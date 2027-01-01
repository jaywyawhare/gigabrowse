#include "ext_app.h"
#include "../../src/shell/ext_far.h"
#include "sandbox.h"
#include "../../src/shell/spaces.h"

#define A "a.localhost"

static const Route routes[] = {
    {"/p", "text/html",
     "<!doctype html><title>One</title><p id=x>text</p><script>var secret = 1;"
     "Array.prototype.push = () => { document.title = 'caught' };"
     "window.addEventListener('message', e => { document.body.dataset.heard = e.data })</script>",
     0, 0, "Set-Cookie: c=1\r\n", 0},
    {"/q", "text/html", "<!doctype html><title>Two</title><iframe src=/f></iframe>", 0, 0, NULL, 0},
    {"/f", "text/html", "<!doctype html><title>Frame</title><p>in", 0, 0, NULL, 0},
    {"/gone", "text/html", "<!doctype html><title>Gone</title><p>in", 0, 0, NULL, 0},
    {"/tell", "text/html",
     "<!doctype html><title>Tells</title><p>in<script>setInterval(() => parent.postMessage("
     "[document.documentElement.dataset.end, document.documentElement.dataset.frame].join(), "
     "'*'), 20)</script>",
     0, 0, NULL, 0},
    {0}};

static const char worker[] =
    "const keep = o => chrome.storage.local.set(o);"
    "chrome.runtime.onInstalled.addListener(d => keep({installed: d.reason}));"
    "chrome.runtime.onMessage.addListener((m, s, reply) => {"
    "  if (m.q == 'add') { reply(m.a + m.b); return; }"
    "  if (m.q == 'who') { reply([typeof s.tab.id, s.frameId, s.url.split('/').pop(), s.id == "
    "chrome.runtime.id]); return; }"
    "  if (m.q == 'later') { setTimeout(() => reply({done: true}), 30); return true; }"
    "  if (m.q == 'promise') return Promise.resolve('P');"
    "  if (m.q == 'empty') return Promise.resolve();"
    "  if (m.q == 'tabs') { chrome.tabs.query({active: true}, t => reply([t.length, t[0].title])); "
    "return true; } });"
    "chrome.runtime.onConnect.addListener(p => {"
    "  p.onMessage.addListener(m => p.postMessage(p.name + (m.n + 1)));"
    "  p.onDisconnect.addListener(() => keep({hung: p.name})) });"
    "chrome.webNavigation.onCompleted.addListener(d => { if (!d.frameId) keep({nav: "
    "d.url.split('/').pop()}) });"
    "chrome.storage.onChanged.addListener((c, area) => { if (c.trace) keep({changed: [area, "
    "c.trace.oldValue ?? 'none', c.trace.newValue]}) });"
    "chrome.alarms.onAlarm.addListener(a => keep({alarm: a.name}));"
    "chrome.commands.onCommand.addListener(n => keep({command: n}));"
    "chrome.contextMenus.onClicked.addListener((i, t) => keep({clicked: [i.menuItemId, "
    "i.selectionText ?? '-', t.url.split('/').pop()]}));";

