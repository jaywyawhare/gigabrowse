#ifndef SANDBOX_H
#define SANDBOX_H
#include "ipc.h"

typedef struct Image Image;
typedef struct NetResponse NetResponse;
typedef struct PhoneMsg PhoneMsg;

typedef enum SbKind {
    SB_DECODER,
    SB_RENDERER,
    SB_RENDERER_JIT,
    SB_NETWORK,
    SB_MEDIA,
    SB_PDF,
    SB_VIDEO,
    SB_GPU,
    SB_PHONE,
    SB_PAC,
    SB_WEBGPU,
    SB_KINDS
} SbKind;

extern const char* const sandbox_kind_names[SB_KINDS];

typedef enum SbLayer {
    SB_LAYER_PROFILE       = 1 << 0,
    SB_LAYER_SYSCALLS      = 1 << 1,
    SB_LAYER_NO_NEW_CODE   = 1 << 2,
    SB_LAYER_NAMESPACES    = 1 << 3,
    SB_LAYER_LANDLOCK      = 1 << 4,
    SB_LAYER_NO_PRIVILEGES = 1 << 5,
    SB_LAYER_APPCONTAINER  = 1 << 6,
    SB_LAYER_JOB           = 1 << 7,
    SB_LAYER_MITIGATIONS   = 1 << 8,
    SB_LAYER_NO_FILES      = 1 << 9
} SbLayer;

typedef struct SbProcess SbProcess;

SbProcess* sandbox_start(SbKind kind, Str store);
bool sandbox_ready(SbProcess* p, int timeout_ms);

enum { SANDBOX_START_MS = 60000 };

SbProcess* sandbox_start_ready(SbKind kind);
IpcChannel* sandbox_channel(SbProcess* p);
u32 sandbox_layers(const SbProcess* p);
i64 sandbox_pid(const SbProcess* p);
u64 sandbox_footprint(const SbProcess* p);
bool sandbox_ended(SbProcess* p);
void sandbox_end(SbProcess* p);
void sandbox_set_program(const char* path);
bool sandbox_can_start(SbKind kind);
bool sandbox_can_confine(SbKind kind);
bool sb_sys_self(char* out, size_t cap);

SbProcess* sandbox_take(SbKind kind);
void sandbox_warm(SbKind kind);
void sandbox_cool(void);

typedef struct SbWork {
    SbKind kind;
    const IpcProtocol* protocol;
    void (*run)(IpcChannel* c);
    void (*before)(void);
} SbWork;

int sandbox_child_main(int argc, char** argv, const SbWork* works, int nworks);

typedef struct SbFontAsk {
    Str path;
} SbFontAsk;

typedef struct SbFontGive {
    IpcShared memory;
} SbFontGive;

#define SB_FONT_ASK IPC_MESSAGE(SbFontAsk, IPC_CHILD, IPC_STR(SbFontAsk, path, 2048))
#define SB_FONT_GIVE IPC_MESSAGE(SbFontGive, IPC_BROKER, IPC_MEMORY(SbFontGive, memory, UINT32_MAX))

bool sb_fonts_give(SbProcess* p, const SbFontAsk* q, u32 give_id);
void sb_fonts_install(IpcChannel* c, u32 ask_id, u32 give_id);

extern const IpcProtocol decoder_protocol;
void decoder_run(IpcChannel* c);
Image* decoder_decode(Str data, u64 owner, bool straight);
bool decoder_install(void);
void decoder_forget(void);
void decoder_uninstall(void);

bool network_install(void);
void network_uninstall(void);

extern const IpcProtocol demuxer_protocol;
void demuxer_run(IpcChannel* c);
bool demuxer_install(void);
void demuxer_uninstall(void);

extern const IpcProtocol pdffile_protocol;
void pdffile_run(IpcChannel* c);
void pdffile_before(void);
bool pdffile_install(void);
void pdffile_uninstall(void);

typedef struct PhoneBox PhoneBox;
extern const IpcProtocol phones_protocol;
void phones_run(IpcChannel* c);
bool phones_install(void);
PhoneBox* phonebox_open(void (*tell)(void* ud, const PhoneMsg* m), void* ud);
void phonebox_do(PhoneBox* b, const PhoneMsg* m);
bool phonebox_look(PhoneBox* b);
IpcHandle phonebox_waits(const PhoneBox* b);
size_t phonebox_unsent(const PhoneBox* b);
void phonebox_close(PhoneBox* b);

extern const IpcProtocol pac_protocol;
void pac_run(IpcChannel* c);
void pac_before(void);
bool pac_install(void);
const struct NetScripts* pac_scripts(void);

typedef struct SbVideo SbVideo;
SbVideo* decoder_video_open(int codec);
void decoder_video_close(SbVideo* v);
bool decoder_video_next(SbVideo* v, Str packet, bool show, Image** out);

typedef enum RendererMessage {
    RM_FETCH,
    RM_COOKIES_GET,
    RM_COOKIES_SET,
    RM_STORE_GET,
    RM_STORE_SET,
    RM_NAVIGATE,
    RM_DOWNLOAD,
    RM_POST_MESSAGE,
    RM_CLIPBOARD_WRITE,
    RM_FRAME,
    RM_TITLE,
    RM_ANSWER,
    RM_COUNT
} RendererMessage;

typedef struct RmFetch {
    Str url, origin, method;
    Str headers;
    Str dest, integrity;
    u32 mode, cred, redirect, cache;
    Str body;
} RmFetch;

typedef struct RmUrl {
    Str url;
} RmUrl;

typedef struct RmCookie {
    Str url, line;
} RmCookie;

typedef struct RmStore {
    Str origin, key, value;
} RmStore;

typedef struct RmDownload {
    Str url, name;
} RmDownload;

typedef struct RmPostMessage {
    u64 to;
    Str origin, to_origin, data;
} RmPostMessage;

typedef struct RmText {
    Str text;
} RmText;

typedef struct RmFrame {
    u32 slot, w, h, x, y, dw, dh;
} RmFrame;

typedef struct RmAnswer {
    bool ok;
    u32 status;
    Str data;
    IpcShared large;
} RmAnswer;

extern const IpcProtocol renderer_protocol;

typedef struct SbIdentity {
    Str site, top_site;
    bool user_acted;
} SbIdentity;

typedef enum SbVerdict { SB_ALLOW, SB_REFUSE, SB_END } SbVerdict;

SbVerdict broker_check(const SbIdentity* who, const IpcIncoming* asked);
bool broker_response_allowed(const SbIdentity* who, const NetResponse* r, Str first_bytes);
bool sandbox_site(Str url, Buf* out);

typedef struct SbTable SbTable;
SbTable* sandbox_table_new(void);
void sandbox_table_free(SbTable* t);
SbProcess* sandbox_table_get(SbTable* t, Str site, Str top_site, u64 group, bool jit);
SbIdentity* sandbox_table_identity(SbTable* t, const SbProcess* p);
void sandbox_table_drop(SbTable* t, SbProcess* p);
#endif
