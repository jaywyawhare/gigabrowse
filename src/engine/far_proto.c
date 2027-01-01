#include "far.h"

#define BITS(T, m) IPC_NUM(T, m, UINT32_MAX)
#define URL(T, m) IPC_STR(T, m, 128 << 10)
#define BLOCK(T, m) IPC_BLOB(T, m, FAR_BLOCK_MAX)

enum { FLUSH_MS = 10000 };

static const IpcMessage messages[] = {
    [FM_HELLO] = IPC_MESSAGE(FmHello, IPC_BROKER, IPC_STR(FmHello, secret, 256), URL(FmHello, push),
                             IPC_NUM(FmHello, webgpu, 1), IPC_NUM(FmHello, driven, 1),
                             IPC_NUM(FmHello, mask, UINT64_MAX)),
    [FM_FORGET] = IPC_MESSAGE(FmForget, IPC_BROKER, IPC_STR(FmForget, site, 256)),
    [FM_CLOSE]  = IPC_MESSAGE(FmNothing, IPC_BROKER, IPC_NUM(FmNothing, unused, 1)),
    [FM_SHEET]  = IPC_MESSAGE(FmSheet, IPC_BROKER, IPC_NUM(FmSheet, which, FAR_SHEETS - 1),
                              BLOCK(FmSheet, css)),
    [FM_OPENED] =
        IPC_MESSAGE(FmOpened, IPC_CHILD, BITS(FmOpened, number), IPC_STR(FmOpened, target, 4096)),
    [FM_ICON] = IPC_MESSAGE(FmIcon, IPC_CHILD, IPC_NUM(FmIcon, w, 1024), IPC_NUM(FmIcon, h, 1024),
                            BLOCK(FmIcon, pixels)),
    [FM_START] =
        IPC_MESSAGE(FmStart, IPC_BROKER, URL(FmStart, url), URL(FmStart, referrer),
                    BITS(FmStart, doc), IPC_NUM(FmStart, how, HIST_RELOAD), BITS(FmStart, sandbox),
                    BITS(FmStart, x), BITS(FmStart, y), IPC_NUM(FmStart, discreet, 1),
                    IPC_NUM(FmStart, anew, 1), IPC_STR(FmStart, name, 4096), BLOCK(FmStart, forms),
                    IPC_NUM(FmStart, mask, UINT64_MAX), IPC_NUM(FmStart, services, UINT64_MAX)),
    [FM_SW_GO] = IPC_MESSAGE(FmSwGo, IPC_BROKER, IPC_NUM(FmSwGo, id, UINT64_MAX), URL(FmSwGo, url),
                             IPC_STR(FmSwGo, method, 256), URL(FmSwGo, referrer),
                             IPC_STR(FmSwGo, policy, 256), IPC_STR(FmSwGo, client, 64),
                             IPC_STR(FmSwGo, origin, 4096), IPC_BLOB(FmSwGo, headers, 64 << 10),
                             IPC_NUM(FmSwGo, how, 2), BLOCK(FmSwGo, body)),
    [FM_SW_LEFT]    = IPC_MESSAGE(FmId, IPC_BROKER, IPC_NUM(FmId, id, UINT64_MAX)),
    [FM_SW_PUSH]    = IPC_MESSAGE(FmSwPush, IPC_BROKER, URL(FmSwPush, key), URL(FmSwPush, scope),
                                  IPC_BLOB(FmSwPush, data, 64 << 10), IPC_NUM(FmSwPush, has, 1)),
    [FM_SW_PERMITS] = IPC_MESSAGE(FmNothing, IPC_BROKER, IPC_NUM(FmNothing, unused, 1)),
    [FM_SW_MORE]    = IPC_MESSAGE(FmNothing, IPC_BROKER, IPC_NUM(FmNothing, unused, 1)),
    [FM_SW_NOTICED] = IPC_MESSAGE(FmSwNoticed, IPC_BROKER, BITS(FmSwNoticed, id),
                                  IPC_NUM(FmSwNoticed, event, 255)),
    [FM_SW_SAYS]    = IPC_MESSAGE(FmSwSays, IPC_CHILD, IPC_NUM(FmSwSays, id, UINT64_MAX),
                                  IPC_NUM(FmSwSays, what, FAR_SW_SAYS - 1), BLOCK(FmSwSays, bytes)),
    [FM_HISTORY]    = IPC_MESSAGE(FmHistory, IPC_BROKER, IPC_NUM(FmHistory, at, 10000)),
    [FM_VIEW]       = IPC_MESSAGE(
        FmView, IPC_BROKER, IPC_NUM(FmView, w, 32767), IPC_NUM(FmView, h, 32767),
        BITS(FmView, dpr), BITS(FmView, zoom), BITS(FmView, text), IPC_NUM(FmView, darken, 1),
        IPC_NUM(FmView, dark, 1), IPC_NUM(FmView, shown, 1), IPC_NUM(FmView, focused, 1),
        IPC_NUM(FmView, less_motion, 1), IPC_NUM(FmView, more_contrast, 1),
        IPC_NUM(FmView, sparing, 1), IPC_NUM(FmView, paced, 1),
        IPC_STR(FmView, locale, sizeof picker_habits.locale - 1), IPC_STR(FmView, language, 8)),
    [FM_SURFACE] =
        IPC_MESSAGE(FmSurface, IPC_BROKER, IPC_NUM(FmSurface, w, 32767),
                    IPC_NUM(FmSurface, h, 32767), IPC_MEMORY(FmSurface, pixels, SCENE_MOST)),
    [FM_MEDIA] =
        IPC_MESSAGE(FmMedia, IPC_BROKER, BITS(FmMedia, codecs), IPC_MEMORY(FmMedia, channel, 1)),
    [FM_CACHES] =
        IPC_MESSAGE(FmMedia, IPC_BROKER, BITS(FmMedia, codecs), IPC_MEMORY(FmMedia, channel, 1)),
    [FM_PAINTED] = IPC_MESSAGE(FmNothing, IPC_BROKER, IPC_NUM(FmNothing, unused, 1)),
    [FM_MOUSE] =
        IPC_MESSAGE(FmMouse, IPC_BROKER, IPC_NUM(FmMouse, what, FAR_MOUSE_COUNT - 1),
                    BITS(FmMouse, number), BITS(FmMouse, x), BITS(FmMouse, y), BITS(FmMouse, dx),
                    BITS(FmMouse, dy), BITS(FmMouse, wheel_x), BITS(FmMouse, wheel_y),
                    BITS(FmMouse, screen_x), BITS(FmMouse, screen_y), IPC_NUM(FmMouse, button, 32),
                    BITS(FmMouse, buttons), BITS(FmMouse, detail), IPC_NUM(FmMouse, mods, 63)),
    [FM_KEY]  = IPC_MESSAGE(FmKey, IPC_BROKER, IPC_STR(FmKey, key, 256), IPC_STR(FmKey, code, 256),
                            IPC_NUM(FmKey, keycode, 65535), IPC_NUM(FmKey, mods, 63),
                            IPC_NUM(FmKey, down, 1)),
    [FM_TEXT] = IPC_MESSAGE(FmText, IPC_BROKER, IPC_BLOB(FmText, text, FAR_BLOCK_MAX),
                            IPC_NUM(FmText, composing, 1)),
    [FM_CALL] =
        IPC_MESSAGE(FmCall, IPC_BROKER, BITS(FmCall, number), IPC_NUM(FmCall, what, FAR_CALLS - 1),
                    BITS(FmCall, a), BITS(FmCall, b), BITS(FmCall, c), BLOCK(FmCall, text)),
    [FM_HEAD] =
        IPC_MESSAGE(FmBlock, IPC_BROKER, IPC_NUM(FmBlock, id, UINT64_MAX), BLOCK(FmBlock, bytes)),
    [FM_DATA] =
        IPC_MESSAGE(FmBlock, IPC_BROKER, IPC_NUM(FmBlock, id, UINT64_MAX), BLOCK(FmBlock, bytes)),
    [FM_SENT] = IPC_MESSAGE(FmSent, IPC_BROKER, IPC_NUM(FmSent, id, UINT64_MAX),
                            IPC_NUM(FmSent, sent, UINT64_MAX), IPC_NUM(FmSent, total, UINT64_MAX)),
    [FM_DONE] =
        IPC_MESSAGE(FmBlock, IPC_BROKER, IPC_NUM(FmBlock, id, UINT64_MAX), BLOCK(FmBlock, bytes)),
    [FM_ANSWER] =
        IPC_MESSAGE(FmAnswer, IPC_BROKER, IPC_NUM(FmAnswer, ok, 1), BLOCK(FmAnswer, text)),
    [FM_STAND_IN] =
        IPC_MESSAGE(FmStandIn, IPC_BROKER, URL(FmStandIn, url), IPC_STR(FmStandIn, name, 256)),
    [FM_FETCH] =
        IPC_MESSAGE(FmFetch, IPC_CHILD, IPC_NUM(FmFetch, id, UINT64_MAX), URL(FmFetch, url),
                    URL(FmFetch, origin), IPC_STR(FmFetch, method, 256), URL(FmFetch, referrer),
                    IPC_STR(FmFetch, policy, 256), IPC_STR(FmFetch, integrity, 4096),
                    IPC_STR(FmFetch, dest, 64), IPC_NUM(FmFetch, mode, MODE_SAME_ORIGIN),
                    IPC_NUM(FmFetch, cred, CRED_INCLUDE), IPC_NUM(FmFetch, redirect, REDIR_WEB),
                    IPC_NUM(FmFetch, cache, CACHE_ONLY), IPC_NUM(FmFetch, priority, 2000),
                    IPC_NUM(FmFetch, flags, 255), BITS(FmFetch, frame), URL(FmFetch, top),
                    IPC_BLOB(FmFetch, about, 64 << 10), BITS(FmFetch, by),
                    IPC_BLOB(FmFetch, headers, 64 << 10), BLOCK(FmFetch, body)),
    [FM_SOCKET]      = IPC_MESSAGE(FmSocket, IPC_CHILD, IPC_NUM(FmSocket, id, UINT64_MAX),
                                   IPC_NUM(FmSocket, what, NET_SOCKET_FREE),
                                   IPC_NUM(FmSocket, code, 65535), IPC_NUM(FmSocket, binary, 1),
                                   IPC_NUM(FmSocket, transport, 1), IPC_NUM(FmSocket, barred, 1),
                                   URL(FmSocket, url), URL(FmSocket, origin), URL(FmSocket, top),
                                   IPC_BLOB(FmSocket, protocols, 16 << 10), BLOCK(FmSocket, data)),
    [FM_SOCKET_NEWS] = IPC_MESSAGE(
        FmSocketNews, IPC_BROKER, IPC_NUM(FmSocketNews, id, UINT64_MAX),
        IPC_NUM(FmSocketNews, n, UINT64_MAX), IPC_NUM(FmSocketNews, what, NET_SOCKET_SENT),
        IPC_NUM(FmSocketNews, code, 65535), IPC_NUM(FmSocketNews, flag, 1),
        IPC_BLOB(FmSocketNews, extensions, 4096), BLOCK(FmSocketNews, data)),
    [FM_CANCEL] = IPC_MESSAGE(FmId, IPC_CHILD, IPC_NUM(FmId, id, UINT64_MAX)),
    [FM_READ]   = IPC_MESSAGE(FmRead, IPC_CHILD, IPC_NUM(FmRead, id, UINT64_MAX),
                              IPC_NUM(FmRead, n, 1ull << 40), IPC_NUM(FmRead, less, 1)),
    [FM_ASK]    = IPC_MESSAGE(FmAsk, IPC_CHILD, IPC_NUM(FmAsk, what, FAR_ASKS - 1), BITS(FmAsk, n),
                              BITS(FmAsk, doc), URL(FmAsk, a), URL(FmAsk, top), BLOCK(FmAsk, b)),
    [FM_TELL]   = IPC_MESSAGE(FmAsk, IPC_CHILD, IPC_NUM(FmAsk, what, FAR_TELLS - 1), BITS(FmAsk, n),
                              BITS(FmAsk, doc), URL(FmAsk, a), URL(FmAsk, top), BLOCK(FmAsk, b)),
    [FM_GO]     = IPC_MESSAGE(
        FmGo, IPC_CHILD, URL(FmGo, url), IPC_STR(FmGo, method, 256), IPC_STR(FmGo, type, 1024),
        URL(FmGo, referrer), IPC_STR(FmGo, policy, 256), IPC_NUM(FmGo, how, HIST_RELOAD),
        IPC_NUM(FmGo, steps, 2000), IPC_NUM(FmGo, anew, 1), BITS(FmGo, doc), BITS(FmGo, sandbox),
        BITS(FmGo, number), IPC_NUM(FmGo, by_user, 1), IPC_NUM(FmGo, held, 1), BITS(FmGo, serial),
        BITS(FmGo, tie), BLOCK(FmGo, body)),
    [FM_ENTRY] = IPC_MESSAGE(FmEntry, IPC_CHILD, URL(FmEntry, url), IPC_NUM(FmEntry, at, 10000),
                             BITS(FmEntry, doc)),
    [FM_FRAME] = IPC_MESSAGE(FmNothing, IPC_CHILD, IPC_NUM(FmNothing, unused, 1)),
    [FM_STATE] = IPC_MESSAGE(
        FmState, IPC_CHILD, IPC_NUM(FmState, loading, 1), IPC_NUM(FmState, typed, 1),
        IPC_NUM(FmState, dark, 1), IPC_NUM(FmState, fullscreen, 1), IPC_NUM(FmState, writes, 1),
        IPC_NUM(FmState, chosen, 1), IPC_NUM(FmState, code, 1),
        IPC_NUM(FmState, types, PAGE_TYPES_PASSWORD), IPC_NUM(FmState, progress, 1000),
        IPC_NUM(FmState, cursor, 255), BITS(FmState, doc), BITS(FmState, x), BITS(FmState, y),
        BITS(FmState, w), BITS(FmState, h)),
    [FM_RESULT]    = IPC_MESSAGE(FmResult, IPC_CHILD, BITS(FmResult, number), BITS(FmResult, a),
                                 BITS(FmResult, b), BLOCK(FmResult, text)),
    [FM_CONTEXT]   = IPC_MESSAGE(FmContext, IPC_CHILD, BITS(FmContext, x), BITS(FmContext, y),
                                 IPC_NUM(FmContext, editable, 1), IPC_NUM(FmContext, misspelled, 1),
                                 IPC_NUM(FmContext, table, 1), URL(FmContext, link),
                                 URL(FmContext, image), IPC_STR(FmContext, selection, 64 << 10)),
    [FM_PART]      = IPC_MESSAGE(FmBlock, IPC_BROKER | IPC_CHILD, IPC_NUM(FmBlock, id, 0),
                                 BLOCK(FmBlock, bytes)),
    [FM_FONT_ASK]  = SB_FONT_ASK,
    [FM_FONT_GIVE] = SB_FONT_GIVE,
};

const IpcProtocol renderer_page_protocol = {"page", messages, FM_COUNT};

/**
 * Send all but the last piece of a long block.
 * @param c (IpcChannel*)
 * @param bytes (Str)
 * @return (Str) what goes with the message itself
 */
Str far_send_parts(IpcChannel* c, Str bytes) {
    while (bytes.n > FAR_BLOCK_MAX) {
        if (ipc_unsent(c) > IPC_QUEUE_MAX / 2)
            ipc_flush(c, FLUSH_MS);
        if (!ipc_send(c, FM_PART, 0, &(FmBlock){.bytes = str_sub(bytes, 0, FAR_BLOCK_MAX)}))
            return S("");
        bytes = str_sub(bytes, FAR_BLOCK_MAX, bytes.n);
    }
    return bytes;
}
