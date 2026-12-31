#ifndef WEB_AV_H
#define WEB_AV_H
#include "forms.h"
#include "fetch.h"
#include "media.h"
#include "cssom.h"

enum { NET_EMPTY, NET_IDLE, NET_LOADING, NET_NO_SOURCE };

enum { HAVE_NOTHING, HAVE_METADATA, HAVE_CURRENT, HAVE_FUTURE, HAVE_ENOUGH };

enum { ERR_ABORTED = 1, ERR_NETWORK, ERR_DECODE, ERR_SOURCE };

typedef struct AvLink {
    int refs, queued;
    WebInbox* in;
    struct Media* m;
} AvLink;

AvLink* av_link(Web* w, struct Media* m);
void av_link_unref(void* link);
void av_link_news(void* link);

typedef struct FrameCall {
    u32 id;
    JSValue fn;
} FrameCall;

typedef struct AvHls AvHls;
typedef struct AvSource AvSource;

typedef struct Media {
    WebState s;
    WebOp op;
    bool held;
    Web* w;
    JSValue el;
    struct Media *next, **spot;
    AvLink* link;

    u32 load_id;
    u8 network, ready;
    bool paused, muted, pitch, picking, seeking, ended, waiting, autoplaying, loaded, started;
    bool was_in, locked, sounds, pictures, cross, full, seen, delayed, user;
    struct LivePlayer* live;
    f64 live_from;
    f64 volume, rate, def_rate, start, duration;
    f64 told, progress, last_play, ended_at;
    JSValue error, src_object, plays, source, pip, cand;
    Str src;
    MediaSpans played;
    f64 play_from;
    f64 stopped;

    MediaPlayer* p;
    MediaTap* tap;
    MediaFrame* frame;
    int w_now, h_now, painted;
    u32 tick;
    VEC(FrameCall) calls;
    u32 call_id, presented;

    MediaFile* file;
    MediaDemuxer* demux;
    NetRequest* req;
    u64 at, size, unread;
    Str home;
    int tries;
    bool far, whole, bad_part;
    bool unsaid, unreached;
    AvHls* hls;
} Media;

#define MEDIA av_of(w->w, ELEM)

Media* av_peek(Element* e);
Media* av_of(Web* w, Element* e);
Element* av_el(const Media* m);
int av_captions(Web* w, Element* e, bool flip);
void av_soon(Media* m, const char* type);
void av_tell(Web* w, JSValue target, void* type);
void av_poke(Media* m, f64 ms);
void av_fail(Media* m, int code, const char* msg);
void av_no_source(Media* m);
void av_metadata(Media* m, MediaFeed feed, f64 duration, bool pictures, bool sounds, int w, int h);
void av_duration(Media* m, f64 duration);
void av_update(Media* m);
f64 av_time(Media* m);
void av_hold(Media* m);
JSValue av_ranges(Web* w, const MediaSpans* s);
bool av_lost(const Media* m);
void av_play(Media* m);
void av_pause(Media* m);
void av_start(Media* m);
void av_volume(Media* m, f64 v, bool muted);
void av_rate(Media* m, f64 v);
void av_seek(Media* m, f64 t);
bool av_may_sound(const Media* m);
void av_show(Media* m);
void av_size(Media* m, int w, int h);

void av_open(Media* m, Str url);
void av_close(Media* m);
void av_blank(Media* m);
void av_steer(Media* m);
void av_file_spans(Media* m, MediaSpans* out);
bool av_wants_more(const Media* m);

bool av_source_is(Web* w, Str url);
void av_source_attach(Media* m, Str url, JSValue object);
void av_source_detach(Media* m);
void av_source_spans(Media* m, MediaSpans* out);
void av_source_seekable(Media* m, MediaSpans* out);
void av_source_url(WCall* w, JSValue source, Str url);
void av_source_revoke(Str url);
void av_source_shutdown(const Web* w);

AvHls* av_hls_new(Media* m, Str url, Str text);
void av_hls_free(AvHls* h);
void av_hls_steer(AvHls* h);
void av_hls_spans(AvHls* h, MediaSpans* out);
void av_hls_seekable(AvHls* h, MediaSpans* out);

bool av_live_open(Media* m);
bool av_live_quiet(const Media* m);
void av_live_close(Media* m);
void av_live_steer(Media* m);
void av_live_update(Media* m);
void av_frame(Media* m, MediaFrame* f);
void av_ready(Media* m, int state);
void av_live_changed(Web* w, JSValue stream);

void av_pip_frame(Media* m);
void av_pip_leave(Media* m);
void av_changed(Media* m);
bool av_pip_allowed(Media* m);
void av_tracks_tick(Web* w, Element* e, f64 t);
#endif
