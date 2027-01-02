#include "signins.h"
#include "vault.h"
#include "window_priv.h"
#include "os.h"
#include <openssl/crypto.h>
#include <stdio.h>

#define PROFILES_MAX 64
#define FILE_MOST ((u64)256 << 20)
#define STATE_MOST ((u64)16 << 20)

static const struct {
    const char *browser, *service, *account, *ring;
} keepers[] = {{"Arc", "Arc Safe Storage", "Arc", "arc"},
               {"Brave", "Brave Safe Storage", "Brave", "brave"},
               {"Chrome", "Chrome Safe Storage", "Chrome", "chrome"},
               {"Edge", "Microsoft Edge Safe Storage", "Microsoft Edge", "chromium"},
               {"Helium", "Helium Storage Key", "Helium", "chromium"},
               {"Vivaldi", "Vivaldi Safe Storage", "Vivaldi", "chrome"}};

static int last_jar = -1;

/**
 * Tell whether a browser is made from Chromium, whose cookies are encrypted.
 * @param source (int)
 * @return (bool)
 */
static bool is_chromium(int source) {
    return import_kind(source) == FROM_CHROMIUM || import_kind(source) == FROM_ARC;
}

/**
 * Tell whether the system lets a program open the cookies of a browser.
 * @param source (int)
 * @return (bool)
 */
bool signins_possible(int source) { return !is_chromium(source) || secret_shares(); }

/**
 * Return the place of a browser in the list of keys.
 * @param source (int)
 * @return (int) -1 when it has none
 */
static int keeper_of(int source) {
    for (size_t i = 0; i < ARRAY_LEN(keepers); i++)
        if (!strcmp(keepers[i].browser, import_source(source)))
            return (int)i;
    return -1;
}

/**
 * Return the name that the user reads in the question for the key of a browser.
 * @param source (int)
 * @return (const char*) NULL when nothing is asked
 */
const char* signins_keeper(int source) {
    const int i = keeper_of(source);
    return i < 0 ? NULL : keepers[i].service;
}

/**
 * Free a list of profiles.
 * @param p (SigninProfiles*)
 * @return (void)
 */
void signins_profiles_free(SigninProfiles* p) {
    for (size_t i = 0; i < p->n; i++) {
        free(p->p[i].name);
        free(p->p[i].dir);
    }
    vec_free(p);
}

/**
 * Tell whether there is a file with a name in a folder; it is not opened.
 * @param dir (const char*)
 * @param name (const char*)
 * @return (bool)
 */
static bool has(const char* dir, const char* name) {
    char* path    = import_join(dir, name);
    const bool is = os_exists(path);
    free(path);
    return is;
}

/**
 * Return where the cookies of a profile are in its folder.
 * @param source (int)
 * @param dir (const char*)
 * @return (const char*) NULL when there are none
 */
static const char* cookie_file(int source, const char* dir) {
    static const char* const chromium[] = {"Network/Cookies", "Cookies"};
    if (!is_chromium(source))
        return has(dir, "cookies.sqlite") ? "cookies.sqlite" : NULL;
    for (size_t i = 0; i < ARRAY_LEN(chromium); i++)
        if (has(dir, chromium[i]))
            return chromium[i];
    return NULL;
}

/**
 * Add the profiles in a folder that have cookies.
 * @param source (int)
 * @param base (const char*)
 * @param names (const Json*) what a browser made from Chromium calls them, by their folders
 * @param files (ImportFiles*)
 * @param out (SigninProfiles*)
 * @return (void)
 */
static void add_profiles(int source, const char* base, const Json* names, ImportFiles* files,
                         SigninProfiles* out) {
    ImportNames list = {0};
    import_list(files, base, &list);
    for (size_t i = 0; i < list.n; i++) {
        const Str folder = str_c(list.p[i]);
        char* dir        = import_join(base, list.p[i]);
        ptrdiff_t dot    = is_chromium(source) ? -1 : str_find_ch(folder, '.');
        const bool ours  = !is_chromium(source) || str_eq(folder, S("Default")) ||
                           str_starts(folder, S("Profile "));
        if (ours && out->n < PROFILES_MAX && cookie_file(source, dir)) {
            Str name = str_trim(json_text(json_get(names, list.p[i]), "name"));
            name     = name.n ? str_cut(name, 60) : str_sub(folder, (size_t)(dot + 1), folder.n);
            vec_push(out, (SigninProfile){.name = str_dupz(name), .dir = dir});
            dir = NULL;
        }
        free(dir);
        free(list.p[i]);
    }
    vec_free(&list);
}

