#include "win32.h"
#include "kit.h"
#include "mirror.h"
#include <uiautomationcore.h>
#include <uiautomationcoreapi.h>
#include <uiautomationclient.h>

enum { FACE_SIMPLE, FACE_PART, FACE_ROOT, FACE_INVOKE, FACE_VALUE, FACE_TOGGLE, FACE_PICK, FACE_N };

typedef struct Elem Elem;

typedef struct Face {
    const void* calls;
    Elem* e;
} Face;

typedef struct Ref {
    HitId h;
    const Node* node;
    u8 role;
} Ref;

struct Elem {
    Face face[FACE_N];
    LONG refs;
    HWND hwnd;
    Ref at;
};

typedef VEC(Ref) Refs;

static struct {
    Win* w;
    const Document* doc;
    f64 when;
    WebAx items;
} web;

static struct {
    LRESULT (*give)(HWND, WPARAM, LPARAM, IRawElementProviderSimple*);
    HRESULT (*host)(HWND, IRawElementProviderSimple**);
    HRESULT (*raise)(IRawElementProviderSimple*, EVENTID);
    HRESULT (*changed)(IRawElementProviderSimple*, enum StructureChangeType, int*, int);
    HRESULT (*say)(IRawElementProviderSimple*, enum NotificationKind, enum NotificationProcessing,
                   BSTR, BSTR);
    BOOL (*heard)(void);
} uia;

static const void* const* faces(void);

/**
 * Return the element behind an interface.
 * @param self (void*)
 * @return (Elem*)
 */
static Elem* elem(void* self) { return ((Face*)self)->e; }

/**
 * Return the window that an element belongs to.
 * @param e (const Elem*)
 * @return (Win*) NULL once it is closed
 */
static Win* win_of(const Elem* e) {
    PWin* p =
        w32_running && IsWindow(e->hwnd) ? (PWin*)GetWindowLongPtrW(e->hwnd, GWLP_USERDATA) : NULL;
    if (p && p->w)
        app_enter(p->w->owner);
    return p ? p->w : NULL;
}

/**
 * Make an element, held once.
 * @param hwnd (HWND)
 * @param at (Ref) kind H_NONE for the window itself
 * @return (Elem*)
 */
static Elem* elem_new(HWND hwnd, Ref at) {
    Elem* e = xcalloc(1, sizeof *e);
    for (int i = 0; i < FACE_N; i++)
        e->face[i] = (Face){faces()[i], e};
    e->refs = 1;
    e->hwnd = hwnd;
    e->at   = at;
    return e;
}

/**
 * Return the items of the page, collected again when it has changed.
 * @param w (Win*)
 * @return (const WebAx*)
 */
static const WebAx* page_items(Win* w) {
    static const WebAx none;
    Page* pg    = win_tab(w) ? win_tab(w)->page : NULL;
    Document* d = pg ? page_document(pg) : NULL;
    f64 age     = now_ms() - web.when;
    bool same   = web.w == w && web.doc == d;
    if (!d)
        return &none;
    if (app.in_page || (same && (age < 250 || (web.items.stamp == webax_stamp(pg) && age < 5000))))
        return same ? &web.items : &none;
    webax_free(&web.items);
    app.in_page++;
    webax_collect(pg, &web.items);
    app.in_page--;
    web.w    = w;
    web.doc  = d;
    web.when = now_ms();
    return &web.items;
}

/**
 * Return what the page says about an item.
 * @param w (Win*)
 * @param at (Ref)
 * @return (const WebAxItem*) NULL when it is gone
 */
static const WebAxItem* item(Win* w, Ref at) {
    const WebAx* l = page_items(w);
    for (size_t i = 0; i < l->n; i++)
        if (l->p[i].node == at.node && l->p[i].role == at.role)
            return &l->p[i];
    return NULL;
}

/**
 * List what is inside an element.
 * @param w (Win*)
 * @param at (Ref)
 * @param out (Refs*)
 * @return (void)
 */
