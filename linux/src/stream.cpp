// raycast-stream (derived from enc2.cpp): double-buffered capture + encoder thread. Two shm buffers alternate: the next
// capture is requested right after a frame is ready, while a worker thread encodes the
// finished buffer with h264_nvenc (libavcodec, bgr0 straight from shm). Sends H.264
// (Annex B) over TCP from a separate sender thread (13-byte header, see
// docs/streaming-design.md) and reports achieved fps, CPU use and per-stage timings.
// Usage: raycast-stream [output-name] [port] [frames] [fps] [queue]
//   output-name: default first HEADLESS-* output ("" also means default)
//   port:        TCP port, listens on 127.0.0.1, default 5600; capture starts once a client connects
//                one client at a time: after a disconnect (or after <frames> frames) it waits for the next client
//   frames:      number of frames to capture and encode (default 600)
//   fps:         encoder frame rate / timestamp base (default 60)
//   queue:       sender queue capacity in packets, default 30
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <wayland-client.h>
#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/buffer.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libavutil/pixfmt.h>
}

using Clock = std::chrono::steady_clock;

struct OutputInfo {
    wl_output* output = nullptr;
    std::string name;
};

struct Globals {
    wl_shm* shm = nullptr;
    ext_image_copy_capture_manager_v1* copy_mgr = nullptr;
    ext_output_image_capture_source_manager_v1* source_mgr = nullptr;
    std::vector<std::unique_ptr<OutputInfo>> outputs;
};

struct SessionState {
    uint32_t width = 0, height = 0;
    std::vector<uint32_t> shm_formats;
    bool done = false;
    bool stopped = false;
};

struct FrameState {
    bool ready = false, failed = false;
    uint32_t fail_reason = 0;
    bool has_time = false;
    uint64_t sec = 0;
    uint32_t nsec = 0;
};

// One outstanding capture request at a time.
struct Pending {
    ext_image_copy_capture_frame_v1* frame = nullptr;
    FrameState fs;
    Clock::time_point t_request;
};

// Work item for the encoder thread; buf < 0 means "stop".
struct Job {
    int buf;
    int64_t pts;
};

// ---- wire format (docs/streaming-design.md): 13-byte little-endian header + Annex B payload ----
static constexpr size_t kHeaderSize = 13;
static constexpr uint32_t kMaxPayload = 4u * 1024 * 1024;

// One packet waiting for the sender thread: header and payload in one buffer, so that it
// goes out in a single send() call.
struct SendItem {
    std::vector<uint8_t> wire;
};

static void put_le32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
static void put_le64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

// send() may write fewer bytes than asked, so loop. MSG_NOSIGNAL: a closed peer returns an
// error (EPIPE) instead of killing the process with SIGPIPE.
static bool send_all(int fd, const uint8_t* p, size_t n) {
    while (n > 0) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += w;
        n -= static_cast<size_t>(w);
    }
    return true;
}

// ---- wl_output (only the name matters here) ----
static void out_geometry(void*, wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t,
                         const char*, const char*, int32_t) {}
static void out_mode(void*, wl_output*, uint32_t, int32_t, int32_t, int32_t) {}
static void out_done(void*, wl_output*) {}
static void out_scale(void*, wl_output*, int32_t) {}
static void out_name(void* d, wl_output*, const char* name) {
    static_cast<OutputInfo*>(d)->name = name;
}
static void out_description(void*, wl_output*, const char*) {}
static const wl_output_listener kOutputListener = {
    .geometry = out_geometry, .mode = out_mode, .done = out_done,
    .scale = out_scale, .name = out_name, .description = out_description};

