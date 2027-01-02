#ifndef SUITE_KIT_H
#define SUITE_KIT_H
#include "image.h"
#include "net.h"
#include <stdio.h>

typedef struct Case {
    const char* name;
    void (*run)(void);
    const char *page, *js, *want;
} Case;

#define RUN(case_name, fn) {.name = (case_name), .run = (fn)}
#define PAGE(case_name, body, code, wanted)                                                        \
    {.name = (case_name), .page = (body), .js = (code), .want = (wanted)}

int suite_main(const char* area, const Case* cases, size_t n, int argc, char** argv);
#define SUITE_MAIN(area, cases)                                                                    \
    int main(int argc, char** argv) {                                                              \
        return suite_main(area, cases, ARRAY_LEN(cases), argc, argv);                              \
    }

_Noreturn void fail(const char* fmt, ...) PRINTF_LIKE(1, 2);
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c))                                                                                  \
            fail("line %d: %s", __LINE__, #c);                                                     \
    } while (0)
const char* text(const char* fmt, ...) PRINTF_LIKE(1, 2);
void rest(int ms);

void tell(const char* fmt, ...) PRINTF_LIKE(1, 2);
const char* ask(const char* fmt, ...) PRINTF_LIKE(1, 2);
const char* js(const char* code);
void go(const char* url);
int patient(int ms);
void leave(const char* url);
void show(const char* html);
void loaded(void);
void expect(const char* js_code, const char* want);
void expect_not(const char* js_code, const char* bad);
void see(const char* part);
void see_ask(const char* command, const char* part);
void see_file(const char* path, const char* part);
void no_file(const char* path);
bool has(const char* haystack, const char* part);
int count_of(const char* haystack, const char* part);
void click(const char* selector);
void click_times(const char* selector, int times);
void key(const char* name);
void type(const char* text_to_type);
void press(const char* name);
void command(int cmd);
void answer(const char* kind, const char* part, const char* button);

typedef struct Start {
    const char* arg;
    const char* profile;
    const char* env;
    const char* option;
    i64 file_max;
    bool dead_end;
} Start;

void browser_start(Start how);
bool in_processes(void);
long process_of(int tab);
void browser_quit(void);
void browser_kill(void);
const char* browser_path(void);
const char* browser_last(void);
void fresh(void);
void spoil(void);

void tool_connect(void);
void tool_leave(void);
const char* tool_ask(const char* session, const char* method, const char* params, ...)
    PRINTF_LIKE(3, 4);
int tool_send(const char* session, const char* method, const char* params, ...) PRINTF_LIKE(3, 4);
const char* tool_answer(int number);
const char* tool_heard(const char* part);
bool tool_has_heard(const char* part);
void tool_forget(void);
const char* tool_text(const char* message, const char* key);

Rect place(const char* selector);
const Surface* picture(void);
u32 color_at(const Surface* s, f32 x, f32 y);
bool near(u32 a, u32 b, int tolerance);
void expect_color(const char* selector, f32 fx, f32 fy, u32 want);
f32 difference(const Surface* s, Rect a, Rect b);
int ink(const Surface* s, Rect b);

typedef struct Exchange {
    char method[16], host[128], path[512];
    Str query;
    Headers in;
    Buf body;
    bool tls, h2;
    int status, delay, slow;
    Buf head;
    Buf out;
    char etag[64];
    i64 cut, claim;
    bool chunked, hang;
} Exchange;

void serve(const char* path, const char* type, const char* body);
void serve_bytes(const char* path, const char* type, Str body);
void serve_with(const char* path, void (*answer)(Exchange* x));
void answer_text(Exchange* x, const char* type, const char* fmt, ...) PRINTF_LIKE(3, 4);
const char* param(const Exchange* x, const char* name);
int hits(const char* path);
const char* asked(const char* path);
void server_offline(bool off);

int server_lines(void);

typedef enum { PROXY_CARRIES, PROXY_SAYS_NOTHING, PROXY_WANTS_NAME } ProxyWay;

int proxy_port(void);
void proxy_does(ProxyWay how);
int proxy_made(void);
const char* proxy_asked_for(void);

bool server_start(const char* ca_file);
void server_forget(void);
void server_fill(const char* template_text, Buf* out, const char* dir);

typedef struct Child {
    long id;
    int in, out;
} Child;

bool host_spawn(Child* c, char* const* argv, const char* const* env, const char* err_file,
                i64 file_max);
bool host_write(Child* c, Str s);
ptrdiff_t host_read(Child* c, char* to, size_t n, int ms);
bool host_end(Child* c, bool at_once, int ms, char* how, size_t n);
bool host_make_dir(const char* path);
void host_remove(const char* path);
void host_sleep(int ms);
#endif