/**
 * List the profiles of a browser that have cookies.
 * @param source (int)
 * @param out (SigninProfiles*) empty; free it with signins_profiles_free
 * @return (bool) false when the system refused to look
 */
bool signins_profiles(int source, SigninProfiles* out) {
    ImportFiles files = {0};
    if (!import_installed(source))
        return true;
    if (import_kind(source) == FROM_SAFARI) {
        vec_push(out, (SigninProfile){str_dupz(S("Safari")), str_dupz(str_c(os_folder(OS_HOME)))});
        return true;
    }
    char* base = import_dir(source);
    import_files_begin(&files);
    if (is_chromium(source)) {
        char* below    = import_join(base, "User Data");
        const char* in = import_kind(source) == FROM_ARC ? below : base;
        Arena a        = {0};
        Str state      = {0};
        import_load(&files, in, "Local State", STATE_MOST, &state);
        const Json* all = state.n ? json_parse(&a, state) : NULL;
        add_profiles(source, in, json_get(json_get(all, "profile"), "info_cache"), &files, out);
        import_unload(state);
        arena_free(&a);
        free(below);
    } else {
        char* below = import_join(base, "Profiles");
        add_profiles(source, os_exists(below) ? below : base, NULL, &files, out);
        free(below);
    }
    import_files_end(&files);
    free(base);
    return out->n || !files.denied;
}

/**
 * Read a database and its write-ahead log from copies.
 * @param f (ImportFiles*)
 * @param dir (const char*)
 * @param name (const char*)
 * @param read (bool (*)(Signins*, Str, Str))
 * @param s (Signins*)
 * @return (void)
 */
static void read_database(ImportFiles* f, const char* dir, const char* name,
                          bool (*read)(Signins*, Str, Str), Signins* s) {
    Str db, wal;
    char log[64];
    if (!import_load(f, dir, name, FILE_MOST, &db))
        return;
    snprintf(log, sizeof log, "%s-wal", name);
    import_load(f, dir, log, FILE_MOST, &wal);
    f->damaged |= !read(s, db, wal);
    import_unload(db);
    import_unload(wal);
}

/**
 * Read the cookies of Safari, which has them in its container since macOS 11.
 * @param f (ImportFiles*)
 * @param home (const char*)
 * @param s (Signins*)
 * @return (void)
 */
static void read_safari(ImportFiles* f, const char* home, Signins* s) {
    static const char* const places[] = {
        "Library/Containers/com.apple.Safari/Data/Library/Cookies/Cookies.binarycookies",
        "Library/Cookies/Cookies.binarycookies"};
    Str file;
    for (size_t i = 0; i < ARRAY_LEN(places) && !s->v.n && !f->denied; i++)
        if (import_load(f, home, places[i], FILE_MOST, &file)) {
            f->damaged |= !signins_safari(s, file);
            import_unload(file);
        }
}

/**
 * Tell whether a cookie is what a protection service gave a browser that passed its check.
 * @param name (Str)
 * @return (bool)
 */
static bool is_guard(Str name) {
    static const char* const whole[] = {
        "cf_clearance",  "__cf_bm", "_cfuvid",  "__cfruid", "datadome",    "ak_bmsc",
        "aws-waf-token", "_abck",   "bm_sz",    "bm_sv",    "bm_mi",       "bm_so",
        "bm_s",          "reese84", "___utmvc", "KP_UIDz",  "KP_UIDz-ssn", "_pxhd",
        "_pxvid",        "pxcts",   "_px",      "_px2",     "_px3",        "_pxde"};
    static const char* const starts[] = {"cf_chl_", "incap_ses_", "visid_incap_", "nlbi_", "TSPD_"};
    for (size_t i = 0; i < ARRAY_LEN(whole); i++)
        if (str_eq(name, str_c(whole[i])))
            return true;
    for (size_t i = 0; i < ARRAY_LEN(starts); i++)
        if (str_starts(name, str_c(starts[i])))
            return true;
    return false;
}

/**
 * Return the site of a cookie: its registrable domain, or its host when it has none.
 * @param s (const Signin*)
 * @return (Str)
 */
