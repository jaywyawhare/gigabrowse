#include "shell.h"
#include "objc.h"
#include "capture_mac.h"
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <unistd.h>

#define NSSTRING(s) MSG(id, CLS("NSString"), "stringWithUTF8String:", (const char*)(s))
#define METHOD(c, sel, fn, types) class_addMethod(c, sel_registerName(sel), (IMP)(fn), types)

/**
 * Load a framework of the system.
 * @param name (const char*)
 * @return (void*) its handle, or NULL
 */
static void* framework(const char* name) {
    char path[200];
    snprintf(path, sizeof path, "/System/Library/Frameworks/%s.framework/%s", name, name);
    return dlopen(path, RTLD_LAZY | RTLD_LOCAL);
}

/**
 * Make an NSString of a Str.
 * @param s (Str)
 * @return (id) autoreleased; empty when s is not text
 */
static id text(Str s) {
    char* z = str_dupz(s);
    id v    = NSSTRING(z);
    free(z);
    return v ? v : NSSTRING("");
}

/**
 * Tell whether the application says in its Info.plist why it uses something. macOS ends a process
 * that asks without.
 * @param key (const char*)
 * @return (bool)
 */
static bool has_reason(const char* key) {
    id bundle = MSG(id, CLS("NSBundle"), "mainBundle");
    return MSG(id, bundle, "objectForInfoDictionaryKey:", NSSTRING(key)) != NULL;
}

typedef struct Coordinate {
    f64 lat, lon;
} Coordinate;

static id locator;

/**
 * CLLocationManagerDelegate: a position.
 * @param self (id)
 * @param cmd (SEL)
 * @param manager (id)
 * @param places (id) NSArray of CLLocation, the last one is the newest
 * @return (void)
 */
static void place_found(id self, SEL cmd, id manager, id places) {
    UNUSED(self);
    UNUSED(cmd);
    UNUSED(manager);
    id at = MSG(id, places, "lastObject");
    if (!at)
        return;
    Coordinate c = MSG(Coordinate, at, "coordinate");
    f64 across = MSG(f64, at, "horizontalAccuracy"), up = MSG(f64, at, "verticalAccuracy");
    f64 course = MSG(f64, at, "course"), speed = MSG(f64, at, "speed");
    f64 when = MSG(f64, MSG(id, at, "timestamp"), "timeIntervalSince1970") * 1000;
    if (across < 0)
        return;
    service_fix(&(GeoFix){.lat          = c.lat,
                          .lon          = c.lon,
                          .accuracy     = across,
                          .alt          = up > 0 ? MSG(f64, at, "altitude") : NAN,
                          .alt_accuracy = up > 0 ? up : NAN,
                          .heading      = course >= 0 && speed > 0 ? course : NAN,
                          .speed        = speed >= 0 ? speed : NAN,
                          .when         = when});
}

/**
 * CLLocationManagerDelegate: there is no position now.
 * @param self (id)
 * @param cmd (SEL)
 * @param manager (id)
 * @param error (id) kCLErrorDenied is 1; 0 means that it goes on trying
 * @return (void)
 */
static void place_lost(id self, SEL cmd, id manager, id error) {
    UNUSED(self);
    UNUSED(cmd);
    UNUSED(manager);
    long code = MSG(long, error, "code");
    if (code)
        service_fix(&(GeoFix){.error = code == 1 ? 1 : 2, .when = wall_ms()});
}

/**
 * Services.locate by Core Location, which asks the user the first time.
 * @param on (bool)
 * @return (bool)
 */
static bool locate(bool on) {
    if (!locator) {
        if (!on)
            return true;
        if (!framework("CoreLocation") || !CLS("CLLocationManager"))
            return false;
        Class c = objc_allocateClassPair((Class)CLS("NSObject"), "CBLocator", 0);
        METHOD(c, "locationManager:didUpdateLocations:", place_found, "v@:@@");
        METHOD(c, "locationManager:didFailWithError:", place_lost, "v@:@@");
        objc_registerClassPair(c);
        locator = NEW("CLLocationManager");
        MSG(void, locator, "setDelegate:", NEW("CBLocator"));
        MSG(void, locator, "setDesiredAccuracy:", (f64)-1);
    }
    if (on && has_reason("NSLocationWhenInUseUsageDescription"))
        MSG(void, locator, "requestWhenInUseAuthorization");
    MSG(void, locator, on ? "startUpdatingLocation" : "stopUpdatingLocation");
    return true;
}

typedef void (^Shown)(unsigned long how);
typedef void (^Done)(void);

static id center;

/**
 * Return the number that a notification of this run has in its identifier "PID-KEY".
 * @param note (id) UNNotification
 * @return (u32) 0 for one of an earlier run
 */
static u32 key_of(id note) {
    id name       = MSG(id, MSG(id, note, "request"), "identifier");
    const char* s = MSG(const char*, name, "UTF8String");
    int pid       = 0;
    u32 key       = 0;
    return s && sscanf(s, "%d-%u", &pid, &key) == 2 && pid == getpid() ? key : 0;
}

