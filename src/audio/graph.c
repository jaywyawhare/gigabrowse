#include "internal.h"

/**
 * Run the commands that wait; the graph is not being rendered.
 * @param g (AudioGraph*)
 * @return (void)
 */
static void drain(AudioGraph* g) {
    for (;;) {
        pthread_mutex_lock(&g->lock);
        Command* q     = g->queue.p;
        const size_t n = g->queue.n;
        g->queue.p     = NULL;
        g->queue.n = g->queue.cap = 0;
        pthread_mutex_unlock(&g->lock);
        for (size_t i = 0; i < n; i++)
            q[i].run(&q[i]);
        free(q);
        if (!n)
            return;
    }
}

/**
 * Run a command between two blocks: now, if none is being rendered.
 * @param g (AudioGraph*)
 * @param c (Command)
 * @return (void)
 */
void graph_do(AudioGraph* g, Command c) {
    if (!pthread_mutex_trylock(&g->rendering)) {
        drain(g);
        c.run(&c);
        pthread_mutex_unlock(&g->rendering);
        return;
    }
    pthread_mutex_lock(&g->lock);
    vec_push(&g->queue, c);
    pthread_mutex_unlock(&g->lock);
}

/**
 * Tell the owner some news, unless it does not listen any more.
 * @param g (AudioGraph*)
 * @param what (AudioNews)
 * @param ud (void*) of the node
 * @return (void)
 */
void graph_tell(AudioGraph* g, AudioNews what, void* ud) {
    pthread_mutex_lock(&g->news_lock);
    if (!g->quiet && g->owner.news)
        g->owner.news(g->owner.ud, what, ud);
    pthread_mutex_unlock(&g->news_lock);
}

static const Ops* const kinds[AUDIO_KINDS] = {
    [AUDIO_DESTINATION] = &destination_ops,
    [AUDIO_GAIN]        = &gain_ops,
    [AUDIO_DELAY]       = &delay_ops,
    [AUDIO_BIQUAD]      = &biquad_ops,
    [AUDIO_IIR]         = &iir_ops,
    [AUDIO_SHAPER]      = &shaper_ops,
    [AUDIO_STEREO]      = &stereo_ops,
    [AUDIO_PANNER]      = &panner_ops,
    [AUDIO_CONVOLVER]   = &convolver_ops,
    [AUDIO_COMPRESSOR]  = &compressor_ops,
    [AUDIO_ANALYSER]    = &analyser_ops,
    [AUDIO_SPLITTER]    = &splitter_ops,
    [AUDIO_MERGER]      = &merger_ops,
    [AUDIO_CONSTANT]    = &constant_ops,
    [AUDIO_OSCILLATOR]  = &oscillator_ops,
    [AUDIO_BUFFER]      = &buffer_ops,
    [AUDIO_LISTENER]    = &listener_ops,
    [AUDIO_HOOK]        = &hook_ops,
};

/**
 * Command: a new node.
 * @param c (Command*)
 * @return (void)
 */
static void do_add(Command* c) {
    vec_push(&c->a->g->nodes, c->a);
    c->a->g->stale = true;
}

/**
 * Make a node.
 * @param g (AudioGraph*)
 * @param s (const AudioSpec*)
 * @return (AudioNode*) audio_node_drop gives it back
 */