static Str site_of(const Signin* s) {
    const Str site = psl_registrable_domain(s->b.c.domain);
    return site.n ? site : s->b.c.domain;
}

/**
 * Tell whether the sessions of a site are bound to the other browser.
 * @param all (const Signins*)
 * @param site (Str)
 * @return (bool)
 */
static bool is_bound(const Signins* all, Str site) {
    for (size_t i = 0; i < all->bound.n; i++) {
        const Str host = url_host_of(str_c(all->bound.p[i]));
        const Str its  = psl_registrable_domain(host);
        if (str_eq(its.n ? its : host, site))
            return true;
    }
    return false;
}

/**
 * Decide about every cookie that nothing speaks against yet.
 * @param all (Signins*)
 * @return (void)
 */
static void judge(Signins* all) {
    const f64 now = wall_ms();
    for (size_t i = 0; i < all->v.n; i++) {
        Signin* s = &all->v.p[i];
        if (s->fate != SIGNIN_TAKEN)
            continue;
        s->fate = s->b.c.persistent && s->b.c.expires <= now ? SIGNIN_ENDED
                  : is_bound(all, site_of(s))                ? SIGNIN_BOUND
                  : block_tracker(s->b.c.domain)             ? SIGNIN_TRACKER
                  : is_guard(s->b.c.name)                    ? SIGNIN_GUARD
                                                             : SIGNIN_TAKEN;
    }
}

/**
 * Read the cookies of a profile and decide about them.
 * @param source (int)
 * @param p (const SigninProfile*)
 * @param out (Signins*) empty; free it with signins_free
 * @param damaged (bool*)
 * @return (SigninState)
 */
static SigninState read_all(int source, const SigninProfile* p, Signins* out, bool* damaged) {
    ImportFiles f = {0};
    import_files_begin(&f);
    if (import_kind(source) == FROM_SAFARI)
        read_safari(&f, p->dir, out);
    else {
        const char* name = cookie_file(source, p->dir);
        if (name)
            read_database(&f, p->dir, name, is_chromium(source) ? signins_chromium : signins_gecko,
                          out);
        if (is_chromium(source) && has(p->dir, "Network/Device Bound Sessions"))
            read_database(&f, p->dir, "Network/Device Bound Sessions", signins_bound, out);
        else if (is_chromium(source) && has(p->dir, "Device Bound Sessions"))
            read_database(&f, p->dir, "Device Bound Sessions", signins_bound, out);
    }
    import_files_end(&f);
    judge(out);
    *damaged = f.damaged;
    return out->v.n    ? SIGNINS_OK
           : f.denied  ? SIGNINS_DENIED
           : f.damaged ? SIGNINS_DAMAGED
                       : SIGNINS_NONE;
}

/**
 * Free a list of sites.
 * @param s (SigninSites*)
 * @return (void)
 */
void signins_sites_free(SigninSites* s) {
    for (size_t i = 0; i < s->n; i++)
        free(s->p[i].name);
    vec_free(s);
}

/**
 * Order names for qsort.
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int by_name(const void* a, const void* b) {
    return strcmp(*(char* const*)a, *(char* const*)b);
}

/**
 * Copy the keys of a map in the order of the alphabet, and free the map.
 * @param m (Map*)
 * @param out (ImportNames*)
 * @return (void)
 */
static void take_names(Map* m, ImportNames* out) {
    for (size_t i = 0; i < m->cap; i++)
        if (m->ents[i].used)
            vec_push(out, str_dupz(m->ents[i].key));
    map_free(m);
    if (out->n)
        qsort(out->p, out->n, sizeof *out->p, by_name);
}

/**
 * List the sites of a profile that something could be taken over of.
 * @param source (int)
 * @param p (const SigninProfile*)
 * @param out (SigninSites*) empty
 * @return (SigninState)
 */
SigninState signins_look(int source, const SigninProfile* p, SigninSites* out) {
    static char yes;
    Signins all       = {0};
    ImportNames names = {0};
    Map sites         = {0};
    bool damaged;
    const SigninState state = read_all(source, p, &all, &damaged);
    for (size_t i = 0; i < all.v.n; i++)
        if (all.v.p[i].fate == SIGNIN_TAKEN)
            map_set(&sites, site_of(&all.v.p[i]), &yes);
    take_names(&sites, &names);
    for (size_t i = 0; i < names.n; i++)
        vec_push(out, (SigninSite){.name = names.p[i]});
    vec_free(&names);
    signins_free(&all);
    return state == SIGNINS_OK && !out->n ? SIGNINS_NONE : state;
}