/**
 * UNUserNotificationCenterDelegate: show it although the browser is in front.
 * @param self (id)
 * @param cmd (SEL)
 * @param from (id)
 * @param note (id)
 * @param done (Shown)
 * @return (void)
 */
static void note_shows(id self, SEL cmd, id from, id note, Shown done) {
    UNUSED(self);
    UNUSED(cmd);
    UNUSED(from);
    UNUSED(note);
    done(1UL << 1 | 1UL << 3 | 1UL << 4);
}

/**
 * UNUserNotificationCenterDelegate: the user clicked it or took it away.
 * @param self (id)
 * @param cmd (SEL)
 * @param from (id)
 * @param response (id)
 * @param done (Done)
 * @return (void)
 */
static void note_answered(id self, SEL cmd, id from, id response, Done done) {
    UNUSED(self);
    UNUSED(cmd);
    UNUSED(from);
    const char* what = MSG(const char*, MSG(id, response, "actionIdentifier"), "UTF8String");
    u32 key          = key_of(MSG(id, response, "notification"));
    if (key && what && !strcmp(what, "com.apple.UNNotificationDefaultActionIdentifier"))
        service_notice(key, NOTICE_CLICKED);
    if (key)
        service_notice(key, NOTICE_CLOSED);
    done();
}

/**
 * Get ready to show notifications.
 * @return (bool)
 */
static bool notes_ready(void) {
    if (center)
        return true;
    id bundle     = MSG(id, CLS("NSBundle"), "mainBundle");
    id path       = MSG(id, bundle, "bundlePath");
    const char* p = path ? MSG(const char*, path, "UTF8String") : NULL;
    if (!p || !str_ends(str_c(p), S(".app")) || !MSG(id, bundle, "bundleIdentifier") ||
        !framework("UserNotifications") || !CLS("UNUserNotificationCenter"))
        return false;
    center =
        MSG(id, MSG(id, CLS("UNUserNotificationCenter"), "currentNotificationCenter"), "retain");
    Class c = objc_allocateClassPair((Class)CLS("NSObject"), "CBNotices", 0);
    METHOD(c, "userNotificationCenter:willPresentNotification:withCompletionHandler:", note_shows,
           "v@:@@@?");
    METHOD(c, "userNotificationCenter:didReceiveNotificationResponse:withCompletionHandler:",
           note_answered, "v@:@@@?");
    objc_registerClassPair(c);
    MSG(void, center, "setDelegate:", NEW("CBNotices"));
    id none     = MSG(id, CLS("NSArray"), "array");
    id category = MSG(id, CLS("UNNotificationCategory"),
                      "categoryWithIdentifier:actions:intentIdentifiers:options:", NSSTRING("site"),
                      none, none, 1UL);
    MSG(void, center,
        "setNotificationCategories:", MSG(id, CLS("NSSet"), "setWithObject:", category));
    return true;
}

/**
 * Return where the picture of a notification is until the system takes it over.
 * @param key (u32)
 * @return (id) NSURL
 */
static id icon_url(u32 key) {
    char name[64];
    snprintf(name, sizeof name, "notice-%d-%u.png", getpid(), key);
    id folder = MSG(id, MSG(id, CLS("NSFileManager"), "defaultManager"), "temporaryDirectory");
    return MSG(id, folder, "URLByAppendingPathComponent:", NSSTRING(name));
}

/**
 * Remove the picture of a notification that the system did not take: it tells of a visit.
 * @param key (u32)
 * @return (void)
 */
static void icon_drop(u32 key) {
    MSG(BOOL, MSG(id, CLS("NSFileManager"), "defaultManager"),
        "removeItemAtURL:error:", icon_url(key), (id*)NULL);
}

/**
 * Give a notification its picture, by way of a file that the system takes over.
 * @param content (id)
 * @param s (const Surface*)
 * @param key (u32)
 * @return (void)
 */
static void attach(id content, const Surface* s, u32 key) {
    Buf png = {0};
    id path = icon_url(key);
    if (png_encode(s, &png)) {
        id data = MSG(id, CLS("NSData"), "dataWithBytes:length:", (const void*)png.p,
                      (unsigned long)png.n);
        id made = MSG(BOOL, data, "writeToURL:atomically:", path, (BOOL)YES)
                      ? MSG(id, CLS("UNNotificationAttachment"),
                            "attachmentWithIdentifier:URL:options:error:", NSSTRING("icon"), path,
                            (id)NULL, (id*)NULL)
                      : NULL;
        if (made)
            MSG(void, content,
                "setAttachments:", MSG(id, CLS("NSArray"), "arrayWithObject:", made));
        else
            icon_drop(key);
    }
    buf_free(&png);
}

/**
 * Name a notification for the system.
 * @param key (u32)
 * @return (id) NSString
 */
static id name_of(u32 key) {
    char name[40];
    snprintf(name, sizeof name, "%d-%u", getpid(), key);
    return NSSTRING(name);
}

/**
 * Services.unnotify by the User Notifications framework.
 * @param key (u32)
 * @return (void)
 */
