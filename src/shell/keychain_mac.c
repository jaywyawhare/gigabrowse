#include "vault.h"
#include "objc.h"
#include <Security/Security.h>
#include <dlfcn.h>
#include <openssl/crypto.h>
#include <stdio.h>

#define KEEPER "GigaBrowse Passwords"
#define CARD_KEEPER "GigaBrowse Cards"
#define SYNC_KEEPER "GigaBrowse Sync"
#define LOCK_KEEPER "GigaBrowse Locked Spaces"
#define PHONE_KEEPER APP_NAME " Phones"

static bool live;
static SecKeychainRef other;

/**
 * Have secrets go to the keychain of the user from now on.
 * @return (void)
 */
void secrets_go_live(void) { live = true; }

/**
 * Tell whether secrets are the user's own, and not those of a test or a scripted run.
 * @return (bool)
 */
bool secrets_live(void) { return live; }

/**
 * Tell whether secret_owner proves that the owner is there.
 * @return (bool)
 */
bool secret_proves(void) { return true; }

/**
 * Make an autoreleased string object.
 * @param z (const char*)
 * @return (CFStringRef)
 */
static CFStringRef text(const char* z) {
    return MSG(CFStringRef, CLS("NSString"), "stringWithUTF8String:", z);
}

/**
 * Return what the user calls an item of a name in Keychain Access.
 * @param name (const char*)
 * @return (const char*)
 */
static const char* title(const char* name) {
    const SecretKind kind = secret_kind(name, NULL);
    return kind == SECRET_CARDS    ? CARD_KEEPER
           : kind == SECRET_SYNC   ? SYNC_KEEPER
           : kind == SECRET_LOCKS  ? LOCK_KEEPER
           : kind == SECRET_PHONES ? PHONE_KEEPER
                                   : KEEPER;
}

/**
 * Describe the item of a name for the Sec functions.
 * @param name (const char*)
 * @return (CFMutableDictionaryRef) to be released
 */
static CFMutableDictionaryRef item(const char* name) {
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                         &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(d, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(d, kSecAttrService, text(title(name)));
    CFDictionarySetValue(d, kSecAttrAccount, text(name));
    return d;
}

/**
 * Tell what the result of a Sec function means.
 * @param s (OSStatus)
 * @return (SecretState)
 */
static SecretState state_of(OSStatus s) {
    switch (s) {
    case errSecSuccess:
        return SECRET_OK;
    case errSecItemNotFound:
        return SECRET_NONE;
    case errSecUserCanceled:
    case errSecAuthFailed:
    case errSecInteractionNotAllowed:
        return SECRET_DENIED;
    default:
        LOGE("passwords", "the keychain answers %d", (int)s);
        return SECRET_FAILED;
    }
}

/**
 * Look only in the keychain of a test, when there is one.
 * @param d (CFMutableDictionaryRef)
 * @return (void)
 */
static void look_in(CFMutableDictionaryRef d) {
    if (!other)
        return;
    CFArrayRef list = CFArrayCreate(NULL, (const void**)&other, 1, &kCFTypeArrayCallBacks);
    CFDictionarySetValue(d, kSecMatchSearchList, list);
    CFRelease(list);
}

/**
 * Have the keychain look for an item and return what is in it. macOS asks the user here when it is
 * not ours.
 * @param d (CFMutableDictionaryRef)
 * @param out (Buf*) empty
 * @return (SecretState)
 */
static SecretState fetch(CFMutableDictionaryRef d, Buf* out) {
    CFTypeRef data = NULL;
    look_in(d);
    CFDictionarySetValue(d, kSecReturnData, kCFBooleanTrue);
    const SecretState s = state_of(SecItemCopyMatching(d, &data));
    if (data) {
        const size_t n = (size_t)CFDataGetLength(data);
        buf_reserve(out, n + 1);
        buf_put(out, CFDataGetBytePtr(data), n);
        OPENSSL_cleanse((void*)CFDataGetBytePtr(data), n);
        CFRelease(data);
    }
    return s;
}

/**
 * Read a secret.
 * @param name (const char*)
 * @param out (Buf*) empty; free it with secret_free
 * @return (SecretState)
 */
SecretState secret_read(const char* name, Buf* out) {
    if (!live && !other)
        return secret_stand_read(name, out);
    void* pool               = objc_autoreleasePoolPush();
    CFMutableDictionaryRef d = item(name);
    const SecretState s      = fetch(d, out);
    CFRelease(d);
    objc_autoreleasePoolPop(pool);
    return s;
}

/**
 * Store a secret in the place of the one that is there.
 * @param name (const char*)
 * @param data (Str)
 * @return (SecretState)
 */
SecretState secret_write(const char* name, Str data) {
    if (!live && !other)
        return secret_stand_write(name, data);
    void* pool               = objc_autoreleasePoolPush();
    CFMutableDictionaryRef d = item(name);
    CFDataRef bytes =
        CFDataCreateWithBytesNoCopy(NULL, (const u8*)data.p, (CFIndex)data.n, kCFAllocatorNull);
    CFMutableDictionaryRef v = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                         &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(v, kSecValueData, bytes);
    look_in(d);
    OSStatus s = SecItemUpdate(d, v);
    if (s == errSecItemNotFound) {
        CFDictionaryRemoveValue(d, kSecMatchSearchList);
        if (other)
            CFDictionarySetValue(d, kSecUseKeychain, other);
        CFDictionarySetValue(d, kSecAttrLabel, text(title(name)));
        CFDictionarySetValue(d, kSecValueData, bytes);
        s = SecItemAdd(d, NULL);
    }
    CFRelease(v);
    CFRelease(bytes);
    CFRelease(d);
    objc_autoreleasePoolPop(pool);
    return state_of(s);
}

/**
 * Delete a secret.
 * @param name (const char*)
 * @return (bool) it is gone, or was not there
 */
bool secret_drop(const char* name) {
    if (!live && !other) {
        secret_free(secret_stand_for(name));
        return true;
    }
    void* pool               = objc_autoreleasePoolPush();
    CFMutableDictionaryRef d = item(name);
    look_in(d);
    const SecretState s = state_of(SecItemDelete(d));
    CFRelease(d);
    objc_autoreleasePoolPop(pool);
    return s == SECRET_OK || s == SECRET_NONE;
}

/**
 * Use a keychain file of its own for a test, made anew, and never a window.
 * @param path (const char*)
 * @param password (const char*)
 * @return (bool)
 */
bool secret_store_file(const char* path, const char* password) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    SecKeychainSetUserInteractionAllowed(false);
    if (other)
        CFRelease(other);
    other = NULL;
    return SecKeychainCreate(path, (UInt32)strlen(password), password, false, NULL, &other) ==
           errSecSuccess;
#pragma clang diagnostic pop
}