static void kids(Win* w, Ref at, Refs* out) {
    if (at.h.kind == H_PAGE) {
        const WebAx* l      = page_items(w);
        const WebAxItem* of = at.node ? item(w, at) : NULL;
        if (at.node && !of)
            return;
        for (int i = of ? (int)(of - l->p) + 1 : 0, end = of ? of->end : (int)l->n; i < end;
             i = l->p[i].end)
            vec_push(out, ((Ref){{H_PAGE, 0}, l->p[i].node, l->p[i].role}));
        return;
    }
    HitIds v = {0};
    ax_kids(w, at.h, &v);
    for (size_t i = 0; i < v.n; i++)
        vec_push(out, ((Ref){.h = v.p[i]}));
    vec_free(&v);
}

/**
 * Return the element around another.
 * @param w (Win*)
 * @param at (Ref) not the window
 * @return (Ref)
 */
static Ref parent(Win* w, Ref at) {
    if (!at.node)
        return (Ref){.h = ax_parent_of(w, at.h)};
    const WebAxItem* it = item(w, at);
    if (!it || it->up < 0)
        return (Ref){.h = {H_PAGE, 0}};
    const WebAxItem* up = &page_items(w)->p[it->up];
    return (Ref){{H_PAGE, 0}, up->node, up->role};
}

/**
 * Tell whether two are the same.
 * @param a (Ref)
 * @param b (Ref)
 * @return (bool)
 */
static bool same(Ref a, Ref b) {
    return a.h.kind == b.h.kind && a.h.i == b.h.i && a.node == b.node && a.role == b.role;
}

/**
 * Return the place of an element.
 * @param w (Win*)
 * @param at (Ref)
 * @return (Rect) window points
 */
static Rect place(Win* w, Ref at) {
    const WebAxItem* it = at.node ? item(w, at) : NULL;
    if (at.node)
        return it ? webax_rect(w, it) : (Rect){0};
    return at.h.kind ? mirror_rect(w, ax_rect(w, at.h)) : (Rect){0, 0, w->w, w->h};
}

/**
 * Return the kind of control that an element is.
 * @param w (Win*)
 * @param at (Ref)
 * @return (LONG)
 */
static LONG type_of(Win* w, Ref at) {
    static const LONG items[] = {
        [WAX_NONE] = UIA_CustomControlTypeId,    [WAX_TEXT] = UIA_TextControlTypeId,
        [WAX_HEADING] = UIA_TextControlTypeId,   [WAX_LINK] = UIA_HyperlinkControlTypeId,
        [WAX_IMAGE] = UIA_ImageControlTypeId,    [WAX_BUTTON] = UIA_ButtonControlTypeId,
        [WAX_CHECK] = UIA_CheckBoxControlTypeId, [WAX_RADIO] = UIA_RadioButtonControlTypeId,
        [WAX_POPUP] = UIA_ComboBoxControlTypeId, [WAX_SLIDER] = UIA_SliderControlTypeId,
        [WAX_FIELD] = UIA_EditControlTypeId,     [WAX_AREA] = UIA_EditControlTypeId,
        [WAX_GROUP] = UIA_GroupControlTypeId,    [WAX_METER] = UIA_ProgressBarControlTypeId,
        [WAX_LINE] = UIA_SeparatorControlTypeId};

    static const struct {
        u8 aria;
        LONG type;
    } parts[] = {
        {ARIA_table, UIA_TableControlTypeId},     {ARIA_grid, UIA_DataGridControlTypeId},
        {ARIA_row, UIA_DataItemControlTypeId},    {ARIA_cell, UIA_DataItemControlTypeId},
        {ARIA_list, UIA_ListControlTypeId},       {ARIA_listitem, UIA_ListItemControlTypeId},
        {ARIA_toolbar, UIA_ToolBarControlTypeId}, {ARIA_tablist, UIA_TabControlTypeId},
        {ARIA_tree, UIA_TreeControlTypeId},       {ARIA_treeitem, UIA_TreeItemControlTypeId}};

    static const struct {
        const char* role;
        LONG type;
    } roles[] = {{"AXToolbar", UIA_ToolBarControlTypeId},
                 {"AXTabGroup", UIA_TabControlTypeId},
                 {"AXList", UIA_ListControlTypeId},
                 {"AXTextField", UIA_EditControlTypeId},
                 {"AXWebArea", UIA_DocumentControlTypeId},
                 {"AXMenuItem", UIA_ListItemControlTypeId},
                 {"AXStaticText", UIA_TextControlTypeId},
                 {"AXCheckBox", UIA_CheckBoxControlTypeId},
                 {"AXRadioButton", UIA_RadioButtonControlTypeId},
                 {"AXSplitter", UIA_ThumbControlTypeId},
                 {"AXButton", UIA_ButtonControlTypeId},
                 {"AXMenuButton", UIA_ButtonControlTypeId},
                 {"AXDisclosureTriangle", UIA_ButtonControlTypeId}};

    if (at.node && at.role != WAX_GROUP)
        return items[at.role];
    const WebAxItem* it = at.node ? item(w, at) : NULL;
    if (it)
        for (size_t i = 0; i < ARRAY_LEN(parts); i++)
            if (parts[i].aria == it->aria)
                return parts[i].type;
    if (at.node)
        return UIA_GroupControlTypeId;
    if (!at.h.kind)
        return UIA_WindowControlTypeId;
    if (at.h.kind == H_TAB)
        return UIA_TabItemControlTypeId;
    const char* role = ax_role_of(w, at.h);
    for (size_t i = 0; i < ARRAY_LEN(roles); i++)
        if (!strcmp(role, roles[i].role))
            return roles[i].type;
    return UIA_GroupControlTypeId;
}

