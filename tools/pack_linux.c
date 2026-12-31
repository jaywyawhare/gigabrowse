#include "../src/shell/shell.h"
#include <errno.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define ID APP_ID
#define NAME APP_NAME
#define PROGRAM APP_PROGRAM
#define SUMMARY "A web browser without tracking, written from scratch"

#define PROFILE "etc/apparmor.d/" PROGRAM

typedef struct Entry {
    char* path;
    Buf data;
    int mode;
} Entry;

typedef struct Files {
    VEC(Entry) v;
} Files;

static const char desktop[] =
    "[Desktop Entry]\n"
    "Type=Application\n"
    "Version=1.5\n"
    "Name=" NAME "\n"
    "GenericName=Web Browser\n"
    "Comment=" SUMMARY "\n"
    "Exec=" PROGRAM " -- %U\n"
    "TryExec=" PROGRAM "\n"
    "Icon=" ID "\n"
    "Terminal=false\n"
    "StartupNotify=true\n"
    "StartupWMClass=" ID "\n"
    "Categories=Network;WebBrowser;\n"
    "Keywords=web;internet;browser;\n"
    "MimeType=text/html;application/xhtml+xml;image/svg+xml;x-scheme-handler/http;"
    "x-scheme-handler/https;\n"
    "Actions=new-window;new-private-window;\n"
    "\n"
    "[Desktop Action new-window]\n"
    "Name=New Window\n"
    "Exec=" PROGRAM " --new-window\n"
    "\n"
    "[Desktop Action new-private-window]\n"
    "Name=New Private Window\n"
    "Exec=" PROGRAM " --private\n";