static const FxFile files[] = {
    {"manifest.json",
     "{\"manifest_version\":3,\"name\":\"__MSG_name__\",\"version\":\"1.2\",\"default_locale\":"
     "\"en\",\"permissions\":[\"storage\",\"tabs\",\"scripting\",\"alarms\",\"cookies\","
     "\"webNavigation\",\"contextMenus\",\"notifications\"],\"optional_permissions\":[\"history\"],"
     "\"host_permissions\":[\"http://a.localhost/*\"],\"background\":{\"service_worker\":\"sw.js\"}"
     ",\"action\":{\"default_popup\":\"pop.html\",\"default_title\":\"Press\"},"
     "\"content_scripts\":[{\"matches\":[\"http://a.localhost/*\"],\"js\":[\"start.js\"],\"css\":["
     "\"c.css\"],\"run_at\":\"document_start\"},{\"matches\":[\"http://a.localhost/*\"],\"js\":["
     "\"end.js\",\"after.js\"],\"run_at\":\"document_end\",\"all_frames\":true}],\"web_accessible_"
     "resources\":[{"
     "\"resources\":[\"open.txt\"],\"matches\":[\"http://a.localhost/*\"]}],\"commands\":{\"go\":{"
     "\"suggested_key\":{\"default\":\"Alt+Shift+K\"},\"description\":\"Go\"},"
     "\"held\":{\"suggested_key\":{\"default\":\"Ctrl+Shift+Y\"}}},\"options_page\":"
     "\"opt.html\"}"},
    {"_locales/en/messages.json",
     "{\"name\":{\"message\":\"Tester\"},\"greet\":{\"message\":\"Hi $WHO$!\",\"placeholders\":{"
     "\"who\":{\"content\":\"$1\"}}}}"},
    {"sw.js", worker},
    {"start.js",
     "var mine = 7; const d = document.documentElement.dataset;"
     "d.start = document.body ? 'late' : 'early'; d.secret = typeof secret;"
     "d.apis = [typeof chrome.tabs, typeof chrome.cookies, typeof chrome.storage.local, typeof "
     "chrome.runtime.sendMessage].join();"},
    {"end.js", "{ const d = document.documentElement.dataset; d.kept = typeof mine; d.end = "
               "document.querySelectorAll('p').length; [].push(1); d.frame = window == top; }"
               "if (location.pathname == '/gone') { top.document.body.dataset.gone = 'ran'; "
               "frameElement.remove() }"},
    {"after.js", "if (location.pathname == '/gone') top.document.body.dataset.gone += 'on'"},
    {"c.css", "p { letter-spacing: 3px }"},
    {"open.txt", "open"},
    {"shut.txt", "shut"},
    {"pop.html", "<!doctype html><title>Pop</title><style>body{margin:0;width:210px;height:120px}"
                 "p{margin:0}</style><p>pop</p><script src=pop.js></script>"},
    {"pop.js", "document.body.dataset.ran = 1"},
    {"opt.html", "<!doctype html><title>Options</title><script src=opt.js></script>"},
    {"opt.js", "document.body.dataset.inline = typeof inline"},
};

/**
 * Run a script in the world of the extension in the page of a tab.
 * @param e (Ext*)
 * @param js (const char*)
 * @return (void)
 */
static void inside(Ext* e, const char* js) {
    if (page_is_far(front()->page)) {
        ExtDocs l = {0};
        ext_docs(front()->page, &l);
        CHECK(l.n > 0);
        if (l.n)
            far_run(e, &l.p[0], false, 0, str_c(js), S("test"), false, S(""));
        vec_free(&l);
        return;
    }
    ExtPeer* p = script_peer(e, front()->page, true);
    CHECK(p != NULL);
    Web* w = p ? web_world(page_web(front()->page), e, false) : NULL;
    CHECK(w != NULL);
    if (w)
        PG(ctx_run(w, p->ctx, 0, str_c(js), S("test"), false, S("")));
}

/**
 * Worlds: what scripts and pages see of each other.
 * @param e (Ext*)
 * @return (void)
 */
static void test_worlds(Ext* e) {
    char js[200];
    visit(A, "/p");
    EVAL("document.documentElement.dataset.end", "1");
    EVAL("['start','secret','kept','frame'].map(k => document.documentElement.dataset[k]).join()",
         "early,undefined,number,true");
    EVAL("document.documentElement.dataset.apis", "undefined,undefined,object,function");
    EVAL("typeof mine + typeof chrome + document.title", "undefinedundefinedOne");
    EVAL("getComputedStyle(document.querySelector('p')).letterSpacing", "3px");
    snprintf(js, sizeof js,
             "fetch('chrome-extension://%s/open.txt').then(() => document.title = 'found', () => "
             "document.title = 'nothing'); 1",
             e->id);
    EVAL(js, "1");
    EVAL("document.title", "nothing");
    inside(e, "document.body.dataset.url = chrome.runtime.getURL('open.txt')");
    snprintf(js, sizeof js, "document.body.dataset.url.includes('%s')", e->id);
    EVAL(js, "false");
    EVAL("fetch(document.body.dataset.url).then(r => r.text()).then(t => document.title = t); 1",
         "1");
    EVAL("document.title", "open");
    EVAL("fetch(document.body.dataset.url.replace('open', 'shut')).then(r => document.title = 'got "
         "it', () => document.title = 'refused'); 1",
         "1");
    EVAL("document.title", "refused");
    visit(A, "/q");
    EVAL("frames[0].document.documentElement.dataset.end", "1");
    EVAL("frames[0].document.documentElement.dataset.start + "
         "frames[0].document.documentElement.dataset.frame",
         "undefinedfalse");
    EVAL("for (let i = 0; i < 5; i++) { const f = document.createElement('iframe'); f.src = "
         "'/gone'; document.body.append(f) } 1",
         "1");
    EVAL("document.body.dataset.gone + document.querySelectorAll('iframe').length", "ran1");
    visit("b.localhost", "/p");
    rest(100);
    EVAL("{ const f = document.createElement('iframe'); f.style.display = 'none'; f.src = '/f'; "
         "document.body.append(f); 1 }",
         "1");
    rest(300);
    CHECK(!front()->loading);
    EVAL("document.documentElement.dataset.end + ''", "undefined");
}

