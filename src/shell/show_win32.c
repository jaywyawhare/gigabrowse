#include "win32.h"
#include <stdio.h>

static ID3D11Device* device;
static ID3D11DeviceContext* context;
static bool no_gpu;

/**
 * Load a function of a DLL of the system; programs start without those that are missing.
 * @param dll (const WCHAR*)
 * @param name (const char*)
 * @return (FARPROC) or NULL
 */
FARPROC w32_load(const WCHAR* dll, const char* name) {
    HMODULE m = LoadLibraryExW(dll, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return m ? GetProcAddress(m, name) : NULL;
}

/**
 * Start Direct3D on the graphics processor, once for all windows.
 * @return (bool)
 */
static bool device_start(void) {
    if (device || no_gpu)
        return device != NULL;
    PFN_D3D11_CREATE_DEVICE make = NULL;
    FARPROC f = getenv("GIGA_GDI") ? NULL : w32_load(L"d3d11.dll", "D3D11CreateDevice");
    memcpy(&make, &f, sizeof make);
    no_gpu = !make || FAILED(make(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL,
                                  D3D11_CREATE_DEVICE_BGRA_SUPPORT |
                                      D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS,
                                  NULL, 0, D3D11_SDK_VERSION, &device, NULL, &context));
    return !no_gpu;
}

/**
 * Release what the graphics processor holds of a window.
 * @param g (Gpu*)
 * @return (void)
 */
static void gpu_free(Gpu* g) {
    if (g->ready)
        CloseHandle(g->ready);
    if (g->chain)
        IDXGISwapChain2_Release(g->chain);
    *g = (Gpu){0};
}

/**
 * Give up Direct3D for all windows, as when the driver was replaced; `again` tries it anew.
 * @param again (bool)
 * @return (void)
 */
static void device_drop(bool again) {
    EACH_APP(a) {
        for (size_t i = 0; i < a->wins.n; i++)
            if (a->wins.p[i]->plat)
                gpu_free(&((PWin*)a->wins.p[i]->plat)->gpu);
    }
    if (context)
        ID3D11DeviceContext_Release(context);
    if (device)
        ID3D11Device_Release(device);
    context = NULL;
    device  = NULL;
    no_gpu  = !again;
}

/**
 * Return the factory of the adapter that the device is on.
 * @return (IDXGIFactory2*) or NULL
 */
static IDXGIFactory2* factory(void) {
    IDXGIDevice1* dxgi  = NULL;
    IDXGIAdapter* card  = NULL;
    IDXGIFactory2* made = NULL;
    if (SUCCEEDED(ID3D11Device_QueryInterface(device, &IID_IDXGIDevice1, (void**)&dxgi)) &&
        SUCCEEDED(IDXGIDevice1_GetAdapter(dxgi, &card)))
        IDXGIAdapter_GetParent(card, &IID_IDXGIFactory2, (void**)&made);
    if (card)
        IDXGIAdapter_Release(card);
    if (dxgi)
        IDXGIDevice1_Release(dxgi);
    return made;
}

/**
 * Make the chain of frames of a window.
 * @param p (PWin*)
 * @return (bool)
 */
static bool chain_start(PWin* p) {
    IDXGIFactory2* f    = device_start() ? factory() : NULL;
    IDXGISwapChain1* c1 = NULL;
    if (!f)
        return false;
    DXGI_SWAP_CHAIN_DESC1 d = {.Width       = (UINT)p->view.w,
                               .Height      = (UINT)p->view.h,
                               .Format      = DXGI_FORMAT_B8G8R8A8_UNORM,
                               .SampleDesc  = {1, 0},
                               .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
                               .BufferCount = 2,
                               .Scaling     = DXGI_SCALING_NONE,
                               .SwapEffect  = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL,
                               .AlphaMode   = DXGI_ALPHA_MODE_IGNORE,
                               .Flags       = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT};
    HRESULT r =
        IDXGIFactory2_CreateSwapChainForHwnd(f, (IUnknown*)device, p->hwnd, &d, NULL, NULL, &c1);
    IDXGIFactory2_MakeWindowAssociation(f, p->hwnd, DXGI_MWA_NO_ALT_ENTER);
    IDXGIFactory2_Release(f);
    if (FAILED(r))
        return false;
    r = IDXGISwapChain1_QueryInterface(c1, &IID_IDXGISwapChain2, (void**)&p->gpu.chain);
    IDXGISwapChain1_Release(c1);
    if (FAILED(r))
        return false;
    IDXGISwapChain2_SetMaximumFrameLatency(p->gpu.chain, 1);
    p->gpu.ready = IDXGISwapChain2_GetFrameLatencyWaitableObject(p->gpu.chain);
    p->gpu.w     = p->view.w;
    p->gpu.h     = p->view.h;
    p->gpu.last  = (RECT){0, 0, p->view.w, p->view.h};
    return true;
}

/**
 * Copy a part of the picture into the buffer that is shown next, and show it.
 * @param p (PWin*)
 * @param part (RECT) what is new since the last frame
 * @return (HRESULT)
 */
static HRESULT chain_show(PWin* p, RECT part) {
    Gpu* g              = &p->gpu;
    ID3D11Texture2D* to = NULL;
    if (g->w != p->view.w || g->h != p->view.h) {
        HRESULT r = IDXGISwapChain2_ResizeBuffers(
            g->chain, 0, (UINT)p->view.w, (UINT)p->view.h, DXGI_FORMAT_UNKNOWN,
            DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
        if (FAILED(r))
            return r;
        g->w    = p->view.w;
        g->h    = p->view.h;
        g->last = part = (RECT){0, 0, g->w, g->h};
    }
    RECT all;
    UnionRect(&all, &part, &g->last);
    HRESULT r = IDXGISwapChain2_GetBuffer(g->chain, 0, &IID_ID3D11Texture2D, (void**)&to);
    if (FAILED(r))
        return r;
    D3D11_BOX box = {(UINT)all.left, (UINT)all.top, 0, (UINT)all.right, (UINT)all.bottom, 1};
    ID3D11DeviceContext_UpdateSubresource(
        context, (ID3D11Resource*)to, 0, &box,
        p->view.px + (ptrdiff_t)all.top * p->view.stride + all.left, (UINT)p->view.stride * 4, 0);
    ID3D11Texture2D_Release(to);
    g->last                   = part;
    g->free                   = false;
    DXGI_PRESENT_PARAMETERS d = {.DirtyRectsCount = 1, .pDirtyRects = &part};
    return IDXGISwapChain2_Present1(g->chain, 0, 0, &d);
}

/**
 * Show a new part of the picture of a window.
 * @param p (PWin*)
 * @param part (const RECT*) device pixels; may reach over the edge
 * @return (void)
 */
void w32_show(PWin* p, const RECT* part) {
    RECT all = {0, 0, p->view.w, p->view.h}, r;
    if (!p->view.px || !IntersectRect(&r, part, &all))
        return;
    GdiFlush();
    for (int tries = 0; tries < 2 && !no_gpu; tries++) {
        if (!p->gpu.chain && !chain_start(p)) {
            device_drop(false);
            break;
        }
        HRESULT hr = chain_show(p, tries ? all : r);
        if (SUCCEEDED(hr))
            return;
        device_drop(tries == 0 &&
                    (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET));
    }
    HDC dc = GetDC(p->hwnd);
    BitBlt(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, p->dc, r.left, r.top, SRCCOPY);
    ReleaseDC(p->hwnd, dc);
}

/**
 * Free the picture of a window in memory.
 * @param p (PWin*)
 * @return (void)
 */
static void view_free(PWin* p) {
    if (p->dc)
        DeleteDC(p->dc);
    if (p->bitmap)
        DeleteObject(p->bitmap);
    p->dc     = NULL;
    p->bitmap = NULL;
    p->view   = (Surface){0};
}

/**
 * Make the picture of a window anew in another size.
 * @param p (PWin*)
 * @param w (int)
 * @param h (int)
 * @return (void)
 */
void w32_view_size(PWin* p, int w, int h) {
    view_free(p);
    BITMAPINFO info = {.bmiHeader = {.biSize        = sizeof info.bmiHeader,
                                     .biWidth       = w,
                                     .biHeight      = -h,
                                     .biPlanes      = 1,
                                     .biBitCount    = 32,
                                     .biCompression = BI_RGB}};
    void* px        = NULL;
    p->dc           = CreateCompatibleDC(NULL);
    p->bitmap       = CreateDIBSection(p->dc, &info, DIB_RGB_COLORS, &px, NULL, 0);
    if (!px)
        return;
    SelectObject(p->dc, p->bitmap);
    p->view = (Surface){.px = px, .w = w, .h = h, .stride = w};
}

/**
 * Free all that shows a window.
 * @param p (PWin*)
 * @return (void)
 */
void w32_show_free(PWin* p) {
    gpu_free(&p->gpu);
    view_free(p);
}

/**
 * Return the time between two frames of the screen that a window is on.
 * @param hwnd (HWND)
 * @return (f64) ms
 */
f64 w32_period(HWND hwnd) {
    static HMONITOR last;
    static f64 period = 1000. / 60, asked;
    HMONITOR on       = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (on == last && now_ms() - asked < 5000)
        return period;
    MONITORINFOEXW mi = {.cbSize = sizeof mi};
    DEVMODEW mode     = {.dmSize = sizeof mode};
    last              = on;
    asked             = now_ms();
    period            = 1000. / 60;
    if (GetMonitorInfoW(on, (MONITORINFO*)&mi) &&
        EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &mode) &&
        mode.dmDisplayFrequency > 1)
        period = 1000. / CLAMP((f64)mode.dmDisplayFrequency, 30, 500);
    return period;
}
