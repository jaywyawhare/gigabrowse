#include "../src/shell/shell.h"
#include "objc.h"
#include "icns.h"
#include <errno.h>
#include <fcntl.h>
#include <copyfile.h>
#include <removefile.h>
#include <spawn.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;

typedef struct Release {
    const char *version, *update_url, *update_key, *crash_url, *lists_url;
    const char* sign;
} Release;

static Release release_opts = {.version = APP_VERSION, .sign = "-"};
static char work[1200];

/**
 * Print the error with errno, remove the half-made bundle and exit with 1.
 * @param what (const char*)
 * @param path (const char*)
 * @return (void)
 */
static _Noreturn void die(const char* what, const char* path) {
    fprintf(stderr, "bundle: %s %s%s%s\n", what, path, errno ? ": " : "",
            errno ? strerror(errno) : "");
    if (*work)
        removefile(work, NULL, REMOVEFILE_RECURSIVE);
    exit(1);
}

/**
 * Return the path of rel inside the unfinished bundle; valid for the next three calls.
 * @param rel (const char*)
 * @return (const char*)
 */
static const char* in(const char* rel) {
    static char b[4][1400];
    static int k;
    k = (k + 1) & 3;
    snprintf(b[k], sizeof b[k], "%s%s", work, rel);
    return b[k];
}

/**
 * Create a directory in the bundle or die.
 * @param rel (const char*)
 * @return (void)
 */
static void make_dir(const char* rel) {
    if (mkdir(in(rel), 0755))
        die("cannot make", in(rel));
}

/**
 * Write a file in the bundle or die.
 * @param rel (const char*)
 * @param s (Str)
 * @return (void)
 */
static void write_file(const char* rel, Str s) {
    errno = 0;
    if (!file_write(in(rel), s))
        die("cannot write", in(rel));
}

/**
 * Draw the app icon in all sizes and write AppIcon.icns.
 * @return (void)
 */
static void icon(void) {
    Buf file = {0};
    if (!icns_make(ui_app_icon, &file))
        die("no memory for the icon", "");
    write_file("/Contents/Resources/AppIcon.icns", buf_str(&file));
    buf_free(&file);
}

/**
 * Return a CFString made from UTF-8, owned by the caller.
 * @param z (const char*)
 * @return (CFStringRef)
 */
static CFStringRef str(const char* z) {
    return CFStringCreateWithCString(NULL, z, kCFStringEncodingUTF8);
}

/**
 * Set a dictionary entry, releasing the caller's reference to the value.
 * @param d (CFMutableDictionaryRef)
 * @param k (const char*)
 * @param v (CFTypeRef)
 * @return (void)
 */
static void put(CFMutableDictionaryRef d, const char* k, CFTypeRef v) {
    CFStringRef s = str(k);
    CFDictionarySetValue(d, s, v);
    CFRelease(s);
    CFRelease(v);
}

/**
 * Set a dictionary entry to a string.
 * @param d (CFMutableDictionaryRef)
 * @param k (const char*)
 * @param v (const char*)
 * @return (void)
 */
static void puts_(CFMutableDictionaryRef d, const char* k, const char* v) { put(d, k, str(v)); }

/**
 * Return a new empty dictionary that retains its keys and values.
 * @return (CFMutableDictionaryRef)
 */
static CFMutableDictionaryRef dict(void) {
    return CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                     &kCFTypeDictionaryValueCallBacks);
}

/**
 * Return a new array of n strings.
 * @param z (const char* const*)
 * @param n (int)
 * @return (CFArrayRef)
 */
static CFArrayRef list(const char* const* z, int n) {
    CFMutableArrayRef a = CFArrayCreateMutable(NULL, n, &kCFTypeArrayCallBacks);
    for (int i = 0; i < n; i++) {
        CFStringRef s = str(z[i]);
        CFArrayAppendValue(a, s);
        CFRelease(s);
    }
    return a;
}