/**
 * Messages and ports between a page and the worker.
 * @param e (Ext*)
 * @return (void)
 */
static void test_messages(Ext* e) {
    KEPT(e, "installed", "\"install\"");
    visit(A, "/p");
    inside(e, "const s = document.body.dataset, say = (m, k) => chrome.runtime.sendMessage(m, r => "
              "{ s[k] = JSON.stringify(r) + (chrome.runtime.lastError ? '!' : '') });"
              "say({q: 'add', a: 2, b: 3}, 'sum'); say({q: 'who'}, 'who'); say({q: 'later'}, "
              "'later'); say({q: 'tabs'}, 'tabs'); say({q: 'nothing'}, 'none');"
              "chrome.runtime.sendMessage({q: 'promise'}).then(r => s.promise = r); say({q: "
              "'empty'}, 'empty')");
    EVAL("document.body.dataset.sum", "5");
    EVAL("document.body.dataset.who", "[\"number\",0,\"p\",true]");
    EVAL("document.body.dataset.later", "{\"done\":true}");
    EVAL("document.body.dataset.tabs", "[1,\"One\"]");
    EVAL("document.body.dataset.promise", "P");
    EVAL("document.body.dataset.none + document.body.dataset.empty", "undefined!undefined!");
    inside(e, "{ const p = chrome.runtime.connect({name: 'line'}); p.onMessage.addListener(m => { "
              "document.body.dataset.port = m; p.disconnect() }); p.postMessage({n: 41}) }");
    EVAL("document.body.dataset.port", "line42");
    KEPT(e, "hung", "\"line\"");
    KEPT(e, "nav", "\"p\"");
    inside(e,
           "self.held = []; for (let i = 0; i < 60; i++) held.push(chrome.runtime.connect({name: "
           "'held'})); held[59].onMessage.addListener(m => document.body.dataset.held = m)");
    Tab* page = front();
    own_page(e, "opt.html");
    EVAL("window.r = ''; for (let i = 0; i < 5; i++) { const p = chrome.runtime.connect({name: "
         "'own' "
         "+ i}); p.onMessage.addListener(m => r += m + ';'); p.postMessage({n: i}) } 1",
         "1");
    EVAL("r", "own01;own12;own23;own34;own45;");
    win_close_tab(app.wins.p[0], app.wins.p[0]->active);
    for (size_t i = 0; i < app.wins.p[0]->tabs.n; i++)
        if (app.wins.p[0]->tabs.p[i] == page)
            win_select(app.wins.p[0], (int)i);
    inside(e, "held[59].postMessage({n: 7}); 1");
    EVAL("document.body.dataset.held", "held8");
    inside(e,
           "document.body.dataset.msg = chrome.i18n.getMessage('greet', ['you']) + "
           "chrome.i18n.getMessage('@@extension_id').length + chrome.runtime.getManifest().name");
    EVAL("document.body.dataset.msg", "Hi you!32Tester");
    inside(e, "document.body.dataset.no = typeof chrome.scripting + typeof chrome.permissions");
    EVAL("document.body.dataset.no", "undefinedundefined");
}

/**
 * What the pages of an extension can do: storage, tabs, scripts, cookies, and the policy they are
 * under.
 * @param e (Ext*)
 * @return (void)
 */
