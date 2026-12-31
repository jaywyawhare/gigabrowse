#ifndef OS_H
#define OS_H
#include "base.h"
#include <pthread.h>
#include <time.h>

typedef struct OsStat {
    u64 size;
    f64 mtime;
    bool file, dir;
    u64 id;
} OsStat;

enum {
    OS_READ     = 1,
    OS_WRITE    = 2,
    OS_CREATE   = 4,
    OS_NEW      = 8,
    OS_EMPTY    = 16,
    OS_APPEND   = 32,
    OS_NOFOLLOW = 64,
    OS_PUBLIC   = 128
};

bool os_stat(const char* path, OsStat* out);
bool os_stat_fd(int fd, OsStat* out);
bool os_exists(const char* path);
bool os_readable(const char* path);
int os_open(const char* path, u32 how);
bool os_close(int fd);
ptrdiff_t os_read(int fd, void* p, size_t n);
ptrdiff_t os_read_at(int fd, void* p, size_t n, u64 at);
bool os_write(int fd, const void* p, size_t n);
bool os_write_at(int fd, const void* p, size_t n, u64 at);
bool os_can_leave_holes(int fd);
bool os_empty(int fd);
bool os_cut(int fd, u64 size);
bool os_sync(int fd);
bool os_lock(int fd);
const void* os_map(int fd, size_t n);
void os_unmap(const void* p, size_t n);
bool os_rename(const char* from, const char* to);
bool os_rename_new(const char* from, const char* to);
bool os_remove(const char* path);
bool os_remove_dir(const char* path);
bool os_make_dir(const char* path);
bool os_make_dirs(const char* path);
bool os_temp_dir(const char* name, Buf* out);
bool os_is_path(Str s);
int os_open_inside(const char* folder, const char* name);
bool os_user_temp(Buf* out);
bool os_dir_mine(const char* path);
bool os_can_move(const char* from, const char* to);
bool os_full_path(const char* path, Buf* out);
void os_touch(const char* path);
bool os_from_network(int fd, const char* path, const char* program);
void os_came_from(const char* path, Str url);
void os_safe_name(Buf* name);
int os_copy_nameless(int from, const char* path);

typedef struct OsDir OsDir;
OsDir* os_dir_open(const char* path);
const char* os_dir_next(OsDir* d);
void os_dir_close(OsDir* d);

typedef enum { OS_HOME, OS_DATA, OS_CACHE, OS_DOWNLOADS } OsFolder;

const char* os_folder(OsFolder f);
const char* os_app_folder(const char* program);

void* os_block_new(size_t n, size_t align);
void os_block_free(void* p);
void* os_mem_new(size_t n, size_t align);
void os_mem_free(void* p, size_t n);
void os_mem_idle(void* p, size_t n);
void os_mem_use(void* p, size_t n);
void* os_mem_reserve(size_t n);
bool os_mem_commit(void* p, size_t n);
void os_mem_trim(void);
size_t os_code_unit(void);
void* os_code_reserve(size_t n);
void os_code_put(void* at, const void* code, size_t n);
bool os_code_faults(u64 (*f)(u64 pc, const u64* regs, u64 at));
void os_mem_warn(void (*f)(void* ud));
u64 os_mem_used(void);

#ifndef PTHREAD_RECURSIVE_MUTEX_INITIALIZER
#define PTHREAD_RECURSIVE_MUTEX_INITIALIZER PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP
#endif
bool os_thread(void* (*run)(void*), void* arg, size_t stack);
void os_thread_name(const char* name);
void os_threads_unnamed(void);
void os_cond_wait(pthread_cond_t* c, pthread_mutex_t* m, f64 ms);
void os_stack_bounds(char** low, char** high);
void os_sleep(f64 ms);
int os_cpus(void);
int os_fast_cpus(void);
void os_thread_urgent(void);
void os_forked(void (*in_child)(void));

f64 os_clock(void);
f64 os_clock_awake(void);
bool os_local_time(time_t t, struct tm* out);
bool os_zone_name(char* out, size_t cap);
bool os_zone_file(const char* zone, Buf* out);
void os_random(void* p, size_t n);
void os_locale(char* out, size_t cap);
void os_languages(Buf* out);
bool os_constants(const char* literal, const char** from, const char** to);

typedef struct OsAddr {
    u8 ip[16];
    bool v6;
    u16 port;
    u32 scope;
} OsAddr;

typedef enum { OS_LOOKUP_OK, OS_LOOKUP_NONE, OS_LOOKUP_AGAIN } OsLookup;