/**
 * Tell whether an element supports what an interface is for.
 * @param e (const Elem*)
 * @param face (int)
 * @return (bool)
 */
static bool can(const Elem* e, int face) {
    Win* w = win_of(e);
    if (face == FACE_SIMPLE || face == FACE_PART)
        return true;
    if (!w || (!e->at.h.kind && face != FACE_ROOT))
        return false;
    LONG type = type_of(w, e->at);
    bool open = e->at.h.kind == H_FOLDER;
    switch (face) {
    case FACE_ROOT:
        return !e->at.h.kind;
    case FACE_INVOKE:
        return type == UIA_HyperlinkControlTypeId || type == UIA_ListItemControlTypeId ||
               type == UIA_ComboBoxControlTypeId || (type == UIA_ButtonControlTypeId && !open);
    case FACE_VALUE:
        return type == UIA_EditControlTypeId || type == UIA_DocumentControlTypeId ||
               type == UIA_SliderControlTypeId || type == UIA_ComboBoxControlTypeId;
    case FACE_TOGGLE:
        return type == UIA_CheckBoxControlTypeId || open;
    default:
        return type == UIA_RadioButtonControlTypeId || type == UIA_TabItemControlTypeId;
    }
}

/**
 * IUnknown: return another interface of the element.
 * @param self (void*)
 * @param iid (REFIID)
 * @param out (void**)
 * @return (HRESULT)
 */
static HRESULT query(void* self, REFIID iid, void** out) {
    static const IID* const ids[FACE_N] = {&IID_IRawElementProviderSimple,
                                           &IID_IRawElementProviderFragment,
                                           &IID_IRawElementProviderFragmentRoot,
                                           &IID_IInvokeProvider,
                                           &IID_IValueProvider,
                                           &IID_IToggleProvider,
                                           &IID_ISelectionItemProvider};
    Elem* e                             = elem(self);
    *out                                = NULL;
    if (IsEqualIID(iid, &IID_IUnknown))
        *out = &e->face[FACE_SIMPLE];
    for (int i = 0; i < FACE_N && !*out; i++)
        if (IsEqualIID(iid, ids[i]) && can(e, i))
            *out = &e->face[i];
    if (!*out)
        return E_NOINTERFACE;
    InterlockedIncrement(&e->refs);
    return S_OK;
}

/**
 * IUnknown: hold the element once more.
 * @param self (void*)
 * @return (ULONG)
 */
static ULONG hold(void* self) { return (ULONG)InterlockedIncrement(&elem(self)->refs); }

/**
 * IUnknown: let the element go.
 * @param self (void*)
 * @return (ULONG)
 */
static ULONG let_go(void* self) {
    LONG n = InterlockedDecrement(&elem(self)->refs);
    if (!n)
        free(elem(self));
    return (ULONG)n;
}

