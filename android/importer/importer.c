/* The native methods of the app's class org.lightemu.Importer. */
#include <jni.h>

char *importer_install(int package, int google, const char *dir);
char *importer_progress(float *part);
char *importer_kernel(const char *dir);
void importer_free(char *s);

static jstring take(JNIEnv *env, char *s)
{
    jstring r = (*env)->NewStringUTF(env, s);

    importer_free(s);
    return r;
}

JNIEXPORT jstring JNICALL Java_org_lightemu_Importer_install(JNIEnv *env, jclass c, jint package, jint google, jstring dir)
{
    const char *d = (*env)->GetStringUTFChars(env, dir, 0);
    char *r = importer_install(package, google, d);

    (*env)->ReleaseStringUTFChars(env, dir, d);
    return take(env, r);
}

JNIEXPORT jstring JNICALL Java_org_lightemu_Importer_progress(JNIEnv *env, jclass c, jfloatArray part)
{
    float p = 0;
    char *what = importer_progress(&p);

    (*env)->SetFloatArrayRegion(env, part, 0, 1, &p);
    return take(env, what);
}

JNIEXPORT jstring JNICALL Java_org_lightemu_Importer_kernel(JNIEnv *env, jclass c, jstring dir)
{
    const char *d = (*env)->GetStringUTFChars(env, dir, 0);
    char *r = importer_kernel(d);

    (*env)->ReleaseStringUTFChars(env, dir, d);
    return take(env, r);
}
