#include "window_priv.h"
#include <math.h>

#define SHORTEST 5
#define SKIP_S 10

static struct {
    const Tab* tab;
    NowPlaying n;
    u64 names;
    f64 at;
} told;

/**
 * Tell whether the system may know what a tab plays, and whether it is worth telling.
 * @param t (const Tab*)
 * @param in (AvInfo*) what it plays
 * @return (bool)
 */
static bool tellable(const Tab* t, AvInfo* in) {
    if (!t->playing || !t->page || !t->win || t->win->owner->prof.incognito || tab_shut(t) ||
        !playing_in(t, in))
        return false;
    if (in->live && !in->title.n && in->time <= 0)
        return false;
    return in->audio && !(in->duration < SHORTEST);
}

/**
 * Return the tab that the system is told about: what plays, and of several what began last; else
 * what was told before, so that a key can let it go on.
 * @param in (AvInfo*)
 * @return (Tab*) or NULL
 */
static Tab* chosen(AvInfo* in) {
    Tab* best = NULL;
    AvInfo one;
    EACH_TAB(t) {
        if ((t->playing != 2 && t != told.tab) || !tellable(t, &one))
            continue;
        const bool better = !best || t->playing > best->playing ||
                            (t->playing == best->playing && t->play_t > best->play_t);
        if (better) {
            best = t;
            *in  = one;
        }
    }
    return best;
}

/**
 * Say what the system is told now.
 * @param out (NowPlaying*)
 * @return (bool) false: nothing plays that it may know of
 */
bool playing_now(NowPlaying* out) {
    AvInfo in;
    const Tab* t = chosen(&in);
    if (!t)
        return false;
    *out = (NowPlaying){.title    = in.title.n ? in.title : str_c(t->title),
                        .artist   = in.title.n ? in.artist : url_host_of(str_c(t->url)),
                        .album    = in.album,
                        .time     = in.time,
                        .duration = in.duration,
                        .rate     = in.rate,
                        .volume   = in.volume,
                        .playing  = !in.paused,
                        .live     = in.live,
                        .loop     = in.loop,
                        .muted    = in.muted,
                        .next     = in.next,
                        .previous = in.previous};
    return true;
}

/**
 * Tell the system when something has changed that it cannot know: it counts the seconds itself.
 * @return (void)
 */
void playing_report(void) {
    NowPlaying n;
    AvInfo in;
    const Tab* t = chosen(&in);
    if (!t || !playing_now(&n)) {
        if (told.tab)
            plat_playing(NULL);
        told.tab = NULL;
        return;
    }
    const u64 names   = str_hash(n.title) * 3 + str_hash(n.artist) * 5 + str_hash(n.album);
    const f64 now     = now_ms();
    const f64 expects = told.n.time + (told.n.playing ? (now - told.at) / 1000 * told.n.rate : 0);
    if (told.tab == t && told.names == names && told.n.playing == n.playing &&
        told.n.rate == n.rate && told.n.volume == n.volume && told.n.muted == n.muted &&
        told.n.loop == n.loop && told.n.next == n.next && told.n.previous == n.previous &&
        told.n.live == n.live && (told.n.duration == n.duration) && fabs(expects - n.time) < 1.5)
        return;
    told.tab     = t;
    told.names   = names;
    told.at      = now;
    told.n       = n;
    told.n.title = told.n.artist = told.n.album = (Str){0};
    plat_playing(&n);
}

/**
 * Return the tab that the system was told about last.
 * @return (const Tab*) only to be compared; NULL: it shows nothing
 */
const Tab* playing_told(void) { return told.tab; }

/**
 * The page of a tab goes away: nothing of it is shown any more.
 * @param t (const Tab*)
 * @return (void)
 */
void playing_gone(const Tab* t) {
    if (told.tab == t)
        playing_report();
}

/**
 * Do what a media key or a button of the system's display asks for.
 * @param what (AvDo)
 * @param v (f64)
 * @return (void)
 */
void playing_command(AvDo what, f64 v) {
    AvInfo in;
    Tab* t = chosen(&in);
    if (t)
        player_do(t, NULL, (AvDo)(what | AV_BY_KEY), v);
}

/**
 * A media key was pressed, or a button of the system's display.
 * @param k (PlayKey)
 * @param v (f64) seconds: where to, or how far; 0 for a step of the usual length
 * @return (void)
 */
void playing_key(PlayKey k, f64 v) {
    static const AvDo does[KEY_OF__N] = {AV_PLAY,     AV_PAUSE, AV_TOGGLE, AV_STOP, AV_NEXT,
                                         AV_PREVIOUS, AV_SKIP,  AV_SKIP,   AV_SEEK};
    if (k == KEY_OF_FORWARD || k == KEY_OF_BACKWARD)
        v = (k == KEY_OF_BACKWARD ? -1 : 1) * (v > 0 ? v : SKIP_S);
    playing_command(does[k], v);
}

/**
 * Tell whether the system is to offer a key: a step by seconds takes the place of a title that is
 * not there.
 * @param k (PlayKey)
 * @param n (const NowPlaying*)
 * @return (bool)
 */
bool playing_key_on(PlayKey k, const NowPlaying* n) {
    const bool ends = isfinite(n->duration) && n->duration > 0;
    switch (k) {
    case KEY_OF_NEXT:
        return n->next;
    case KEY_OF_PREVIOUS:
        return n->previous;
    case KEY_OF_FORWARD:
        return ends && !n->next;
    case KEY_OF_BACKWARD:
        return ends && !n->previous;
    case KEY_OF_SEEK:
        return ends;
    default:
        return true;
    }
}