/**
 * Return an interface of a new element, for the caller to let go.
 * @param e (const Elem*) one of the same window
 * @param at (Ref)
 * @param face (int)
 * @return (void*)
 */
static void* give(const Elem* e, Ref at, int face) { return &elem_new(e->hwnd, at)->face[face]; }

/**
 * Say how the calls want to come: one at a time, on the thread of the windows.
 * @param self (void*)
 * @param out (enum ProviderOptions*)
 * @return (HRESULT)
 */
static HRESULT options(void* self, enum ProviderOptions* out) {
    *out = ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading;
    return S_OK;
}

/**
 * Return the interface for something that an element can do.
 * @param self (void*)
 * @param id (PATTERNID)
 * @param out (IUnknown**) NULL when it cannot
 * @return (HRESULT)
 */
static HRESULT pattern(void* self, PATTERNID id, IUnknown** out) {
    Elem* e  = elem(self);
    int face = id == UIA_InvokePatternId          ? FACE_INVOKE
               : id == UIA_ValuePatternId         ? FACE_VALUE
               : id == UIA_TogglePatternId        ? FACE_TOGGLE
               : id == UIA_SelectionItemPatternId ? FACE_PICK
                                                  : -1;
    *out     = NULL;
    if (face < 0 || !can(e, face))
        return S_OK;
    InterlockedIncrement(&e->refs);
    *out = (IUnknown*)&e->face[face];
    return S_OK;
}

/**
 * Return a text the way COM passes it.
 * @param s (Str)
 * @return (BSTR)
 */
static BSTR bstr(Str s) {
    WCHAR* t = w32_wide(s);
    BSTR out = SysAllocString(t);
    free(t);
    return out;
}

/**
 * Return the name of an element.
 * @param w (Win*)
 * @param at (Ref)
 * @return (BSTR)
 */
static BSTR name(Win* w, Ref at) {
    const WebAxItem* it = at.node ? item(w, at) : NULL;
    Buf b               = {0};
    if (it)
        buf_puts(&b, str_c(it->role == WAX_TEXT ? it->value : it->label));
    else if (!at.node && at.h.kind)
        ax_name(w, at.h, &b);
    BSTR out = bstr(buf_str(&b));
    buf_free(&b);
    return out;
}

/**
 * Return the element that has the keyboard.
 * @param w (Win*)
 * @return (Ref)
 */
static Ref focus_at(Win* w) {
    HitId h        = ax_focus(w);
    const WebAx* l = h.kind == H_PAGE ? page_items(w) : NULL;
    for (size_t i = 0; l && i < l->n; i++)
        if (l->p[i].focused)
            return (Ref){{H_PAGE, 0}, l->p[i].node, l->p[i].role};
    return (Ref){.h = h};
}

/**
 * Answer what is true or false of an element.
 * @param w (Win*)
 * @param at (Ref)
 * @param id (PROPERTYID)
 * @return (int) -1 when that is not known here
 */
static int yes(Win* w, Ref at, PROPERTYID id) {
    const WebAxItem* it = at.node ? item(w, at) : NULL;
    switch (id) {
    case UIA_IsControlElementPropertyId:
    case UIA_IsContentElementPropertyId:
        return at.h.kind != H_GROUP || id == UIA_IsControlElementPropertyId;
    case UIA_IsKeyboardFocusablePropertyId:
        return at.node ? at.role >= WAX_LINK && at.role != WAX_IMAGE
                       : at.h.kind == H_PAGE || ax_can_focus(at.h);
    case UIA_HasKeyboardFocusPropertyId:
        return GetForegroundWindow() == ((PWin*)w->plat)->hwnd && same(at, focus_at(w));
    case UIA_IsEnabledPropertyId:
        return at.node ? it && !it->disabled : !at.h.kind || ax_enabled_at(w, at.h);
    case UIA_IsOffscreenPropertyId: {
        Rect r = place(w, at);
        return rect_empty(r) || r.x >= w->w || r.y >= w->h || r.x + r.w <= 0 || r.y + r.h <= 0;
    }
    default:
        return -1;
    }
}

/**
 * Return a property of an element.
 * @param self (void*)
 * @param id (PROPERTYID)
 * @param out (VARIANT*) empty: the system decides
 * @return (HRESULT)
 */
