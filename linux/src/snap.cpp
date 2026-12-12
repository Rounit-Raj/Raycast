// raycast-snap: capture frames of one Wayland output via ext-image-copy-capture-v1 into a
// shared-memory buffer, report the buffer formats offered and the DMA-BUF device (mapped to
// /dev/dri nodes), save the first frame as PPM, then capture more frames and report timing.
// Usage: raycast-snap [output-name] [out.ppm] [repeats] [mode]
//   output-name: default first HEADLESS-* output ("" also means default)
//   repeats:     number of frames to capture after frame 1 (default 1)
//   mode:        "fast" = no per-frame work (no diff, no copy, no per-frame lines): measures
//                the raw delivery rate. Anything else = per-frame damage, presentation
//                interval and pixel diff against the previous frame, plus its processing time.
#include <poll.h>
#include <sys/mman.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <unistd.h>
#include <xf86drm.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <wayland-client.h>
#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"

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

struct DmabufFmt {
    uint32_t format;
    size_t modifiers;
};

struct SessionState {
    uint32_t width = 0, height = 0;
    std::vector<uint32_t> shm_formats;
    std::vector<DmabufFmt> dmabuf_formats;
    bool has_dmabuf_device = false;
    size_t dmabuf_device_bytes = 0;
    dev_t dmabuf_dev = 0;
    bool done = false;
    bool stopped = false;
};

struct FrameState {
    bool ready = false, failed = false;
    uint32_t fail_reason = 0;
    uint32_t transform = 0;
    // Damage: number of damage events and the bounding box of all of them.
    int damage_events = 0;
    int32_t bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
    bool has_time = false;
    uint64_t sec = 0;
    uint32_t nsec = 0;
};

// Result of comparing two frames pixel by pixel (alpha / unused byte ignored).
struct DiffStats {
    size_t changed = 0;
    uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // bounding box of changed pixels (x1,y1 exclusive)
    int max_delta = 0;                         // largest per-channel difference seen
};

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
static void s_dmabuf_device(void* d, ext_image_copy_capture_session_v1*, wl_array* dev) {
    auto* s = static_cast<SessionState*>(d);
    s->has_dmabuf_device = true;
    s->dmabuf_device_bytes = dev->size;
    // The payload is a dev_t; only trust it if the size matches exactly.
    if (dev->size == sizeof(dev_t)) std::memcpy(&s->dmabuf_dev, dev->data, sizeof(dev_t));
}
static void s_dmabuf_format(void* d, ext_image_copy_capture_session_v1*, uint32_t f,
                            wl_array* mods) {
    static_cast<SessionState*>(d)->dmabuf_formats.push_back({f, mods->size / sizeof(uint64_t)});
}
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
static void f_transform(void* d, ext_image_copy_capture_frame_v1*, uint32_t t) {
    static_cast<FrameState*>(d)->transform = t;
}
static void f_damage(void* d, ext_image_copy_capture_frame_v1*, int32_t x, int32_t y, int32_t w,
                     int32_t h) {
    auto* f = static_cast<FrameState*>(d);
    if (f->damage_events == 0) {
        f->bx0 = x;
        f->by0 = y;
        f->bx1 = x + w;
        f->by1 = y + h;
    } else {
        f->bx0 = std::min(f->bx0, x);
        f->by0 = std::min(f->by0, y);
        f->bx1 = std::max(f->bx1, x + w);
        f->by1 = std::max(f->by1, y + h);
    }
    ++f->damage_events;
}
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

// "damage=N rect(s) bbox=x,y WxH" (or "no damage events")
static std::string damage_text(const FrameState& f) {
    if (f.damage_events == 0) return "no damage events";
    char buf[96];
    std::snprintf(buf, sizeof buf, "damage=%d rect(s) bbox=%d,%d %dx%d", f.damage_events, f.bx0,
                  f.by0, f.bx1 - f.bx0, f.by1 - f.by0);
    return buf;
}