// ---- registry ----
static void on_global(void* data, wl_registry* reg, uint32_t name, const char* iface,
                      uint32_t version) {
    auto* g = static_cast<Globals*>(data);
    if (!std::strcmp(iface, wl_shm_interface.name)) {
        g->shm = static_cast<wl_shm*>(wl_registry_bind(reg, name, &wl_shm_interface, 1));
    } else if (!std::strcmp(iface, ext_image_copy_capture_manager_v1_interface.name)) {
        g->copy_mgr = static_cast<ext_image_copy_capture_manager_v1*>(
            wl_registry_bind(reg, name, &ext_image_copy_capture_manager_v1_interface, 1));
    } else if (!std::strcmp(iface, ext_output_image_capture_source_manager_v1_interface.name)) {
        g->source_mgr = static_cast<ext_output_image_capture_source_manager_v1*>(
            wl_registry_bind(reg, name, &ext_output_image_capture_source_manager_v1_interface, 1));
    } else if (!std::strcmp(iface, wl_output_interface.name)) {
        auto o = std::make_unique<OutputInfo>();
        o->output = static_cast<wl_output*>(
            wl_registry_bind(reg, name, &wl_output_interface, std::min<uint32_t>(version, 4)));
        wl_output_add_listener(o->output, &kOutputListener, o.get());
        g->outputs.push_back(std::move(o));
    }
}
static void on_global_remove(void*, wl_registry*, uint32_t) {}
static const wl_registry_listener kRegistryListener = {on_global, on_global_remove};

// ---- capture session ----
static void s_buffer_size(void* d, ext_image_copy_capture_session_v1*, uint32_t w, uint32_t h) {
    auto* s = static_cast<SessionState*>(d);
    s->width = w;
    s->height = h;
}
static void s_shm_format(void* d, ext_image_copy_capture_session_v1*, uint32_t f) {
    static_cast<SessionState*>(d)->shm_formats.push_back(f);
}
static void s_dmabuf_device(void*, ext_image_copy_capture_session_v1*, wl_array*) {}
static void s_dmabuf_format(void*, ext_image_copy_capture_session_v1*, uint32_t, wl_array*) {}
static void s_done(void* d, ext_image_copy_capture_session_v1*) {
    static_cast<SessionState*>(d)->done = true;
}
static void s_stopped(void* d, ext_image_copy_capture_session_v1*) {
    static_cast<SessionState*>(d)->stopped = true;
}
static const ext_image_copy_capture_session_v1_listener kSessionListener = {
    .buffer_size = s_buffer_size, .shm_format = s_shm_format, .dmabuf_device = s_dmabuf_device,
    .dmabuf_format = s_dmabuf_format, .done = s_done, .stopped = s_stopped};

// ---- capture frame ----
static void f_transform(void*, ext_image_copy_capture_frame_v1*, uint32_t) {}
static void f_damage(void*, ext_image_copy_capture_frame_v1*, int32_t, int32_t, int32_t,
                     int32_t) {}
static void f_presentation_time(void* d, ext_image_copy_capture_frame_v1*, uint32_t hi,
                                uint32_t lo, uint32_t nsec) {
    auto* f = static_cast<FrameState*>(d);
    f->has_time = true;
    f->sec = (static_cast<uint64_t>(hi) << 32) | lo;
    f->nsec = nsec;
}
static void f_ready(void* d, ext_image_copy_capture_frame_v1*) {
    static_cast<FrameState*>(d)->ready = true;
}
static void f_failed(void* d, ext_image_copy_capture_frame_v1*, uint32_t reason) {
    auto* f = static_cast<FrameState*>(d);
    f->failed = true;
    f->fail_reason = reason;
}
static const ext_image_copy_capture_frame_v1_listener kFrameListener = {
    .transform = f_transform, .damage = f_damage, .presentation_time = f_presentation_time,
    .ready = f_ready, .failed = f_failed};

static double present_seconds(const FrameState& f) {
    return static_cast<double>(f.sec) + static_cast<double>(f.nsec) * 1e-9;
}

static double ms_since(Clock::time_point t) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

// Dispatch events until done() is true or the timeout passes.
template <class Pred>
static bool wait_for(wl_display* d, Pred done, int timeout_ms) {
    auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    while (!done()) {
        while (wl_display_prepare_read(d) != 0) wl_display_dispatch_pending(d);
        if (wl_display_flush(d) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(d);
            return false;
        }
        int remaining = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                             deadline - Clock::now()).count());
        if (remaining <= 0) {
            wl_display_cancel_read(d);
            return done();
        }
        pollfd pfd{wl_display_get_fd(d), POLLIN, 0};
        int r = poll(&pfd, 1, remaining);
        if (r > 0) {
            if (wl_display_read_events(d) < 0) return false;
        } else {
            wl_display_cancel_read(d);
        }
        wl_display_dispatch_pending(d);
    }
    return true;
}