/**
 * Free a report.
 * @param r (SigninReport*)
 * @return (void)
 */
void signins_report_free(SigninReport* r) {
    for (int k = 0; k < SIGNIN__N; k++) {
        for (size_t i = 0; i < r->sites[k].n; i++)
            free(r->sites[k].p[i]);
        vec_free(&r->sites[k]);
    }
    *r = (SigninReport){0};
}

/**
 * Take the cookies of sites that were not chosen out of the list.
 * @param all (Signins*)
 * @param only (const SigninSites*)
 * @return (void)
 */
static void keep_chosen(Signins* all, const SigninSites* only) {
    static char yes;
    Map on      = {0};
    size_t kept = 0;
    for (size_t i = 0; i < only->n; i++)
        if (only->p[i].on)
            map_set(&on, str_c(only->p[i].name), &yes);
    for (size_t i = 0; i < all->v.n; i++) {
        Signin* s = &all->v.p[i];
        if (map_has(&on, site_of(s))) {
            all->v.p[kept++] = *s;
            continue;
        }
        OPENSSL_cleanse(s->block, s->size);
        free(s->block);
    }
    all->v.n = kept;
    map_free(&on);
}

/**
 * Get the keys that the values to come over are sealed with, asking the user where the system does.
 * On Linux "v10" is a key that every copy of the browser has, and only "v11" is in the keyring.
 * @param source (int)
 * @param all (const Signins*)
 * @param keys (SigninKeys*) empty; a secret of the caller
 * @return (SigninState)
 */
static SigninState get_keys(int source, const Signins* all, SigninKeys* keys) {
    const int k      = keeper_of(source);
    const int rounds = secret_cookie_rounds();
    const bool ring  = rounds == 1;
    bool kept        = !ring;
    if (ring) {
        signin_key(S("peanuts"), rounds, keys->v10);
        keys->has10 = true;
        for (size_t i = 0; i < all->v.n; i++)
            kept |= all->v.p[i].sealed && all->v.p[i].fate == SIGNIN_TAKEN &&
                    str_starts(all->v.p[i].b.c.value, S("v11"));
    }
    if (!kept)
        return SIGNINS_OK;
    Buf password = {0};
    const SecretState got =
        k < 0 ? SECRET_NO_STORE
              : secret_of_app(keepers[k].service, ring ? keepers[k].ring : keepers[k].account,
                              &password);
    if (got == SECRET_OK) {
        signin_key(buf_str(&password), rounds, ring ? keys->v11 : keys->v10);
        *(ring ? &keys->has11 : &keys->has10) = true;
    }
    secret_free(&password);
    return got == SECRET_OK ? SIGNINS_OK : got == SECRET_DENIED ? SIGNINS_REFUSED : SIGNINS_NO_KEY;
}

/**
 * Decrypt the cookies that are to come over, after asking the user for the key if any needs it.
 * @param source (int)
 * @param all (Signins*)
 * @return (SigninState)
 */
static SigninState open_all(int source, Signins* all) {
    size_t sealed = 0, opened = 0;
    for (size_t i = 0; i < all->v.n; i++)
        sealed += all->v.p[i].sealed && all->v.p[i].fate == SIGNIN_TAKEN;
    if (!sealed)
        return SIGNINS_OK;
    SigninKeys keys      = {0};
    const SigninState is = get_keys(source, all, &keys);
    for (size_t i = 0; is == SIGNINS_OK && i < all->v.n; i++) {
        Signin* s = &all->v.p[i];
        if (!s->sealed || s->fate != SIGNIN_TAKEN)
            continue;
        if (signin_open(s, &keys, all->hashed))
            opened++;
        else
            s->fate = SIGNIN_CLOSED;
    }
    OPENSSL_cleanse(&keys, sizeof keys);
    return is != SIGNINS_OK ? is : opened ? SIGNINS_OK : SIGNINS_NO_KEY;
}