static const char policy[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<!DOCTYPE policyconfig PUBLIC \"-//freedesktop//DTD PolicyKit Policy Configuration 1.0//EN\"\n"
    " \"http://www.freedesktop.org/standards/PolicyKit/1/policyconfig.dtd\">\n"
    "<policyconfig>\n"
    "  <vendor>" NAME "</vendor>\n"
    "  <action id=\"" ID ".owner\">\n"
    "    <description>Confirm that you are the owner</description>\n"
    "    <message>Authentication is required to confirm that you are the owner of this "
    "computer</message>\n"
    "    <defaults>\n"
    "      <allow_any>no</allow_any>\n"
    "      <allow_inactive>no</allow_inactive>\n"
    "      <allow_active>auth_self</allow_active>\n"
    "    </defaults>\n"
    "  </action>\n"
    "</policyconfig>\n";

static const char about[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<component type=\"desktop-application\">\n"
    "  <id>" ID "</id>\n"
    "  <name>" NAME "</name>\n"
    "  <summary>" SUMMARY "</summary>\n"
    "  <metadata_license>CC0-1.0</metadata_license>\n"
    "  <launchable type=\"desktop-id\">" ID ".desktop</launchable>\n"
    "  <description><p>" NAME " loads pages with an engine of its own. It blocks ads and trackers, "
    "and contacts nobody unless you ask it to.</p></description>\n"
    "  <provides><binary>" PROGRAM "</binary></provides>\n"
    "</component>\n";

static const char apparmor[] =
    "abi <abi/4.0>,\n"
    "include <tunables/global>\n"
    "\n"
    "profile " PROGRAM " /usr{,/local}/bin/" PROGRAM
    " flags=(attach_disconnected,mediate_deleted) {\n"
    "  userns,\n"
    "  capability sys_admin,\n"
    "  network inet stream,\n"
    "  network inet dgram,\n"
    "  network inet6 stream,\n"
    "  network inet6 dgram,\n"
    "  network unix stream,\n"
    "  network unix dgram,\n"
    "  network netlink raw,\n"
    "  dbus,\n"
    "  signal,\n"
    "  ptrace (read),\n"
    "  unix,\n"
    "  /{usr/,usr/local/}bin/" PROGRAM " mrix,\n"
    "  /{usr/,usr/local/}lib/" PROGRAM "/ r,\n"
    "  /{usr/,usr/local/}lib/" PROGRAM "/browser-child Px -> " PROGRAM "-child,\n"
    "  /{usr/,usr/local/}lib/" PROGRAM "/browser-child-jit Px -> " PROGRAM "-child,\n"
    "  /{usr/,usr/local/}lib/" PROGRAM "/browser-child-gpu Px -> " PROGRAM "-child,\n"
    "  /{usr/,usr/local/}lib/" PROGRAM "/browser-child-net Px -> " PROGRAM "-child,\n"
    "  /{usr/,usr/local/}bin/{xdg-open,xdg-mime,xdg-settings} PUxr,\n"
    "  /{usr/,usr/local/,}bin/* Pixr,\n"
    "  owner @{HOME}/{bin,.local/bin}/* Pixr,\n"
    "  /{,usr/,usr/local/}lib{,32,64,x32}/{,**} mr,\n"
    "  /{,usr/}lib/@{multiarch}/{,**} mr,\n"
    "  /etc/ld.so.cache r,\n"
    "  /etc/ld.so.conf r,\n"
    "  /etc/ld.so.conf.d/{,**} r,\n"
    "  /etc/{passwd,group,hosts,host.conf,gai.conf,nsswitch.conf,resolv.conf,services} r,\n"
    "  /etc/{localtime,timezone,machine-id,hostname} r,\n"
    "  /etc/ssl/{,**} r,\n"
    "  /etc/pki/{,**} r,\n"
    "  /etc/ca-certificates/{,**} r,\n"
    "  /usr/share/ca-certificates/{,**} r,\n"
    "  /var/lib/ca-certificates/{,**} r,\n"
    "  /run/systemd/resolve/{,**} r,\n"
    "  /usr/share/zoneinfo/{,**} r,\n"
    "  /usr/share/{locale,mime,glib-2.0,X11,icons,pixmaps,themes}/** r,\n"
    "  /usr/share/fonts/{,**} r,\n"
    "  /usr/local/share/{fonts,icons}/** r,\n"
    "  /etc/fonts/{,**} r,\n"
    "  /etc/xdg/{,**} r,\n"
    "  /var/cache/fontconfig/{,**} r,\n"
    "  /usr/share/alsa/{,**} r,\n"
    "  /etc/alsa/{,**} r,\n"
    "  /var/lib/alsa/{,**} r,\n"
    "  /etc/pulse/{,**} r,\n"
    "  /usr/share/pulseaudio/{,**} r,\n"
    "  /usr/share/pipewire/{,**} r,\n"
    "  /usr/share/hunspell/{,**} r,\n"
    "  /usr/share/myspell/{,**} r,\n"
    "  /usr/share/poppler/{,**} r,\n"
    "  /usr/local/share/hunspell/{,**} r,\n"
    "  /usr/share/enchant/{,**} r,\n"
    "  /usr/share/enchant-2/{,**} r,\n"
    "  /usr/share/aspell/{,**} r,\n"
    "  /var/lib/aspell/{,**} r,\n"
    "  /usr/lib/aspell/{,**} r,\n"
    "  /etc/enchant/{,**} r,\n"
    "  /usr/share/cups/{,**} r,\n"
    "  /etc/cups/{,**} r,\n"
    "  /run/cups/{,**} rw,\n"
    "  /var/run/cups/{,**} rw,\n"
    "  /etc/drirc r,\n"
    "  /usr/share/drirc.d/{,**} r,\n"
    "  /etc/igfx_user_feature*.txt r,\n"
    "  /usr/share/glvnd/{,**} r,\n"
    "  /etc/glvnd/{,**} r,\n"
    "  /sys/devices/{,**} r,\n"
    "  /sys/class/{,**} r,\n"
    "  /sys/bus/{,**} r,\n"
    "  /proc/ r,\n"
    "  /proc/{cpuinfo,meminfo,stat,uptime,version,mounts,filesystems} r,\n"
    "  /proc/asound/{,**} r,\n"
    "  /proc/net/{,**} r,\n"
    "  /proc/sys/{,**} r,\n"
    "  owner @{PROC}/@{pid}/{,**} rw,\n"
    "  owner @{PROC}/@{pid}/uid_map w,\n"
    "  owner @{PROC}/@{pid}/gid_map w,\n"
    "  owner @{PROC}/@{pid}/setgroups w,\n"
    "  /dev/ r,\n"
    "  /dev/{null,zero,full,urandom,random} rw,\n"
    "  /dev/shm/{,**} rw,\n"
    "  /dev/pts/{,**} rw,\n"
    "  /dev/dri/{,**} rw,\n"
    "  /dev/video[0-9]* rw,\n"
    "  /dev/snd/{,**} rw,\n"
    "  /dev/hidraw[0-9]* rw,\n"
    "  /run/dbus/system_bus_socket rw,\n"
    "  /var/run/dbus/system_bus_socket rw,\n"
    "  /run/user/[0-9]*/** rw,\n"
    "  /tmp/{,**} rw,\n"
    "  /tmp/.X11-unix/{,**} rw,\n"
    "  /var/tmp/{,**} rw,\n"
    "  owner @{HOME}/ r,\n"
    "  owner @{HOME}/** rwkl,\n"
    "  audit deny @{HOME}/.config/ w,\n"
    "  audit deny @{HOME}/{bin,.local/bin}/{,**} wl,\n"
    "  audit deny @{HOME}/.local/share/{applications,dbus-1,systemd,thumbnailers}/{,**} wl,\n"
    "  audit deny @{HOME}/.config/{autostart,environment.d,plasma-workspace,systemd}/{,**} wl,\n"
    "  audit deny @{HOME}/.{*rc,bash*,profile,zprofile,zshenv,zlogin,zlogout,pam_environment} wl,\n"
    "  audit deny @{HOME}/.{gnupg,ssh}/{,**} wl,\n"
    "  audit deny @{HOME}/.gnupg/{,**} r,\n"
    "  audit deny @{HOME}/.ssh/id_{dsa,ecdsa,ecdsa_sk,ed25519,ed25519_sk,rsa} r,\n"
    "  audit deny @{HOME}/.*history r,\n"
    "  /media/{,**} rw,\n"
    "  /mnt/{,**} rw,\n"
    "  /run/media/{,**} rw,\n"
    "  include if exists <local/" PROGRAM ">\n"
    "}\n"
    "\n"
    "profile " PROGRAM "-child /usr{,/local}/lib/" PROGRAM
    "/browser-child{,-jit,-gpu,-net} flags=(attach_disconnected,mediate_deleted) {\n"
    "  userns,\n"
    "  capability sys_admin,\n"
    "  capability setpcap,\n"
    "  network inet stream,\n"
    "  network inet dgram,\n"
    "  network inet6 stream,\n"
    "  network inet6 dgram,\n"
    "  network unix stream,\n"
    "  network unix dgram,\n"
    "  network netlink raw,\n"
    "  signal (receive),\n"
    "  signal peer=" PROGRAM "-child,\n"
    "  unix,\n"
    "  mount options=(rw, rprivate) -> /,\n"
    "  mount fstype=tmpfs -> /proc/,\n"
    "  mount options=(rw, rbind) -> /proc/**,\n"
    "  remount /,\n"
    "  remount /proc/**,\n"
    "  umount /,\n"
    "  pivot_root /proc/,\n"
    "  /{usr/,usr/local/}lib/" PROGRAM "/browser-child{,-jit,-gpu,-net} mr,\n"
    "  /{,usr/,usr/local/}lib{,32,64,x32}/{,**} mr,\n"
    "  /{,usr/}lib/@{multiarch}/{,**} mr,\n"
    "  /etc/ld.so.cache r,\n"
    "  /etc/ld.so.conf r,\n"
    "  /etc/ld.so.conf.d/{,**} r,\n"
    "  /etc/{passwd,group,hosts,host.conf,gai.conf,nsswitch.conf,resolv.conf,services} r,\n"
    "  /etc/{localtime,timezone} r,\n"
    "  /etc/ssl/{,**} r,\n"
    "  /etc/pki/{,**} r,\n"
    "  /etc/ca-certificates/{,**} r,\n"
    "  /usr/share/ca-certificates/{,**} r,\n"
    "  /var/lib/ca-certificates/{,**} r,\n"
    "  /run/systemd/resolve/{,**} r,\n"
    "  /usr/share/zoneinfo/{,**} r,\n"
    "  /proc/ rw,\n"
    "  /proc/{etc,run,usr,var}/{,**} rw,\n"
    "  /proc/{cpuinfo,meminfo,stat,uptime} r,\n"
    "  owner @{PROC}/@{pid}/{,**} rw,\n"
    "  /dev/{null,zero,urandom,random} rw,\n"
    "  /dev/dri/{,**} rw,\n"
    "  /sys/devices/{,**} r,\n"
    "  /sys/class/{,**} r,\n"
    "  /usr/share/glvnd/{,**} r,\n"
    "  /etc/glvnd/{,**} r,\n"
    "  /etc/drirc r,\n"
    "  /usr/share/drirc.d/{,**} r,\n"
    "}\n";

/**
 * Print the error with errno and exit with 1.
 * @param what (const char*)
 * @param path (const char*)
 * @return (void)
 */
static _Noreturn void die(const char* what, const char* path) {
    fprintf(stderr, "pack_linux: %s %s%s%s\n", what, path, errno ? ": " : "",
            errno ? strerror(errno) : "");
    exit(1);
}

/**
 * Add a file, after the directories that lead to it.
 * @param f (Files*)
 * @param path (const char*)
 * @param mode (int)
 * @param data (Buf) taken over
 * @return (void)
 */
static void add(Files* f, const char* path, int mode, Buf data) {
    for (const char* p = strchr(path, '/'); p; p = strchr(p + 1, '/')) {
        Str dir    = str_n(path, (size_t)(p - path));
        bool known = false;
        for (size_t i = 0; i < f->v.n; i++)
            known |= str_eq(str_c(f->v.p[i].path), dir);
        if (!known)
            vec_push(&f->v, ((Entry){.path = str_dupz(dir)}));
    }
    vec_push(&f->v, ((Entry){.path = str_dupz(str_c(path)), .data = data, .mode = mode}));
}

/**
 * Free the files of a list.
 * @param f (Files*)
 * @return (void)
 */
static void files_free(Files* f) {
    for (size_t i = 0; i < f->v.n; i++) {
        free(f->v.p[i].path);
        buf_free(&f->v.p[i].data);
    }
    vec_free(&f->v);
}

/**
 * Return a buffer with a copy of a text.
 * @param s (Str)
 * @return (Buf)
 */
static Buf copy(Str s) {
    Buf b = {0};
    buf_puts(&b, s);
    return b;
}

/**
 * Draw the icon.
 * @param px (int) of a side
 * @return (Buf) a PNG
 */
static Buf icon(int px) {
    Buf png    = {0};
    Surface* s = surface_new(px, px);
    Canvas* c  = s ? canvas_new(s) : NULL;
    if (!c)
        die("no memory for", "the icon");
    ui_app_icon(c, (f32)px);
    canvas_free(c);
    if (!png_encode(s, &png))
        die("cannot encode", "the icon");
    surface_free(s);
    return png;
}

/**
 * Add the AppArmor profile, and a copy beside the children.
 * @param f (Files*)
 * @return (void)
 */
static void carry_profile(Files* f) {
    add(f, PROFILE, 0644, copy(str_c(apparmor)));
    add(f, "lib/" PROGRAM "/apparmor", 0644, copy(str_c(apparmor)));
}

/**
 * Collect what every package holds.
 * @param f (Files*)
 * @param program (Str) its bytes
 * @param child (Str)
 * @param jitchild (Str)
 * @param gpuchild (Str)
 * @param netchild (Str)
 * @return (void)
 */
static void collect(Files* f, Str program, Str child, Str jitchild, Str gpuchild, Str netchild) {
    static const int sizes[] = {16, 24, 32, 48, 64, 128, 256, 512};
    char path[200];
    add(f, "bin/" PROGRAM, 0755, copy(program));
    add(f, "lib/" PROGRAM "/browser-child", 0755, copy(child));
    add(f, "lib/" PROGRAM "/browser-child-jit", 0755, copy(jitchild));
    add(f, "lib/" PROGRAM "/browser-child-gpu", 0755, copy(gpuchild));
    add(f, "lib/" PROGRAM "/browser-child-net", 0755, copy(netchild));
    add(f, "share/applications/" ID ".desktop", 0644, copy(str_c(desktop)));
    add(f, "share/metainfo/" ID ".metainfo.xml", 0644, copy(str_c(about)));
    add(f, "share/polkit-1/actions/" ID ".policy", 0644, copy(str_c(policy)));
    add(f, "lib/" PROGRAM "/" ID ".policy", 0644, copy(str_c(policy)));
    for (size_t i = 0; i < ARRAY_LEN(sizes); i++) {
        snprintf(path, sizeof path, "share/icons/hicolor/%dx%d/apps/" ID ".png", sizes[i],
                 sizes[i]);
        add(f, path, 0644, icon(sizes[i]));
    }
}

/**
 * Return the time that is noted for every file: SOURCE_DATE_EPOCH where it is set, or now.
 * @return (long long)
 */
static long long stamp(void) {
    const char* fixed = getenv("SOURCE_DATE_EPOCH");
    return fixed ? atoll(fixed) : (long long)time(NULL);
}

/**
 * Append an entry to an archive in the format ustar.
 * @param tar (Buf*)
 * @param prefix (const char*)
 * @param e (const Entry*)
 * @return (void)
 */
static void tar_entry(Buf* tar, const char* prefix, const Entry* e) {
    char h[512]  = {0};
    unsigned sum = 0;
    if (snprintf(h, 100, "%s%s%s", prefix, e->path, e->mode ? "" : "/") >= 100)
        die("the path is too long:", e->path);
    snprintf(h + 100, 8, "%07o", (unsigned)(e->mode ? e->mode : 0755));
    snprintf(h + 108, 8, "%07o", 0U);
    snprintf(h + 116, 8, "%07o", 0U);
    snprintf(h + 124, 12, "%011llo", (unsigned long long)e->data.n);
    snprintf(h + 136, 12, "%011llo", (unsigned long long)stamp());
    memset(h + 148, ' ', 8);
    h[156] = e->mode ? '0' : '5';
    memcpy(h + 257, "ustar\00000", 8);
    memcpy(h + 265, "root", 5);
    memcpy(h + 297, "root", 5);
    for (size_t i = 0; i < sizeof h; i++)
        sum += (unsigned char)h[i];
    snprintf(h + 148, 8, "%06o", sum);
    buf_put(tar, h, sizeof h);
    buf_puts(tar, buf_str(&e->data));
    while (tar->n % 512)
        buf_putc(tar, 0);
}

/**
 * Pack files into a compressed archive.
 * @param f (const Files*)
 * @param prefix (const char*) of every path, with a slash at its end
 * @return (Buf)
 */
static Buf tar_gz(const Files* f, const char* prefix) {
    Buf tar = {0}, out = {0};
    for (const char* p = strchr(prefix + 2 * (prefix[0] == '.'), '/'); p; p = strchr(p + 1, '/')) {
        char dir[100];
        snprintf(dir, sizeof dir, "%.*s", (int)(p - prefix), prefix);
        tar_entry(&tar, "", &(Entry){.path = dir});
    }
    for (size_t i = 0; i < f->v.n; i++)
        tar_entry(&tar, prefix, &f->v.p[i]);
    for (int i = 0; i < 1024; i++)
        buf_putc(&tar, 0);
    deflate_gzip(buf_str(&tar), &out);
    buf_free(&tar);
    return out;
}

/**
 * Append a member to an archive in the format of ar.
 * @param ar (Buf*)
 * @param name (const char*)
 * @param data (Str)
 * @return (void)
 */
static void ar_member(Buf* ar, const char* name, Str data) {
    char h[61];
    snprintf(h, sizeof h, "%-16s%-12lld%-6d%-6d%-8s%-10zu`\n", name, stamp(), 0, 0, "100644",
             data.n);
    buf_put(ar, h, 60);
    buf_puts(ar, data);
    if (ar->n & 1)
        buf_putc(ar, '\n');
}

/**
 * Find the newest version of the C library that the program asks for.
 * @param program (Str)
 * @return (int) the 38 of 2.38; 0 when there is none
 */
static int libc_needed(Str program) {
    static const char mark[] = "GLIBC_2.";
    int newest               = 0;
    for (size_t i = 0; i + sizeof mark < program.n; i++)
        if (program.p[i] == 'G' && !memcmp(program.p + i, mark, sizeof mark - 1)) {
            int v = 0;
            for (size_t k = i + sizeof mark - 1;
                 k < program.n && program.p[k] >= '0' && program.p[k] <= '9' && v < 1000; k++)
                v = v * 10 + program.p[k] - '0';
            newest = MAX(newest, v);
        }
    return newest;
}

/**
 * Make the package for Debian and its relatives.
 * @param f (const Files*)
 * @param arch (const char*) as Debian names it
 * @param libc (int) the 38 of the 2.38 that it needs
 * @return (Buf)
 */
static Buf deb(const Files* f, const char* arch, int libc) {
    char text[1500];
    size_t bytes = 0;
    Files c = {0}, d = {0};
    Buf ar = copy(S("!<arch>\n"));
    for (size_t i = 0; i < f->v.n; i++)
        bytes += (f->v.p[i].data.n + 4095) / 4096 * 4096;
    snprintf(text, sizeof text,
             "Package: " PROGRAM "\n"
             "Version: " APP_VERSION "\n"
             "Architecture: %s\n"
             "Maintainer: " NAME " <jaywyawhare@users.noreply.github.com>\n"
             "Installed-Size: %zu\n"
             "Depends: libc6 (>= 2.%d)\n"
             "Recommends: ca-certificates, libdbus-1-3, libxkbcommon0, xdg-utils, "
             "xdg-desktop-portal, polkitd\n"
             "Suggests: libx11-6, libxext6, libxi6, libxcursor1\n"
             "Provides: www-browser\n"
             "Section: web\n"
             "Priority: optional\n"
             "Homepage: https://github.com/jaywyawhare/gigabrowse\n"
             "Description: " SUMMARY "\n"
             " It blocks ads and trackers, and contacts nobody unless you ask it to.\n",
             arch, bytes / 1024, libc);
    add(&c, "control", 0644, copy(str_c(text)));
    add(&c, "conffiles", 0644, copy(S("/" PROFILE "\n")));
    for (size_t i = 0; i < f->v.n; i++) {
        const Entry* e = &f->v.p[i];
        char path[200];
        snprintf(path, sizeof path, "usr/%s", e->path);
        if (e->mode)
            add(&d, path, e->mode, copy(buf_str(&e->data)));
    }
    add(&d, PROFILE, 0644, copy(str_c(apparmor)));
    add(&d, "usr/lib/" PROGRAM "/apparmor", 0644, copy(str_c(apparmor)));
    Buf control = tar_gz(&c, "./"), data = tar_gz(&d, "./");
    ar_member(&ar, "debian-binary", S("2.0\n"));
    ar_member(&ar, "control.tar.gz", buf_str(&control));
    ar_member(&ar, "data.tar.gz", buf_str(&data));
    buf_free(&control);
    buf_free(&data);
    files_free(&c);
    files_free(&d);
    return ar;
}

/**
 * Write a file or die, and say so.
 * @param dir (const char*)
 * @param name (const char*)
 * @param data (Str)
 * @param mode (int)
 * @return (void)
 */
static void put_file(const char* dir, const char* name, Str data, int mode) {
    char path[1400];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    errno = 0;
    if (unlink(path) && errno != ENOENT)
        die("cannot replace", path);
    if (!file_write(path, data) || chmod(path, (mode_t)mode))
        die("cannot write", path);
}

/**
 * Make a directory unless it is there.
 * @param dir (const char*)
 * @param name (const char*)
 * @return (void)
 */
static void put_dir(const char* dir, const char* name) {
    char path[1400];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    if (mkdir(path, 0755) && errno != EEXIST)
        die("cannot make", path);
}

/**
 * Write the AppDir, from which appimagetool makes an AppImage.
 * @param out (const char*)
 * @param f (const Files*)
 * @return (void)
 */
static void app_dir(const char* out, const Files* f) {
    char dir[1100], path[300];
    Buf image = icon(256);
    snprintf(dir, sizeof dir, "%s/" NAME ".AppDir", out);
    put_dir(dir, "");
    put_dir(dir, "usr");
    for (size_t i = 0; i < f->v.n; i++) {
        const Entry* e = &f->v.p[i];
        const bool system =
            str_eq(str_c(e->path), S("etc")) || str_starts(str_c(e->path), S("etc/"));
        snprintf(path, sizeof path, "%s%s", system ? "" : "usr/", e->path);
        if (e->mode)
            put_file(dir, path, buf_str(&e->data), e->mode);
        else
            put_dir(dir, path);
    }
    put_file(dir, ID ".desktop", str_c(desktop), 0644);
    put_file(dir, ID ".png", buf_str(&image), 0644);
    put_file(dir, ".DirIcon", buf_str(&image), 0644);
    buf_free(&image);
    snprintf(path, sizeof path, "%s/AppRun", dir);
    if ((unlink(path) && errno != ENOENT) || symlink("usr/bin/" PROGRAM, path))
        die("cannot write", path);
}

/**
 * Make the packages.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    Buf program = {0}, child = {0}, jitchild = {0}, gpuchild = {0}, netchild = {0};
    Files f = {0};
    char name[200], prefix[80];
    if (argc != 7 || strlen(argv[6]) > 1000) {
        fprintf(stderr, "usage: pack_linux BINARY CHILD JITCHILD GPUCHILD NETCHILD DIRECTORY\n");
        return 2;
    }
    if (!file_read(argv[1], &program) || program.n < 64)
        die("cannot read", argv[1]);
    if (!file_read(argv[2], &child) || child.n < 64)
        die("cannot read", argv[2]);
    if (!file_read(argv[3], &jitchild) || jitchild.n < 64)
        die("cannot read", argv[3]);
    if (!file_read(argv[4], &gpuchild) || gpuchild.n < 64)
        die("cannot read", argv[4]);
    if (!file_read(argv[5], &netchild) || netchild.n < 64)
        die("cannot read", argv[5]);
    const char* to = argv[6];
    int machine    = (u8)program.p[18];
    bool elf = !memcmp(program.p, "\177ELF\2\1", 6), arm = machine == 183;
    errno = 0;
    if (!elf || (!arm && machine != 62) || memcmp(program.p, child.p, 20) != 0 ||
        memcmp(program.p, jitchild.p, 20) != 0 || memcmp(program.p, gpuchild.p, 20) != 0 ||
        memcmp(program.p, netchild.p, 20) != 0)
        die("not a program for Linux on x86_64 or arm64:", argv[1]);
    const char *arch = arm ? "aarch64" : "x86_64", *debian = arm ? "arm64" : "amd64";
    if (mkdir(to, 0755) && errno != EEXIST)
        die("cannot make", to);
    collect(&f, buf_str(&program), buf_str(&child), buf_str(&jitchild), buf_str(&gpuchild),
            buf_str(&netchild));
    snprintf(prefix, sizeof prefix, PROGRAM "-" APP_VERSION "/");
    const int libc = MAX(libc_needed(buf_str(&program)),
                         MAX(libc_needed(buf_str(&child)),
                             MAX(libc_needed(buf_str(&jitchild)),
                                 MAX(libc_needed(buf_str(&gpuchild)),
                                     libc_needed(buf_str(&netchild))))));
    Buf package    = deb(&f, debian, libc);
    carry_profile(&f);
    Buf tar = tar_gz(&f, prefix);
    snprintf(name, sizeof name, PROGRAM "-" APP_VERSION "-linux-%s.tar.gz", arch);
    put_file(to, name, buf_str(&tar), 0644);
    printf("%s/%s\n", to, name);
    snprintf(name, sizeof name, PROGRAM "_" APP_VERSION "_%s.deb", debian);
    put_file(to, name, buf_str(&package), 0644);
    printf("%s/%s\n", to, name);
    app_dir(to, &f);
    printf("%s/" NAME ".AppDir\n", to);
    buf_free(&tar);
    buf_free(&package);
    buf_free(&program);
    buf_free(&child);
    buf_free(&jitchild);
    buf_free(&gpuchild);
    buf_free(&netchild);
    files_free(&f);
    return 0;
}
