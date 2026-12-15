#define UNICODE
#define _UNICODE
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include "nonagon.h"

#define N_SIDES   9
#define DIAMETER  234
#define RADIUS    (DIAMETER / 2)
#define WIN       DIAMETER
#define FADE_NEAR 3
#define FADE_FAR  44
#define SS        4

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ---- рендер-ядро: без изменений ---- */

static void hsv_to_rgb(double h, double s, double v,
                       unsigned char *r, unsigned char *g, unsigned char *b)
{
    double c = v * s;
    double x = c * (1.0 - fabs(fmod(h / 60.0, 2.0) - 1.0));
    double m = v - c;
    double r1, g1, b1;
    if      (h >=   0 && h <  60) { r1 = c; g1 = x; b1 = 0; }
    else if (h >=  60 && h < 120) { r1 = x; g1 = c; b1 = 0; }
    else if (h >= 120 && h < 180) { r1 = 0; g1 = c; b1 = x; }
    else if (h >= 180 && h < 240) { r1 = 0; g1 = x; b1 = c; }
    else if (h >= 240 && h < 300) { r1 = x; g1 = 0; b1 = c; }
    else                          { r1 = c; g1 = 0; b1 = x; }
    *r = (unsigned char)((r1 + m) * 255);
    *g = (unsigned char)((g1 + m) * 255);
    *b = (unsigned char)((b1 + m) * 255);
}

static double seg_dist(double px, double py,
                       double ax, double ay, double bx, double by)
{
    double dx = bx - ax, dy = by - ay;
    double t = ((px - ax) * dx + (py - ay) * dy) / (dx * dx + dy * dy);
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    return hypot(px - (ax + t * dx), py - (ay + t * dy));
}

static double clamp01(double v)
{
    if (v < 0) return 0;
    if (v > 1) return 1;
    return v;
}

static double smoothstep(double edge0, double edge1, double x)
{
    double u = clamp01((x - edge0) / (edge1 - edge0));
    return u * u * (3.0 - 2.0 * u);
}

static double vx[N_SIDES], vy[N_SIDES];

typedef struct { int y0, y1; char *data; } job_t;

static DWORD WINAPI render_rows(LPVOID arg)
{
    job_t *j = arg;
    for (int y = j->y0; y < j->y1; y++)
        for (int x = 0; x < WIN; x++) {
            double accR = 0, accG = 0, accB = 0, accA = 0;
            for (int sy = 0; sy < SS; sy++)
                for (int sx = 0; sx < SS; sx++) {
                    double px = x + (sx + 0.5) / SS;
                    double py = y + (sy + 0.5) / SS;
                    int inside = 1;
                    double dist = 1e9;
                    for (int i = 0; i < N_SIDES; i++) {
                        int jn = (i + 1) % N_SIDES;
                        double cross = (vx[jn] - vx[i]) * (py - vy[i])
                                     - (vy[jn] - vy[i]) * (px - vx[i]);
                        if (cross < 0) inside = 0;
                        double d = seg_dist(px, py, vx[i], vy[i], vx[jn], vy[jn]);
                        if (d < dist) dist = d;
                    }
                    if (!inside) continue;
                    double alpha = smoothstep(FADE_NEAR, FADE_FAR, dist);

                    double dx = px - RADIUS;
                    double dy = py - RADIUS;
                    double dist_c = sqrt(dx * dx + dy * dy);
                    double angle = atan2(dy, dx) * 180.0 / M_PI;
                    angle += 30.0;              /* границы секторов на вершины */
                    if (angle < 0)     angle += 360.0;
                    if (angle >= 360.0) angle -= 360.0;
                    double sat = clamp01(dist_c / RADIUS);

                    unsigned char r, g, b;
                    hsv_to_rgb(angle, sat, 1.0, &r, &g, &b);
                    accR += r * alpha;      /* premultiplied alpha */
                    accG += g * alpha;
                    accB += b * alpha;
                    accA += alpha;
                }
            double inv = 1.0 / (SS * SS);
            accR *= inv; accG *= inv; accB *= inv; accA *= inv;
            unsigned char *p = (unsigned char *)j->data + 4 * (y * WIN + x);
            int ir = (int)(accR + 0.5), ig = (int)(accG + 0.5);
            int ib = (int)(accB + 0.5), ia = (int)(accA * 255 + 0.5);
            if (ir > 255) ir = 255;
            if (ig > 255) ig = 255;
            if (ib > 255) ib = 255;
            p[0] = (unsigned char)ib;   /* B */
            p[1] = (unsigned char)ig;   /* G */
            p[2] = (unsigned char)ir;   /* R */
            p[3] = (unsigned char)ia;   /* A */
        }
    return 0;
}

typedef struct {
    HWND hwnd;
    HHOOK kbhook;
    HANDLE ev_handle;
    DWORD  ev_tid;
    CRITICAL_SECTION lock;
    volatile LONG running;
    int wx, wy;
} nonagon_t;

static nonagon_t *g_n;   /* для клавиатурного хука (один инстанс на процесс) */

static LRESULT CALLBACK kbd_hook(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && wp == WM_KEYDOWN && g_n) {
        KBDLLHOOKSTRUCT *k = (KBDLLHOOKSTRUCT *)lp;
        if (k->vkCode == VK_ESCAPE && g_n->running) {
            InterlockedExchange(&g_n->running, 0);
            PostThreadMessageW(g_n->ev_tid, WM_QUIT, 0, 0);
        }
    }
    return CallNextHookEx(NULL, code, wp, lp);  /* Esc не глотаем — пропускаем дальше */
}