AudioNode* audio_node_new(AudioGraph* g, const AudioSpec* s) {
    AudioNode* n = xcalloc(1, sizeof *n);
    n->g         = g;
    n->ops       = kinds[s->kind];
    n->kind      = s->kind;
    n->ninputs   = s->inputs;
    n->noutputs  = s->outputs;
    n->channels  = s->channels;
    n->mode      = s->mode;
    n->discrete  = s->discrete;
    n->hook      = s->hook;
    n->ud        = s->ud;
    n->nparams   = n->ops->nparams + s->nparams;
    n->from      = INFINITY;
    n->until     = INFINITY;
    n->source    = s->kind == AUDIO_CONSTANT || s->kind == AUDIO_OSCILLATOR ||
                   s->kind == AUDIO_BUFFER || (s->kind == AUDIO_HOOK && s->hook.source);
    n->in        = xcalloc((size_t)n->ninputs + 1, sizeof *n->in);
    n->out       = xcalloc((size_t)n->noutputs + 1, sizeof *n->out);
    n->out_room  = xcalloc((size_t)n->noutputs + 1, sizeof *n->out_room);
    n->p         = xcalloc((size_t)n->nparams + 1, sizeof *n->p);
    if (n->ops->size)
        n->my = xcalloc(1, n->ops->size);
    for (int i = 0; i < n->nparams; i++)
        param_init(&n->p[i], n,
                   i < n->ops->nparams ? n->ops->ranges[i] : s->ranges[i - n->ops->nparams]);
    if (s->kind == AUDIO_BIQUAD) {
        n->p[AUDIO_P_FREQUENCY].r.min = 0;
        n->p[AUDIO_P_FREQUENCY].r.max = g->rate / 2;
    } else if (s->kind == AUDIO_OSCILLATOR) {
        n->p[AUDIO_P_FREQUENCY].r.min = -g->rate / 2;
        n->p[AUDIO_P_FREQUENCY].r.max = g->rate / 2;
    }
    for (int i = 0; i < n->noutputs; i++)
        node_silent(n, i);
    if (s->out_channels) {
        n->hook_channels = xcalloc((size_t)n->noutputs + 1, sizeof *n->hook_channels);
        memcpy(n->hook_channels, s->out_channels, (size_t)n->noutputs * sizeof *n->hook_channels);
    }
    if (s->kind == AUDIO_DELAY)
        delay_make(n, s->max_delay);
    graph_do(g, (Command){.run = do_add, .a = n});
    return n;
}

/**
 * Free a node that nothing refers to.
 * @param n (AudioNode*)
 * @return (void)
 */
static void node_free(AudioNode* n) {
    if (n->ops->free)
        n->ops->free(n);
    if (n->hook.free)
        n->hook.free(n->hook.ud);
    for (int i = 0; i < n->nparams; i++)
        param_free(&n->p[i]);
    for (int i = 0; i < n->ninputs; i++) {
        vec_free(&n->in[i].links);
        free(n->in[i].bus.v[0]);
    }
    for (int i = 0; i < n->noutputs; i++)
        free(n->out[i].v[0]);
    free(n->in);
    free(n->out);
    free(n->out_room);
    free(n->hook_channels);
    free(n->p);
    free(n->my);
    free(n);
}

/**
 * Return connection list i of a node: its inputs, then its parameters.
 * @param n (AudioNode*)
 * @param i (int)
 * @return (Links*) NULL past the end
 */
static Links* links_of(AudioNode* n, int i) {
    if (i < n->ninputs)
        return &n->in[i].links;
    i -= n->ninputs;
    return i < n->nparams ? &n->p[i].links : NULL;
}

/**
 * Tell whether a node sounds, or will without being asked again.
 * @param n (const AudioNode*)
 * @return (bool)
 */
static bool sounding(const AudioNode* n) {
    if (n->source && !n->over && (n->started || (n->kind == AUDIO_HOOK && !n->resting)))
        return true;
    for (int i = 0; i < n->noutputs; i++)
        if (!n->out[i].silent)
            return true;
    return false;
}

/**
 * Tell whether something that stays leads to a node.
 * @param n (AudioNode*)
 * @return (bool)
 */
static bool fed(AudioNode* n) {
    const Links* l;
    for (int i = 0; (l = links_of(n, i)); i++)
        for (size_t k = 0; k < l->n; k++)
            if (l->p[k].from->marked)
                return true;
    return false;
}

/**
 * Free the nodes that control has dropped and that will not sound again.
 * @param g (AudioGraph*)
 * @return (void)
 */