static void test_apis(Ext* e) {
    visit(A, "/p");
    Tab* page = front();
    own_page(e, "opt.html");
    EVAL("document.title + document.body.dataset.inline", "Optionsundefined");
    EVAL("{ const s = document.createElement('script'); s.textContent = 'var inline = 1'; "
         "document.body.append(s); typeof inline }",
         "undefined");
    EVAL("try { eval('1') } catch (e) { e.name }", "EvalError");
#define RUN(js, want)                                                                              \
    EVAL("window.r = undefined; (async () => { " js                                                \
         " })().then(v => r = JSON.stringify(v), x => r = x.message); 1",                          \
         "1");                                                                                     \
    EVAL("window.r", want)
    RUN("await chrome.storage.local.set({trace: 1, two: {a: [1, null, 'x']}}); return await "
        "chrome.storage.local.get({two: 0, three: 3})",
        "{\"two\":{\"a\":[1,null,\"x\"]},\"three\":3}");
    KEPT(e, "changed", "[\"local\",\"none\",1]");
    RUN("await chrome.storage.session.set({s: 1}); await chrome.storage.local.remove(['two']); "
        "return [await chrome.storage.session.get(null), await chrome.storage.local.get('two')]",
        "[{\"s\":1},{}]");
    RUN("const t = await chrome.tabs.query({url: 'http://a.localhost/*'}); return [t.length, "
        "t[0].title, t[0].active]",
        "[1,\"One\",false]");
    RUN("const [t] = await chrome.tabs.query({url: 'http://a.localhost/*'}); const r = await "
        "chrome.scripting.executeScript({target: {tabId: t.id}, args: [2, 'z'], func: (a, b) => "
        "[a, b, typeof mine, typeof secret]}); return r[0].result",
        "[2,\"z\",\"number\",\"undefined\"]");
    RUN("const [t] = await chrome.tabs.query({url: 'http://a.localhost/*'}); const r = await "
        "chrome.scripting.executeScript({target: {tabId: t.id}, world: 'MAIN', func: async () => "
        "typeof secret}); await chrome.scripting.insertCSS({target: {tabId: t.id}, css: 'p { "
        "word-spacing: 9px }'}); return r[0].result",
        "\"number\"");
    eval_at(page->page, "getComputedStyle(document.querySelector('p')).wordSpacing", "9px",
            __LINE__);
    RUN("const c = await chrome.cookies.get({url: 'http://a.localhost/', name: 'c'}); await "
        "chrome.cookies.set({url: 'http://a.localhost/', name: 'd', value: '2'}); const all = "
        "await chrome.cookies.getAll({domain: 'a.localhost'}); return [c.value, all.length]",
        "[\"1\",2]");
    RUN("return await chrome.cookies.get({url: 'http://b.localhost/', name: 'c'})",
        "No host permissions for cookies at url: \"http://b.localhost/\".");
    RUN("chrome.alarms.create('soon', {when: Date.now() + 50}); return (await "
        "chrome.alarms.getAll()).length",
        "1");
    KEPT(e, "alarm", "\"soon\"");
    RUN("return typeof chrome.history + typeof chrome.nothing", "\"undefinedundefined\"");
    RUN("return await chrome.permissions.contains({origins: ['http://b.localhost/*']})", "false");
#undef RUN
    win_close_tab(app.wins.p[0], app.wins.p[0]->active);
    rest(20);
}

/**
 * Content scripts run in a frame that has a process of its own, whose site they are for, and not in
 * the page around it.
 * @return (void)
 */
static void test_apart(void) {
    i64 pid = 0;
    Win* w  = app.wins.p[0];
    win_open(w, S("about:blank"), true, -1);
    browser_split_frames(app.b, true);
    visit("b.localhost", "/p");
    EVAL("{ const f = document.createElement('iframe'); f.src = location.href.replace('b.', "
         "'a.').replace('/p', '/tell'); document.body.append(f); 1 }",
         "1");
    EVAL("document.body.dataset.heard", "1,false");
    EVAL("typeof document.documentElement.dataset.end", "undefined");
    CHECK(page_frame_processes(front()->page, &pid, 1) == page_is_far(front()->page));
    browser_split_frames(app.b, false);
    win_close_tab(w, w->active);
    rest(20);
}

/**
 * What the user opened to an extension by using it on a tab: the site of the tab, and none of the
 * frames that other sites have in it.
 * @param e (Ext*)
 * @return (void)
 */
