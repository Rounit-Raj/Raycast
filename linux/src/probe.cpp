// raycast-probe: checks Wayland connection, capture protocol support, and the h264_nvenc encoder.
#include <algorithm>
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

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
#include <libavutil/pixfmt.h>
}

struct Global {
    uint32_t name;
    std::string interface;
    uint32_t version;
};

struct OutputInfo {
    wl_output* output = nullptr;
    std::string name;
    std::string description;
    int32_t x = 0, y = 0;
    int32_t width = 0, height = 0, refresh_mhz = 0;
    int32_t scale = 1;
};

struct State {
    std::vector<Global> globals;
    std::vector<std::unique_ptr<OutputInfo>> outputs;
    ext_image_copy_capture_manager_v1* copy_manager = nullptr;
    ext_output_image_capture_source_manager_v1* output_source_manager = nullptr;
};

// ---- wl_output events (bound at version <= 4 so the name/description events exist) ----
static void out_geometry(void* d, wl_output*, int32_t x, int32_t y, int32_t, int32_t, int32_t,
                         const char*, const char*, int32_t) {
    auto* o = static_cast<OutputInfo*>(d);
    o->x = x;
    o->y = y;
}
static void out_mode(void* d, wl_output*, uint32_t flags, int32_t w, int32_t h, int32_t refresh) {
    auto* o = static_cast<OutputInfo*>(d);
    if (flags & WL_OUTPUT_MODE_CURRENT) {
        o->width = w;
        o->height = h;
        o->refresh_mhz = refresh;
    }
}
static void out_done(void*, wl_output*) {}
static void out_scale(void* d, wl_output*, int32_t factor) {
    static_cast<OutputInfo*>(d)->scale = factor;
}
static void out_name(void* d, wl_output*, const char* name) {
    static_cast<OutputInfo*>(d)->name = name;
}
static void out_description(void* d, wl_output*, const char* desc) {
    static_cast<OutputInfo*>(d)->description = desc;
}
static const wl_output_listener kOutputListener = {
    out_geometry, out_mode, out_done, out_scale, out_name, out_description};

// ---- registry events ----
static void on_global(void* data, wl_registry* registry, uint32_t name, const char* interface,
                      uint32_t version) {
    auto* s = static_cast<State*>(data);
    s->globals.push_back({name, interface, version});

    if (!std::strcmp(interface, wl_output_interface.name)) {
        auto o = std::make_unique<OutputInfo>();
        o->output = static_cast<wl_output*>(wl_registry_bind(
            registry, name, &wl_output_interface, std::min<uint32_t>(version, 4)));
        wl_output_add_listener(o->output, &kOutputListener, o.get());
        s->outputs.push_back(std::move(o));
    } else if (!std::strcmp(interface, ext_image_copy_capture_manager_v1_interface.name)) {
        s->copy_manager = static_cast<ext_image_copy_capture_manager_v1*>(wl_registry_bind(
            registry, name, &ext_image_copy_capture_manager_v1_interface, 1));
    } else if (!std::strcmp(interface, ext_output_image_capture_source_manager_v1_interface.name)) {
        s->output_source_manager = static_cast<ext_output_image_capture_source_manager_v1*>(
            wl_registry_bind(registry, name, &ext_output_image_capture_source_manager_v1_interface, 1));
    }
}
static void on_global_remove(void*, wl_registry*, uint32_t) {}
static const wl_registry_listener kRegistryListener = {on_global, on_global_remove};

static bool probe_wayland() {
    wl_display* display = wl_display_connect(nullptr);
    if (!display) {
        const char* env = std::getenv("WAYLAND_DISPLAY");
        std::fprintf(stderr, "wayland: cannot connect (WAYLAND_DISPLAY=%s)\n", env ? env : "unset");
        return false;
    }
    State state;
    wl_registry* registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &kRegistryListener, &state);
    wl_display_roundtrip(display);  // receive globals, bind outputs and managers
    wl_display_roundtrip(display);  // receive wl_output events

    std::printf("== wayland: connected\n");
    std::printf("== outputs\n");
    for (const auto& o : state.outputs) {
        std::printf("  %-12s %dx%d@%.2f at %d,%d scale=%d  (%s)\n", o->name.c_str(), o->width,
                    o->height, o->refresh_mhz / 1000.0, o->x, o->y, o->scale,
                    o->description.c_str());
    }

    std::printf("== capture protocols\n");
    const char* wanted[] = {"zwlr_screencopy_manager_v1",
                            "ext_image_copy_capture_manager_v1",
                            "ext_output_image_capture_source_manager_v1",
                            "ext_foreign_toplevel_image_capture_source_manager_v1",
                            "hyprland_workspace_image_capture_source_manager_v1"};
    for (const char* w : wanted) {
        auto it = std::find_if(state.globals.begin(), state.globals.end(),
                               [&](const Global& g) { return g.interface == w; });
        if (it != state.globals.end())
            std::printf("  %-55s v%u\n", w, it->version);
        else
            std::printf("  %-55s not advertised\n", w);
    }
    std::printf("  bound ext_image_copy_capture_manager_v1:            %s\n",
                state.copy_manager ? "yes" : "no");
    std::printf("  bound ext_output_image_capture_source_manager_v1:   %s\n",
                state.output_source_manager ? "yes" : "no");

    bool ok = state.copy_manager && state.output_source_manager;

    if (state.copy_manager) ext_image_copy_capture_manager_v1_destroy(state.copy_manager);
    if (state.output_source_manager)
        ext_output_image_capture_source_manager_v1_destroy(state.output_source_manager);
    for (auto& o : state.outputs) {
        if (wl_output_get_version(o->output) >= 3)
            wl_output_release(o->output);
        else
            wl_output_destroy(o->output);
    }
    wl_registry_destroy(registry);
    wl_display_disconnect(display);
    return ok;
}

static bool probe_encoder() {
    std::printf("== encoder\n");
    const AVCodec* codec = avcodec_find_encoder_by_name("h264_nvenc");
    if (!codec) {
        std::printf("  h264_nvenc: not found in this libavcodec\n");
        return false;
    }
    std::printf("  found: %s (%s)\n", codec->name, codec->long_name);

    AVCodecContext* ctx = avcodec_alloc_context3(codec);
    ctx->width = 1920;
    ctx->height = 1080;
    ctx->time_base = AVRational{1, 60};
    ctx->framerate = AVRational{60, 1};
    ctx->pix_fmt = AV_PIX_FMT_BGR0;

    int rc = avcodec_open2(ctx, codec, nullptr);
    bool ok = rc >= 0;
    if (ok) {
        std::printf("  opened 1920x1080@60 with BGR0 input: yes\n");
    } else {
        char err[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(rc, err, sizeof err);
        std::printf("  open failed: %s (%d)\n", err, rc);
    }
    avcodec_free_context(&ctx);
    return ok;
}

int main() {
    bool wl_ok = probe_wayland();
    bool enc_ok = probe_encoder();
    std::printf("== result: wayland+ext protocols %s, h264_nvenc %s\n", wl_ok ? "OK" : "FAILED",
                enc_ok ? "OK" : "FAILED");
    return (wl_ok && enc_ok) ? 0 : 1;
}
