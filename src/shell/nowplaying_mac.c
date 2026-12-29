#include "shell.h"
#include "objc.h"
#include <dlfcn.h>

#define FRAMEWORK "/System/Library/Frameworks/MediaPlayer.framework/MediaPlayer"

static bool g_wanted;
static void* g_lib;
static id g_target;

typedef struct Key {
    const char *command, *action;
} Key;

static const Key keys[KEY_OF__N] = {
    [KEY_OF_PLAY]     = {"playCommand", "cbPlay:"},
    [KEY_OF_PAUSE]    = {"pauseCommand", "cbPause:"},
    [KEY_OF_TOGGLE]   = {"togglePlayPauseCommand", "cbToggle:"},
    [KEY_OF_STOP]     = {"stopCommand", "cbStop:"},
    [KEY_OF_NEXT]     = {"nextTrackCommand", "cbNext:"},
    [KEY_OF_PREVIOUS] = {"previousTrackCommand", "cbPrevious:"},
    [KEY_OF_FORWARD]  = {"skipForwardCommand", "cbForward:"},
    [KEY_OF_BACKWARD] = {"skipBackwardCommand", "cbBackward:"},
    [KEY_OF_SEEK]     = {"changePlaybackPositionCommand", "cbSeek:"},
};

/**
 * Let what plays be shown by the system from now on.
 * @return (void)
 */
void plat_playing_init(void) { g_wanted = true; }

/**
 * A key was pressed, or a button of the display.
 * @param self (id)
 * @param c (SEL)
 * @param event (id)
 * @return (long) MPRemoteCommandHandlerStatusSuccess
 */
static long pressed(id self, SEL c, id event) {
    UNUSED(self);
    for (int i = 0; i < KEY_OF__N; i++)
        if (!strcmp(sel_getName(c), keys[i].action))
            playing_key((PlayKey)i, i == KEY_OF_SEEK ? MSG(f64, event, "positionTime")
                                    : i == KEY_OF_FORWARD || i == KEY_OF_BACKWARD
                                        ? MSG(f64, event, "interval")
                                        : 0);
    return 0;
}

/**
 * Return the object that has the commands.
 * @return (id)
 */
static id center(void) { return MSG(id, CLS("MPRemoteCommandCenter"), "sharedCommandCenter"); }

/**
 * Load the framework and take the keys, once.
 * @return (bool)
 */
static bool ready(void) {
    if (g_target)
        return true;
    g_lib = dlopen(FRAMEWORK, RTLD_LAZY);
    if (!g_lib || !CLS("MPRemoteCommandCenter") || !CLS("MPNowPlayingInfoCenter"))
        return false;
    Class k = objc_allocateClassPair((Class)CLS("NSObject"), "CBMediaKeys", 0);
    for (size_t i = 0; i < ARRAY_LEN(keys); i++)
        class_addMethod(k, sel_registerName(keys[i].action), (IMP)pressed, "q@:@");
    objc_registerClassPair(k);
    g_target = NEW("CBMediaKeys");
    for (size_t i = 0; i < ARRAY_LEN(keys); i++)
        MSG(void, MSG(id, center(), keys[i].command), "addTarget:action:", g_target,
            sel_registerName(keys[i].action));
    return true;
}

/**
 * Put a value into the description under a key of the framework.
 * @param d (CFMutableDictionaryRef)
 * @param name (const char*) of the constant
 * @param v (CFTypeRef) released; NULL: nothing
 * @return (void)
 */
static void put(CFMutableDictionaryRef d, const char* name, CFTypeRef v) {
    const CFStringRef* key = dlsym(g_lib, name);
    if (key && v)
        CFDictionarySetValue(d, *key, v);
    if (v)
        CFRelease(v);
}

/**
 * Return a string for the framework.
 * @param s (Str)
 * @return (CFStringRef) NULL when it is empty
 */
static CFStringRef text(Str s) {
    s = str_cut(s, 400);
    return s.n ? CFStringCreateWithBytes(NULL, (const UInt8*)s.p, (CFIndex)s.n,
                                         kCFStringEncodingUTF8, false)
               : NULL;
}

/**
 * Return a number for the framework.
 * @param v (f64)
 * @return (CFNumberRef)
 */
static CFNumberRef number(f64 v) { return CFNumberCreate(NULL, kCFNumberDoubleType, &v); }

/**
 * Show what plays, or that nothing does.
 * @param n (const NowPlaying*) NULL: nothing
 * @return (void)
 */
void plat_playing(const NowPlaying* n) {
    if (!g_wanted || (!n && !g_lib) || !ready())
        return;
    const id info = MSG(id, CLS("MPNowPlayingInfoCenter"), "defaultCenter");
    if (!n) {
        MSG(void, info, "setNowPlayingInfo:", (id)NULL);
        MSG(void, info, "setPlaybackState:", 3UL);
        return;
    }
    const bool ends          = isfinite(n->duration) && n->duration > 0;
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                         &kCFTypeDictionaryValueCallBacks);
    put(d, "MPMediaItemPropertyTitle", text(n->title));
    put(d, "MPMediaItemPropertyArtist", text(n->artist));
    put(d, "MPMediaItemPropertyAlbumTitle", text(n->album));
    put(d, "MPNowPlayingInfoPropertyPlaybackRate", number(n->playing ? n->rate : 0));
    put(d, "MPNowPlayingInfoPropertyElapsedPlaybackTime", number(MAX(n->time, 0)));
    if (ends)
        put(d, "MPMediaItemPropertyPlaybackDuration", number(n->duration));
    else if (n->live)
        put(d, "MPNowPlayingInfoPropertyIsLiveStream", CFRetain(kCFBooleanTrue));
    MSG(void, info, "setNowPlayingInfo:", (id)d);
    CFRelease(d);
    MSG(void, info, "setPlaybackState:", n->playing ? 1UL : 2UL);
    for (int i = 0; i < KEY_OF__N; i++)
        MSG(void, MSG(id, center(), keys[i].command),
            "setEnabled:", (BOOL)playing_key_on((PlayKey)i, n));
}