static void test_visited(Ext* e) {
    Win* w = app.wins.p[0];
    visit("b.localhost", "/p");
    EVAL("{ const f = document.createElement('iframe'); f.src = location.href.replace('b.', 'c.'); "
         "document.body.append(f); f.onload = () => document.title = 'there'; 1 }",
         "1");
    EVAL("document.title", "there");
    vec_push(&e->visits, (ExtVisit){front()->id, str_dupz(S("b.localhost"))});
    own_page(e, "opt.html");
    char js[400];
    snprintf(js, sizeof js,
             "chrome.scripting.executeScript({target: {tabId: %d, allFrames: true}, func: () => "
             "location.hostname}).then(r => document.title = r.map(x => x.result).join()); 1",
             e->visits.p[e->visits.n - 1].tab);
    EVAL(js, "1");
    EVAL("document.title", "b.localhost");
    const Tab* own = front();
    const int at   = e->visits.p[e->visits.n - 1].tab;
    for (size_t i = 0; i < w->tabs.n; i++)
        if (w->tabs.p[i]->id == at)
            win_select(w, (int)i);
    visit(A, "/p");
    win_select(w, tabs_find(w, own));
    snprintf(js, sizeof js,
             "chrome.tabs.update(%d, {active: true}).then(() => chrome.tabs.captureVisibleTab())"
             ".then(() => { document.title = 'taken' }, () => { document.title = 'refused' }); 1",
             at);
    EVAL(js, "1");
    rest(300);
    win_select(w, tabs_find(w, own));
    EVAL("document.title", "refused");
    win_close_tab(w, w->active);
    rest(20);
}

/**
 * The button: its page, its size, its face, and the shortcut of a command.
 * @param e (Ext*)
 * @return (void)
 */
static void test_button(Ext* e) {
    Win* w = app.wins.p[0];
    visit(A, "/p");
    CHECK(!rect_empty(w->g.exts[0]));
    CHECK_STR(ext_title(e, front()->id), S("Press"));
    win_command(w, CMD_FIND);
    CHECK(w->find_open);
    ext_button_run(w, e);
    CHECK(!w->find_open);
    CHECK(w->peek && !strcmp(w->peek->popup, e->id));
    EVAL("document.title + document.body.dataset.ran", "Pop1");
    const f64 end = now_ms() + 4000;
    while (now_ms() < end && !(w->peek && w->peek->pw == 210))
        rest(5);
    CHECK(w->peek && w->peek->pw == 210 && w->peek->ph == 120);
    EVAL("chrome.action.setBadgeText({text: '7'}); chrome.action.setBadgeBackgroundColor({color: "
         "'#f00'}); 1",
         "1");
    EVAL("chrome.action.getBadgeText({}).then(t => document.title = t); 1", "1");
    EVAL("document.title", "7");
    EVAL("setTimeout(() => window.close(), 1); 1", "1");
    rest(60);
    CHECK(!w->peek);
    ext_button_run(w, e);
    CHECK(w->peek);
    win_command(w, CMD_CLOSE_TAB);
    CHECK(!w->peek && front() && str_ends(str_c(front()->url), S("/p")));
    const KeyInfo k = {.key = S("K"), .code = S("KeyK"), .alt = true, .shift = true};
    CHECK(ext_key(w, &k));
    KEPT(e, "command", "\"go\"");
    bool runs;
    CHECK(win_shortcut(w, &k, CMD_LOCATION, &runs) && !runs);
    win_shortcut(w, &k, CMD_NEW_TAB, &runs);
    CHECK(runs && !w->key_ext);
    const KeyInfo other = {.key = S("K"), .code = S("KeyK"), .alt = true};
    CHECK(!ext_key(w, &other));
    const bool mac     = os_brand.meta_keys;
    const KeyInfo held = {
        .key = S("Y"), .code = S("KeyY"), .ctrl = !mac, .meta = mac, .shift = true};
    CHECK(ext_key(w, &held));
    KEPT(e, "command", "\"held\"");
}

/**
 * How shortcuts are read and written on this system, and what it says it is.
 * @param e (Ext*)
 * @return (void)
 */
