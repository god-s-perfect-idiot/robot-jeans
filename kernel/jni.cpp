#include <android/log.h>
#include <android/native_window_jni.h>
#include <jni.h>

#include "report.h"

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
    if (window)
        options.present = [window](const uint32_t* pixels, uint32_t width, uint32_t height) {
            Show(window, pixels, width, height);
        };
    rj::RunAndReport(options, [&](const std::string& line) {
        __android_log_print(ANDROID_LOG_INFO, "RobotJeans", "%s", line.c_str());
        jstring js = env->NewStringUTF(line.c_str());
        env->CallVoidMethod(activity, append, js);
        env->DeleteLocalRef(js);
    });
    if (window) ANativeWindow_release(window);
}
