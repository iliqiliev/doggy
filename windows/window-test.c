/*
 * Distributed under terms of the GPL3 license.
 */

// Opens windows using the Win32 backend of GLFW, draws in them using the
// OpenGL GPU driver and logs all the events received, to test both without the
// rest of kitty. The log is printed and also saved as window-test.log.
// Without a working OpenGL driver it falls back to software rendering, as kitty
// does, using Mesa from a mesa folder next to it, see fetch-deps.py. Run it as
// window-test.exe software to always use software rendering.

#include "../glfw/internal.h"
#include "../gpu/api.h"
#include <stdarg.h>

GLFWAPI void *glfwGetWin32Window(GLFWwindow *handle);
bool kitty_gpu_driver_load(uint32_t api_version, const GPUDriverInitParams *params, GPUDriverAPI *api, void **driver, char *errbuf, size_t errbuf_size);

typedef struct Params {
    float size[2], mouse[2], hue, blink;
} Params;

typedef struct TestWindow {
    GLFWwindow *handle;
    int number, width, height;
    gpu_surface_t surface;
    gpu_vertex_layout_t layout;
    Params params;
    unsigned frames;
    bool needs_render;
} TestWindow;

static FILE *log_file;
static GPUDriverAPI gpu;
static void *driver;
static gpu_pipeline_t pipeline;
static TestWindow windows[8];
static unsigned window_count, total_opened;
static const char *clipboard_text = "Copied from kitty: Здравей, 世界 🐱\nsecond line";
static bool log_motion = true;
static GPURendererKind renderer = GPU_RENDERER_HARDWARE;

static void logmsg(const char *fmt, ...) __attribute__((format(gnu_printf, 1, 2)));

static void
logmsg(const char *fmt, ...) {
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    const double now = monotonic_t_to_s_double(monotonic());
    FILE *files[] = {stdout, log_file};
    for (size_t i = 0; i < arraysz(files); i++) {
        if (!files[i]) continue;
        fprintf(files[i], "[%8.3f] %s\n", now, buf);
        fflush(files[i]);
    }
}

static void
log_error(const char *msg) {
    logmsg("ERROR: %s", msg);
}

static void
log_debug(const char *msg) {
    logmsg("GPU: %s", msg);
}

static void
fatal(const char *msg) {
    logmsg("FATAL: %s", msg);
    MessageBoxA(NULL, msg, "kitty window test", MB_ICONERROR);
    exit(1);
}

static void
on_glfw_error(int code, const char *msg) {
    logmsg("ERROR: GLFW: 0x%x %s", code, msg);
}

static TestWindow *
window_for(GLFWwindow *handle) {
    for (unsigned i = 0; i < window_count; i++) {
        if (windows[i].handle == handle) return windows + i;
    }
    return NULL;
}

static void
request_render(TestWindow *w) {
    if (w) {
        w->needs_render = true;
        glfwPostEmptyEvent();
    }
}

#define WINDOW                          \
    TestWindow *w = window_for(handle); \
    if (!w) return;

// Drawing {{{
static const char *vertex_shader = "#version 140\n"
                                   "void main() {\n"
                                   "    vec2 corners[4] = vec2[4](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, 1));\n"
                                   "    gl_Position = vec4(corners[gl_VertexID], 0, 1);\n"
                                   "}\n";
// A one pixel border, to check that the size is correct, a ring around the
// mouse position, a blinking square driven by a timer and a background that
// changes color on every key press
static const char *fragment_shader = "#version 140\n"
                                     "uniform vec2 size, mouse;\n"
                                     "uniform float hue, blink;\n"
                                     "out vec4 color;\n"
                                     "void main() {\n"
                                     "    vec2 p = vec2(gl_FragCoord.x, size.y - gl_FragCoord.y);\n"
                                     "    vec3 c = 0.15 + 0.1 * cos(6.2832 * (hue + vec3(0, 0.33, 0.67))) + 0.1 * p.y / size.y;\n"
                                     "    float d = distance(p, mouse);\n"
                                     "    if (d > 10 && d < 14) c = vec3(1, 0.8, 0.2);\n"
                                     "    if (blink > 0.5 && p.x > 20 && p.x < 40 && p.y > 20 && p.y < 60) c = vec3(0.9);\n"
                                     "    if (p.x < 1 || p.y < 1 || p.x > size.x - 1 || p.y > size.y - 1) c = vec3(0, 1, 0);\n"
                                     "    color = vec4(c, 1);\n"
                                     "}\n";

