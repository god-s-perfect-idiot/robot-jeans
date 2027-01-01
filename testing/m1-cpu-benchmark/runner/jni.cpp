#include <android/log.h>
#include <jni.h>

#include "runner.h"

extern "C" JNIEXPORT void JNICALL
Java_org_robotjeans_m1_MainActivity_run(JNIEnv* env, jobject activity, jbyteArray image) {
    std::vector<unsigned char> bytes(env->GetArrayLength(image));
    env->GetByteArrayRegion(image, 0, bytes.size(), reinterpret_cast<jbyte*>(bytes.data()));
    jmethodID append = env->GetMethodID(env->GetObjectClass(activity), "append",
                                        "(Ljava/lang/String;)V");
    RunBenchmarks(bytes, [&](const std::string& s) {
        __android_log_print(ANDROID_LOG_INFO, "RobotJeans", "%s", s.c_str());
        jstring js = env->NewStringUTF(s.c_str());
        env->CallVoidMethod(activity, append, js);
        env->DeleteLocalRef(js);
    });
}