static std::string format_name(uint32_t f) {
    if (f == WL_SHM_FORMAT_ARGB8888) return "ARGB8888";
    if (f == WL_SHM_FORMAT_XRGB8888) return "XRGB8888";
    char s[5] = {static_cast<char>(f), static_cast<char>(f >> 8), static_cast<char>(f >> 16),
                 static_cast<char>(f >> 24), 0};
    return s;
}

// "label: n=.. mean .. median .. p95 .. max .. ms"
static void print_stats(const char* label, std::vector<double> v) {
    if (v.empty()) return;
    std::sort(v.begin(), v.end());
    double sum = 0;
    for (double x : v) sum += x;
    size_t p95 = std::min(v.size() - 1, static_cast<size_t>(static_cast<double>(v.size()) * 0.95));
    std::printf("%s: n=%zu mean %.2f  median %.2f  p95 %.2f  max %.2f ms\n", label, v.size(),
                sum / static_cast<double>(v.size()), v[v.size() / 2], v[p95], v.back());
}

static std::string av_err(int code) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {0};
    av_strerror(code, buf, sizeof buf);
    return buf;
}

static double cpu_seconds() {
    rusage ru{};
    getrusage(RUSAGE_SELF, &ru);
    return static_cast<double>(ru.ru_utime.tv_sec + ru.ru_stime.tv_sec) +
           static_cast<double>(ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) * 1e-6;
}

static void noop_free(void*, uint8_t*) {}