static HRESULT property(void* self, PROPERTYID id, VARIANT* out) {
    Elem* e = elem(self);
    Win* w  = win_of(e);
    out->vt = VT_EMPTY;
    if (!w)
        return UIA_E_ELEMENTNOTAVAILABLE;
    if (!e->at.h.kind && id != UIA_NamePropertyId && id != UIA_ControlTypePropertyId)
        return S_OK;
    const WebAxItem* it = e->at.role == WAX_HEADING ? item(w, e->at) : NULL;
    if (id == UIA_NamePropertyId && e->at.h.kind) {
        out->vt      = VT_BSTR;
        out->bstrVal = name(w, e->at);
    } else if (id == UIA_ControlTypePropertyId) {
        out->vt   = VT_I4;
        out->lVal = type_of(w, e->at);
    } else if (id == UIA_HeadingLevelPropertyId && it) {
        out->vt   = VT_I4;
        out->lVal = HeadingLevel_None + CLAMP(it->level, 1, 9);
    } else if (yes(w, e->at, id) >= 0) {
        out->vt      = VT_BOOL;
        out->boolVal = yes(w, e->at, id) ? VARIANT_TRUE : VARIANT_FALSE;
    }
    return S_OK;
}

/**
 * Return what the system itself provides for the window.
 * @param self (void*)
 * @param out (IRawElementProviderSimple**) NULL for all below it
 * @return (HRESULT)
 */
static HRESULT host(void* self, IRawElementProviderSimple** out) {
    Elem* e = elem(self);
    *out    = NULL;
    return e->at.h.kind || !uia.host ? S_OK : uia.host(e->hwnd, out);
}

/**
 * Go to an element beside, above or below.
 * @param self (void*)
 * @param dir (enum NavigateDirection)
 * @param out (IRawElementProviderFragment**) NULL at the end
 * @return (HRESULT)
 */
static HRESULT navigate(void* self, enum NavigateDirection dir, IRawElementProviderFragment** out) {
    Elem* e = elem(self);
    Win* w  = win_of(e);
    Refs l  = {0};
    *out    = NULL;
    if (!w)
        return UIA_E_ELEMENTNOTAVAILABLE;
    bool down = dir == NavigateDirection_FirstChild || dir == NavigateDirection_LastChild;
    if (!down && !e->at.h.kind)
        return S_OK;
    if (dir == NavigateDirection_Parent) {
        *out = give(e, parent(w, e->at), FACE_PART);
        return S_OK;
    }
    kids(w, down ? e->at : parent(w, e->at), &l);
    size_t i = dir == NavigateDirection_LastChild ? l.n - 1 : 0;
    if (!down) {
        while (i < l.n && !same(l.p[i], e->at))
            i++;
        if (i < l.n)
            i += dir == NavigateDirection_NextSibling ? 1 : (size_t)-1;
    }
    if (i < l.n)
        *out = give(e, l.p[i], FACE_PART);
    vec_free(&l);
    return S_OK;
}

/**
 * Return numbers that no other element of the window has.
 * @param self (void*)
 * @param out (SAFEARRAY**)
 * @return (HRESULT)
 */
static HRESULT runtime_id(void* self, SAFEARRAY** out) {
    Elem* e = elem(self);
    u64 n   = (u64)(uintptr_t)e->at.node;
    int v[] = {UiaAppendRuntimeId, e->at.h.kind,          e->at.h.i,
               e->at.role,         (int)(n & 0xFFFFFFFF), (int)(n >> 32)};
    *out    = NULL;
    if (!e->at.h.kind)
        return S_OK;
    *out = SafeArrayCreateVector(VT_I4, 0, ARRAY_LEN(v));
    for (LONG i = 0; *out && i < (LONG)ARRAY_LEN(v); i++)
        SafeArrayPutElement(*out, &i, &v[i]);
    return *out ? S_OK : E_OUTOFMEMORY;
}

/**
 * Return the place of an element on the screen.
 * @param self (void*)
 * @param out (struct UiaRect*)
 * @return (HRESULT)
 */
