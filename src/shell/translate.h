#ifndef SHELL_TRANSLATE_H
#define SHELL_TRANSLATE_H
#include "pack.h"
#include "window_priv.h"

typedef enum { TR_COLLECT, TR_APPLY, TR_RESTORE, TR__N } TrOp;

enum { TR_TEXTS = 40, TR_TEXT_MOST = 4000, TR_PIECE_MOST = 500 };

void translate_page(Page* p, Str ask, Buf* out);

typedef enum { TR_OK, TR_SAME, TR_LIMIT, TR_FAILED } TrGot;

extern const char* translate_default;
extern const char* const translate_company;
extern const char* const translate_company_host;

bool translate_url_ok(Str url);
void translate_request(Str service, Str text, Str from, Str to, Buf* url, Buf* body);
TrGot translate_answer(Str service, int status, Str body, Buf* out);
size_t translate_cut(Str text, size_t most);

typedef enum { TR_IDLE, TR_ON, TR_LIMITED } TrState;

extern bool (*translate_ask)(Win* w, const char* heading, Str msg);

bool translate_can(const Tab* t);
bool translate_shown(const Tab* t);
TrState translate_state(const Tab* t);
void translate_start(Win* w);
void translate_original(Win* w);
f64 translate_pump(f64 now);
void translate_end(void);

#endif
