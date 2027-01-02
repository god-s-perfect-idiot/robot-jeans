#include <android/log.h>
#include <jni.h>

#include "report.h"

// Runs one boot: the volume directory, the first program, and optionally a file of ours to place
// in its system32.
extern "C" JNIEXPORT void JNICALL
Java_org_robotjeans_MainActivity_run(JNIEnv* env, jobject activity, jstring root, jstring program,
                                     jstring overlay, jstring then) {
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
    options.overlay = utf(overlay);
    options.then = utf(then);
    rj::RunAndReport(options, [&](const std::string& line) {
        __android_log_print(ANDROID_LOG_INFO, "RobotJeans", "%s", line.c_str());
        jstring js = env->NewStringUTF(line.c_str());
        env->CallVoidMethod(activity, append, js);
        env->DeleteLocalRef(js);
    });
}