/**
 * Return a new array holding v, whose reference it takes over.
 * @param v (CFTypeRef)
 * @return (CFArrayRef)
 */
static CFArrayRef one(CFTypeRef v) {
    CFArrayRef a = CFArrayCreate(NULL, &v, 1, &kCFTypeArrayCallBacks);
    CFRelease(v);
    return a;
}

/**
 * Return what the Finder is told about a kind of file that the browser opens.
 * @param name (const char*)
 * @param kinds (const char* const*)
 * @param n (int)
 * @return (CFDictionaryRef)
 */
static CFDictionaryRef opens(const char* name, const char* const* kinds, int n) {
    CFMutableDictionaryRef d = dict();
    puts_(d, "CFBundleTypeName", name);
    puts_(d, "CFBundleTypeRole", "Viewer");
    puts_(d, "LSHandlerRank", "Alternate");
    put(d, "LSItemContentTypes", list(kinds, n));
    return d;
}

/**
 * Write Info.plist in binary form.
 * @return (void)
 */
static void info(void) {
    static const char* const plain[][2] = {
        {"CFBundleDevelopmentRegion", "en"},
        {"CFBundleExecutable", APP_PROGRAM},
        {"CFBundleIconFile", "AppIcon"},
        {"CFBundleIdentifier", APP_ID},
        {"CFBundleInfoDictionaryVersion", "6.0"},
        {"CFBundleName", APP_NAME},
        {"CFBundleDisplayName", APP_NAME},
        {"CFBundlePackageType", "APPL"},
        {"LSApplicationCategoryType", "public.app-category.productivity"},
        {"LSMinimumSystemVersion", "14.0"},
        {"NSPrincipalClass", "NSApplication"},
        {"NSLocalNetworkUsageDescription",
         "Pages you open can be on your local network, and so can a phone that you connect."},
        {"NSLocationUsageDescription", "A site that you allowed asks where you are."},
        {"NSLocationWhenInUseUsageDescription", "A site that you allowed asks where you are."},
        {"NSCameraUsageDescription", "A site that you allowed uses the camera."},
        {"NSMicrophoneUsageDescription", "A site that you allowed uses the microphone."}};
    CFMutableDictionaryRef d = dict(), u = dict();
    for (size_t i = 0; i < ARRAY_LEN(plain); i++)
        puts_(d, plain[i][0], plain[i][1]);
    const char* const chosen[][2] = {{"CFBundleShortVersionString", release_opts.version},
                                     {"CFBundleVersion", release_opts.version},
                                     {"ReleaseUpdateURL", release_opts.update_url},
                                     {"ReleaseUpdateKey", release_opts.update_key},
                                     {"ReleaseCrashURL", release_opts.crash_url},
                                     {"ReleaseListsURL", release_opts.lists_url}};
    for (size_t i = 0; i < ARRAY_LEN(chosen); i++)
        if (chosen[i][1])
            puts_(d, chosen[i][0], chosen[i][1]);
    put(d, "NSUserActivityTypes", list((const char* const[]){"NSUserActivityTypeBrowsingWeb"}, 1));
    put(d, "NSHighResolutionCapable", CFRetain(kCFBooleanTrue));
    puts_(u, "CFBundleURLName", "Web address");
    puts_(u, "CFBundleTypeRole", "Viewer");
    put(u, "CFBundleURLSchemes", list((const char* const[]){"http", "https"}, 2));
    put(d, "CFBundleURLTypes", one(u));
    CFMutableArrayRef files = CFArrayCreateMutable(NULL, 2, &kCFTypeArrayCallBacks);
    CFDictionaryRef pages   = opens(
        "Web page", (const char* const[]){"public.html", "public.xhtml", "public.svg-image"}, 3);
    CFDictionaryRef papers = opens("PDF document", (const char* const[]){"com.adobe.pdf"}, 1);
    CFArrayAppendValue(files, pages);
    CFArrayAppendValue(files, papers);
    CFRelease(pages);
    CFRelease(papers);
    put(d, "CFBundleDocumentTypes", files);
    CFDataRef out = CFPropertyListCreateData(NULL, d, kCFPropertyListBinaryFormat_v1_0, 0, NULL);
    if (!out)
        die("cannot make", "Info.plist");
    write_file("/Contents/Info.plist",
               str_n((const char*)CFDataGetBytePtr(out), (size_t)CFDataGetLength(out)));
    CFRelease(out);
    CFRelease(d);
}