static void collect(AudioGraph* g) {
    for (size_t i = 0; i < g->nodes.n; i++)
        g->nodes.p[i]->marked = !g->nodes.p[i]->dropped || sounding(g->nodes.p[i]);
    for (bool more = true; more;) {
        more = false;
        for (size_t i = 0; i < g->nodes.n; i++)
            if (!g->nodes.p[i]->marked && fed(g->nodes.p[i]))
                g->nodes.p[i]->marked = more = true;
    }
    size_t left = 0, gone = 0;
    for (size_t i = 0; i < g->nodes.n; i++)
        gone += !g->nodes.p[i]->marked;
    if (!gone)
        return;
    for (size_t i = 0; i < g->nodes.n; i++) {
        Links* l;
        for (int k = 0; (l = links_of(g->nodes.p[i], k)); k++)
            for (size_t j = l->n; j-- > 0;)
                if (!l->p[j].from->marked)
                    vec_remove(l, j);
    }
    for (size_t i = 0; i < g->nodes.n; i++) {
        AudioNode* n = g->nodes.p[i];
        if (n->marked)
            g->nodes.p[left++] = n;
        else
            node_free(n);
    }
    g->nodes.n = left;
    g->drops   = 0;
    g->order.n = 0;
    g->stale   = true;
}

/**
 * Command: control has dropped a node.
 * @param c (Command*)
 * @return (void)
 */
static void do_drop(Command* c) {
    c->a->dropped = true;
    c->a->ud      = NULL;
    if (++c->a->g->drops % 256 == 0)
        collect(c->a->g);
}

/**
 * Give a node back.
 * @param n (AudioNode*)
 * @return (void)
 */
void audio_node_drop(AudioNode* n) { graph_do(n->g, (Command){.run = do_drop, .a = n}); }

/**
 * Command: other channels.
 * @param c (Command*)
 * @return (void)
 */
static void do_channels(Command* c) {
    c->a->channels = c->i;
    c->a->mode     = (u8)c->k;
    c->a->discrete = c->n != 0;
}

/**
 * Say how the inputs of a node are mixed.
 * @param n (AudioNode*)
 * @param channels (int)
 * @param mode (int)
 * @param discrete (bool)
 * @return (void)
 */
void audio_node_channels(AudioNode* n, int channels, int mode, bool discrete) {
    graph_do(n->g, (Command){.run = do_channels, .a = n, .i = channels, .k = mode, .n = discrete});
}

/**
 * Command: connect an output with an input or a parameter.
 * @param c (Command*)
 * @return (void)
 */
static void do_connect(Command* c) {
    Links* l = c->p ? &c->p->links : &c->b->in[c->k].links;
    for (size_t i = 0; i < l->n; i++)
        if (l->p[i].from == c->a && l->p[i].out == c->i)
            return;
    vec_push(l, (Link){c->a, c->i});
    c->a->g->stale = true;
}

/**
 * Connect output `out` of a node with input `in` of another; twice is once.
 * @param from (AudioNode*)
 * @param out (int)
 * @param to (AudioNode*)
 * @param in (int)
 * @return (void)
 */
void audio_connect(AudioNode* from, int out, AudioNode* to, int in) {
    graph_do(from->g, (Command){.run = do_connect, .a = from, .b = to, .i = out, .k = in});
}

/**
 * Add an output to a parameter.
 * @param from (AudioNode*)
 * @param out (int)
 * @param to (AudioParam*)
 * @return (void)
 */
void audio_connect_param(AudioNode* from, int out, AudioParam* to) {
    graph_do(from->g, (Command){.run = do_connect, .a = from, .p = to, .i = out});
}

/**
 * Take the connections of an output off a list.
 * @param l (Links*)
 * @param from (const AudioNode*)
 * @param out (int) -1: of all outputs
 * @return (void)
 */
static void unlink_from(Links* l, const AudioNode* from, int out) {
    for (size_t i = l->n; i-- > 0;)
        if (l->p[i].from == from && (out < 0 || l->p[i].out == out))
            vec_remove(l, i);
}

/**
 * Command: undo connections.
 * @param c (Command*)
 * @return (void)
 */
static void do_disconnect(Command* c) {
    AudioGraph* g = c->a->g;
    Links* l;
    g->stale = true;
    if (c->p) {
        unlink_from(&c->p->links, c->a, c->i);
        return;
    }
    for (size_t i = 0; i < g->nodes.n; i++) {
        AudioNode* n = g->nodes.p[i];
        if (c->b && n != c->b)
            continue;
        for (int k = 0; (l = links_of(n, k)) && (!c->b || k < n->ninputs); k++)
            if (c->k < 0 || k == c->k)
                unlink_from(l, c->a, c->i);
    }
}

