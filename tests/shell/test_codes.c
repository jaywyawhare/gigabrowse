#include "../../src/shell/sync.h"
#include "../../src/shell/window_priv.h"
#define plat_dialog answer_dialog
static int answer_dialog(Win* win, int kind, const char* heading, Str msg, Str deflt, Buf* out,
                         bool* suppress);
#include "../../src/shell/codes.c"
#undef plat_dialog
#include "ext_app.h"

#define MESSAGE "Your code is 482 913. Do not share it"

static int answer, dialogs;
static const char *host_asked = "localhost", *said = "bank.test";

/**
 * Stand in for plat_dialog.
 * @param win (Win*)
 * @param kind (int)
 * @param heading (const char*)
 * @param msg (Str)
 * @param deflt (Str)
 * @param out (Buf*)
 * @param suppress (bool*)
 * @return (int)
 */
static int answer_dialog(Win* win, int kind, const char* heading, Str msg, Str deflt, Buf* out,
                         bool* suppress) {
    UNUSED(win);
    UNUSED(deflt);
    UNUSED(out);
    UNUSED(suppress);
    CHECK(kind == DIALOG_CODE && strstr(heading, host_asked) && str_find(msg, str_c(said)) >= 0);
    CHECK(!strcmp(dialog_title(kind, true), "Give Code"));
    dialogs++;
    return answer;
}

#define ONE(id) "<input id=" id " size=1 maxlength=1 inputmode=numeric>"
#define HEAD "<!doctype html><body style='margin:30px'><script>var log=[];</script>"
#define ROW ONE("a") ONE("b") ONE("c") ONE("d") ONE("e") ONE("f")
#define JOINED "a.value+b.value+c.value+d.value+e.value+f.value"
static Route routes[] = {
    {"/one", "text/html",
     HEAD "<input id=c autocomplete=one-time-code><input id=n name=city><script>"
          "c.onpaste=e=>log.push(e.clipboardData.getData('text'))</script>",
     0, 0, 0, 0},
    {"/row", "text/html", HEAD "<form>" ROW "</form>", 0, 0, 0, 0},
    {"/own", "text/html",
     HEAD "<form>" ROW "</form><script>a.onpaste=e=>{e.preventDefault();"
          "log.push(e.clipboardData.getData('text'))}</script>",
     0, 0, 0, 0},
    {"/framed", "text/html",
     HEAD "<script>got=text='';onmessage=e=>e.data[0]=='='?text=e.data:got=e.data;document.write('<"
          "iframe id=f src=//127.0.0.1:'"
          "+location.port+'/inner>')</script>",
     0, 0, 0, 0},
    {"/inner", "text/html",
     HEAD "<form>" ROW "</form><script>onmessage=()=>{a.focus();parent.postMessage('in','*')};"
          "a.onpaste=e=>parent.postMessage('='+e.clipboardData.getData('text'),'*');"
          "oninput=()=>parent.postMessage(" JOINED ",'*')</script>",
     0, 0, 0, 0},
    {"/four", "text/html", HEAD "<input id=c name=otp maxlength=4>", 0, 0, 0, 0},
    {0}};

/**
 * Give a field of the page the focus and paste a text there.
 * @param id (const char*)
 * @param text (Str)
 * @param cmd (const char*)
 * @return (void)
 */
static void paste(const char* id, Str text, const char* cmd) {
    char js[60];
    Win* w = app.wins.p[0];
    win_focus(w, FOCUS_PAGE);
    snprintf(js, sizeof js, "%s.focus(),document.activeElement.id", id);
    EVAL(js, id);
    rest(60);
    plat_clip_write(text);
    win_edit(w, cmd);
    rest(20);
}

/**
 * Paste messages into fields of pages.
 * @return (void)
 */
static void test_pages(void) {
    Win* w = app.wins.p[0];
    visit("localhost", "/one");
    paste("c", S(MESSAGE), "paste");
    EVAL("c.value", "482913");
    EVAL("log.join()", "482913");
    win_edit(w, "undo");
    EVAL("c.value", MESSAGE);
    win_edit(w, "undo");
    EVAL("c.value", "");
    win_edit(w, "redo");
    win_edit(w, "redo");
    EVAL("c.value", "482913");
    paste("n", S(MESSAGE), "paste");
    EVAL("n.value", MESSAGE);
    visit("localhost", "/one");
    paste("c", S(MESSAGE), "pasteAsPlainText");
    EVAL("c.value", MESSAGE);
    visit("localhost", "/one");
    paste("c", S("Codes: 111222, 333444"), "paste");
    EVAL("c.value", "Codes: 111222, 333444");

    visit("localhost", "/row");
    paste("a", S("G-482913 is your Acme verification code."), "paste");
    EVAL(JOINED, "482913");
    visit("localhost", "/row");
    paste("a", S(""), "selectAll");
    win_insert_text(w, S("771204"));
    EVAL(JOINED, "771204");
    visit("localhost", "/row");
    paste("a", S("Your temporary Acme sign-in code is K7Q-2MX."), "paste");
    EVAL(JOINED, "K7Q2MX");
    visit("localhost", "/own");
    paste("a", S(MESSAGE), "paste");
    EVAL("log.join()+" JOINED, "482913");
    visit("localhost", "/four");
    paste("c", S(MESSAGE), "paste");
    EVAL("c.value", "Your");
}

