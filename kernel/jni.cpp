#include <android/log.h>
#include <android/native_window_jni.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <algorithm>
#include <map>
#include <memory>
#include <mutex>
#include <vector>
#include <jni.h>

#include "report.h"

// The activity can replace the SurfaceView while the guest is still drawing. The guest thread
// always shows to the window that is on screen now.
static std::mutex window_mutex;
static ANativeWindow* live_window;

static ANativeWindow* CurrentWindow(ANativeWindow* fallback) {
    std::lock_guard<std::mutex> lock(window_mutex);
    return live_window ? live_window : fallback;
}

static void ReplaceWindow(ANativeWindow* window) {
    std::lock_guard<std::mutex> lock(window_mutex);
    if (live_window && live_window != window) ANativeWindow_release(live_window);
    live_window = window;
}

// Copies one frame to the window, which wants red in the low byte. Posting waits for the display.
static void Show(ANativeWindow* window, const uint32_t* pixels, uint32_t width, uint32_t height) {
    ANativeWindow_Buffer buffer;
    ANativeWindow_setBuffersGeometry(window, width, height, WINDOW_FORMAT_RGBA_8888);
    if (ANativeWindow_lock(window, &buffer, nullptr)) return;
    for (uint32_t y = 0; y < height && y < uint32_t(buffer.height); y++) {
        uint32_t* to = static_cast<uint32_t*>(buffer.bits) + size_t{y} * buffer.stride;
        const uint32_t* from = pixels + size_t{y} * width;
        for (uint32_t x = 0; x < width && x < uint32_t(buffer.width); x++) {
            const uint32_t p = from[x];
            to[x] = 0xFF000000u | (p & 0x0000FF00u) | (p >> 16 & 0xFF) | (p & 0xFF) << 16;
        }
    }
    ANativeWindow_unlockAndPost(window);
}

namespace {

// The phone's GPU through OpenGL ES 3. A target is a texture with a framebuffer; showing one copies
// it to the window. Everything runs on the guest's thread, where the context is made on first use.
struct Gles : rj::Graphics {
    explicit Gles(ANativeWindow* window) : window(window) {}
    ~Gles() override {
        if (display == EGL_NO_DISPLAY) return;
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(display, surface);
        eglDestroyContext(display, context);
        eglTerminate(display);
    }

    bool Bind(ANativeWindow* next) {
        if (!next) return false;
        if (display != EGL_NO_DISPLAY && surface != EGL_NO_SURFACE) {
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            eglDestroySurface(display, surface);
            surface = EGL_NO_SURFACE;
        }
        window = next;
        surface = eglCreateWindowSurface(display, config, window, nullptr);
        return surface != EGL_NO_SURFACE && context != EGL_NO_CONTEXT &&
               eglMakeCurrent(display, surface, surface, context);
    }

    bool Start() {
        if (display != EGL_NO_DISPLAY) {
            ANativeWindow* next = CurrentWindow(window);
            if (next != window || surface == EGL_NO_SURFACE) return Bind(next);
            return context != EGL_NO_CONTEXT;
        }
        display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        const EGLint wanted[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                                 EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
        const EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        EGLint count = 0;
        if (!eglInitialize(display, nullptr, nullptr) || !eglChooseConfig(display, wanted, &config, 1, &count) ||
            !count)
            return false;
        context = eglCreateContext(display, config, EGL_NO_CONTEXT, version);
        if (context == EGL_NO_CONTEXT || !Bind(CurrentWindow(window))) return false;
        __android_log_print(ANDROID_LOG_INFO, "RobotJeans", "GPU: %s, %s", glGetString(GL_RENDERER),
                            glGetString(GL_VERSION));
        return true;
    }

    bool Create(uint32_t id, uint32_t width, uint32_t height) override {
        if (!Start()) return false;
        Target& t = targets[id];
        t.width = width;
        t.height = height;
        t.pixels.assign(size_t{width} * height, 0);
        glGenTextures(1, &t.texture);
        glBindTexture(GL_TEXTURE_2D, t.texture);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, width, height);
        glGenFramebuffers(1, &t.framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, t.framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.texture, 0);
        return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    }

    void Clear(uint32_t id, const float rgba[4]) override {
        const auto found = targets.find(id);
        if (found == targets.end()) return;
        glBindFramebuffer(GL_FRAMEBUFFER, found->second.framebuffer);
        glClearColor(rgba[0], rgba[1], rgba[2], rgba[3]);
        glClear(GL_COLOR_BUFFER_BIT);
        auto byte = [&](int i) { return uint32_t(std::clamp(rgba[i], 0.f, 1.f) * 255 + 0.5f); };
        std::fill(found->second.pixels.begin(), found->second.pixels.end(),
                  byte(3) << 24 | byte(0) << 16 | byte(1) << 8 | byte(2));
    }

