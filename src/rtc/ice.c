#include "internal.h"
#include "net.h"
#include <math.h>
#include <openssl/rand.h>

enum { MAX_PEERS = 64, MAX_TRIES = 8, KEEP_TRIES = 4, NAME = 4, PASSWORD = 24 };

#define PACE_MS 20.
#define WAIT_MS 200.
#define KEEP_MS 2500.
#define DOUBT_MS 6000.
#define GIVE_UP_MS 30000.
#define SEARCH_MS 15000.
#define SETTLE_MS 300.

typedef enum { PAIR_WAITING, PAIR_ASKED, PAIR_GOOD, PAIR_FAILED } PairState;

typedef struct Own {
    bool on;
    RtcAddr addr;
    u32 priority;
} Own;

typedef struct Peer {
    RtcAddr addr;
    u32 priority;
} Peer;

typedef struct Pair {
    int via, peer;
    u64 priority;
    PairState state;
    bool ahead;
    bool use;
    bool wanted;
    bool chosen;
    bool open;
    int tries;
    f64 due, asked;
    u8 id[12];
} Pair;

struct Ice {
    IceHost h;
    char name[NAME + 1], password[PASSWORD + 1];
    char peer_name[257], peer_password[257];
    bool lead, lite, no_more;
    u64 tie;
    Own own[ICE_VIAS];
    VEC(Peer) peers;
    VEC(Pair) pairs;
    int route;
    bool old;
    int old_via;
    RtcAddr old_peer;
    char old_name[NAME + 1], old_password[PASSWORD + 1];
    f64 next, begun, first_good, heard;
    f64 rtt;
    bool failed;
    u8 shut, waiting, wanted;
};

/**
 * Write a random word of letters and digits.
 * @param out (char*)
 * @param n (int) letters, then a zero
 * @return (void)
 */