static long copied;
static const char* board_name;
static f64 board_s = SECRET_COPY_S;

/**
 * Have secrets copied to a pasteboard of a test from now on, and kept there for some time.
 * @param name (const char*) borrowed
 * @param seconds (f64)
 * @return (void)
 */
void secret_board(const char* name, f64 seconds) {
    board_name = name;
    board_s    = seconds;
}

/**
 * Return the pasteboard that secrets are copied to.
 * @return (id)
 */
static id the_board(void) {
    return board_name ? MSG(id, CLS("NSPasteboard"), "pasteboardWithName:", text(board_name))
                      : MSG(id, CLS("NSPasteboard"), "generalPasteboard");
}

/**
 * Take a copied secret off the clipboard, unless something else was copied since.
 * @return (void)
 */
void secret_uncopy(void) {
    secret_free(&secret_stand_in.clip);
    if (!copied)
        return;
    void* pool = objc_autoreleasePoolPush();
    id board   = the_board();
    if (MSG(long, board, "changeCount") == copied)
        MSG(long, board, "clearContents");
    copied = 0;
    objc_autoreleasePoolPop(pool);
}

/**
 * Put a secret on the clipboard for a while, marked so that programs which keep what was copied
 * leave it out.
 * @param s (Str)
 * @return (bool) false when it is no text
 */