/**
 * Order cookies for qsort: those used last come first, as there may not be room for all.
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int by_use(const void* a, const void* b) {
    const f64 x = ((const Signin*)a)->b.used, y = ((const Signin*)b)->b.used;
    return x < y ? 1 : x > y ? -1 : 0;
}

/**
 * Put the cookies that are to come over into the store of a browser.
 * @param all (Signins*)
 * @param net (Net*)
 * @return (void)
 */
static void put_all(Signins* all, Net* net) {
    static const u8 fates[] = {[BRING_TAKEN] = SIGNIN_TAKEN,
                               [BRING_NEWER] = SIGNIN_NEWER,
                               [BRING_FULL]  = SIGNIN_FULL,
                               [BRING_BAD]   = SIGNIN_BAD};
    CookieBring* v          = xcalloc(all->v.n + 1, sizeof *v);
    size_t n                = 0;
    if (all->v.n)
        qsort(all->v.p, all->v.n, sizeof *all->v.p, by_use);
    for (size_t i = 0; i < all->v.n; i++)
        if (all->v.p[i].fate == SIGNIN_TAKEN)
            v[n++] = all->v.p[i].b;
    net_bring_cookies(net, v, n);
    n = 0;
    for (size_t i = 0; i < all->v.n; i++)
        if (all->v.p[i].fate == SIGNIN_TAKEN)
            all->v.p[i].fate = fates[v[n++].fate];
    free(v);
}

/**
 * Tell whether a reason is told also of a site of which something else came over.
 * @param fate (int)
 * @return (bool)
 */
static bool always_told(int fate) {
    return fate == SIGNIN_NEWER || fate == SIGNIN_GUARD || fate == SIGNIN_CLOSED ||
           fate == SIGNIN_APART || fate == SIGNIN_FULL;
}

/**
 * Note what became of each site.
 * @param all (const Signins*)
 * @param r (SigninReport*)
 * @return (void)
 */
static void tell(const Signins* all, SigninReport* r) {
    static char yes;
    Map seen = {0};
    for (int k = 0; k < SIGNIN__N; k++) {
        Map mine = {0};
        for (size_t i = 0; i < all->v.n; i++) {
            const Signin* s = &all->v.p[i];
            if (s->fate == k && (always_told(k) || !map_has(&seen, site_of(s))))
                map_set(&mine, site_of(s), &yes);
        }
        take_names(&mine, &r->sites[k]);
        for (size_t i = 0; i < r->sites[k].n; i++)
            map_set(&seen, str_c(r->sites[k].p[i]), &yes);
    }
    map_free(&seen);
}

/**
 * Return the network of a space that is open, with a store that lasts.
 * @param space (int)
 * @return (Net*) NULL when nothing may be put there
 */
static Net* net_of(int space) {
    if (app.prof.incognito || space < 0 || space >= MAX(space_count(), 1) || space_shut(space))
        return NULL;
    const int jar    = space_jar(space);
    const Browser* b = jar_browser(jar);
    if (!b || (jar && b == app.b))
        return NULL;
    Net* net = browser_net((Browser*)b);
    return net && (net_profile_dir(net).n || !app.prof.dir) ? net : NULL;
}

/**
 * Take over the cookies of a profile into a space.
 * @param source (int)
 * @param p (const SigninProfile*)
 * @param only (const SigninSites*) those that are on, or NULL for all
 * @param space (int)
 * @param out (SigninReport*) empty; free it with signins_report_free
 * @return (void)
 */
void signins_bring(int source, const SigninProfile* p, const SigninSites* only, int space,
                   SigninReport* out) {
    Signins all = {0};
    out->state  = SIGNINS_NO_SPACE;
    if (!net_of(space))
        return;
    out->state = read_all(source, p, &all, &out->damaged);
    if (only)
        keep_chosen(&all, only);
    if (out->state == SIGNINS_OK)
        out->state = open_all(source, &all);
    if (out->state == SIGNINS_OK) {
        Net* net = net_of(space);
        if (net) {
            put_all(&all, net);
            tell(&all, out);
            last_jar = space_jar(space);
        } else
            out->state = SIGNINS_NO_SPACE;
    }
    signins_free(&all);
}

/**
 * Remove what was taken over last, and put back what it replaced.
 * @return (bool) false when that is not possible any more
 */
bool signins_undo(void) {
    Browser* b    = last_jar < 0 ? NULL : jar_open(last_jar);
    const bool ok = b && net_unbring_cookies(browser_net(b));
    last_jar      = -1;
    return ok;
}