static void word(char* out, int n) {
    static const char letters[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    RAND_bytes((u8*)out, n);
    for (int i = 0; i < n; i++)
        out[i] = letters[(u8)out[i] & 63];
    out[n] = 0;
}

/**
 * Make an agent.
 * @param h (const IceHost*) copied
 * @return (Ice*)
 */
Ice* ice_new(const IceHost* h) {
    Ice* c   = xcalloc(1, sizeof *c);
    c->h     = *h;
    c->route = -1;
    c->tie   = (u64)rtc_random() << 32 | rtc_random();
    word(c->name, NAME);
    word(c->password, PASSWORD);
    return c;
}

/**
 * Free an agent.
 * @param c (Ice*) NULL is allowed
 * @return (void)
 */
void ice_free(Ice* c) {
    if (!c)
        return;
    vec_free(&c->peers);
    vec_free(&c->pairs);
    free(c);
}

/**
 * Begin anew with another name; what is in use stays so until something else is found.
 * @param c (Ice*)
 * @return (void)
 */
void ice_restart(Ice* c) {
    if (!c->old) {
        memcpy(c->old_name, c->name, sizeof c->name);
        memcpy(c->old_password, c->password, sizeof c->password);
    }
    c->old = ice_route(c, &c->old_via, &c->old_peer);
    word(c->name, NAME);
    word(c->password, PASSWORD);
    c->peer_name[0] = c->peer_password[0] = 0;
    c->peers.n = c->pairs.n = 0;
    c->wanted               = 0;
    c->route                = -1;
    c->begun = c->first_good = 0;
    c->failed = c->no_more = false;
}

/**
 * Return our name.
 * @param c (const Ice*)
 * @return (Str) borrowed
 */
Str ice_name(const Ice* c) { return str_c(c->name); }

/**
 * Return our password.
 * @param c (const Ice*)
 * @return (Str) borrowed
 */
Str ice_password(const Ice* c) { return str_c(c->password); }

/**
 * Compute the priority of a pair; both ends get the same.
 * @param c (const Ice*)
 * @param p (const Pair*)
 * @return (u64)
 */
static u64 pair_priority(const Ice* c, const Pair* p) {
    const u64 own = c->own[p->via].priority, peer = c->peers.p[p->peer].priority,
              g = c->lead ? own : peer, d = c->lead ? peer : own;
    return (MIN(g, d) << 32) + 2 * MAX(g, d) + (g > d);
}

/**
 * Say who decides which way is taken.
 * @param c (Ice*)
 * @param controlling (bool) we do
 * @return (void)
 */
void ice_lead(Ice* c, bool controlling) {
    c->lead = controlling;
    for (size_t i = 0; i < c->pairs.n; i++)
        c->pairs.p[i].priority = pair_priority(c, &c->pairs.p[i]);
}

/**
 * Tell whether an address is one that nothing may be sent to by a way of our own, and note that it
 * was wanted.
 * @param c (Ice*)
 * @param a (const RtcAddr*)
 * @return (bool)
 */
bool ice_barred(Ice* c, const RtcAddr* a) {
    if (!c->shut)
        return false;
    char text[48];
    rtc_addr_text(a, text);
    const u8 near = host_near(str_c(text)) & c->shut;
    c->wanted |= near;
    return near != 0;
}

/**
 * Add a pair when its two ends speak the same version of IP.
 * @param c (Ice*)
 * @param via (int)
 * @param peer (int)
 * @return (void)
 */
static void pair_add(Ice* c, int via, int peer) {
    if (!c->own[via].on || c->own[via].addr.family != c->peers.p[peer].addr.family ||
        (via < ICE_DIRECT && ice_barred(c, &c->peers.p[peer].addr)))
        return;
    Pair p     = {.via = via, .peer = peer};
    p.priority = pair_priority(c, &p);
    vec_push(&c->pairs, p);
    c->failed = false;
}

/**
 * Keep direct ways from addresses of this computer or its network, as far as the page may not
 * reach them.
 * @param c (Ice*)
 * @param shut (u8) NEAR_ bits that nothing is sent to
 * @param waiting (u8) of those, what the user may yet allow: no giving up while one is wanted
 * @return (void)
 */
void ice_shut(Ice* c, u8 shut, u8 waiting) {
    const bool opened = c->shut & ~shut;
    c->shut           = shut;
    c->waiting        = waiting;
    for (int peer = 0; opened && peer < (int)c->peers.n; peer++)
        for (int via = 0; via < ICE_DIRECT; via++) {
            bool had = false;
            for (size_t i = 0; i < c->pairs.n; i++)
                had |= c->pairs.p[i].via == via && c->pairs.p[i].peer == peer;
            if (!had)
                pair_add(c, via, peer);
        }
    if (opened) {
        c->failed = false;
        c->begun  = 0;
    }
}

/**
 * Tell what kinds of addresses were kept from.
 * @param c (const Ice*)
 * @return (u8) NEAR_ bits
 */
u8 ice_wanted(const Ice* c) { return c->wanted; }

/**
 * Tell that a way out can be used now.
 * @param c (Ice*)
 * @param via (int) below ICE_VIAS
 * @param own (const RtcAddr*) its address
 * @param priority (u32)
 * @return (void)
 */
void ice_open(Ice* c, int via, const RtcAddr* own, u32 priority) {
    const bool was = c->own[via].on;
    c->own[via]    = (Own){true, *own, priority};
    for (int i = 0; !was && i < (int)c->peers.n; i++)
        pair_add(c, via, i);
}

/**
 * Take over name and password of the other end.
 * @param c (Ice*)
 * @param name (Str)
 * @param password (Str)
 * @param lite (bool) it only answers
 * @return (void)
 */
void ice_peer(Ice* c, Str name, Str password, bool lite) {
    snprintf(c->peer_name, sizeof c->peer_name, STR_FMT, STR_ARG(str_sub(name, 0, 256)));
    password = str_sub(password, 0, 256);
    snprintf(c->peer_password, sizeof c->peer_password, STR_FMT, STR_ARG(password));
    c->lite = lite;
    if (lite)
        ice_lead(c, true);
}

/**
 * Tell whether a page may have us send packets there: not to the well-known services of others.
 * @param a (const RtcAddr*)
 * @return (bool)
 */
static bool port_allowed(const RtcAddr* a) {
    return a->port == 443 || a->port == 80 || (a->port >= 1024 && !net_port_blocked(a->port));
}

/**
 * Add an address of the other end.
 * @param c (Ice*)
 * @param a (const RtcAddr*)
 * @param priority (u32)
 * @return (void)
 */
void ice_candidate(Ice* c, const RtcAddr* a, u32 priority) {
    for (size_t i = 0; i < c->peers.n; i++)
        if (rtc_addr_same(&c->peers.p[i].addr, a))
            return;
    if (c->peers.n >= MAX_PEERS || !port_allowed(a))
        return;
    vec_push(&c->peers, (Peer){*a, priority});
    for (int via = 0; via < ICE_VIAS; via++)
        pair_add(c, via, (int)c->peers.n - 1);
}

/**
 * Tell that all candidates of both ends are known.
 * @param c (Ice*)
 * @return (void)
 */
void ice_no_more(Ice* c) { c->no_more = true; }

/**
 * Find a pair.
 * @param c (const Ice*)
 * @param via (int)
 * @param from (const RtcAddr*)
 * @return (int) -1 when there is none
 */
static int pair_find(const Ice* c, int via, const RtcAddr* from) {
    for (size_t i = 0; i < c->pairs.n; i++)
        if (c->pairs.p[i].via == via && rtc_addr_same(&c->peers.p[c->pairs.p[i].peer].addr, from))
            return (int)i;
    return -1;
}

/**
 * Tell whether an address is one of the other end: strangers have nothing to say to the machines
 * behind this one.
 * @param c (const Ice*)
 * @param via (int)
 * @param from (const RtcAddr*)
 * @return (bool)
 */
bool ice_knows(const Ice* c, int via, const RtcAddr* from) {
    return pair_find(c, via, from) >= 0 ||
           (c->old && c->old_via == via && rtc_addr_same(&c->old_peer, from));
}

/**
 * Take a pair into use when it is better than the one at hand.
 * @param c (Ice*)
 * @param i (int)
 * @param now (f64)
 * @return (void)
 */
static void choose(Ice* c, int i, f64 now) {
    Pair* p   = &c->pairs.p[i];
    p->chosen = true;
    if (c->route >= 0 && c->pairs.p[c->route].state == PAIR_GOOD &&
        c->pairs.p[c->route].priority >= p->priority)
        return;
    c->route = i;
    c->heard = now;
    c->old   = false;
}

/**
 * Answer a question.
 * @param c (const Ice*)
 * @param via (int)
 * @param from (const RtcAddr*)
 * @param m (const Stun*)
 * @param error (int) 0: none
 * @param password (const char*) of ours, that the question was signed with
 * @return (void)
 */
static void answer(const Ice* c, int via, const RtcAddr* from, const Stun* m, int error,
                   const char* password) {
    Buf b = {0};
    stun_begin(&b, STUN_BINDING | (error ? STUN_ERROR : STUN_SUCCESS), m->id);
    if (error)
        stun_put_number(&b, AT_ERROR, (u64)(error / 100 << 8 | error % 100), 4);
    else
        stun_put_address(&b, AT_MAPPED, from);
    stun_end(&b, str_c(password));
    c->h.send(c->h.ud, via, from, buf_str(&b));
    buf_free(&b);
}

/**
 * The other end asks: answer, and ask it back.
 * @param c (Ice*)
 * @param via (int)
 * @param from (const RtcAddr*)
 * @param m (const Stun*)
 * @param now (f64)
 * @return (void)
 */
static void asked(Ice* c, int via, const RtcAddr* from, const Stun* m, f64 now) {
    const Str user = stun_get(m, AT_USERNAME);
    if (user.n <= NAME || user.p[NAME] != ':')
        return;
    if (c->old && !memcmp(user.p, c->old_name, NAME) && stun_signed(m, str_c(c->old_password))) {
        answer(c, via, from, m, 0, c->old_password);
        return;
    }
    if (memcmp(user.p, c->name, NAME) || !stun_signed(m, str_c(c->password)) ||
        (via < ICE_DIRECT && ice_barred(c, from)))
        return;
    const int theirs = c->lead ? AT_CONTROLLING : AT_CONTROLLED;
    if (stun_has(m, theirs)) {
        const bool ours = c->tie >= stun_number(m, theirs, 8);
        if (ours == c->lead) {
            answer(c, via, from, m, 487, c->password);
            return;
        }
        ice_lead(c, !c->lead);
    }
    answer(c, via, from, m, 0, c->password);
    if (pair_find(c, via, from) < 0) {
        const u32 priority = (u32)stun_number(m, AT_PRIORITY, 4);
        const size_t had   = c->peers.n;
        ice_candidate(c, from, priority);
        if (c->peers.n == had)
            return;
    }
    const int i = pair_find(c, via, from);
    if (i < 0)
        return;
    Pair* p = &c->pairs.p[i];
    if (!c->lead && stun_has(m, AT_USE_CANDIDATE)) {
        p->wanted = true;
        if (p->state == PAIR_GOOD)
            choose(c, i, now);
    }
    if (p->state == PAIR_FAILED || p->state == PAIR_WAITING) {
        p->state = PAIR_WAITING;
        p->ahead = true;
        p->tries = 0;
    }
}

/**
 * An answer has come.
 * @param c (Ice*)
 * @param via (int)
 * @param from (const RtcAddr*)
 * @param m (const Stun*)
 * @param now (f64)
 * @return (void)
 */
static void answered(Ice* c, int via, const RtcAddr* from, const Stun* m, f64 now) {
    const int i = pair_find(c, via, from);
    if (i < 0 || !c->pairs.p[i].open || memcmp(c->pairs.p[i].id, m->id, 12) ||
        !stun_signed(m, str_c(c->peer_password)))
        return;
    Pair* p = &c->pairs.p[i];
    if ((m->type & STUN_CLASS) == STUN_ERROR) {
        if (stun_number(m, AT_ERROR, 4) == (4 << 8 | 87)) {
            ice_lead(c, !c->lead);
            p->state = PAIR_WAITING;
            p->ahead = true;
        }
        return;
    }
    p->open = false;
    c->rtt  = c->rtt > 0 ? c->rtt * .8 + (now - p->asked) * .2 : now - p->asked;
    if (!c->first_good)
        c->first_good = now;
    p->state = PAIR_GOOD;
    p->tries = 0;
    p->due   = now + KEEP_MS;
    if (i == c->route)
        c->heard = now;
    if (c->lead ? p->use : p->wanted)
        choose(c, i, now);
}

/**
 * Take a packet that may be STUN.
 * @param c (Ice*)
 * @param via (int)
 * @param from (const RtcAddr*)
 * @param packet (Str)
 * @param now (f64)
 * @return (bool) false when it is something else
 */
bool ice_packet(Ice* c, int via, const RtcAddr* from, Str packet, f64 now) {
    Stun m;
    if (!stun_is(packet))
        return false;
    if (!stun_parse(packet, &m) || (m.type & ~STUN_CLASS) != STUN_BINDING)
        return true;
    if ((m.type & STUN_CLASS) == STUN_REQUEST)
        asked(c, via, from, &m, now);
    else if ((m.type & STUN_CLASS) != STUN_INDICATION)
        answered(c, via, from, &m, now);
    return true;
}

/**
 * Ask through a pair.
 * @param c (Ice*)
 * @param p (Pair*)
 * @param now (f64)
 * @return (void)
 */
static void ask(Ice* c, Pair* p, f64 now) {
    Buf b = {0}, user = {0};
    if (!p->tries || (p->state == PAIR_GOOD && p->tries >= KEEP_TRIES)) {
        RAND_bytes(p->id, sizeof p->id);
        p->asked = now;
        p->open  = true;
        p->tries = 0;
    }
    buf_printf(&user, "%s:%s", c->peer_name, c->name);
    stun_begin(&b, STUN_BINDING | STUN_REQUEST, p->id);
    stun_put(&b, AT_USERNAME, buf_str(&user));
    stun_put_number(&b, c->lead ? AT_CONTROLLING : AT_CONTROLLED, c->tie, 8);
    stun_put_number(&b, AT_PRIORITY, (110u << 24) | (c->own[p->via].priority & 0xffffff), 4);
    if (p->use && c->lead)
        stun_put(&b, AT_USE_CANDIDATE, S(""));
    stun_end(&b, str_c(c->peer_password));
    c->h.send(c->h.ud, p->via, &c->peers.p[p->peer].addr, buf_str(&b));
    p->due = now + WAIT_MS * (1 << MIN(p->tries, 3));
    p->tries++;
    p->ahead = false;
    buf_free(&user);
    buf_free(&b);
}

/**
 * Decide which way is taken once enough have answered.
 * @param c (Ice*) that leads
 * @param now (f64)
 * @return (void)
 */
static void decide(Ice* c, f64 now) {
    int best   = -1;
    bool above = false;
    for (int i = 0; i < (int)c->pairs.n; i++)
        if (c->pairs.p[i].state == PAIR_GOOD &&
            (best < 0 || c->pairs.p[i].priority > c->pairs.p[best].priority))
            best = i;
    for (size_t i = 0; best >= 0 && i < c->pairs.n; i++)
        above |= c->pairs.p[i].priority > c->pairs.p[best].priority &&
                 c->pairs.p[i].state != PAIR_FAILED;
    if (best < 0 || best == c->route || (above && now - c->first_good < SETTLE_MS))
        return;
    if (c->route >= 0 && c->pairs.p[c->route].state == PAIR_GOOD &&
        c->pairs.p[c->route].priority >= c->pairs.p[best].priority)
        return;
    Pair* p  = &c->pairs.p[best];
    p->use   = true;
    p->state = PAIR_WAITING;
    p->ahead = true;
}

/**
 * See to the way in use: ask again now and then, and look for another when it is silent.
 * @param c (Ice*)
 * @param now (f64)
 * @return (void)
 */
static void keep(Ice* c, f64 now) {
    Pair* p = &c->pairs.p[c->route];
    if (p->state == PAIR_GOOD && now >= p->due)
        ask(c, p, now);
    if (now - c->heard <= DOUBT_MS)
        return;
    if (p->state == PAIR_GOOD) {
        p->state = PAIR_WAITING;
        p->ahead = true;
    }
    for (size_t i = 0; i < c->pairs.n; i++)
        if (c->pairs.p[i].state == PAIR_FAILED) {
            c->pairs.p[i].state = PAIR_WAITING;
            c->pairs.p[i].tries = 0;
        }
    if (now - c->heard > GIVE_UP_MS) {
        c->failed = true;
        c->route  = -1;
    }
}

/**
 * Ask again where an answer is late, and find the pair to ask next.
 * @param c (Ice*)
 * @param now (f64)
 * @param again (f64*) when the next answer is late
 * @param open (bool*) there are pairs that may still answer
 * @return (Pair*) or NULL
 */
static Pair* look(Ice* c, f64 now, f64* again, bool* open) {
    Pair* next = NULL;
    for (size_t i = 0; i < c->pairs.n; i++) {
        Pair* p = &c->pairs.p[i];
        if (p->state == PAIR_ASKED && now >= p->due) {
            if (p->tries >= MAX_TRIES)
                p->state = PAIR_FAILED;
            else
                ask(c, p, now);
        }
        *open |= p->state == PAIR_WAITING || p->state == PAIR_ASKED;
        if (p->state == PAIR_WAITING && (!next || p->ahead > next->ahead ||
                                         (p->ahead == next->ahead && p->priority > next->priority)))
            next = p;
        if (p->state == PAIR_ASKED)
            *again = MIN(*again, p->due);
    }
    return next;
}

/**
 * Do what is due.
 * @param c (Ice*)
 * @param now (f64)
 * @return (f64) when to call again
 */
f64 ice_tick(Ice* c, f64 now) {
    f64 again = INFINITY;
    bool open = false;
    if (!c->peer_name[0] || c->failed)
        return INFINITY;
    if (!c->begun)
        c->begun = now;
    if (c->route >= 0)
        keep(c, now);
    Pair* next = look(c, now, &again, &open);
    if (next && now >= c->next) {
        next->tries = 0;
        ask(c, next, now);
        next->state = PAIR_ASKED;
        c->next     = now + PACE_MS;
    }
    if (c->lead)
        decide(c, now);
    if (c->route < 0 && !open && !c->first_good && !(c->wanted & c->waiting) &&
        now - c->begun > (c->no_more ? 1000 : SEARCH_MS)) {
        c->failed = true;
        return INFINITY;
    }
    if (c->route >= 0)
        again = MIN(again, MAX(c->pairs.p[c->route].due, now + 5));
    return MIN(again, next ? MAX(c->next, now + 1) : now + (c->route < 0 ? 50 : 500));
}

/**
 * Return where to send to now: the way that was chosen, or one that answers.
 * @param c (const Ice*)
 * @param via (int*)
 * @param to (RtcAddr*)
 * @return (bool) false while there is none
 */
bool ice_route(const Ice* c, int* via, RtcAddr* to) {
    int best = c->route;
    for (int i = 0; c->route < 0 && i < (int)c->pairs.n; i++)
        if (c->pairs.p[i].state == PAIR_GOOD &&
            (best < 0 || c->pairs.p[i].priority > c->pairs.p[best].priority))
            best = i;
    if (best < 0 && c->old) {
        *via = c->old_via;
        *to  = c->old_peer;
        return true;
    }
    if (best < 0)
        return false;
    *via = c->pairs.p[best].via;
    *to  = c->peers.p[c->pairs.p[best].peer].addr;
    return true;
}

/**
 * Return how it stands.
 * @param c (const Ice*)
 * @return (RtcIceState)
 */
RtcIceState ice_state(const Ice* c) {
    if (c->failed)
        return RTC_ICE_FAILED;
    if (c->route >= 0)
        return now_ms() - c->heard > DOUBT_MS ? RTC_ICE_DISCONNECTED : RTC_ICE_CONNECTED;
    if (c->old)
        return RTC_ICE_CONNECTED;
    return c->peer_name[0] && c->pairs.n ? RTC_ICE_CHECKING : RTC_ICE_NEW;
}

/**
 * Return how long an answer takes.
 * @param c (const Ice*)
 * @return (f64) ms, 0 when it is not known
 */
f64 ice_rtt(const Ice* c) { return c->rtt; }

/**
 * Return the two ends of the way in use.
 * @param c (const Ice*)
 * @param own (RtcAddr*)
 * @param peer (RtcAddr*)
 * @param via (int*)
 * @return (bool) false when none is
 */
bool ice_way(const Ice* c, RtcAddr* own, RtcAddr* peer, int* via) {
    if (!ice_route(c, via, peer))
        return false;
    *own = c->own[*via].addr;
    return true;
}