/**
 * Undo connections of a node.
 * @param from (AudioNode*)
 * @param out (int) -1: of all outputs
 * @param to (AudioNode*) NULL: with everything
 * @param in (int) -1: to all inputs
 * @return (void)
 */
void audio_disconnect(AudioNode* from, int out, AudioNode* to, int in) {
    graph_do(from->g, (Command){.run = do_disconnect, .a = from, .b = to, .i = out, .k = in});
}

/**
 * Undo connections with a parameter.
 * @param from (AudioNode*)
 * @param out (int) -1: of all outputs
 * @param to (AudioParam*)
 * @return (void)
 */
void audio_disconnect_param(AudioNode* from, int out, AudioParam* to) {
    graph_do(from->g, (Command){.run = do_disconnect, .a = from, .p = to, .i = out});
}

typedef struct Step {
    AudioNode* n;
    int list;
    size_t at;
} Step;

typedef struct Search {
    VEC(Step) path;
    VEC(AudioNode*) open;
    VEC(AudioNode*) done;
    int count;
    bool cut;
    bool found;
} Search;

/**
 * Return the next node that leads to the one at hand.
 * @param s (const Search*)
 * @param p (Step*)
 * @return (AudioNode*) NULL: that was all
 */
static AudioNode* next_before(const Search* s, Step* p) {
    const Links* l;
    for (; (l = links_of(p->n, p->list)); p->list++, p->at = 0)
        if (p->at < l->n && !(s->cut && p->n->looped && p->list < p->n->ninputs))
            return l->p[p->at++].from;
    if (p->n->kind != AUDIO_PANNER || p->at)
        return NULL;
    p->at = 1;
    return p->n->g->listener;
}

/**
 * Begin with a node that was not met yet.
 * @param s (Search*)
 * @param n (AudioNode*)
 * @return (void)
 */
static void enter(Search* s, AudioNode* n) {
    n->index = n->low = ++s->count;
    n->on_stack       = true;
    vec_push(&s->open, n);
    vec_push(&s->path, (Step){.n = n});
}

/**
 * Tell whether a node is connected with itself.
 * @param s (const Search*)
 * @param n (AudioNode*)
 * @return (bool)
 */
static bool own_tail(const Search* s, AudioNode* n) {
    Step p = {.n = n};
    for (AudioNode* b; (b = next_before(s, &p));)
        if (b == n)
            return true;
    return false;
}

/**
 * Close the part that begins with a node: a cycle, or that node alone.
 * @param s (Search*)
 * @param n (AudioNode*)
 * @return (void)
 */
static void close_part(Search* s, AudioNode* n) {
    const bool cycle = vec_last(&s->open) != n || own_tail(s, n);
    AudioNode* m;
    do {
        m           = vec_pop(&s->open);
        m->on_stack = false;
        s->found |= cycle;
        if (cycle && s->cut)
            m->muted = true;
        else if (cycle && m->kind == AUDIO_DELAY)
            m->looped = true;
        vec_push(&s->done, m);
    } while (m != n);
}

/**
 * Go through the whole graph: s->done has every node after those that lead to it.
 * @param g (AudioGraph*)
 * @param s (Search*)
 * @return (void)
 */
static void search(AudioGraph* g, Search* s) {
    s->done.n = 0;
    s->count  = 0;
    for (size_t i = 0; i < g->nodes.n; i++)
        g->nodes.p[i]->index = 0;
    for (size_t i = 0; i < g->nodes.n; i++) {
        if (g->nodes.p[i]->index)
            continue;
        enter(s, g->nodes.p[i]);
        while (s->path.n) {
            Step* p      = &vec_last(&s->path);
            AudioNode *n = p->n, *b = next_before(s, p);
            if (b && !b->index)
                enter(s, b);
            else if (b && b->on_stack)
                n->low = MIN(n->low, b->index);
            if (b)
                continue;
            s->path.n--;
            if (s->path.n)
                vec_last(&s->path).n->low = MIN(vec_last(&s->path).n->low, n->low);
            if (n->low == n->index)
                close_part(s, n);
        }
    }
}

/**
 * Find the order to render in.
 * @param g (AudioGraph*)
 * @return (void)
 */