bool secret_copy(Str s) {
    if (!live && !board_name) {
        secret_free(&secret_stand_in.clip);
        buf_puts(&secret_stand_in.clip, s);
        return true;
    }

    enum { THIS_MAC_ONLY = 1 };

    static const char* const marks[] = {"org.nspasteboard.ConcealedType",
                                        "org.nspasteboard.TransientType"};
    static const char plain[]        = "public.utf8-plain-text";
    void* pool                       = objc_autoreleasePoolPush();
    id board                         = the_board();
    id value = MSG(id, MSG(id, CLS("NSString"), "alloc"),
                   "initWithBytes:length:encoding:", (const void*)s.p, (unsigned long)s.n, 4ul);
    if (!value) {
        objc_autoreleasePoolPop(pool);
        return false;
    }
    MSG(long, board, "prepareForNewContentsWithOptions:", (unsigned long)THIS_MAC_ONLY);
    MSG(BOOL, board, "setString:forType:", value, text(plain));
    MSG(void, value, "release");
    for (size_t i = 0; i < ARRAY_LEN(marks); i++)
        MSG(BOOL, board, "setString:forType:", text(""), text(marks[i]));
    const long mine = copied = MSG(long, board, "changeCount");
    dispatch_after(dispatch_walltime(NULL, (int64_t)(board_s * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
                     if (copied == mine)
                         secret_uncopy();
                   });
    objc_autoreleasePoolPop(pool);
    return true;
}

/**
 * Wait for an answer that comes on the main thread.
 * @param is (const volatile int*) less than 0 until then
 * @return (void)
 */
void secret_await(const volatile int* is) {
    enum { FLAGS_CHANGED = 12, APP_DEFINED = 15 };

    static const f64 step = .1;
    id ns_app             = MSG(id, CLS("NSApplication"), "sharedApplication");
    KEEP_APP;
    app.in_page++;
    while (*is < 0) {
        void* pool = objc_autoreleasePoolPush();
        id e       = MSG(id, ns_app, "nextEventMatchingMask:untilDate:inMode:dequeue:", ~0ul,
                         MSG(id, CLS("NSDate"), "dateWithTimeIntervalSinceNow:", step),
                         (id)text("kCFRunLoopDefaultMode"), (BOOL)YES);
        const unsigned long type = e ? MSG(unsigned long, e, "type") : 0;
        if (type >= FLAGS_CHANGED && type <= APP_DEFINED)
            MSG(void, ns_app, "sendEvent:", e);
        objc_autoreleasePoolPop(pool);
    }
    app_enter(kept_app);
    app.in_page--;
}

/**
 * Have macOS ask for Touch ID, a watch or the password, and wait.
 * @param why (const char*) goes on after "GigaBrowse is trying to"
 * @return (bool) true also on a Mac without a password, where nothing can be asked for
 */
bool secret_owner(const char* why) {
    enum { OWNER = 2, NO_PASSCODE = -5 };

    if (!live)
        return secret_stand_ask(why);
    void* pool = objc_autoreleasePoolPush();
    dlopen("/System/Library/Frameworks/LocalAuthentication.framework/LocalAuthentication",
           RTLD_LAZY);
    id context     = NEW("LAContext");
    __block int is = -1;
    if (context) {
        MSG(void, context, "evaluatePolicy:localizedReason:reply:", (long)OWNER, (id)text(why),
            ^(BOOL ok, id error) {
              const long code = error ? MSG(long, error, "code") : 0;
              dispatch_async(dispatch_get_main_queue(), ^{
                is = ok || code == NO_PASSCODE;
              });
            });
        secret_await(&is);
        MSG(void, context, "release");
    }
    objc_autoreleasePoolPop(pool);
    plat_wake();
    return is > 0;
}

/**
 * Tell that programs can share secrets here, when the user agrees.
 * @return (bool)
 */
bool secret_shares(void) { return true; }

/**
 * Tell how the key for the cookies of another browser is made out of its password.
 * @return (int) the rounds of PBKDF2
 */
int secret_cookie_rounds(void) { return 1003; }

/**
 * Read a secret of another program.
 * @param service (const char*)
 * @param account (const char*)
 * @param out (Buf*) empty; free it with secret_free
 * @return (SecretState)
 */
SecretState secret_of_app(const char* service, const char* account, Buf* out) {
    if (!live && !other)
        return secret_stand_app(service, out);
    void* pool               = objc_autoreleasePoolPush();
    CFMutableDictionaryRef d = item("");
    CFDictionarySetValue(d, kSecAttrService, text(service));
    CFDictionarySetValue(d, kSecAttrAccount, text(account));
    SecretState s = SECRET_FAILED;
    if (!live)
        s = fetch(d, out);
    else {
        __block int is = -1;
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
          const int got = fetch(d, out);
          dispatch_async(dispatch_get_main_queue(), ^{
            is = got;
          });
        });
        secret_await(&is);
        s = (SecretState)is;
    }
    CFRelease(d);
    objc_autoreleasePoolPop(pool);
    plat_wake();
    return s;
}

/**
 * CFNotificationCenter callback: the screen was locked.
 * @param c (CFNotificationCenterRef)
 * @param locked (void*)
 * @param name (CFNotificationName)
 * @param from (const void*)
 * @param info (CFDictionaryRef)
 * @return (void)
 */
static void screen_locked(CFNotificationCenterRef c, void* locked, CFNotificationName name,
                          const void* from, CFDictionaryRef info) {
    ((void (*)(void))locked)();
}

/**
 * Have a function called whenever the user locks the screen.
 * @param locked (void (*)(void))
 * @return (void)
 */
void secret_watch_lock(void (*locked)(void)) {
    if (live)
        CFNotificationCenterAddObserver(CFNotificationCenterGetDistributedCenter(), locked,
                                        screen_locked, CFSTR("com.apple.screenIsLocked"), NULL,
                                        CFNotificationSuspensionBehaviorDeliverImmediately);
}