static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    nonagon_t *n = (nonagon_t *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_LBUTTONDOWN:   /* системное перетаскивание */
        ReleaseCapture();
        SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        return 0;
    case WM_RBUTTONUP:     /* правый клик — выход */
        if (n) InterlockedExchange(&n->running, 0);
        PostQuitMessage(0);
        return 0;
    case WM_PAINT:
        ValidateRect(hwnd, NULL);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static DWORD WINAPI event_loop(LPVOID arg)
{
    nonagon_t *n = arg;
    n->kbhook = SetWindowsHookExW(WH_KEYBOARD_LL, kbd_hook,
                                  GetModuleHandleW(NULL), 0);
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (n->kbhook) UnhookWindowsHookEx(n->kbhook);
    return 0;
}

void *nonagon_init(void)
{
    nonagon_t *n = calloc(1, sizeof *n);
    if (!n) return NULL;
    g_n = n;
    n->running = 1;
    InitializeCriticalSection(&n->lock);
    SetProcessDPIAware();               /* координаты в пикселях, без масштаба */

    WNDCLASSW wc = {0};
    wc.lpfnWndProc   = wndproc;
    wc.hInstance     = GetModuleHandleW(NULL);
    wc.lpszClassName = L"NonagonOverlay";
    RegisterClassW(&wc);

    int Wscr = GetSystemMetrics(SM_CXSCREEN);
    int Hscr = GetSystemMetrics(SM_CYSCREEN);

    for (int i = 0; i < N_SIDES; i++) {
        double a = 2 * M_PI * i / N_SIDES - M_PI / 2;
        vx[i] = RADIUS + RADIUS * cos(a);
        vy[i] = RADIUS + RADIUS * sin(a);
    }

    /* рендер пикселей — те же 4 потока, что в X11-версии */
    char *data = calloc((size_t)WIN * WIN * 4, 1);
    {
        enum { NTHREADS = 4 };
        HANDLE th[NTHREADS]; job_t jobs[NTHREADS];
        int chunk = (WIN + NTHREADS - 1) / NTHREADS;
        for (int i = 0; i < NTHREADS; i++) {
            jobs[i].y0 = i * chunk;
            jobs[i].y1 = jobs[i].y0 + chunk;
            if (jobs[i].y1 > WIN) jobs[i].y1 = WIN;
            jobs[i].data = data;
            if (jobs[i].y0 < jobs[i].y1)
                th[i] = CreateThread(NULL, 0, render_rows, &jobs[i], 0, NULL);
        }
        for (int i = 0; i < NTHREADS; i++)
            if (jobs[i].y0 < jobs[i].y1) {
                WaitForSingleObject(th[i], INFINITE);
                CloseHandle(th[i]);
            }
    }

    n->wx = (Wscr - WIN) / 2;
    n->wy = (Hscr - WIN) / 2;

    n->hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        L"NonagonOverlay", L"", WS_POPUP,
        n->wx, n->wy, WIN, WIN, NULL, NULL, wc.hInstance, NULL);
    SetWindowLongPtrW(n->hwnd, GWLP_USERDATA, (LONG_PTR)n);

    /* буфер -> DIB -> UpdateLayeredWindow */
    HDC scr = GetDC(NULL);
    BITMAPINFO bi = {0};
    bi.bmiHeader.biSize        = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth       = WIN;
    bi.bmiHeader.biHeight      = -WIN;      /* top-down, как у нашего буфера */
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *pv = NULL;
    HBITMAP bmp = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, &pv, NULL, 0);
    memcpy(pv, data, (size_t)WIN * WIN * 4);
    free(data);

    HDC mem = CreateCompatibleDC(scr);
    HGDIOBJ old = SelectObject(mem, bmp);
    POINT src = {0, 0}, dst = {n->wx, n->wy};
    SIZE  size = {WIN, WIN};
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(n->hwnd, scr, &dst, &size, mem, &src, 0, &bf, ULW_ALPHA);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(NULL, scr);

    ShowWindow(n->hwnd, SW_SHOWNOACTIVATE);

    n->ev_handle = CreateThread(NULL, 0, event_loop, n, 0, &n->ev_tid);
    return n;
}

void nonagon_move(void *handle, int x, int y)
{
    nonagon_t *n = handle;
    if (!n) return;
    EnterCriticalSection(&n->lock);
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > GetSystemMetrics(SM_CXSCREEN) - WIN) x = GetSystemMetrics(SM_CXSCREEN) - WIN;
    if (y > GetSystemMetrics(SM_CYSCREEN) - WIN) y = GetSystemMetrics(SM_CYSCREEN) - WIN;
    int changed = (x != n->wx || y != n->wy);
    if (changed) { n->wx = x; n->wy = y; }
    LeaveCriticalSection(&n->lock);
    if (changed)
        SetWindowPos(n->hwnd, NULL, x, y, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

int nonagon_done(void *handle)
{
    nonagon_t *n = handle;
    if (!n) return 0;
    return InterlockedExchangeAdd(&n->running, 0);
}

void nonagon_close(void *handle)
{
    nonagon_t *n = handle;
    if (!n) return;
    InterlockedExchange(&n->running, 0);
    PostThreadMessageW(n->ev_tid, WM_QUIT, 0, 0);
    WaitForSingleObject(n->ev_handle, INFINITE);
    CloseHandle(n->ev_handle);
    DestroyWindow(n->hwnd);
    DeleteCriticalSection(&n->lock);
    free(n);
    g_n = NULL;
}