static void sort(AudioGraph* g) {
    Search s = {0};
    for (size_t i = 0; i < g->nodes.n; i++)
        g->nodes.p[i]->looped = g->nodes.p[i]->muted = false;
    search(g, &s);
    if (s.found) {
        s.cut = true;
        search(g, &s);
    }
    vec_free(&g->order);
    g->order.p   = s.done.p;
    g->order.n   = s.done.n;
    g->order.cap = s.done.cap;
    vec_free(&s.path);
    vec_free(&s.open);
    g->stale = false;
}

/**
 * Mix what is connected to an input.
 * @param n (AudioNode*)
 * @param i (int)
 * @return (const AudioBus*)
 */
static const AudioBus* gather(AudioNode* n, int i) {
    Input* in            = &n->in[i];
    int channels         = 1;
    const AudioBus* only = NULL;
    int sounds           = 0;
    for (size_t k = 0; k < in->links.n; k++) {
        const AudioBus* b = &in->links.p[k].from->out[in->links.p[k].out];
        channels          = MAX(channels, b->channels);
        if (!b->silent) {
            only = b;
            sounds++;
        }
    }
    if (n->mode == AUDIO_CLAMPED)
        channels = MIN(channels, n->channels);
    else if (n->mode == AUDIO_EXPLICIT)
        channels = n->channels;
    if (sounds == 1 && only->channels == channels)
        return only;
    const bool clean = in->bus.silent && in->bus.channels == channels && in->room >= channels;
    bus_room(&in->bus, &in->room, channels);
    in->bus.channels = channels;
    if (!sounds && clean)
        return &in->bus;
    bus_clear(&in->bus);
    in->bus.silent = !sounds;
    for (size_t k = 0; k < in->links.n; k++) {
        const AudioBus* b = &in->links.p[k].from->out[in->links.p[k].out];
        if (!b->silent)
            bus_mix(&in->bus, b, n->discrete);
    }
    return &in->bus;
}

/**
 * Compute a block of a node.
 * @param g (AudioGraph*)
 * @param n (AudioNode*)
 * @param frame (u64)
 * @return (void)
 */
static void run_node(AudioGraph* g, AudioNode* n, u64 frame) {
    const AudioBus* in[AUDIO_CHANNELS + 1];
    UNUSED(g);
    for (int i = 0; i < n->nparams; i++)
        param_run(&n->p[i], frame);
    if (n->muted) {
        for (int i = 0; i < n->noutputs; i++)
            node_silent(n, i);
        return;
    }
    for (int i = 0; i < n->ninputs && !n->looped; i++)
        in[i] = gather(n, i);
    n->ops->run(n, in);
}

/**
 * Render another number of channels from the next block on.
 * @param g (AudioGraph*)
 * @param channels (int) 1 to AUDIO_CHANNELS
 * @return (void)
 */
void audio_graph_set_channels(AudioGraph* g, int channels) {
    pthread_mutex_lock(&g->rendering);
    g->channels = channels;
    pthread_mutex_unlock(&g->rendering);
}

/**
 * Render the next block; the commands that wait come first.
 * @param g (AudioGraph*)
 * @param out (f32* const*) AUDIO_BLOCK samples for each channel of the destination
 * @return (void)
 */
void audio_graph_render(AudioGraph* g, f32* const* out) {
    pthread_mutex_lock(&g->rendering);
    drain(g);
    const u64 frame = atomic_load(&g->frame);
    if (g->drops && frame / N % 64 == 0)
        collect(g);
    if (g->stale)
        sort(g);
    g->sink    = out;
    bool quiet = true;
    for (size_t i = 0; i < g->order.n; i++) {
        run_node(g, g->order.p[i], frame);
        quiet &= !sounding(g->order.p[i]);
    }
    for (size_t i = 0; i < g->order.n; i++)
        if (g->order.p[i]->looped)
            delay_write(g->order.p[i], gather(g->order.p[i], 0));
    for (size_t i = 0; i < g->order.n; i++)
        if (g->order.p[i]->hook.after)
            g->order.p[i]->hook.after(g->order.p[i]->hook.ud);
    g->quiet_blocks = quiet ? g->quiet_blocks + 1 : 0;
    atomic_store(&g->frame, frame + N);
    pthread_mutex_unlock(&g->rendering);
}