static void test_system(Ext* e) {
    const bool mac                     = os_brand.meta_keys;
    static const char* const keys[][3] = {{"Ctrl+Shift+Y", "⇧⌘Y", "Ctrl+Shift+Y"},
                                          {"Alt+Up", "⌥Up", "Alt+Up"},
                                          {"Command+Y", "⌘Y", ""},
                                          {"MacCtrl+Y", "⌃Y", ""},
                                          {"Ctrl+Alt+Y", "⌥⌘Y", ""}};
    for (size_t i = 0; i < ARRAY_LEN(keys); i++) {
        const ExtCommand k = {S("x"), str_c(keys[i][0]), S("")};
        CHECK_STR(ext_command_keys(&k), str_c(keys[i][mac ? 1 : 2]));
    }
    const char* os = mac                                ? "mac"
                     : os_brand.mobile                  ? "android"
                     : strcmp(os_brand.hint, "Windows") ? "linux"
                                                        : "win";
    char want[64];
    snprintf(want, sizeof want, "%s,%s", os,
             strcmp(OS_MACHINE, "arm64") ? "x86-64,x86-64" : "arm64,arm");
    ext_button_run(app.wins.p[0], e);
    EVAL("document.title + document.body.dataset.ran", "Pop1");
    EVAL("chrome.runtime.getPlatformInfo().then(i => document.title = "
         "[i.os, i.arch, i.nacl_arch].join()); 1",
         "1");
    EVAL("document.title", want);
    win_command(app.wins.p[0], CMD_CLOSE_TAB);
}

/**
 * Items for the menus of the page and of the button.
 * @param e (Ext*)
 * @return (void)
 */
static void test_menus(Ext* e) {
    Win* w = app.wins.p[0];
    MenuItem m[8];
    own_page(e, "opt.html");
    EVAL("chrome.contextMenus.create({id: 'a', title: 'Say \\'%s\\'', contexts: ['selection']});"
         "chrome.contextMenus.create({id: 'b', title: 'Both', type: 'checkbox', contexts: ['page', "
         "'action']}); chrome.contextMenus.create({id: 'c', title: 'Not here', contexts: ['all'], "
         "documentUrlPatterns: ['http://elsewhere.test/*']}, () => document.title = 'made'); 1",
         "1");
    EVAL("document.title", "made");
    win_close_tab(w, w->active);
    visit(A, "/p");
    free(w->ctx[2]);
    w->ctx[2] = str_dupz(S("words"));
    CHECK(ext_menu_items(w, NULL, m, 8) == 1);
    CHECK_STR(str_c(m[0].title), S("Say 'words'"));
    CHECK(ext_menu_run(w, m[0].id));
    KEPT(e, "clicked", "[\"a\",\"words\",\"p\"]");
    CHECK(ext_menu_items(w, e, m, 8) == 1);
    CHECK_STR(str_c(m[0].title), S("Both"));
    CHECK(ext_menu_run(w, m[0].id));
    KEPT(e, "clicked", "[\"b\",\"-\",\"p\"]");
    w->ctx[2][0] = 0;
    CHECK(ext_menu_items(w, NULL, m, 8) == 1 && m[0].checked);
    CHECK(!ext_menu_run(w, 1) && ext_menu_run(w, m[0].id));
}

/**
 * Click with the mouse where the page of the front tab has its first button.
 * @param w (Win*)
 * @return (void)
 */
static void click_first(Win* w) {
    Buf at = {0};
    f32 x = 0, y = 0;
    page_eval(front()->page,
              S("(r => (r.x + 9) + ' ' + (r.y + 9))(document.querySelector('.btn')"
                ".getBoundingClientRect())"),
              &at);
    buf_putc(&at, 0);
    CHECK(sscanf(at.p, "%f %f", &x, &y) == 2);
    buf_free(&at);
    chrome_layout(w);
    x += w->g.page.x;
    y += w->g.page.y;
    win_mouse_down(w, x, y, 0, 1, (Mods){0}, 0, 0);
    win_mouse_up(w, x, y, 0, 1, (Mods){0}, 0, 0);
    rest(60);
}

/**
 * Permissions that are asked for later, on a page of the browser.
 * @param e (Ext*)
 * @return (void)
 */
