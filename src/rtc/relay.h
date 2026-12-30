#ifndef RTC_RELAY_H
#define RTC_RELAY_H
#include "internal.h"
#include "ipc.h"

typedef enum {
    RELAY_ROUTE,
    RELAY_LOOKUP,
    RELAY_UDP,
    RELAY_TCP,
    RELAY_NAME,
    RELAY_TRUST,
    RELAY_OPEN,
    RELAY_ASKS
} RelayWhat;

typedef struct RelayAsk {
    u32 what, family;
    Str a, b;
    Str text, chain;
} RelayAsk;

typedef struct RelayAnswer {
    bool ok;
    Str addrs;
    IpcShared fd;
} RelayAnswer;

enum {
    RELAY_MSG_ASK,
    RELAY_MSG_ANSWER,
    RELAY_MSG_COUNT,
    RELAY_PACKET = 9000,
    RELAY_ADDRS  = 4,
    RELAY_CHAIN  = 256 << 10
};

typedef struct RelayFrame {
    RtcAddr peer;
    f64 at;
} RelayFrame;

extern const IpcProtocol rtc_relay_protocol;

typedef struct RtcElsewhere {
    RtcShut (*blocked)(void);
    int (*lookup)(const char* host, int family, RtcAddr* out, int max);
    bool (*route)(const RtcAddr* to, RtcAddr* own);
    int (*udp_new)(RtcAddr* own);
    bool (*udp_send)(int fd, const RtcAddr* to, Str packet);
    ptrdiff_t (*udp_get)(int fd, char* b, size_t cap, RtcAddr* from, f64* ago);
    int (*tcp_new)(const RtcAddr* own, const RtcAddr* server);
    ptrdiff_t (*tcp_send)(int fd, const char* b, size_t n);
    ptrdiff_t (*tcp_get)(int fd, char* b, size_t n);
    RtcNames* (*name_new)(const RtcAddr* a, Str name, void (*done)(void* ud, Str name, bool ok),
                          void* ud);
    int (*name_fd)(const RtcNames* n);
    bool (*name_run)(RtcNames* n);
    void (*name_free)(RtcNames* n);
} RtcElsewhere;

extern const RtcElsewhere* rtc_else;
#endif