// Compare two w*h frames of 32-bit pixels. The top byte (alpha / unused X) is masked out.
static DiffStats diff_frames(const uint32_t* cur, const uint32_t* prev, uint32_t w, uint32_t h) {
    constexpr uint32_t kMask = 0x00FFFFFFu;
    DiffStats s;
    bool any = false;
    for (uint32_t y = 0; y < h; ++y) {
        const uint32_t* c = cur + static_cast<size_t>(y) * w;
        const uint32_t* p = prev + static_cast<size_t>(y) * w;
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t a = c[x] & kMask, b = p[x] & kMask;
            if (a == b) continue;
            ++s.changed;
            if (!any) {
                s.x0 = x;
                s.y0 = y;
                s.x1 = x + 1;
                s.y1 = y + 1;
                any = true;
            } else {
                s.x0 = std::min(s.x0, x);
                s.y0 = std::min(s.y0, y);
                s.x1 = std::max(s.x1, x + 1);
                s.y1 = std::max(s.y1, y + 1);
            }
            for (int sh = 0; sh < 24; sh += 8) {
                int d = std::abs(static_cast<int>((a >> sh) & 0xFF) -
                                 static_cast<int>((b >> sh) & 0xFF));
                s.max_delta = std::max(s.max_delta, d);
            }
        }
    }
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

// Map the advertised dev_t to DRM nodes and print them.
static void print_dmabuf_device(const SessionState& ss) {
    if (!ss.has_dmabuf_device) return;
    if (ss.dmabuf_device_bytes != sizeof(dev_t)) {
        std::printf("dmabuf device: payload is %zu bytes, expected %zu (not decoded)\n",
                    ss.dmabuf_device_bytes, sizeof(dev_t));
        return;
    }
    std::printf("dmabuf device: dev_t major=%u minor=%u\n", major(ss.dmabuf_dev),
                minor(ss.dmabuf_dev));
    drmDevicePtr dev = nullptr;
    int rc = drmGetDeviceFromDevId(ss.dmabuf_dev, 0, &dev);
    if (rc < 0) {
        std::printf("  drmGetDeviceFromDevId failed: %s\n", std::strerror(-rc));
        return;
    }
    const char* kinds[] = {"primary", "control", "render"};
    for (int i = 0; i < DRM_NODE_MAX; ++i) {
        if (dev->available_nodes & (1 << i))
            std::printf("  %s node: %s\n", i < 3 ? kinds[i] : "other", dev->nodes[i]);
    }
    if (dev->bustype == DRM_BUS_PCI && dev->deviceinfo.pci)
        std::printf("  pci vendor=0x%04x device=0x%04x\n", dev->deviceinfo.pci->vendor_id,
                    dev->deviceinfo.pci->device_id);
    drmFreeDevice(&dev);
}