static void test_asking(Ext* e) {
    Win* w = app.wins.p[0];
    for (int yes = 0; yes < 3; yes++) {
        Tab* own = own_page(e, "opt.html");
        EVAL(
            "chrome.permissions.request({permissions: ['history']}).then(v => document.title = v); "
            "1",
            "1");
        rest(100);
        CHECK(front() != own && str_eq(str_c(front()->url), S("about:extensions")));
        EVAL("document.querySelector('.asks').textContent",
             "Read your browsing history and delete from it");
        front()->came = now_ms();
        click_first(w);
        CHECK(!ext_has(e, EP_HISTORY));
        front()->came -= 1000;
        if (yes == 2)
            click_first(w);
        else if (yes)
            press("document.querySelector('.alt')");
        win_close_tab(w, w->active);
        rest(30);
        win_select(w, tabs_find(w, own));
        EVAL("document.title", yes == 2 ? "true" : "false");
        CHECK(ext_has(e, EP_HISTORY) == (yes == 2));
        win_close_tab(w, w->active);
    }
    own_page(e, "opt.html");
    EVAL("chrome.permissions.request({permissions: ['bookmarks']}).catch(x => document.title = "
         "x.message.slice(0, 4)); 1",
         "1");
    EVAL("document.title", "Only");
    EVAL("typeof chrome.history.search", "function");
    win_close_tab(w, w->active);
    rest(20);
}

/**
 * The worker ends when it has nothing to do, and comes back for an event.
 * @param e (Ext*)
 * @return (void)
 */
static void test_idle(Ext* e) {
    visit(A, "/p");
    rest(100);
    CHECK(e->back.ctx && e->back.ready);
    e->back.used -= 1e6;
    rest(100);
    CHECK(!e->back.ctx && !e->back.page);
    CHECK_STR(kept(e, AREA_SESSION, "s"), S("1"));
    inside(e, "chrome.runtime.sendMessage({q: 'add', a: 20, b: 3}, r => document.body.dataset.up = "
              "r)");
    EVAL("document.body.dataset.up", "23");
    CHECK(e->back.ctx);
}

/**
 * What the user decides: not on this site, only on some, off, and gone.
 * @param e (Ext*)
 * @return (void)
 */
static void test_user(Ext* e) {
    ext_site_set(e, S(A), false);
    visit(A, "/p");
    rest(100);
    EVAL("document.documentElement.dataset.end + ''", "undefined");
    EVAL("getComputedStyle(document.querySelector('p')).letterSpacing", "normal");
    ext_site_set(e, S(A), true);
    visit(A, "/p");
    EVAL("document.documentElement.dataset.end", "1");
    e->only = true;
    visit(A, "/p");
    rest(100);
    EVAL("document.documentElement.dataset.end + ''", "undefined");
    ext_site_set(e, S(A), true);
    visit(A, "/p");
    EVAL("document.documentElement.dataset.end", "1");
    ext_switch(e, false);
    visit(A, "/p");
    rest(100);
    EVAL("document.documentElement.dataset.end + ''", "undefined");
    CHECK(rect_empty(app.wins.p[0]->g.exts[0]));
    ext_switch(e, true);
    visit(A, "/p");
    EVAL("document.documentElement.dataset.end", "1");
}

/**
 * Private windows: no extension is there, and none hears of them.
 * @param e (Ext*)
 * @return (void)
 */
static void test_private(Ext* e) {
    MenuItem m[4];
    visit(A, "/q");
    KEPT(e, "nav", "\"q\"");
    CHECK(private_window(S("")) != NULL);
    CHECK(app_private() != NULL);
    app_enter(app_private());
    visit(A, "/p");
    rest(100);
    EVAL("document.documentElement.dataset.end + ''", "undefined");
    EVAL("getComputedStyle(document.querySelector('p')).letterSpacing", "normal");
    CHECK(rect_empty(app.wins.p[0]->g.exts[0]));
    CHECK(!ext_menu_items(app.wins.p[0], NULL, m, 4));
    app_enter(app_home());
    rest(200);
    KEPT(e, "nav", "\"q\"");
    private_end();
    visit(A, "/p");
    EVAL("document.documentElement.dataset.end", "1");
}

/**
 * Spaces: no extension runs where the sign-ins are others, and none hears of what is locked.
 * @param e (Ext*)
 * @return (void)
 */
