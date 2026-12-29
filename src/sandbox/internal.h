#ifndef SANDBOX_INTERNAL_H
#define SANDBOX_INTERNAL_H
#include "sandbox.h"

typedef struct SbEnter {
    u32 kind;
    Str policy;
    Str store;
} SbEnter;

typedef struct SbEntered {
    u32 layers;
} SbEntered;

enum { SB_MSG_ENTER, SB_MSG_ENTERED };

extern const IpcProtocol sandbox_control_protocol;

struct SbProcess {
    SbKind kind;
    IpcChannel* channel;
    i64 pid;
    IpcHandle process, job;
    u32 layers;
    bool ready, ended;
    void* appcontainer_sid;
    char appcontainer_name[80];
};

typedef struct SbLimits {
    u64 memory;
    u32 cpu_seconds;
    u32 open_handles;
} SbLimits;

extern const SbLimits sandbox_limits[SB_KINDS];

bool sb_sys_start(SbProcess* p, const char* program, IpcHandle child_end);
void sb_sys_program(const char* base, const char* suffix, char* out, size_t cap);
void sb_sys_kept(const char* base, char* path, size_t cap);
void sb_sys_again(size_t which, int file, char* path, size_t cap);
bool sb_sys_policy(SbKind kind, Str store, Buf* out);
bool sb_sys_enter(const SbEnter* e, u32* layers);
u32 sb_sys_required(SbKind kind);
u64 sb_sys_settings(void);
extern const bool sb_sys_may_fail;
extern const bool sb_sys_finds_less;
void sb_sys_end(SbProcess* p);
bool sb_sys_ended(SbProcess* p);
u64 sb_sys_footprint(const SbProcess* p);
IpcHandle sb_sys_child_end(const char* argument);
#endif