int main(int argc, char** argv) {
    std::string want = argc > 1 ? argv[1] : "";
    int port = argc > 2 ? std::atoi(argv[2]) : 5600;
    int total = argc > 3 ? std::atoi(argv[3]) : 600;
    int fps = argc > 4 ? std::atoi(argv[4]) : 60;
    size_t queue_cap = argc > 5 ? static_cast<size_t>(std::atoi(argv[5])) : 30;
    const char* delay_opt = "0";  // nvenc delay 0: the packet exists when send_frame returns
    if (total < 1) total = 1;
    if (fps < 1) fps = 60;
    if (port < 1 || port > 65535) port = 5600;
    if (queue_cap < 1) queue_cap = 1;

    // ---- Wayland setup ----
    wl_display* display = wl_display_connect(nullptr);
    if (!display) {
        std::fprintf(stderr, "cannot connect to the wayland display\n");
        return 1;
    }
    Globals g;
    wl_registry* registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &kRegistryListener, &g);
    wl_display_roundtrip(display);
    wl_display_roundtrip(display);

    if (!g.shm || !g.copy_mgr || !g.source_mgr) {
        std::fprintf(stderr, "missing globals: wl_shm=%d copy_mgr=%d source_mgr=%d\n", !!g.shm,
                     !!g.copy_mgr, !!g.source_mgr);
        return 1;
    }

    OutputInfo* target = nullptr;
    for (auto& o : g.outputs) {
        bool match = want.empty() ? o->name.rfind("HEADLESS-", 0) == 0 : o->name == want;
        if (match) {
            target = o.get();
            break;
        }
    }
    if (!target) {
        std::fprintf(stderr, "output not found (wanted '%s'); available:", want.c_str());
        for (auto& o : g.outputs) std::fprintf(stderr, " %s", o->name.c_str());
        std::fprintf(stderr, "\n");
        return 1;
    }
    std::printf("output: %s\n", target->name.c_str());

    ext_image_capture_source_v1* source =
        ext_output_image_capture_source_manager_v1_create_source(g.source_mgr, target->output);
    ext_image_copy_capture_session_v1* session =
        ext_image_copy_capture_manager_v1_create_session(g.copy_mgr, source, 0);
    SessionState ss;
    ext_image_copy_capture_session_v1_add_listener(session, &kSessionListener, &ss);

    if (!wait_for(display, [&] { return ss.done || ss.stopped; }, 3000) || ss.stopped) {
        std::fprintf(stderr, "session did not become ready (stopped=%d, wl error=%d)\n",
                     ss.stopped, wl_display_get_error(display));
        return 1;
    }
    std::printf("session buffer size: %ux%u\n", ss.width, ss.height);

    // XRGB8888 (bytes B,G,R,X) = bgr0, ARGB8888 = bgra: both go to the encoder unconverted.
    uint32_t chosen = 0;
    AVPixelFormat pix_fmt = AV_PIX_FMT_NONE;
    if (std::find(ss.shm_formats.begin(), ss.shm_formats.end(), WL_SHM_FORMAT_XRGB8888) !=
        ss.shm_formats.end()) {
        chosen = WL_SHM_FORMAT_XRGB8888;
        pix_fmt = AV_PIX_FMT_BGR0;
    } else if (std::find(ss.shm_formats.begin(), ss.shm_formats.end(), WL_SHM_FORMAT_ARGB8888) !=
               ss.shm_formats.end()) {
        chosen = WL_SHM_FORMAT_ARGB8888;
        pix_fmt = AV_PIX_FMT_BGRA;
    } else {
        std::fprintf(stderr, "neither XRGB8888 nor ARGB8888 offered\n");
        return 1;
    }
    std::printf("shm format: %s -> libavcodec pix_fmt %s\n", format_name(chosen).c_str(),
                av_get_pix_fmt_name(pix_fmt));

    // Two buffers in one memfd: buffer 0 at offset 0, buffer 1 at offset `size`.
    const uint32_t w = ss.width, h = ss.height, stride = w * 4;
    const size_t size = static_cast<size_t>(stride) * h;
    int fd = memfd_create("raycast-enc2", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, static_cast<off_t>(size * 2)) < 0) {
        std::perror("memfd");
        return 1;
    }
    void* map = mmap(nullptr, size * 2, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) {
        std::perror("mmap");
        return 1;
    }
    uint8_t* base = static_cast<uint8_t*>(map);
    wl_shm_pool* pool = wl_shm_create_pool(g.shm, fd, static_cast<int32_t>(size * 2));
    wl_buffer* buffers[2];
    for (int i = 0; i < 2; ++i)
        buffers[i] = wl_shm_pool_create_buffer(pool, static_cast<int32_t>(size * i), w, h,
                                               stride, chosen);
    wl_shm_pool_destroy(pool);
    close(fd);

    // ---- Encoder setup ----
    const AVCodec* codec = avcodec_find_encoder_by_name("h264_nvenc");
    if (!codec) {
        std::fprintf(stderr, "encoder h264_nvenc not found\n");
        return 1;
    }
    AVCodecContext* ctx = nullptr;
    AVPacket* pkt = av_packet_alloc();
    // Every client session gets a fresh encoder context, so its first packet is an IDR frame
    // with SPS/PPS in front (what a client joining mid-stream needs).
    auto open_encoder = [&]() -> bool {
        ctx = avcodec_alloc_context3(codec);
        ctx->width = static_cast<int>(w);
        ctx->height = static_cast<int>(h);
        ctx->pix_fmt = pix_fmt;
        ctx->time_base = AVRational{1, fps};
        ctx->framerate = AVRational{fps, 1};
        ctx->gop_size = fps;  // keyframe every second
        ctx->max_b_frames = 0;
        ctx->bit_rate = 20'000'000;
        auto set_opt = [&](const char* k, const char* v) {
            int sr = av_opt_set(ctx->priv_data, k, v, 0);
            std::printf("  option %s=%s -> %s\n", k, v, sr < 0 ? av_err(sr).c_str() : "ok");
        };
        std::printf("encoder: %s, %dx%d @ %d fps, %lld bit/s\n", codec->name, ctx->width,
                    ctx->height, fps, static_cast<long long>(ctx->bit_rate));
        set_opt("preset", "p1");
        set_opt("tune", "ll");
        set_opt("zerolatency", "1");
        set_opt("delay", delay_opt);
        int r = avcodec_open2(ctx, codec, nullptr);
        if (r < 0) {
            std::fprintf(stderr, "avcodec_open2 failed: %s\n", av_err(r).c_str());
            avcodec_free_context(&ctx);
            return false;
        }
        return true;
    };

    // ---- Network: keep listening on loopback, serve one client at a time ----
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (lfd < 0 || setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) < 0 ||
        bind(lfd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) < 0 || listen(lfd, 1) < 0) {
        std::perror("listen");
        return 1;
    }
    int exit_code = 0;
    bool capture_dead = false;  // capture session stopped or a frame failed: nothing more to serve
    for (int session_no = 1;; ++session_no) {
        std::printf("waiting for a client on 127.0.0.1:%d\n", port);
        std::fflush(stdout);
        int cfd = accept(lfd, nullptr, nullptr);
        if (cfd < 0) {
            std::perror("accept");
            return 1;
        }
        setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        std::printf("session %d: client connected, TCP_NODELAY on, queue capacity %zu packets\n",
                    session_no, queue_cap);
        std::fflush(stdout);
        if (!open_encoder()) {
            close(cfd);
            return 1;
        }

        // ---- Shared state between the capture thread (this one) and the encoder thread ----
        std::mutex mu;
        std::condition_variable cv;
        std::deque<Job> queue;
        bool busy[2] = {false, false};  // buffer is queued for, or being read by, the encoder

        std::vector<Clock::time_point> ready_time(static_cast<size_t>(total));
        std::vector<double> send_ms, queue_ms, lat_ms;  // written by the encoder thread only
        size_t bytes_out = 0;
        int packets = 0;
        bool enc_ok = true;

        // ---- Sender: bounded queue between the encoder thread and a sender thread ----
        // The encoder thread only copies a finished packet into the queue and never waits on the
        // network. When the queue is full, packets are dropped until the next keyframe, because a
        // dropped P-frame would corrupt every frame up to the next keyframe.
        std::mutex smu;
        std::condition_variable scv;
        std::deque<SendItem> squeue;                // guarded by smu
        bool sender_stop = false;                   // guarded by smu
        size_t max_depth = 0;                       // guarded by smu
        bool dropping = false;                      // encoder thread only
        size_t dropped = 0, drop_runs = 0;          // encoder thread only
        std::atomic<bool> net_ok{true};
        size_t sent_packets = 0, sent_bytes = 0;    // sender thread only, read after join
        std::vector<double> sendcall_ms;            // sender thread only, read after join

        auto enqueue = [&](const AVPacket* p) {
            if (!net_ok) return;
            const bool key = (p->flags & AV_PKT_FLAG_KEY) != 0;
            const bool framable = p->size > 0 && static_cast<uint32_t>(p->size) <= kMaxPayload;
            bool accept = false;
            if (framable && !(dropping && !key)) {
                std::lock_guard<std::mutex> lk(smu);
                accept = squeue.size() < queue_cap;
            }
            if (!accept) {
                ++dropped;
                if (!dropping) ++drop_runs;
                dropping = true;
                return;
            }
            dropping = false;
            int64_t pts_us = 0;
            if (p->pts >= 0 && p->pts < total)
                pts_us = std::chrono::duration_cast<std::chrono::microseconds>(
                             ready_time[static_cast<size_t>(p->pts)] - ready_time[0]).count();
            SendItem it;
            it.wire.resize(kHeaderSize + static_cast<size_t>(p->size));
            put_le32(it.wire.data(), static_cast<uint32_t>(p->size));
            put_le64(it.wire.data() + 4, static_cast<uint64_t>(pts_us));
            it.wire[12] = key ? 1 : 0;
            std::memcpy(it.wire.data() + kHeaderSize, p->data, static_cast<size_t>(p->size));
            {
                std::lock_guard<std::mutex> lk(smu);
                squeue.push_back(std::move(it));
                max_depth = std::max(max_depth, squeue.size());
            }
            scv.notify_one();
        };

        std::thread send_thread([&] {
            for (;;) {
                SendItem it;
                {
                    std::unique_lock<std::mutex> lk(smu);
                    scv.wait(lk, [&] { return !squeue.empty() || sender_stop; });
                    if (squeue.empty()) break;  // stop requested and the queue is drained
                    it = std::move(squeue.front());
                    squeue.pop_front();
                }
                auto t0 = Clock::now();
                if (!send_all(cfd, it.wire.data(), it.wire.size())) {
                    std::fprintf(stderr, "send failed: %s\n", std::strerror(errno));
                    net_ok = false;
                    break;
                }
                sendcall_ms.push_back(ms_since(t0));
                ++sent_packets;
                sent_bytes += it.wire.size();
            }
        });

        auto drain = [&]() -> bool {
            for (;;) {
                int rr = avcodec_receive_packet(ctx, pkt);
                if (rr == AVERROR(EAGAIN) || rr == AVERROR_EOF) return true;
                if (rr < 0) {
                    std::fprintf(stderr, "receive_packet: %s\n", av_err(rr).c_str());
                    return false;
                }
                if (pkt->pts >= 0 && pkt->pts < total)
                    lat_ms.push_back(ms_since(ready_time[static_cast<size_t>(pkt->pts)]));
                enqueue(pkt);
                bytes_out += static_cast<size_t>(pkt->size);
                ++packets;
                av_packet_unref(pkt);
            }
        };

        std::thread enc_thread([&] {
            AVFrame* frame = av_frame_alloc();
            for (;;) {
                Job job;
                {
                    std::unique_lock<std::mutex> lk(mu);
                    cv.wait(lk, [&] { return !queue.empty(); });
                    job = queue.front();
                    queue.pop_front();
                }
                if (job.buf < 0) break;
                if (enc_ok) {
                    queue_ms.push_back(ms_since(ready_time[static_cast<size_t>(job.pts)]));
                    // The frame points into the shm buffer. A refcounted wrapper with a no-op
                    // free makes libavcodec reference the memory instead of copying it.
                    uint8_t* p = base + static_cast<size_t>(job.buf) * size;
                    av_frame_unref(frame);
                    frame->format = pix_fmt;
                    frame->width = static_cast<int>(w);
                    frame->height = static_cast<int>(h);
                    frame->data[0] = p;
                    frame->linesize[0] = static_cast<int>(stride);
                    frame->buf[0] = av_buffer_create(p, size, noop_free, nullptr,
                                                     AV_BUFFER_FLAG_READONLY);
                    frame->pts = job.pts;
                    auto t0 = Clock::now();
                    int sr = avcodec_send_frame(ctx, frame);
                    send_ms.push_back(ms_since(t0));
                    if (sr < 0) {
                        std::fprintf(stderr, "send_frame: %s\n", av_err(sr).c_str());
                        enc_ok = false;
                    }
                }
                {
                    std::lock_guard<std::mutex> lk(mu);
                    busy[job.buf] = false;  // send_frame is done with this buffer
                }
                cv.notify_all();
                if (enc_ok && !drain()) enc_ok = false;
            }
            avcodec_send_frame(ctx, nullptr);  // flush
            drain();
            av_frame_free(&frame);
        });

        // ---- Capture loop ----
        Pending pend;
        auto request = [&](int idx) {
            pend.fs = FrameState{};
            pend.frame = ext_image_copy_capture_session_v1_create_frame(session);
            ext_image_copy_capture_frame_v1_add_listener(pend.frame, &kFrameListener, &pend.fs);
            ext_image_copy_capture_frame_v1_attach_buffer(pend.frame, buffers[idx]);
            ext_image_copy_capture_frame_v1_damage_buffer(pend.frame, 0, 0, w, h);
            pend.t_request = Clock::now();
            ext_image_copy_capture_frame_v1_capture(pend.frame);
        };

        std::vector<double> wait_ms, present_dt, bufwait_ms;
        int captured = 0;
        bool prev_has_time = false;
        double prev_present = 0.0;

        double cpu0 = cpu_seconds();
        auto t_start = Clock::now();
        int cur = 0;
        request(cur);
        for (int i = 0; i < total; ++i) {
            wait_for(display, [&] { return pend.fs.ready || pend.fs.failed || ss.stopped; }, 10000);
            auto t_ready = Clock::now();
            double wms = std::chrono::duration<double, std::milli>(t_ready - pend.t_request).count();
            FrameState done = pend.fs;
            ext_image_copy_capture_frame_v1_destroy(pend.frame);
            pend.frame = nullptr;
            if (!done.ready) {
                std::printf("frame %d: %s after %.1f ms (stopping)\n", i,
                            done.failed ? "capture failed" : "no frame (timeout)", wms);
                if (done.failed || ss.stopped) capture_dead = true;
                break;
            }
            ++captured;
            if (!net_ok) {
                std::printf("client connection lost, stopping capture\n");
                break;
            }
            wait_ms.push_back(wms);
            if (done.has_time && prev_has_time)
                present_dt.push_back((present_seconds(done) - prev_present) * 1000.0);
            prev_has_time = done.has_time;
            if (done.has_time) prev_present = present_seconds(done);

            // Hand the finished buffer to the encoder, then immediately request the next frame
            // into the other buffer.
            ready_time[static_cast<size_t>(i)] = t_ready;
            {
                std::lock_guard<std::mutex> lk(mu);
                busy[cur] = true;
                queue.push_back(Job{cur, i});
            }
            cv.notify_all();
            if (i + 1 < total) {
                int next = 1 - cur;
                auto tw = Clock::now();
                {
                    std::unique_lock<std::mutex> lk(mu);
                    cv.wait(lk, [&] { return !busy[next]; });
                }
                bufwait_ms.push_back(ms_since(tw));
                request(next);
                cur = next;
            }
        }
        {
            std::lock_guard<std::mutex> lk(mu);
            queue.push_back(Job{-1, 0});
        }
        cv.notify_all();
        enc_thread.join();
        double wall = std::chrono::duration<double>(Clock::now() - t_start).count();
        double cpu = cpu_seconds() - cpu0;
        {
            std::lock_guard<std::mutex> lk(smu);
            sender_stop = true;
        }
        scv.notify_all();
        send_thread.join();  // sends whatever is still queued, then returns
        close(cfd);

        // ---- Report ----
        std::printf("\ncaptured %d frame(s), %d packet(s) in %.2f s = %.1f fps%s\n", captured, packets,
                    wall, wall > 0 ? captured / wall : 0.0, enc_ok ? "" : " (encoder error)");
        std::printf("encoded: %zu bytes (%.2f Mbit/s at %.1f fps)\n", bytes_out,
                    wall > 0 ? static_cast<double>(bytes_out) * 8.0 / wall / 1e6 : 0.0,
                    wall > 0 ? captured / wall : 0.0);
        std::printf("sender: %zu packet(s), %zu bytes sent incl. headers; dropped %zu packet(s) in "
                    "%zu run(s); max queue depth %zu of %zu%s\n",
                    sent_packets, sent_bytes, dropped, drop_runs, max_depth, queue_cap,
                    net_ok ? "" : " (connection lost)");
        print_stats("send call (one packet)", sendcall_ms);
        std::printf("process CPU: %.3f s over %.2f s wall = %.1f%% of one core, %.2f ms per frame\n",
                    cpu, wall, wall > 0 ? 100.0 * cpu / wall : 0.0,
                    captured > 0 ? 1000.0 * cpu / captured : 0.0);
        if (!lat_ms.empty()) std::printf("first frame latency: %.2f ms\n", lat_ms.front());
        print_stats("capture wait", wait_ms);
        print_stats("present dt", present_dt);
        print_stats("buffer wait (encoder behind)", bufwait_ms);
        print_stats("queue wait (ready -> encode start)", queue_ms);
        print_stats("send_frame call", send_ms);
        print_stats("latency (ready -> packet)", lat_ms);
        size_t b1 = 0, b2 = 0, b3 = 0, b4 = 0;
        for (double d : present_dt) {
            if (d <= 20) ++b1;
            else if (d <= 25) ++b2;
            else if (d <= 50) ++b3;
            else ++b4;
        }
        std::printf("present dt buckets: <=20ms %zu, 20-25ms %zu, 25-50ms %zu, >50ms %zu\n", b1, b2,
                    b3, b4);

        avcodec_free_context(&ctx);
        if (!enc_ok) exit_code = 1;
        if (capture_dead || !enc_ok) break;
        std::printf("session %d finished, waiting for the next client\n\n", session_no);
    }
    close(lfd);

    av_packet_free(&pkt);
    avcodec_free_context(&ctx);
    munmap(map, size * 2);
    for (int i = 0; i < 2; ++i) wl_buffer_destroy(buffers[i]);
    ext_image_copy_capture_session_v1_destroy(session);
    ext_image_capture_source_v1_destroy(source);
    ext_image_copy_capture_manager_v1_destroy(g.copy_mgr);
    ext_output_image_capture_source_manager_v1_destroy(g.source_mgr);
    wl_display_disconnect(display);
    return exit_code;
}
