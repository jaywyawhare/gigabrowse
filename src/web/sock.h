#ifndef WEB_SOCK_H
#define WEB_SOCK_H
#include "sw.h"

typedef struct Sock Sock;

Sock* sock_open(Web* w, const CspWorker* who, Str url, const Str* protos, int n, Str origin,
                const WsCallbacks* cb, bool transport, bool barred);
void sock_send(Sock* s, Str data, bool bin);
void sock_free(Sock* s);
#endif