OsLookup os_lookup(const char* host, OsAddr* out, size_t max, size_t* n);
bool os_addr_parse(const char* text, OsAddr* out);
int os_connect(const OsAddr* a, int* error);
int os_connect_udp(const OsAddr* a, int* error);
int os_listen(OsAddr* a);
int os_accept(int s);
void os_sock_no_wait(int s);
ptrdiff_t os_recv(int s, void* p, size_t n);
ptrdiff_t os_send(int s, const void* p, size_t n);
bool os_sock_wait(int s, bool write, f64 ms);
void os_sock_finish(int s);
void os_sock_close(int s);
int os_open_udp(const OsAddr* a);
ptrdiff_t os_recv_from(int s, void* p, size_t n, OsAddr* from);
ptrdiff_t os_send_to(int s, const void* p, size_t n, const OsAddr* to);
bool os_sock_peer(int s, OsAddr* out);
bool os_sock_own(int s, OsAddr* out);
void os_sock_keep(int s);

typedef struct OsNear {
    OsAddr me, all, router;
    u8 mac[6];
    int bits;
} OsNear;

bool os_near(OsNear* out);
int os_net_error(void);
void os_net_error_clear(void);

typedef struct OsLoop OsLoop;

typedef struct OsEvent {
    void* ud;
    int s;
    bool readable, writable;
    int error;
} OsEvent;

OsLoop* os_loop_new(void);
void os_loop_free(OsLoop* l);
void os_loop_add(OsLoop* l, int s, void* ud);
void os_loop_remove(OsLoop* l, int s);
int os_connect_result(const OsEvent* ev);
void os_loop_wake(OsLoop* l);
int os_loop_wait(OsLoop* l, OsEvent* out, int max, f64 ms);

typedef struct OsBell {
    int fd, ring_fd;
} OsBell;

bool os_bell_new(OsBell* b);
void os_bell_free(OsBell* b);
void os_bell_ring(const OsBell* b);
void os_bell_quiet(const OsBell* b);
bool os_bell_wait(int fd, f64 ms);
bool os_bells_wait(const int* fds, int n, f64 ms);

typedef enum { OS_PROXY_NONE, OS_PROXY_HTTP, OS_PROXY_SOCKS5, OS_PROXY_HTTPS } OsProxyKind;

typedef struct OsProxy {
    OsProxyKind kind;
    char host[256];
    int port;
    bool script;
    char url[1024];
    bool pending;
} OsProxy;

bool os_net_up(void);
void os_proxy(bool tls, const char* host, OsProxy* out);

typedef struct OsDesktop {
    void (*find)(bool tls, const char* host, OsProxy* out);
    u32 (*round)(void);
} OsDesktop;

void os_proxy_desktop(const OsDesktop* d);
void os_proxy_parse(Str s, OsProxy* out);
u32 os_proxy_round(void);
bool os_proxy_except(Str list, Str host);
bool os_proxy_within(Str range, Str host);

void os_roots(void (*file)(void* ud, const char* path), bool (*der)(void* ud, Str cert), void* ud);

bool os_trusts(const Str* chain, size_t n, const char* host);

const char* os_font_dir(int i);

typedef struct OsGenericFont {
    const char *name, *family[6];
} OsGenericFont;

typedef struct OsScriptFont {
    char script[5];
    const char *serif[3], *sans[3];
} OsScriptFont;

typedef struct OsFonts {
    bool deep;
    const OsGenericFont* generics;
    const OsScriptFont* scripts;
    const char* standard[6];
    const char *symbols_serif[12], *symbols_sans[12];
    const char *math, *emoji, *dingbats, *numbers[2];
    const char* cjk[6];
} OsFonts;

extern const OsFonts os_fonts;

typedef struct OsChild {
    intptr_t id;
    int out;
} OsChild;

bool os_spawn(const char* const* argv, bool read_out, OsChild* c);
bool os_child_done(OsChild* c, f64 ms, int* code);
void os_child_kill(OsChild* c);
int os_pid(void);
f64 os_started(void);
f64 os_cpu_time(void);
void os_args(int* argc, char*** argv);

typedef void (*OsDeath)(int sig, bool null, void* context);

typedef enum OsEnd { OS_END_TRAP, OS_END_MEMORY, OS_END_ABORT, OS_END_MATHS } OsEnd;

OsEnd os_death_kind(int sig);
void os_death_watch(OsDeath f);

#ifdef __aarch64__
#define OS_MACHINE "arm64"
#else
#define OS_MACHINE "x86_64"
#endif

typedef struct OsBrand {
    const char* agent;
    const char* platform;
    const char* hint;
    const char* show_file;
    const char* vault;
    const char* owner;
    bool mobile;
    bool meta_keys;
    const char* build;
} OsBrand;

extern const OsBrand os_brand;

extern const int os_wheel_step;
void os_computer(Buf* out);
void os_describe(Buf* out);
#endif