static void test_spaces(Ext* e) {
    Win* w = app.wins.p[0];
    vec_push(&app.prof.set.spaces, (Space){.name = str_dupz(S("Home"))});
    vec_push(&app.prof.set.spaces, (Space){.name = str_dupz(S("Work")), .jar = 1});
    spaces_changed();
    space_select(w, 1);
    Tab* t = win_open(w, S("about:blank"), true, -1);
    visit(A, "/p");
    rest(100);
    CHECK(front() == t && t->jar == 1 && !ext_knows(t));
    EVAL("document.documentElement.dataset.end + ''", "undefined");
    chrome_layout(w);
    CHECK(rect_empty(w->g.exts[0]));
    win_close_tab(w, tabs_find(w, t));
    app.prof.set.spaces.p[1].jar = 0;
    space_select(w, 1);
    t = win_open(w, S("about:blank"), true, -1);
    visit(A, "/p");
    EVAL("document.documentElement.dataset.end", "1");
    const int id = t->id;
    CHECK(tab_by_id(id, NULL) == t);
    app.prof.set.spaces.p[1].lock = 5;
    locks_shut(1);
    app.prof.set.spaces.p[1].open = false;
    CHECK(!tab_by_id(id, NULL) && !ext_sees(e, t));
    app.prof.set.spaces.p[1].lock = 0;
    CHECK(tab_by_id(id, NULL) == t && ext_sees(e, t));
    win_close_tab(w, tabs_find(w, t));
    space_select(w, 0);
    for (size_t i = 0; i < app.prof.set.spaces.n; i++)
        free(app.prof.set.spaces.p[i].name);
    app.prof.set.spaces.n = 0;
    spaces_changed();
}

/**
 * All of it is there again after the browser was closed.
 * @param id (const char*)
 * @return (void)
 */
static void test_again(const char* id) {
    Ext* e = ext_find(str_c(id));
    CHECK(e && e->on && e->only && e->sites.n == 1 && ext_has(e, EP_HISTORY));
    if (!e)
        return;
    CHECK_STR(kept(e, AREA_LOCAL, "trace"), S("1"));
    CHECK_STR(kept(e, AREA_SESSION, "s"), S(""));
    visit(A, "/p");
    EVAL("document.documentElement.dataset.end", "1");
    char dir[800];
    snprintf(dir, sizeof dir, "%s/extensions/%s", fx_profile, id);
    struct stat st;
    CHECK(!stat(dir, &st));
    ext_remove(e);
    CHECK(stat(dir, &st) && !exts.n);
    rest(50);
    visit(A, "/p");
    EVAL("document.documentElement.dataset.end + ''", "undefined");
}

/**
 * Install the extension and go through all of it.
 * @param apart (bool) pages are in processes of their own
 * @return (void)
 */
static void test_all(bool apart) {
    Ext* e = install(files, ARRAY_LEN(files));
    if (!e)
        return;
    char id[33];
    memcpy(id, e->id, sizeof id);
    printf("%s\n", apart ? "in processes of their own" : "in the browser");
    fflush(stdout);
    CHECK_STR(e->m->name, S("Tester"));
    while (app.wins.p[0]->tabs.n > 1)
        win_close_tab(app.wins.p[0], 0);
    visit(A, "/p");
    CHECK((page_process(front()->page) != 0) == apart);
    test_worlds(e);
    test_messages(e);
    test_apis(e);
    test_visited(e);
    test_apart();
    test_button(e);
    test_system(e);
    test_menus(e);
    test_asking(e);
    test_idle(e);
    test_private(e);
    test_spaces(e);
    test_user(e);
    CHECK((page_process(front()->page) != 0) == apart);
    app_free();
    begin();
    test_again(id);
}

/**
 * Test extensions in the real browser.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    UNUSED(argc);
    char path[700];
    fx_start(routes);
    test_all(false);
#if defined(__APPLE__) || defined(__linux__) || defined(__ANDROID__)
    snprintf(path, sizeof path, "%s", argv[0]);
    char* end = strstr(path, "tests/");
    CHECK(end != NULL);
    if (end) {
        snprintf(end, sizeof path - (size_t)(end - path), "browser-child");
        sandbox_set_program(path);
        setenv("BROWSER_PROCESSES", "1", 1);
        app_free();
        begin();
        test_all(true);
    }
#endif
    fx_end();
    TEST_DONE();
}