/**
 * Run a program of the system with these arguments or die.
 * @param args (char* const*) beginning with its name in /usr/bin
 * @return (void)
 */
static void run(char* const* args) {
    char path[60];
    pid_t p;
    int st;
    snprintf(path, sizeof path, "/usr/bin/%s", args[0]);
    errno = posix_spawn(&p, path, NULL, NULL, args, environ);
    if (errno)
        die("cannot run", path);
    if (waitpid(p, &st, 0) < 0 || st) {
        fprintf(stderr, "bundle: %s failed\n", path);
        errno = 0;
        die("cannot finish", work);
    }
}

/**
 * Write the file for codesign with what a program may do.
 * @param rights (const char* const*) up to NULL
 * @param list (char*) gets its path, for whoever removes it
 * @param cap (size_t)
 * @return (void)
 */
static void write_rights(const char* const* rights, char* list, size_t cap) {
    snprintf(list, cap, "%s.rights", work);
    CFMutableDictionaryRef d = dict();
    for (size_t i = 0; rights[i]; i++)
        put(d, rights[i], CFRetain(kCFBooleanTrue));
    CFDataRef out = CFPropertyListCreateData(NULL, d, kCFPropertyListXMLFormat_v1_0, 0, NULL);
    if (!out ||
        !file_write(list, str_n((const char*)CFDataGetBytePtr(out), (size_t)CFDataGetLength(out))))
        die("cannot write", list);
    CFRelease(out);
    CFRelease(d);
}

/**
 * Sign the bundle with the hardened runtime: no other program can load code into the browser or
 * change its memory.
 * @return (void)
 */
static void sign_app(void) {
    static const char* const rights[] = {"com.apple.security.cs.allow-jit",
                                         "com.apple.security.device.camera",
                                         "com.apple.security.device.audio-input",
                                         "com.apple.security.personal-information.location", NULL};
    char list[1300];
    bool ad_hoc = !strcmp(release_opts.sign, "-");
    write_rights(rights, list, sizeof list);
    run((char*[]){"codesign", "--force", "--sign", (char*)release_opts.sign, "--identifier", APP_ID,
                  "--options", "runtime", "--entitlements", list,
                  ad_hoc ? "--timestamp=none" : "--timestamp", work, NULL});
    unlink(list);
    run((char*[]){"codesign", "--verify", "--strict", work, NULL});
}

/**
 * Copy a program for confined children from beside the main one.
 * @param bin (const char*)
 * @param child (const char*)
 * @param compiles (bool) it may turn memory that it wrote into code
 * @return (void)
 */
static void add_child(const char* bin, const char* child, bool compiles) {
    static const char* const jit[] = {"com.apple.security.cs.allow-jit", NULL};
    char from[1200], name[64], list[1300];
    snprintf(name, sizeof name, "/Contents/Helpers/%s", child);
    const char* end = strrchr(bin, '/');
    snprintf(from, sizeof from, "%.*s%s", (int)(end ? end + 1 - bin : 0), bin, child);
    if (copyfile(from, in(name), NULL, COPYFILE_DATA) || chmod(in(name), 0755))
        die("cannot copy", from);
    if (!strcmp(release_opts.sign, "-"))
        return;
    write_rights(compiles ? jit : jit + 1, list, sizeof list);
    run((char*[]){"codesign", "--force", "--sign", (char*)release_opts.sign, "--identifier",
                  APP_ID ".child", "--options", "runtime", "--entitlements", list, "--timestamp",
                  (char*)in(name), NULL});
    unlink(list);
}