/**
 * A code that says that it is for another site goes there only when the user wants that.
 * @return (void)
 */
static void test_sites(void) {
    CHECK(!dialogs);
    visit("localhost", "/one");
    paste("c", S("Your code is 482913\n@bank.test #482913"), "paste");
    CHECK(dialogs == 1);
    EVAL("c.value", "");
    answer = 1;
    paste("c", S("Your code is 482913\n@bank.test #482913"), "paste");
    CHECK(dialogs == 2);
    EVAL("c.value", "482913");
    visit("localhost", "/one");
    paste("c", S("Your code is 482913\n@localhost #482913"), "paste");
    CHECK(dialogs == 2);
    EVAL("c.value", "482913");
}

/**
 * A code that the system types into a frame of another site is typed as anything else is, and not
 * spread over its fields.
 * @return (void)
 */
static void test_frame(void) {
    Win* w = app.wins.p[0];
    visit("localhost", "/framed");
    win_focus(w, FOCUS_PAGE);
    EVAL("f.focus(),f.contentWindow.postMessage('go','*'),document.activeElement.id", "f");
    EVAL("got", "in");
    rest(60);
    win_insert_text(w, S("771204"));
    EVAL("got", "7");
}

/**
 * A message that names no site gives its code to a frame of another site only when the user wants
 * that.
 * @return (void)
 */
static void test_unnamed(void) {
    Win* w     = app.wins.p[0];
    host_asked = "127.0.0.1";
    said       = "does not say";
    answer     = 0;
    visit("localhost", "/framed");
    win_focus(w, FOCUS_PAGE);
    EVAL("f.focus(),f.contentWindow.postMessage('go','*'),document.activeElement.id", "f");
    EVAL("got", "in");
    rest(60);
    const int before = dialogs;
    plat_clip_write(S(MESSAGE));
    win_edit(w, "paste");
    rest(100);
    CHECK(dialogs == before + 1);
    EVAL("got", "in");
    answer = 1;
    win_edit(w, "paste");
    rest(100);
    CHECK(dialogs == before + 2);
    EVAL("got", "482913");
    EVAL("text", "=482913");
}

/**
 * A pasted text with one link offers that link first.
 * @return (void)
 */
static void test_address(void) {
    static const struct {
        const char *text, *link;
    } of[] = {{"Your parcel: https://shop.test/p/8, see you", "https://shop.test/p/8"},
              {"look amzn.in/d/8xKq2", "https://amzn.in/d/8xKq2"},
              {"see https://a.test/1 or https://b.test/2", NULL},
              {"nothing of the kind", NULL}};

    Win* w = app.wins.p[0];
    for (size_t i = 0; i < ARRAY_LEN(of); i++) {
        win_focus(w, FOCUS_ADDR);
        win_edit(w, "selectAll");
        plat_clip_write(str_c(of[i].text));
        win_edit(w, "paste");
        CHECK(w->omni.open && w->omni.n > 0 && !w->omni.sel);
        CHECK((w->omni.s[0].kind == SUG_URL) == (of[i].link != NULL));
        if (of[i].link)
            CHECK_STR(str_c(w->omni.s[0].url), str_c(of[i].link));
        CHECK_STR(buf_str(&win_tab(w)->addr.text), str_c(of[i].text));
    }
    win_focus(w, FOCUS_PAGE);
}

/**
 * Tell which page other devices may have.
 * @param want (const char*) the end of its address; NULL: none
 * @param line (int)
 * @return (void)
 */
static void offered(const char* want, int line) {
    Buf b          = {0};
    const bool any = handoff_page(&b);
    CHECK(any == (want != NULL) && (!any || str_ends(buf_str(&b), str_c(want))));
    if (any != (want != NULL))
        fprintf(stderr, "in line %d\n", line);
    buf_free(&b);
}

/**
 * Nothing is offered by itself, and nothing private ever.
 * @return (void)
 */
static void test_handoff(void) {
    Win* w = app.wins.p[0];
    visit("localhost", "/one");
    offered(NULL, __LINE__);
    CHECK(!app.prof.set.handoff);
    app.prof.set.handoff = true;
    offered("/one", __LINE__);
    vec_push(&app.prof.set.spaces, (Space){.name = str_dupz(S("Home"))});
    vec_push(&app.prof.set.spaces, (Space){.name = str_dupz(S("Work"))});
    locks_set(w, w->space, 5);
    CHECK(space_quiet(w->space));
    offered(NULL, __LINE__);
    locks_set(w, w->space, 0);
    offered("/one", __LINE__);
    win_navigate(w, S("about:settings"));
    rest(50);
    offered(NULL, __LINE__);
    visit("localhost", "/one");
    private_window(S(""));
    app_enter(app_ahead());
    CHECK(app.prof.incognito);
    offered(NULL, __LINE__);
    plat_window_close(app.wins.p[0]);
    app_enter(app_home());
    rest(50);
}

/**
 * Run the tests.
 * @return (int)
 */
int main(void) {
    secret_stand_in.owner = true;
    fx_folder(fx_dir);
    setenv("HOME", fx_dir, 1);
    CHECK(scratch_free(fx_dir));
    fx_start(routes);
    test_pages();
    test_sites();
    test_frame();
    test_unnamed();
    test_address();
    test_handoff();
    fx_end();
    TEST_DONE();
}
