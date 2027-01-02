#ifndef SHELL_JAVA_ANDROID_H
#define SHELL_JAVA_ANDROID_H
#include "base.h"
#include "os.h"
#include <android/input.h>
#include <android/native_activity.h>

typedef enum {
    SOFT_TEXT,
    SOFT_LINES,
    SOFT_ADDRESS,
    SOFT_EMAIL,
    SOFT_PHONE,
    SOFT_NUMBER,
    SOFT_PASSWORD
} SoftKind;

enum { SDK_TIRAMISU = 33, NOT_EXPORTED = 4 };

typedef void SoftSink(const u16* text, size_t n, int from, int to, int round);

void java_start(ANativeActivity* a, SoftSink* typed);
void java_end(const ANativeActivity* a);
void java_serve(void);
void java_key_text(const AInputEvent* e, u32* types, u32* plain);
int java_screen(ANativeActivity* a, bool* dark);
bool java_intent(ANativeActivity* a, Buf* out);

bool java_near(OsNear* out);

bool java_clip_read(Buf* out);
void java_clip_write(Str s, bool secret);
void java_share(Str url, Str title);
void java_view(const char* url);
void java_downloads(void);
bool java_viewer(const char* url, Buf* name);
bool java_pick_begin(int kind, bool multiple, Str accept, const char* name);
bool java_pick_ready(void);
int java_pick_take(void (*each)(void*, Str), void* ud);
bool java_pick_save(Buf* path);
void java_open_file(const char* path);
void java_scan_file(const char* path);
void java_keyboard(bool on, SoftKind kind, int round);
void java_full_screen(bool on);
void java_bars(bool dark);
bool java_seal(bool open, Str in, Buf* out);
void java_secret(bool on);
void java_to_back(void);
void java_finish(void);

void java_ui(void (*f)(JNIEnv*, jobject, void*), void* ud);
JNIEnv* java_attach(void);
void java_detach(void);
bool java_threw(JNIEnv* e);
jobject java_ask(JNIEnv* e, jobject o, const char* name, const char* sig, ...);
jint java_ask_int(JNIEnv* e, jobject o, const char* name, const char* sig, ...);
bool java_tell(JNIEnv* e, jobject o, const char* name, const char* sig, ...);
jobject java_make(JNIEnv* e, const char* class, const char* sig, ...);
jobject java_ask_class(JNIEnv* e, const char* class, const char* name, const char* sig, ...);
jstring java_text(JNIEnv* e, Str s);
bool java_from_text(JNIEnv* e, jstring s, Buf* out);
jobject java_service(JNIEnv* e, jobject activity, const char* name);
jint java_sdk(JNIEnv* e);
bool java_listen(JNIEnv* e, jobject activity, const char* action, jobject* kept);

bool java_dex(JNIEnv* e, jobject activity);
jclass java_cls(JNIEnv* e, const char* name);
jobject java_proxy(JNIEnv* e, jobject activity, const char* iface);
typedef void JavaHeard(JNIEnv* e, jobjectArray args);
void java_hear(const char* method, JavaHeard* fn);
void playing_android_intent(JNIEnv* e, jobject intent);
void services_android_opened(JNIEnv* e, jobject activity);
#endif