static HRESULT bounds(void* self, struct UiaRect* out) {
    Elem* e = elem(self);
    Win* w  = win_of(e);
    POINT o = {0, 0};
    *out    = (struct UiaRect){0};
    if (!w)
        return UIA_E_ELEMENTNOTAVAILABLE;
    Rect r = place(w, e->at);
    if (rect_empty(r))
        return S_OK;
    ClientToScreen(e->hwnd, &o);
    *out = (struct UiaRect){o.x + r.x * w->dpr, o.y + r.y * w->dpr, r.w * w->dpr, r.h * w->dpr};
    return S_OK;
}

/**
 * Return other windows inside this element: there are none.
 * @param self (void*)
 * @param out (SAFEARRAY**)
 * @return (HRESULT)
 */
static HRESULT embedded(void* self, SAFEARRAY** out) {
    *out = NULL;
    return S_OK;
}

/**
 * Have the loop press or focus an element: a press can open a menu, and the program that asks for
 * it must not wait until that is closed.
 * @param e (const Elem*)
 * @param focus (bool) no press
 * @return (HRESULT)
 */
static HRESULT later(const Elem* e, bool focus) {
    Win* w = win_of(e);
    if (!w || (e->at.node && !item(w, e->at)))
        return UIA_E_ELEMENTNOTAVAILABLE;
    Elem* job = elem_new(e->hwnd, e->at);
    if (!PostMessageW(e->hwnd, W32_UIA_ACT, focus, (LPARAM)job))
        free(job);
    return S_OK;
}

/**
 * Give an element the keyboard.
 * @param self (void*)
 * @return (HRESULT)
 */
static HRESULT set_focus(void* self) { return later(elem(self), true); }

/**
 * Return the window that an element is in.
 * @param self (void*)
 * @param out (IRawElementProviderFragmentRoot**)
 * @return (HRESULT)
 */
static HRESULT root(void* self, IRawElementProviderFragmentRoot** out) {
    *out = give(elem(self), (Ref){0}, FACE_ROOT);
    return S_OK;
}

/**
 * Return the innermost element at a point of the screen.
 * @param self (void*)
 * @param x (double)
 * @param y (double)
 * @param out (IRawElementProviderFragment**)
 * @return (HRESULT)
 */
static HRESULT from_point(void* self, double x, double y, IRawElementProviderFragment** out) {
    Elem* e  = elem(self);
    Win* w   = win_of(e);
    POINT pt = {(LONG)x, (LONG)y};
    Ref at   = {0};
    *out     = NULL;
    if (!w)
        return UIA_E_ELEMENTNOTAVAILABLE;
    ScreenToClient(e->hwnd, &pt);
    for (int depth = 0; depth < 8; depth++) {
        Refs l   = {0};
        size_t i = 0;
        kids(w, at, &l);
        for (i = l.n; i > 0; i--)
            if (in(place(w, l.p[i - 1]), (f32)pt.x / w->dpr, (f32)pt.y / w->dpr))
                break;
        if (i)
            at = l.p[i - 1];
        vec_free(&l);
        if (!i)
            break;
    }
    *out = give(e, at, FACE_PART);
    return S_OK;
}

/**
 * Return the element that has the keyboard.
 * @param self (void*)
 * @param out (IRawElementProviderFragment**)
 * @return (HRESULT)
 */
static HRESULT get_focus(void* self, IRawElementProviderFragment** out) {
    Elem* e = elem(self);
    Win* w  = win_of(e);
    *out    = NULL;
    if (!w)
        return UIA_E_ELEMENTNOTAVAILABLE;
    *out = give(e, focus_at(w), FACE_PART);
    return S_OK;
}

/**
 * Press an element.
 * @param self (void*)
 * @return (HRESULT)
 */
static HRESULT press(void* self) { return later(elem(self), false); }

/**
 * Refuse a new value: fields are filled by typing.
 * @param self (void*)
 * @param text (LPCWSTR)
 * @return (HRESULT)
 */
static HRESULT set_value(void* self, LPCWSTR text) { return UIA_E_INVALIDOPERATION; }

/**
 * Return the text of a field, or the address of a page.
 * @param self (void*)
 * @param out (BSTR*)
 * @return (HRESULT)
 */