/**
 * Take the options off the front of the arguments.
 * @param argc (int*)
 * @param argv (char***)
 * @return (bool) false when one is not known
 */
static bool options(int* argc, char*** argv) {
    const struct {
        const char *name, **to;
    } known[] = {
        {"--version=", &release_opts.version},       {"--update-url=", &release_opts.update_url},
        {"--update-key=", &release_opts.update_key}, {"--crash-url=", &release_opts.crash_url},
        {"--lists-url=", &release_opts.lists_url},   {"--sign=", &release_opts.sign}};

    for (; *argc > 1 && !strncmp((*argv)[1], "--", 2); ++*argv, --*argc) {
        bool found = false;
        for (size_t i = 0; i < ARRAY_LEN(known); i++)
            if (str_starts(str_c((*argv)[1]), str_c(known[i].name))) {
                *known[i].to = (*argv)[1] + strlen(known[i].name);
                found        = **known[i].to != 0;
            }
        if (!found)
            return false;
    }
    u8 key[32];
    const Str lists = str_c(release_opts.lists_url), shown = str_c(release_opts.update_key);
    return !release_opts.update_url == !release_opts.update_key &&
           (!shown.n || hex_read(shown, key, sizeof key)) &&
           (!lists.n || (shown.n && (str_starts(lists, S("https://")) ||
                                     str_starts(lists, S("http://127.0.0.1:")))));
}

/**
 * Build the signed application from the program and put it in place by a rename.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    bool ok         = options(&argc, &argv);
    const char *bin = argc > 1 ? argv[1] : "build/release/browser",
               *to  = argc > 2 ? argv[2] : "build";
    char app_path[1100];
    struct stat st;
    snprintf(app_path, sizeof app_path,
             str_ends(str_c(to), S(".app")) ? "%s" : "%s/" APP_NAME ".app", to);
    if (!ok || argc > 3 || strlen(to) > 1000) {
        fprintf(stderr,
                "usage: bundle [--version=N] [--update-url=URL --update-key=HEX] "
                "[--crash-url=URL] [--lists-url=FOLDER] [--sign=IDENTITY] [BINARY] [OUTPUT]\n");
        return 2;
    }
    if (access(bin, X_OK))
        die("no program at", bin);
    if (!lstat(app_path, &st) && !S_ISDIR(st.st_mode)) {
        errno = 0;
        die("something that is not a bundle is in the way:", app_path);
    }
    snprintf(work, sizeof work, "%s.XXXXXX", app_path);
    if (!mkdtemp(work)) {
        work[0] = 0;
        die("cannot make a directory beside", app_path);
    }
    chmod(work, 0755);
    make_dir("/Contents");
    make_dir("/Contents/MacOS");
    make_dir("/Contents/Resources");
    if (copyfile(bin, in("/Contents/MacOS/" APP_PROGRAM), NULL, COPYFILE_DATA) ||
        chmod(in("/Contents/MacOS/" APP_PROGRAM), 0755))
        die("cannot copy", bin);
    run((char*[]){"codesign", "--remove-signature", (char*)in("/Contents/MacOS/" APP_PROGRAM),
                  NULL});
    run((char*[]){"strip", "-S", (char*)in("/Contents/MacOS/" APP_PROGRAM), NULL});
    make_dir("/Contents/Helpers");
    add_child(bin, "browser-child", false);
    add_child(bin, "browser-child-jit", true);
    add_child(bin, "browser-child-gpu", false);
    add_child(bin, "browser-child-net", false);
    icon();
    write_file("/Contents/PkgInfo", S("APPL????"));
    info();
    sign_app();
    if (!lstat(app_path, &st) && removefile(app_path, NULL, REMOVEFILE_RECURSIVE))
        die("cannot replace", app_path);
    if (rename(work, app_path))
        die("cannot write", app_path);
    printf("%s\n", app_path);
    return 0;
}