    void Draw(uint32_t id, const float* xy, uint32_t vertices, const float rgba[4]) override {
        auto found = targets.find(id);
        if (found == targets.end() || vertices < 3) return;
        Target& t = found->second;
        auto byte = [&](int i) { return uint32_t(std::clamp(rgba[i], 0.f, 1.f) * 255 + 0.5f); };
        const uint32_t colour = byte(3) << 24 | byte(0) << 16 | byte(1) << 8 | byte(2);
        auto edge = [](float ax, float ay, float bx, float by, float cx, float cy) {
            return (cx - ax) * (by - ay) - (cy - ay) * (bx - ax);
        };
        for (uint32_t v = 1; v + 1 < vertices; v++) {
            float x0 = (xy[0] * 0.5f + 0.5f) * t.width, y0 = (0.5f - xy[1] * 0.5f) * t.height;
            float x1 = (xy[v * 2] * 0.5f + 0.5f) * t.width, y1 = (0.5f - xy[v * 2 + 1] * 0.5f) * t.height;
            float x2 = (xy[v * 2 + 2] * 0.5f + 0.5f) * t.width, y2 = (0.5f - xy[v * 2 + 3] * 0.5f) * t.height;
            if (edge(x0, y0, x1, y1, x2, y2) == 0) continue;
            for (uint32_t y = 0; y < t.height; y++) {
                for (uint32_t x = 0; x < t.width; x++) {
                    const float px = x + 0.5f, py = y + 0.5f;
                    const float w0 = edge(x1, y1, x2, y2, px, py);
                    const float w1 = edge(x2, y2, x0, y0, px, py);
                    const float w2 = edge(x0, y0, x1, y1, px, py);
                    if ((w0 >= 0 && w1 >= 0 && w2 >= 0) || (w0 <= 0 && w1 <= 0 && w2 <= 0))
                        t.pixels[size_t{y} * t.width + x] = colour;
                }
            }
        }
        std::vector<uint8_t> upload(t.pixels.size() * 4);
        for (size_t i = 0; i < t.pixels.size(); i++) {
            const uint32_t p = t.pixels[i];
            upload[i * 4] = uint8_t(p >> 16);
            upload[i * 4 + 1] = uint8_t(p >> 8);
            upload[i * 4 + 2] = uint8_t(p);
            upload[i * 4 + 3] = uint8_t(p >> 24);
        }
        glBindTexture(GL_TEXTURE_2D, t.texture);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, t.width, t.height, GL_RGBA, GL_UNSIGNED_BYTE, upload.data());
    }

    void Write(uint32_t id, const uint32_t* pixels) override {
        auto found = targets.find(id);
        if (found == targets.end() || !pixels) return;
        Target& t = found->second;
        t.pixels.assign(pixels, pixels + t.pixels.size());
        std::vector<uint8_t> upload(t.pixels.size() * 4);
        for (size_t i = 0; i < t.pixels.size(); i++) {
            const uint32_t p = t.pixels[i];
            upload[i * 4] = uint8_t(p >> 16);
            upload[i * 4 + 1] = uint8_t(p >> 8);
            upload[i * 4 + 2] = uint8_t(p);
            upload[i * 4 + 3] = uint8_t(p >> 24);
        }
        glBindTexture(GL_TEXTURE_2D, t.texture);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, t.width, t.height, GL_RGBA, GL_UNSIGNED_BYTE, upload.data());
    }

    void Show(uint32_t id) override {
        if (!Start()) return;
        const auto found = targets.find(id);
        if (found == targets.end()) return;
        const Target& t = found->second;
        EGLint width = 0, height = 0;
        eglQuerySurface(display, surface, EGL_WIDTH, &width);
        eglQuerySurface(display, surface, EGL_HEIGHT, &height);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, t.framebuffer);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        // Windows counts rows from the top, OpenGL from the bottom.
        glBlitFramebuffer(0, 0, t.width, t.height, 0, height, width, 0, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        if (!eglSwapBuffers(display, surface)) Bind(CurrentWindow(window));
    }

    struct Target {
        GLuint texture = 0, framebuffer = 0;
        uint32_t width = 0, height = 0;
        std::vector<uint32_t> pixels;
    };
    ANativeWindow* window;
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLSurface surface = EGL_NO_SURFACE;
    EGLContext context = EGL_NO_CONTEXT;
    EGLConfig config{};
    std::map<uint32_t, Target> targets;
};

}  // namespace

// Runs one boot: the volume directory, the first program, optionally a file of ours to place in
// its system32 and a second program to start, and where to show frames.
extern "C" JNIEXPORT void JNICALL
Java_org_robotjeans_MainActivity_run(JNIEnv* env, jobject activity, jstring root, jstring program,
                                     jstring overlay, jstring then, jobject surface) {
    auto utf = [&](jstring s) {
        if (!s) return std::string();
        const char* chars = env->GetStringUTFChars(s, nullptr);
        std::string copy = chars;
        env->ReleaseStringUTFChars(s, chars);
        return copy;
    };
    jmethodID append = env->GetMethodID(env->GetObjectClass(activity), "append",
                                        "(Ljava/lang/String;)V");
    rj::Options options;
    options.root = utf(root);
    options.program = utf(program);
    const std::string files = utf(overlay);  // one path a line
    for (size_t at = 0; at < files.size();) {
        const size_t end = files.find('\n', at);
        options.overlays.push_back(files.substr(at, end - at));
        at = end == std::string::npos ? files.size() : end + 1;
    }
    options.then = utf(then);
    ANativeWindow* window = surface ? ANativeWindow_fromSurface(env, surface) : nullptr;
    if (window) ReplaceWindow(window);
    if (window) options.graphics = std::make_shared<Gles>(window);
    if (window)
        options.present = [](const uint32_t* pixels, uint32_t width, uint32_t height) {
            ANativeWindow* current = CurrentWindow(nullptr);
            if (current) Show(current, pixels, width, height);
        };
    rj::RunAndReport(options, [&](const std::string& line) {
        __android_log_print(ANDROID_LOG_INFO, "RobotJeans", "%s", line.c_str());
        jstring js = env->NewStringUTF(line.c_str());
        env->CallVoidMethod(activity, append, js);
        env->DeleteLocalRef(js);
    });
    options.graphics.reset();  // before the window it draws to
    ReplaceWindow(nullptr);
}

extern "C" JNIEXPORT void JNICALL
Java_org_robotjeans_MainActivity_setSurface(JNIEnv* env, jobject, jobject surface) {
    ReplaceWindow(surface ? ANativeWindow_fromSurface(env, surface) : nullptr);
}