static HRESULT value(void* self, BSTR* out) {
    Elem* e = elem(self);
    Win* w  = win_of(e);
    Buf b   = {0};
    *out    = NULL;
    if (!w)
        return UIA_E_ELEMENTNOTAVAILABLE;
    const WebAxItem* it = e->at.node ? item(w, e->at) : NULL;
    if (it)
        buf_puts(&b, str_c(it->value ? it->value : ""));
    else if (e->at.h.kind == H_PAGE && win_tab(w))
        buf_puts(&b, str_c(win_tab(w)->url));
    else if (!e->at.node)
        ax_text(w, e->at.h, &b);
    *out = bstr(buf_str(&b));
    buf_free(&b);
    return S_OK;
}

/**
 * Say that a value cannot be set from outside.
 * @param self (void*)
 * @param out (BOOL*)
 * @return (HRESULT)
 */
static HRESULT read_only(void* self, BOOL* out) {
    *out = TRUE;
    return S_OK;
}

/**
 * Tell whether an element is on or selected.
 * @param e (const Elem*)
 * @return (bool)
 */
static bool on(const Elem* e) {
    Win* w              = win_of(e);
    const WebAxItem* it = w && e->at.node ? item(w, e->at) : NULL;
    if (!w || e->at.node)
        return it && it->on;
    return ax_on(w, e->at.h) == 1 || ax_selected(w, e->at.h);
}

/**
 * Return whether a box is checked.
 * @param self (void*)
 * @param out (enum ToggleState*)
 * @return (HRESULT)
 */
static HRESULT toggle_state(void* self, enum ToggleState* out) {
    *out = on(elem(self)) ? ToggleState_On : ToggleState_Off;
    return S_OK;
}

/**
 * Refuse to select nothing or more than one.
 * @param self (void*)
 * @return (HRESULT)
 */
static HRESULT not_one(void* self) { return UIA_E_INVALIDOPERATION; }

/**
 * Return whether a tab or a choice is the selected one.
 * @param self (void*)
 * @param out (BOOL*)
 * @return (HRESULT)
 */
static HRESULT picked(void* self, BOOL* out) {
    *out = on(elem(self));
    return S_OK;
}

/**
 * Return the group that a choice is made in.
 * @param self (void*)
 * @param out (IRawElementProviderSimple**)
 * @return (HRESULT)
 */
static HRESULT group(void* self, IRawElementProviderSimple** out) {
    Elem* e = elem(self);
    Win* w  = win_of(e);
    *out    = w && e->at.h.kind ? give(e, parent(w, e->at), FACE_SIMPLE) : NULL;
    return S_OK;
}

/**
 * Return the functions of every interface, in the order that the system expects.
 * @return (const void* const*)
 */
static const void* const* faces(void) {
#define UNKNOWN (const void*)query, (const void*)hold, (const void*)let_go
    static const void* const simple[] = {UNKNOWN, (const void*)options, (const void*)pattern,
                                         (const void*)property, (const void*)host};
    static const void* const part[]   = {UNKNOWN,
                                         (const void*)navigate,
                                         (const void*)runtime_id,
                                         (const void*)bounds,
                                         (const void*)embedded,
                                         (const void*)set_focus,
                                         (const void*)root};
    static const void* const top[]    = {UNKNOWN, (const void*)from_point, (const void*)get_focus};
    static const void* const invoke[] = {UNKNOWN, (const void*)press};
    static const void* const text[]   = {UNKNOWN, (const void*)set_value, (const void*)value,
                                         (const void*)read_only};
    static const void* const toggle[] = {UNKNOWN, (const void*)press, (const void*)toggle_state};
    static const void* const pick[]   = {UNKNOWN,
                                         (const void*)press,
                                         (const void*)not_one,
                                         (const void*)not_one,
                                         (const void*)picked,
                                         (const void*)group};
    static const void* const all[FACE_N] = {simple, part, top, invoke, text, toggle, pick};
#undef UNKNOWN
    return all;
}

/**
 * Load the library of the system.
 * @return (bool)
 */
