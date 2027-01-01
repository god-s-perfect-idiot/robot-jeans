#include <android/log.h>
#include <jni.h>

#include "report.h"

extern "C" JNIEXPORT void JNICALL
Java_org_robotjeans_m3_MainActivity_run(JNIEnv* env, jobject activity, jstring system32,
                                        jstring program) {
    auto utf = [&](jstring s) {
        const char* chars = env->GetStringUTFChars(s, nullptr);
        std::string copy = chars;
        env->ReleaseStringUTFChars(s, chars);
        return copy;
    };
    jmethodID append = env->GetMethodID(env->GetObjectClass(activity), "append",
                                        "(Ljava/lang/String;)V");
    rj::RunAndReport(utf(system32), utf(program), [&](const std::string& line) {
        __android_log_print(ANDROID_LOG_INFO, "RobotJeans", "%s", line.c_str());
        jstring js = env->NewStringUTF(line.c_str());
        env->CallVoidMethod(activity, append, js);
        env->DeleteLocalRef(js);
    }, false);
}