static void
create_pipeline(void) {
    const GPUShaderSource sources[] = {
        {.stage = GPU_SHADER_VERTEX, .language = GPU_SHADER_LANGUAGE_GLSL, .code = vertex_shader, .entry_point = "main"},
        {.stage = GPU_SHADER_FRAGMENT, .language = GPU_SHADER_LANGUAGE_GLSL, .code = fragment_shader, .entry_point = "main"},
    };
#define F(field, n) \
    { .name = #field, .offset = offsetof(Params, field), .scalar = GPU_PARAM_FLOAT, .components = n, .count = 1, .stride = 4 * n }
    const GPUParamField fields[] = {F(size, 2), F(mouse, 2), F(hue, 1), F(blink, 1)};
#undef F
    const GPUParamBlock block = {.slot = -1, .size = sizeof(Params), .fields = fields, .num_fields = arraysz(fields)};
    pipeline = gpu.pipeline_create(driver, sources, arraysz(sources), &block, 1, NULL, 0, NULL, 0);
    if (!pipeline) fatal(gpu.last_error(driver));
}

static void
render(TestWindow *w) {
    w->needs_render = false;
    if (w->width <= 0 || w->height <= 0) return;
    if (!gpu.make_surface_current(driver, w->surface)) fatal(gpu.last_error(driver));
    gpu.set_viewport(driver, 0, 0, w->width, w->height);
    gpu.clear(driver, 0, 0, 0, 1);
    gpu.use_pipeline(driver, pipeline);
    gpu.bind_vertex_layout(driver, w->layout);
    w->params.size[0] = w->width;
    w->params.size[1] = w->height;
    gpu.set_params(driver, pipeline, 0, &w->params, sizeof(w->params));
    gpu.draw_quad(driver, 0, GPU_BLEND_NONE);
    if (!w->frames++) {
        // Check the background and the border
        uint8_t px[4], border[4];
        gpu.read_pixels(driver, w->width / 2, w->height / 2, 1, 1, px);
        gpu.read_pixels(driver, 0, w->height / 2, 1, 1, border);
        logmsg(
            "window %d: first frame, center pixel: %d %d %d, border is %s",
            w->number,
            px[0],
            px[1],
            px[2],
            border[0] == 0 && border[1] == 255 && border[2] == 0 ? "correct" : "WRONG");
    }
    if (!gpu.surface_present(driver, w->surface)) log_error(gpu.last_error(driver));
}
// }}}

// Events {{{
static const char *
key_name(uint32_t key) {
    static char buf[2][32];
    static int which = 0;
    which = !which;
    char *ans = buf[which];
    if (!key) return "none";
    if (key >= GLFW_FKEY_FIRST && key <= GLFW_FKEY_LAST) {
        const char *name = glfwGetKeyName(key, 0);
        if (name) return name;
        snprintf(ans, sizeof(buf[0]), "functional key 0x%x", key);
        return ans;
    }
    WCHAR wide[2] = {(WCHAR)key, 0};
    if (key > 0xffff) {
        wide[0] = 0xd800 + (WCHAR)((key - 0x10000) >> 10);
        wide[1] = 0xdc00 + (WCHAR)((key - 0x10000) & 0x3ff);
    }
    char utf8[8] = {0};
    WideCharToMultiByte(CP_UTF8, 0, wide, key > 0xffff ? 2 : 1, utf8, sizeof(utf8) - 1, NULL, NULL);
    snprintf(ans, sizeof(buf[0]), "'%s' (U+%04X)", utf8, key);
    return ans;
}

static const char *
mod_names(int mods) {
    static char buf[128];
    buf[0] = 0;
#define M(x, name) \
    if (mods & GLFW_MOD_##x) strcat(buf, name "+")
    M(CONTROL, "ctrl");
    M(ALT, "alt");
    M(SHIFT, "shift");
    M(SUPER, "super");
    M(CAPS_LOCK, "caps_lock");
    M(NUM_LOCK, "num_lock");
#undef M
    return buf;
}

static bool
print_clipboard_data(void *object, const char *data, size_t sz) {
    logmsg("clipboard: %s: %.*s", (const char *)object, (int)MIN(sz, 1000u), data);
    return true;
}

static GLFWDataChunk
get_clipboard_data(const char *mime_type, void *iter, GLFWClipboardType ctype UNUSED) {
    static bool done;
    GLFWDataChunk ans = {0};
    if (!iter) {
        done = false;
        ans.iter = &done;
        logmsg("clipboard: data requested as %s", mime_type);
    } else if (mime_type && !done) {
        done = true;
        ans.data = clipboard_text;
        ans.sz = strlen(clipboard_text);
    }
    return ans;
}

static void open_window(void);

static void
on_key(GLFWwindow *handle, GLFWkeyevent *ev) {
    WINDOW;
    static const char *actions[] = {"release", "press", "repeat"};
    char extra[128] = "";
    if (ev->shifted_key) snprintf(extra, sizeof(extra), " shifted: %s", key_name(ev->shifted_key));
    if (ev->alternate_key) snprintf(extra + strlen(extra), sizeof(extra) - strlen(extra), " US layout: %s", key_name(ev->alternate_key));
    if (ev->ime_state == GLFW_IME_COMMIT_TEXT) logmsg("window %d: text without a key: \"%s\"", w->number, ev->text);
    else
        logmsg(
            "window %d: key %s: %s%s text: \"%s\"%s", w->number, actions[ev->action], mod_names(ev->mods), key_name(ev->key), ev->text ? ev->text : "", extra);
    if (ev->action == GLFW_RELEASE) return;
    w->params.hue += 0.1f;
    request_render(w);
    if (ev->action != GLFW_PRESS) return;
    switch (ev->key) {
        case GLFW_FKEY_F2: open_window(); break;
        case GLFW_FKEY_F3: {
            const char *mimes[] = {"text/plain"};
            glfwSetClipboardDataTypes(GLFW_CLIPBOARD, mimes, 1, get_clipboard_data);
            logmsg("clipboard: copied");
        } break;
        case GLFW_FKEY_F4:
            glfwGetClipboard(GLFW_CLIPBOARD, NULL, print_clipboard_data, "available type");
            glfwGetClipboard(GLFW_CLIPBOARD, "text/plain", print_clipboard_data, "text");
            break;
        case GLFW_FKEY_F5: {
            static int shape = 0;
            shape = (shape + 1) % GLFW_INVALID_CURSOR;
            GLFWcursor *cursor = glfwCreateStandardCursor(shape);
            glfwSetCursor(handle, cursor);
            logmsg("window %d: cursor shape: %d", w->number, shape);
        } break;
        case GLFW_FKEY_F6:
            log_motion = !log_motion;
            logmsg("logging of mouse movement: %s", log_motion ? "on" : "off");
            break;
        case GLFW_FKEY_F11: logmsg("window %d: fullscreen: %d", w->number, glfwToggleFullscreen(handle, 0)); break;
    }
}

static void
on_mouse_button(GLFWwindow *handle, int button, int action, int mods, monotonic_t t UNUSED) {
    WINDOW;
    logmsg("window %d: mouse button %d %s %s", w->number, button + 1, action == GLFW_PRESS ? "press" : "release", mod_names(mods));
}

static void
on_mouse_move(GLFWwindow *handle, double x, double y, monotonic_t t UNUSED) {
    WINDOW;
    static monotonic_t last = 0;
    const monotonic_t now = monotonic();
    if (log_motion && now - last > ms_to_monotonic_t(250)) {
        last = now;
        logmsg("window %d: mouse at %.0f, %.0f", w->number, x, y);
    }
    w->params.mouse[0] = (float)x;
    w->params.mouse[1] = (float)y;
    request_render(w);
}

static void
on_mouse_enter(GLFWwindow *handle, int entered) {
    WINDOW;
    logmsg("window %d: mouse %s", w->number, entered ? "entered" : "left");
}

static void
on_scroll(GLFWwindow *handle, const GLFWScrollEvent *ev) {
    WINDOW;
    logmsg("window %d: scroll %sx: %.1f y: %.1f type: %d", w->number, mod_names(ev->keyboard_modifiers), ev->x_offset, ev->y_offset, ev->offset_type);
}

static void
on_resize(GLFWwindow *handle, int width, int height) {
    WINDOW;
    logmsg("window %d: resized to %dx%d", w->number, width, height);
    w->width = width;
    w->height = height;
    gpu.surface_resize(driver, w->surface, width, height);
    request_render(w);
}

static void
on_live_resize(GLFWwindow *handle, bool started) {
    WINDOW;
    logmsg("window %d: live resize %s, frames drawn: %u", w->number, started ? "started" : "ended", w->frames);
}

static void
on_focus(GLFWwindow *handle, int focused) {
    WINDOW;
    logmsg("window %d: %s", w->number, focused ? "focused" : "unfocused");
}

static void
on_iconify(GLFWwindow *handle, int iconified) {
    WINDOW;
    logmsg("window %d: %s", w->number, iconified ? "minimized" : "restored");
}

static void
on_maximize(GLFWwindow *handle, int maximized) {
    WINDOW;
    logmsg("window %d: %s", w->number, maximized ? "maximized" : "unmaximized");
}

static void
on_scale(GLFWwindow *handle, float x, float y UNUSED) {
    WINDOW;
    logmsg("window %d: scale changed to %.2f", w->number, x);
}

static void
on_refresh(GLFWwindow *handle) {
    WINDOW;
    request_render(w);
}

static void
on_close(GLFWwindow *handle UNUSED) {
    glfwPostEmptyEvent(); // handled in tick()
}

static void
on_color_scheme(GLFWColorScheme scheme, bool is_initial UNUSED) {
    logmsg("color scheme changed to: %s", scheme == GLFW_COLOR_SCHEME_DARK ? "dark" : "light");
}

static void
on_monitor(GLFWmonitor *monitor, int event) {
    logmsg("monitor %s: %s", event == GLFW_CONNECTED ? "connected" : "disconnected", glfwGetMonitorName(monitor));
}

static void
on_blink(unsigned long long id UNUSED, void *data UNUSED) {
    static monotonic_t last = 0;
    const monotonic_t now = monotonic();
    if (last && now - last > ms_to_monotonic_t(600)) logmsg("timer: LATE, %d ms between calls instead of 500", monotonic_t_to_ms(now - last));
    last = now;
    for (unsigned i = 0; i < window_count; i++) {
        windows[i].params.blink = !windows[i].params.blink;
        request_render(windows + i);
    }
}
// }}}

static void
load_driver(void) {
    const GPUDriverInitParams params = {.debug_rendering = true, .log_error = log_error, .debug_print = log_debug, .fatal = fatal, .renderer = renderer};
    char err[1024] = "";
    if (!kitty_gpu_driver_load(KITTY_GPU_API_VERSION, &params, &gpu, &driver, err, sizeof(err))) fatal(err);
    const GPUNativeWindow display = {.platform = GPU_PLATFORM_WIN32};
    if (!gpu.connect(driver, &display)) fatal(gpu.last_error(driver));
    logmsg("Using the %s renderer", renderer == GPU_RENDERER_SOFTWARE ? "software" : "hardware");
}

static void open_window(void);

// As kitty does with the default value of the gpu_driver option: if the first
// window cannot be rendered to with hardware, use software rendering. The
// window is recreated as the pixel format of a window can be set only once.
static void
fail_first_window(TestWindow *w, const char *what) {
    char msg[2048];
    snprintf(msg, sizeof(msg), "Failed to %s: %s", what, gpu.last_error(driver));
    if (pipeline || renderer == GPU_RENDERER_SOFTWARE) fatal(msg);
    logmsg("%s, trying software rendering", msg);
    if (w->surface) gpu.surface_destroy(driver, w->surface);
    glfwDestroyWindow(w->handle);
    gpu.release_native_resources(driver);
    gpu.destroy(driver);
    renderer = GPU_RENDERER_SOFTWARE;
    load_driver();
    total_opened--;
    open_window();
}

static void
open_window(void) {
    if (window_count >= arraysz(windows)) return;
    TestWindow w = {.number = ++total_opened, .needs_render = true};
    char title[64];
    snprintf(title, sizeof(title), "kitty window test %d 🐱", w.number);
    glfwWindowHint(GLFW_VISIBLE, false);
    if (!(w.handle = glfwCreateWindow(800, 500, title, NULL, NULL))) fatal("Failed to create a window");
    glfwGetFramebufferSize(w.handle, &w.width, &w.height);
    const GPUNativeWindow native = {.platform = GPU_PLATFORM_WIN32, .handle = glfwGetWin32Window(w.handle)};
    const GPUSurfaceConfig config = {.srgb = true, .swap_interval = 1};
    if (!(w.surface = gpu.surface_create(driver, &native, &config, w.width, w.height))) return fail_first_window(&w, "create a surface");
    if (!gpu.make_surface_current(driver, w.surface)) return fail_first_window(&w, "make the surface current");
    if (!pipeline) {
        if (!gpu.initialize(driver)) return fail_first_window(&w, "initialize the GPU");
        GPUCapabilities caps;
        gpu.get_capabilities(driver, &caps);
        logmsg(
            "OpenGL: %s, software: %d, srgb: %d, max texture size: %u",
            gpu.version_string(driver),
            caps.is_software,
            caps.supports_srgb_output,
            caps.max_texture_size);
        // Set by the driver for software rendering, it must not be passed on to programs run by kitty
        logmsg("GALLIUM_DRIVER after initialization: %s", getenv("GALLIUM_DRIVER") ? getenv("GALLIUM_DRIVER") : "(not set)");
        create_pipeline();
    }
    gpu.surface_set_swap_interval(driver, w.surface, config.swap_interval);
    w.layout = gpu.vertex_layout_create(driver);
    float scale;
    glfwGetWindowContentScale(w.handle, &scale, NULL);
    logmsg("window %d: opened, size: %dx%d scale: %.2f", w.number, w.width, w.height, scale);
    w.params.mouse[0] = w.params.mouse[1] = -100;
    windows[window_count++] = w;
    glfwSetKeyboardCallback(w.handle, on_key);
    glfwSetMouseButtonCallback(w.handle, on_mouse_button);
    glfwSetCursorPosCallback(w.handle, on_mouse_move);
    glfwSetCursorEnterCallback(w.handle, on_mouse_enter);
    glfwSetScrollCallback(w.handle, on_scroll);
    glfwSetFramebufferSizeCallback(w.handle, on_resize);
    glfwSetLiveResizeCallback(w.handle, on_live_resize);
    glfwSetWindowFocusCallback(w.handle, on_focus);
    glfwSetWindowIconifyCallback(w.handle, on_iconify);
    glfwSetWindowMaximizeCallback(w.handle, on_maximize);
    glfwSetWindowContentScaleCallback(w.handle, on_scale);
    glfwSetWindowRefreshCallback(w.handle, on_refresh);
    glfwSetWindowCloseCallback(w.handle, on_close);
    render(windows + window_count - 1);
    glfwShowWindow(w.handle, false);
}

static void
tick(void *data UNUSED) {
    for (unsigned i = window_count; i-- > 0;) {
        TestWindow *w = windows + i;
        if (glfwWindowShouldClose(w->handle)) {
            logmsg("window %d: closed, frames drawn: %u", w->number, w->frames);
            gpu.make_surface_current(driver, w->surface);
            gpu.vertex_layout_destroy(driver, w->layout);
            gpu.surface_destroy(driver, w->surface);
            glfwDestroyWindow(w->handle);
            memmove(w, w + 1, (window_count - i - 1) * sizeof(*w));
            window_count--;
        } else if (w->needs_render) render(w);
    }
    if (!window_count) glfwStopMainLoop();
}

int
main(int argc, char **argv) {
    SetConsoleOutputCP(CP_UTF8);
    if (argc > 1 && strcmp(argv[1], "software") == 0) renderer = GPU_RENDERER_SOFTWARE;
    log_file = fopen("window-test.log", "wb");
    glfwSetErrorCallback(on_glfw_error);
    bool occlusion;
    if (!glfwInit(monotonic_(), &occlusion)) fatal("Failed to initialize GLFW");
    WCHAR layout[KL_NAMELENGTH] = L"";
    GetKeyboardLayoutNameW(layout);
    logmsg("%s, keyboard layout: %ls, color scheme: %d", glfwGetVersionString(), layout, glfwGetCurrentSystemColorTheme(false));
    int count;
    GLFWmonitor **monitors = glfwGetMonitors(&count);
    for (int i = 0; i < count; i++) {
        const GLFWvidmode *mode = glfwGetVideoMode(monitors[i]);
        float scale;
        glfwGetMonitorContentScale(monitors[i], &scale, NULL);
        if (mode) logmsg("monitor: %s %dx%d %d Hz scale: %.2f", glfwGetMonitorName(monitors[i]), mode->width, mode->height, mode->refreshRate, scale);
    }
    load_driver();
    logmsg("Keys: F2 new window, F3 copy, F4 paste, F5 next mouse cursor, F6 toggle logging of mouse movement, F11 fullscreen");
    glfwSetSystemColorThemeChangeCallback(on_color_scheme);
    glfwSetMonitorCallback(on_monitor);
    open_window();
    glfwAddTimer(ms_to_monotonic_t(500), true, on_blink, NULL, NULL);
    glfwRunMainLoop(tick, NULL);
    gpu.release_native_resources(driver);
    gpu.destroy(driver);
    glfwTerminate();
    logmsg("exited normally");
    return 0;
}