/**
 * Tell whether nothing sounds, and nothing will unless control asks for it.
 * @param g (AudioGraph*)
 * @return (bool)
 */
bool audio_graph_idle(AudioGraph* g) {
    pthread_mutex_lock(&g->lock);
    const bool idle = !g->queue.n && g->quiet_blocks > 0;
    pthread_mutex_unlock(&g->lock);
    return idle;
}

/**
 * The destination: what comes in goes out, to the speakers and to nodes connected with it.
 * @param n (AudioNode*)
 * @param in (const AudioBus* const*)
 * @return (void)
 */
static void destination_run(AudioNode* n, const AudioBus* const* in) {
    AudioBus all = {.channels = n->g->channels};
    memcpy(all.v, n->g->sink, (size_t)all.channels * sizeof *all.v);
    bus_clear(&all);
    if (!in[0]->silent)
        bus_mix(&all, in[0], n->discrete);
    if (in[0]->silent) {
        node_silent(n, 0);
        return;
    }
    AudioBus* o = node_out(n, 0, in[0]->channels);
    for (int c = 0; c < o->channels; c++)
        memcpy(o->v[c], in[0]->v[c], N * sizeof(f32));
}

const Ops destination_ops = {.run = destination_run};

/**
 * A node that its owner computes.
 * @param n (AudioNode*)
 * @param in (const AudioBus* const*)
 * @return (void)
 */
static void hook_run(AudioNode* n, const AudioBus* const* in) {
    for (int i = 0; i < n->noutputs; i++) {
        node_out(n, i, n->hook_channels ? n->hook_channels[i] : n->ninputs ? in[0]->channels : 1);
        bus_clear(&n->out[i]);
        n->out[i].silent = true;
    }
    if (n->over)
        return;
    const int state = n->hook.run(n->hook.ud, n, in, n->out);
    n->over         = state == AUDIO_OVER;
    n->resting      = state == AUDIO_RESTS;
}

const Ops hook_ops = {.run = hook_run};

/**
 * Make a graph with a destination and a listener.
 * @param rate (f32)
 * @param channels (int) of the destination
 * @param owner (AudioOwner)
 * @return (AudioGraph*)
 */
AudioGraph* audio_graph_new(f32 rate, int channels, AudioOwner owner) {
    AudioGraph* g = xcalloc(1, sizeof *g);
    g->refs       = 1;
    g->rate       = rate;
    g->owner      = owner;
    g->channels   = channels;
    pthread_mutex_init(&g->news_lock, NULL);
    pthread_mutex_init(&g->rendering, NULL);
    pthread_mutex_init(&g->lock, NULL);
    pthread_mutex_init(&g->halt_lock, NULL);
    pthread_cond_init(&g->halt_wake, NULL);
    g->out      = audio_node_new(g, &(AudioSpec){.kind     = AUDIO_DESTINATION,
                                                 .inputs   = 1,
                                                 .outputs  = 1,
                                                 .channels = channels,
                                                 .mode     = AUDIO_EXPLICIT});
    g->listener = audio_node_new(g, &(AudioSpec){.kind = AUDIO_LISTENER, .channels = 1});
    return g;
}

/**
 * Add a reference.
 * @param g (AudioGraph*)
 * @return (AudioGraph*)
 */
AudioGraph* audio_graph_ref(AudioGraph* g) {
    atomic_fetch_add(&g->refs, 1);
    return g;
}

/**
 * Drop a reference; the last one frees the graph with all its nodes.
 * @param g (AudioGraph*)
 * @return (void)
 */
void audio_graph_unref(AudioGraph* g) {
    if (atomic_fetch_sub(&g->refs, 1) != 1)
        return;
    drain(g);
    for (size_t i = 0; i < g->nodes.n; i++)
        node_free(g->nodes.p[i]);
    vec_free(&g->nodes);
    vec_free(&g->order);
    vec_free(&g->halts);
    pthread_mutex_destroy(&g->news_lock);
    pthread_mutex_destroy(&g->rendering);
    pthread_mutex_destroy(&g->lock);
    pthread_mutex_destroy(&g->halt_lock);
    pthread_cond_destroy(&g->halt_wake);
    free(g);
}