int main(int argc, char** argv) {
    std::string want = argc > 1 ? argv[1] : "";
    const char* out_path = argc > 2 ? argv[2] : "/tmp/raycast-snap.ppm";
    int repeats = argc > 3 ? std::atoi(argv[3]) : 1;
    if (repeats < 1) repeats = 1;
    const bool fast = argc > 4 && !std::strcmp(argv[4], "fast");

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
    std::printf("mode: %s\n", fast ? "fast (no per-frame work)" : "full (diff + per-frame lines)");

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
    std::printf("shm formats offered:");
    for (uint32_t f : ss.shm_formats) std::printf(" %s", format_name(f).c_str());
    std::printf("\n");
    std::printf("dmabuf device advertised: %s\n", ss.has_dmabuf_device ? "yes" : "no");
    print_dmabuf_device(ss);
    std::printf("dmabuf formats offered: %zu\n", ss.dmabuf_formats.size());
    for (size_t i = 0; i < ss.dmabuf_formats.size() && i < 12; ++i)
        std::printf("  %s (%zu modifiers)\n", format_name(ss.dmabuf_formats[i].format).c_str(),
                    ss.dmabuf_formats[i].modifiers);

    // Pick a 32-bit shm format we know how to convert.
    const uint32_t preferred[] = {WL_SHM_FORMAT_XRGB8888, WL_SHM_FORMAT_ARGB8888,
                                  WL_SHM_FORMAT_XBGR8888, WL_SHM_FORMAT_ABGR8888};
    uint32_t chosen = 0;
    bool have_format = false;
    for (uint32_t p : preferred) {
        if (std::find(ss.shm_formats.begin(), ss.shm_formats.end(), p) != ss.shm_formats.end()) {
            chosen = p;
            have_format = true;
            break;
        }
    }
    if (!have_format) {
        std::fprintf(stderr, "no supported shm format offered\n");
        return 1;
    }
    bool bgr_order = chosen == WL_SHM_FORMAT_XRGB8888 || chosen == WL_SHM_FORMAT_ARGB8888;
    std::printf("using shm format: %s\n", format_name(chosen).c_str());

    const uint32_t w = ss.width, h = ss.height, stride = w * 4;
    const size_t size = static_cast<size_t>(stride) * h;
    int fd = memfd_create("raycast-snap", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, static_cast<off_t>(size)) < 0) {
        std::perror("memfd");
        return 1;
    }
    void* map = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) {
        std::perror("mmap");
        return 1;
    }
    wl_shm_pool* pool = wl_shm_create_pool(g.shm, fd, static_cast<int32_t>(size));
    wl_buffer* buffer = wl_shm_pool_create_buffer(pool, 0, w, h, stride, chosen);
    wl_shm_pool_destroy(pool);
    close(fd);

    auto capture_one = [&](int timeout_ms, FrameState& fs, double& ms) -> bool {
        fs = FrameState{};
        auto* frame = ext_image_copy_capture_session_v1_create_frame(session);
        ext_image_copy_capture_frame_v1_add_listener(frame, &kFrameListener, &fs);
        ext_image_copy_capture_frame_v1_attach_buffer(frame, buffer);
        ext_image_copy_capture_frame_v1_damage_buffer(frame, 0, 0, w, h);
        auto t0 = Clock::now();
        ext_image_copy_capture_frame_v1_capture(frame);
        wait_for(display, [&] { return fs.ready || fs.failed || ss.stopped; }, timeout_ms);
        ms = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        ext_image_copy_capture_frame_v1_destroy(frame);
        return fs.ready;
    };

    FrameState f1;
    double ms1 = 0;
    if (!capture_one(3000, f1, ms1)) {
        std::fprintf(stderr, "frame 1: %s after %.1f ms (fail reason %u, wl error %d)\n",
                     f1.failed ? "failed" : "no result", ms1, f1.fail_reason,
                     wl_display_get_error(display));
        return 1;
    }
    std::printf("frame 1: ready after %.1f ms, transform=%u, %s", ms1, f1.transform,
                damage_text(f1).c_str());
    if (f1.has_time) std::printf(", presentation=%llu.%09u s",
                                 static_cast<unsigned long long>(f1.sec), f1.nsec);
    std::printf("\n");

    // Convert to RGB, gather simple statistics, save as PPM.
    const uint8_t* px = static_cast<const uint8_t*>(map);
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3);
    size_t nonblack = 0;
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const uint8_t* p = px + static_cast<size_t>(y) * stride + static_cast<size_t>(x) * 4;
            uint8_t r = bgr_order ? p[2] : p[0], gg = p[1], b = bgr_order ? p[0] : p[2];
            uint8_t* o = &rgb[(static_cast<size_t>(y) * w + x) * 3];
            o[0] = r;
            o[1] = gg;
            o[2] = b;
            if (r || gg || b) ++nonblack;
        }
    }
    auto at = [&](uint32_t x, uint32_t y) {
        const uint8_t* o = &rgb[(static_cast<size_t>(y) * w + x) * 3];
        std::printf("  (%4u,%4u) = %3u,%3u,%3u\n", x, y, o[0], o[1], o[2]);
    };
    std::printf("non-black pixels: %.1f%%\n", 100.0 * nonblack / (static_cast<double>(w) * h));
    at(0, 0);
    at(w - 1, 0);
    at(w / 2, h / 2);
    at(0, h - 1);
    at(w - 1, h - 1);

    if (FILE* fp = std::fopen(out_path, "wb")) {
        std::fprintf(fp, "P6\n%u %u\n255\n", w, h);
        std::fwrite(rgb.data(), 1, rgb.size(), fp);
        std::fclose(fp);
        std::printf("saved %s\n", out_path);
    } else {
        std::perror("fopen");
    }

    // Keep a copy of frame 1 so later frames can be compared pixel by pixel (full mode only).
    std::vector<uint32_t> prev;
    if (!fast) {
        prev.resize(static_cast<size_t>(w) * h);
        std::memcpy(prev.data(), map, size);
    }

    // Frames after the first. Presentation intervals come from the compositor's timestamps.
    std::vector<double> lat, dts, proc;
    int identical_frames = 0, changed_frames = 0, delivered = 0;
    bool prev_has_time = f1.has_time;
    double prev_present = f1.has_time ? present_seconds(f1) : 0.0;
    auto loop_start = Clock::now();
    for (int i = 0; i < repeats; ++i) {
        FrameState fn;
        double ms = 0;
        bool ok = capture_one(10000, fn, ms);
        if (!ok) {
            std::printf("frame %d: %s after %.1f ms (stopping)\n", i + 2,
                        fn.failed ? "failed" : "no frame (timeout)", ms);
            break;
        }
        ++delivered;
        double dt_ms = -1.0;
        if (fn.has_time && prev_has_time) {
            dt_ms = (present_seconds(fn) - prev_present) * 1000.0;
            dts.push_back(dt_ms);
        }
        prev_has_time = fn.has_time;
        if (fn.has_time) prev_present = present_seconds(fn);
        lat.push_back(ms);

        if (!fast) {
            auto p0 = Clock::now();
            DiffStats ds = diff_frames(static_cast<const uint32_t*>(map), prev.data(), w, h);
            std::memcpy(prev.data(), map, size);
            proc.push_back(std::chrono::duration<double, std::milli>(Clock::now() - p0).count());

            std::printf("frame %d: ready after %7.1f ms, %s", i + 2, ms, damage_text(fn).c_str());
            if (dt_ms >= 0) std::printf(", present dt=%.1f ms", dt_ms);
            if (ds.changed == 0) {
                std::printf(", pixels: identical");
                ++identical_frames;
            } else {
                std::printf(", pixels changed=%zu (%.3f%%) bbox=%u,%u %ux%u maxdelta=%d", ds.changed,
                            100.0 * static_cast<double>(ds.changed) / (static_cast<double>(w) * h),
                            ds.x0, ds.y0, ds.x1 - ds.x0, ds.y1 - ds.y0, ds.max_delta);
                ++changed_frames;
            }
            std::printf("\n");
        }
    }
    double elapsed = std::chrono::duration<double>(Clock::now() - loop_start).count();

    std::printf("delivered: %d frame(s) in %.2f s = %.1f fps\n", delivered, elapsed,
                elapsed > 0 ? delivered / elapsed : 0.0);
    print_stats("present dt", dts);
    size_t b1 = 0, b2 = 0, b3 = 0, b4 = 0;
    for (double d : dts) {
        if (d <= 20) ++b1;
        else if (d <= 25) ++b2;
        else if (d <= 50) ++b3;
        else ++b4;
    }
    std::printf("present dt buckets: <=20ms %zu, 20-25ms %zu, 25-50ms %zu, >50ms %zu\n", b1, b2,
                b3, b4);
    print_stats("processing per frame (diff+copy)", proc);
    if (lat.size() > 1) {
        std::vector<double> sorted = lat;
        std::sort(sorted.begin(), sorted.end());
        std::printf("latency over %zu frames: min %.1f  median %.1f  max %.1f ms\n", lat.size(),
                    sorted.front(), sorted[sorted.size() / 2], sorted.back());
    }
    if (!fast)
        std::printf("summary: %d frame(s) identical to the previous, %d changed\n",
                    identical_frames, changed_frames);

    munmap(map, size);
    wl_buffer_destroy(buffer);
    ext_image_copy_capture_session_v1_destroy(session);
    ext_image_capture_source_v1_destroy(source);
    ext_image_copy_capture_manager_v1_destroy(g.copy_mgr);
    ext_output_image_capture_source_manager_v1_destroy(g.source_mgr);
    wl_display_disconnect(display);
    return 0;
}