static bool load(void) {
    static bool tried;
    HMODULE m =
        tried ? NULL : LoadLibraryExW(L"uiautomationcore.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    tried = true;
    if (m) {
        uia.host    = (void*)GetProcAddress(m, "UiaHostProviderFromHwnd");
        uia.raise   = (void*)GetProcAddress(m, "UiaRaiseAutomationEvent");
        uia.changed = (void*)GetProcAddress(m, "UiaRaiseStructureChangedEvent");
        uia.say     = (void*)GetProcAddress(m, "UiaRaiseNotificationEvent");
        uia.heard   = (void*)GetProcAddress(m, "UiaClientsAreListening");
        uia.give    = (void*)GetProcAddress(m, "UiaReturnRawElementProvider");
    }
    return uia.give && uia.host;
}

/**
 * Answer a program that asks for the elements of a window.
 * @param p (PWin*)
 * @param wp (WPARAM)
 * @param lp (LPARAM)
 * @return (LRESULT) 0: it wants something else, or there is nothing to give
 */
LRESULT w32_uia(PWin* p, WPARAM wp, LPARAM lp) {
    if ((LONG)lp != UiaRootObjectId || !load())
        return 0;
    Elem* e     = elem_new(p->hwnd, (Ref){0});
    LRESULT out = uia.give(p->hwnd, wp, lp, (void*)&e->face[FACE_SIMPLE]);
    p->asked    = true;
    let_go(e->face);
    return out;
}

/**
 * Press or focus what a program asked for.
 * @param p (PWin*)
 * @param focus (bool)
 * @param job (LPARAM) from later
 * @return (void)
 */
void w32_uia_act(PWin* p, bool focus, LPARAM job) {
    Elem* e = (Elem*)job;
    Ref at  = e->at;
    let_go(e->face);
    if (app.in_page)
        return;
    if (at.node)
        win_web_press(p->w, at.node, focus);
    else if (focus && ax_can_focus(at.h))
        access_enter(p->w, at.h);
    else if (!focus)
        win_press(p->w, at.h);
    plat_wake();
}

/**
 * Take the elements of a window away before it closes.
 * @param p (PWin*)
 * @return (void)
 */
void w32_uia_off(PWin* p) {
    if (p->asked)
        uia.give(p->hwnd, 0, 0, NULL);
    webax_free(&web.items);
    web.w = NULL;
}

/**
 * Tell whether there is somebody to tell about a window.
 * @param w (Win*) or NULL
 * @return (bool)
 */
static bool heard(Win* w) {
    PWin* p = w ? w->plat : NULL;
    return p && p->asked && uia.heard && uia.heard();
}

/**
 * Tell assistive technology that the focus or the active tab has moved.
 * @param w (Win*)
 * @return (void)
 */
void plat_ax_changed(Win* w) {
    KEEP_APP;
    if (!heard(w) || !uia.raise)
        return;
    web.when = 0;
    Elem* e  = elem_new(((PWin*)w->plat)->hwnd, focus_at(w));
    uia.raise((void*)&e->face[FACE_SIMPLE], UIA_AutomationFocusChangedEventId);
    let_go(e->face);
}

/**
 * Tell assistive technology that the active tab has another document or has finished loading it.
 * @param w (Win*)
 * @return (void)
 */
void plat_ax_loaded(Win* w) {
    KEEP_APP;
    if (!heard(w) || !uia.changed)
        return;
    web.when = 0;
    Elem* e  = elem_new(((PWin*)w->plat)->hwnd, (Ref){.h = {H_PAGE, 0}});
    uia.changed((void*)&e->face[FACE_SIMPLE], StructureChangeType_ChildrenInvalidated, NULL, 0);
    let_go(e->face);
}

/**
 * Have a screen reader speak a text, after what it is saying.
 * @param w (Win*)
 * @param text (const char*)
 * @return (void)
 */
void plat_ax_say(Win* w, const char* text) {
    KEEP_APP;
    if (!heard(w) || !uia.say)
        return;
    Elem* e = elem_new(((PWin*)w->plat)->hwnd, (Ref){0});
    BSTR s = bstr(str_c(text)), id = SysAllocString(L"status");
    uia.say((void*)&e->face[FACE_SIMPLE], NotificationKind_Other, NotificationProcessing_All, s,
            id);
    SysFreeString(s);
    SysFreeString(id);
    let_go(e->face);
}