/**
 * Tell the owner nothing from now on; a run without speakers ends.
 * @param g (AudioGraph*)
 * @return (void)
 */
void audio_graph_quiet(AudioGraph* g) {
    pthread_mutex_lock(&g->news_lock);
    g->quiet = true;
    pthread_mutex_unlock(&g->news_lock);
    audio_graph_go(g);
}

/**
 * Return where the next block begins.
 * @param g (const AudioGraph*)
 * @return (u64)
 */
u64 audio_graph_frame(const AudioGraph* g) { return atomic_load(&g->frame); }

/**
 * Return the samples in a second.
 * @param g (const AudioGraph*)
 * @return (f32)
 */
f32 audio_graph_rate(const AudioGraph* g) { return g->rate; }

/**
 * Return the destination.
 * @param g (AudioGraph*)
 * @return (AudioNode*)
 */
AudioNode* audio_graph_out(AudioGraph* g) { return g->out; }

/**
 * Return the listener.
 * @param g (AudioGraph*)
 * @return (AudioNode*)
 */
AudioNode* audio_graph_listener(AudioGraph* g) { return g->listener; }

/**
 * Stop a run before a block.
 * @param g (AudioGraph*)
 * @param frame (u64) where it begins
 * @return (void)
 */
void audio_graph_halt(AudioGraph* g, u64 frame) {
    pthread_mutex_lock(&g->halt_lock);
    vec_push(&g->halts, frame);
    pthread_mutex_unlock(&g->halt_lock);
}

/**
 * Let a run that was stopped go on.
 * @param g (AudioGraph*)
 * @return (void)
 */
void audio_graph_go(AudioGraph* g) {
    pthread_mutex_lock(&g->halt_lock);
    g->halted = false;
    pthread_cond_broadcast(&g->halt_wake);
    pthread_mutex_unlock(&g->halt_lock);
}

/**
 * Tell whether the owner listens no more.
 * @param g (AudioGraph*)
 * @return (bool)
 */
static bool unheard(AudioGraph* g) {
    pthread_mutex_lock(&g->news_lock);
    const bool quiet = g->quiet;
    pthread_mutex_unlock(&g->news_lock);
    return quiet;
}

/**
 * Stop here if that was asked for, until audio_graph_go.
 * @param g (AudioGraph*)
 * @return (void)
 */
static void halt_here(AudioGraph* g) {
    const u64 frame = atomic_load(&g->frame);
    pthread_mutex_lock(&g->halt_lock);
    for (size_t i = g->halts.n; i-- > 0;)
        if (g->halts.p[i] <= frame) {
            vec_remove(&g->halts, i);
            g->halted = true;
        }
    const bool stop = g->halted;
    pthread_mutex_unlock(&g->halt_lock);
    if (!stop)
        return;
    graph_tell(g, AUDIO_SUSPENDED, NULL);
    pthread_mutex_lock(&g->halt_lock);
    while (g->halted && !unheard(g))
        pthread_cond_wait(&g->halt_wake, &g->halt_lock);
    pthread_mutex_unlock(&g->halt_lock);
}

/**
 * Render without speakers, as fast as it goes.
 * @param g (AudioGraph*)
 * @param d (AudioData*) is filled
 * @return (bool) false when nobody waits for it any more
 */
bool audio_graph_run(AudioGraph* g, AudioData* d) {
    f32 rest[N];
    f32* out[AUDIO_CHANNELS];
    f32* part = NULL;
    for (size_t at = 0; at < d->n; at += N) {
        halt_here(g);
        if (unheard(g))
            break;
        const bool whole = d->n - at >= N;
        if (!whole)
            part = xcalloc((size_t)d->channels * N, sizeof *part);
        for (int c = 0; c < AUDIO_CHANNELS; c++)
            out[c] = c >= d->channels ? rest : whole ? d->v + (size_t)c * d->n + at : part + c * N;
        audio_graph_render(g, out);
        for (int c = 0; !whole && c < d->channels; c++)
            memcpy(d->v + (size_t)c * d->n + at, out[c], (d->n - at) * sizeof(f32));
    }
    free(part);
    if (unheard(g))
        return false;
    graph_tell(g, AUDIO_DONE, NULL);
    return true;
}