static void unnotify(u32 key) {
    if (!center)
        return;
    id names = MSG(id, CLS("NSArray"), "arrayWithObject:", name_of(key));
    MSG(void, center, "removeDeliveredNotificationsWithIdentifiers:", names);
    MSG(void, center, "removePendingNotificationRequestsWithIdentifiers:", names);
}

/**
 * Services.notify by the User Notifications framework, which asks the user the first time.
 * @param key (u32)
 * @param n (const WebNotice*)
 * @param site (Str)
 * @param replaces (u32)
 * @return (bool)
 */
static bool notify(u32 key, const WebNotice* n, Str site, u32 replaces) {
    if (!notes_ready())
        return false;
    if (replaces)
        unnotify(replaces);
    id content = MSG(id, NEW("UNMutableNotificationContent"), "autorelease");
    MSG(void, content, "setTitle:", text(n->title));
    MSG(void, content, "setSubtitle:", text(site));
    MSG(void, content, "setBody:", text(n->body));
    MSG(void, content, "setCategoryIdentifier:", NSSTRING("site"));
    if (!n->silent)
        MSG(void, content, "setSound:", MSG(id, CLS("UNNotificationSound"), "defaultSound"));
    if (n->icon)
        attach(content, n->icon, key);
    id ask = MSG(id, CLS("UNNotificationRequest"),
                 "requestWithIdentifier:content:trigger:", name_of(key), content, (id)NULL);
    MSG(id, ask, "retain");
    void (^added)(id) = ^(id error) {
      if (error)
          icon_drop(key);
      service_notice(key, error ? NOTICE_FAILED : NOTICE_SHOWN);
    };
    void (^asked)(BOOL, id) = ^(BOOL yes, id error) {
      UNUSED(error);
      if (yes)
          MSG(void, center, "addNotificationRequest:withCompletionHandler:", ask, added);
      else {
          icon_drop(key);
          service_notice(key, NOTICE_FAILED);
      }
      MSG(void, ask, "release");
    };
    MSG(void, center, "requestAuthorizationWithOptions:completionHandler:", 1UL << 1 | 1UL << 2,
        asked);
    return true;
}

/**
 * Return the class of the devices.
 * @return (id) NULL when there is no AVFoundation
 */
static id device_class(void) {
    static bool loaded;
    if (!loaded)
        framework("AVFoundation");
    loaded = true;
    return CLS("AVCaptureDevice");
}

/**
 * Name the kind of device as AVFoundation does.
 * @param camera (bool)
 * @return (id) NSString
 */
static id media_type(bool camera) { return NSSTRING(camera ? "vide" : "soun"); }

/**
 * Services.devices by AVFoundation; this asks nobody.
 * @param out (CaptureDevice*)
 * @param max (int)
 * @return (int)
 */
static int devices(CaptureDevice* out, int max) {
    id c  = device_class();
    int n = 0;
    for (int camera = 1; c && camera >= 0; camera--) {
        id list = MSG(id, c, "devicesWithMediaType:", media_type(camera));
        for (unsigned long i = 0; i < MSG(unsigned long, list, "count") && n < max; i++) {
            id d            = MSG(id, list, "objectAtIndex:", i);
            const char* id_ = MSG(const char*, MSG(id, d, "uniqueID"), "UTF8String");
            const char* say = MSG(const char*, MSG(id, d, "localizedName"), "UTF8String");
            out[n]          = (CaptureDevice){.camera = camera};
            snprintf(out[n].id, sizeof out[n].id, "%s", id_ ? id_ : "");
            Str label = str_cut(str_c(say ? say : ""), sizeof out[n].label - 1);
            snprintf(out[n].label, sizeof out[n].label, STR_FMT, STR_ARG(label));
            if (camera) {
                const long side = MSG(long, d, "position");
                out[n].facing   = side == 1   ? FACING_ENVIRONMENT
                                  : side == 2 ? FACING_USER
                                              : FACING_UNKNOWN;
                mac_modes(d, &out[n]);
            }
            n++;
        }
    }
    return n + mac_outputs(out + n, max - n);
}

/**
 * Services.access by AVFoundation.
 * @param what (Permission) camera or microphone
 * @param ask (bool) the user, unless that was done before
 * @return (PermState)
 */
static PermState access_to(Permission what, bool ask) {
    static bool asked[2];
    bool camera = what == PERM_CAMERA;
    id c        = device_class();
    if (!c || !has_reason(camera ? "NSCameraUsageDescription" : "NSMicrophoneUsageDescription"))
        return PERM_BLOCK;
    long state = MSG(long, c, "authorizationStatusForMediaType:", media_type(camera));
    if (!state && ask && !asked[camera]) {
        asked[camera]      = true;
        void (^done)(BOOL) = ^(BOOL yes) {
          UNUSED(yes);
          plat_wake();
        };
        MSG(void, c, "requestAccessForMediaType:completionHandler:", media_type(camera), done);
    }
    return !state ? PERM_ASK : state == 3 ? PERM_ALLOW : PERM_BLOCK;
}

/**
 * Have macOS answer from now on.
 * @return (void)
 */
void services_cocoa(void) {
    services =
        (Services){locate, notify, unnotify, devices, access_to, mac_record, mac_resize, mac_stop};
}
