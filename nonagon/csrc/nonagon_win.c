#define UNICODE
#define _UNICODE
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <windowsx.h>
#include <mmsystem.h>

#include "nonagon.h"

#define FADE_NEAR 3
#define N_SIDES   9
#define SS        4
#define FADE_FAR  44
#define MIN_SIZE   9
#define DIAMETER  234
#define OTH_TTL_MS 100
#define ZOOM_STEP  1.25
#define WIN       DIAMETER
#define RADIUS    (DIAMETER / 2)
#define WM_APP_ZOOM (WM_APP + 1)

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ---------- звук удара об стену: «капля» ---------- */
#define SND_RATE        44100
#define SND_MAX_MS      300
#define SND_COOLDOWN_MS 200

static short snd_pcm[SND_RATE * SND_MAX_MS / 1000];   /* до 0.3 с */
static int   snd_len;
static unsigned char snd_wav[44 + sizeof snd_pcm];

static void put32(unsigned char *p, unsigned v){
  p[0] = (unsigned char)v;         p[1] = (unsigned char)(v >> 8);
  p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24);
}
static void put16(unsigned char *p, unsigned v){
  p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8);
}

/* синтез: частота растёт (капля «падает»), амплитуда затухает */
static void snd_make(void){
  double dur = 0.10 + 0.20 * (rand() / (double)RAND_MAX);
  double f0  = 380.0 + 220.0 * (rand() / (double)RAND_MAX);
  double f1  = f0 * (2.2 + 0.8 * (rand() / (double)RAND_MAX));
  int n = (int)(dur * SND_RATE);
  if (n > (int)(sizeof snd_pcm / sizeof snd_pcm[0]))
    n = (int)(sizeof snd_pcm / sizeof snd_pcm[0]);
  double ph = 0, tau = dur / 4.0;
  for (int i = 0; i < n; i++) {
    double t = i / (double)SND_RATE;
    double k = t / dur;
    double f = f0 + (f1 - f0) * k * k;          /* квадратичный рост тона */
    ph += 2.0 * M_PI * f / SND_RATE;
    double env = exp(-t / tau);                 /* затухание */
    double s = (sin(ph) + 0.35 * sin(2 * ph)) * env;
    int v = (int)(s * 0.4 * 32767);
    if (v >  32767) v =  32767;
    if (v < -32767) v = -32767;
    snd_pcm[i] = (short)v;
  }
  snd_len = n;
}

/* упаковка в WAV-контейнер: 44 байта заголовка + PCM16 mono */
static int wav_build(unsigned char *out){
  int data = snd_len * 2, rate = SND_RATE;
  put32(out,      0x46464952);        /* "RIFF" */
  put32(out + 4,  36 + data);
  put32(out + 8,  0x45564157);        /* "WAVE" */
  put32(out + 12, 0x20746D66);        /* "fmt " */
  put32(out + 16, 16);
  put16(out + 20, 1);                 /* PCM */
  put16(out + 22, 1);                 /* mono */
  put32(out + 24, rate);
  put32(out + 28, rate * 2);
  put16(out + 32, 2);
  put16(out + 34, 16);
  put32(out + 36, 0x61746164);        /* "data" */
  put32(out + 40, data);
  for (int i = 0; i < snd_len; i++) {
    out[44 + 2*i]     = (unsigned char)(snd_pcm[i] & 0xFF);
    out[44 + 2*i + 1] = (unsigned char)((snd_pcm[i] >> 8) & 0xFF);
  }
  return 44 + data;
}

static void snd_play(void){
  PlaySoundW((LPCWSTR)snd_wav, NULL,
             SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

static void hsv_to_rgb(double h, double s, double v,
                       unsigned char *r, unsigned char *g, unsigned char *b){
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
                       double ax, double ay, double bx, double by){
  double dx = bx - ax, dy = by - ay;
  double t = ((px - ax) * dx + (py - ay) * dy) / (dx * dx + dy * dy);
  if (t < 0) t = 0;
  if (t > 1) t = 1;
  return hypot(px - (ax + t * dx), py - (ay + t * dy));
}

static double clamp01(double v){
  if (v < 0) return 0;
  if (v > 1) return 1;
  return v;
}

static double smoothstep(double edge0, double edge1, double x){
  double u = clamp01((x - edge0) / (edge1 - edge0));
  return u * u * (3.0 - 2.0 * u);
}

static double vx[N_SIDES], vy[N_SIDES];

typedef struct { int y0, y1; int size; unsigned char *data; } job_t;

static DWORD WINAPI render_rows(LPVOID arg){
  job_t *j = arg;
  int size = j->size;
  double rad = RADIUS     * size / (double)WIN;
  double fn  = FADE_NEAR  * size / (double)WIN;
  double ff  = FADE_FAR   * size / (double)WIN;
  for (int y = j->y0; y < j->y1; y++)
  for (int x = 0; x < size; x++) {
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
        double alpha = smoothstep(fn, ff, dist);
        double dx = px - rad;
        double dy = py - rad;
        double dist_c = sqrt(dx * dx + dy * dy);
        double angle = atan2(dy, dx) * 180.0 / M_PI;
        angle += 30.0;
        if (angle < 0)      angle += 360.0;
        if (angle >= 360.0) angle -= 360.0;
        double sat = clamp01(dist_c / rad);
        unsigned char r, g, b;
        hsv_to_rgb(angle, sat, 1.0, &r, &g, &b);
        accR += r;
        accG += g;
        accB += b;
        accA += alpha;
      }
    double inv = 1.0 / (SS * SS);
    accR *= inv; accG *= inv; accB *= inv;
    double alphaAvg = accA * inv;
    unsigned char *p = (unsigned char *)j->data + 4 * (y * size + x);
    int ir = (int)(accR * alphaAvg + 0.5);
    int ig = (int)(accG * alphaAvg + 0.5);
    int ib = (int)(accB * alphaAvg + 0.5);
    int ia = (int)(alphaAvg * 255 + 0.5);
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

static void set_vertices(int size){
  double rad = RADIUS * size / (double)WIN;
  for (int i = 0; i < N_SIDES; i++) {
    double a = 2 * M_PI * i / N_SIDES - M_PI / 2;
    vx[i] = rad + rad * cos(a);
    vy[i] = rad + rad * sin(a);
  }
}

static unsigned char *render_texture(int size){
  unsigned char *data = malloc((size_t)size * size * 4);
  if (!data) return NULL;
  set_vertices(size);
  enum { NTHREADS = 4 };
  HANDLE th[NTHREADS]; job_t jobs[NTHREADS];
  int chunk = (size + NTHREADS - 1) / NTHREADS;
  for (int i = 0; i < NTHREADS; i++) {
    jobs[i].y0 = i * chunk;
    jobs[i].y1 = jobs[i].y0 + chunk;
    if (jobs[i].y1 > size) jobs[i].y1 = size;
    jobs[i].data = data;
    jobs[i].size = size;
    if (jobs[i].y0 < jobs[i].y1)
        th[i] = CreateThread(NULL, 0, render_rows, &jobs[i], 0, NULL);
  }
  for (int i = 0; i < NTHREADS; i++)
    if (jobs[i].y0 < jobs[i].y1) {
      WaitForSingleObject(th[i], INFINITE);
      CloseHandle(th[i]);
    }
  return data;
}

typedef struct { int x, y, size; } rect2_t;

typedef struct {
  HWND hwnd;
  HHOOK kbhook;
  HANDLE ev_handle;
  DWORD  ev_tid;
  HANDLE ready;
  unsigned char *pixels;
  CRITICAL_SECTION lock;
  volatile LONG running;
  int dragging, offx, offy;
  int wx, wy;
  int size;
  int vminx, vminy;
  int vmaxx, vmaxy;
  rect2_t oth[64];          /* кэш чужих прямоугольников */
  int oth_cnt;
  ULONGLONG oth_tick;       /* время последнего обновления, мс */
  HWND    twnd;      /* окно-подпись с координатами */
  HFONT   tfont;     /* шрифт подписи */
  int     tcx, tcy;  /* центр, при котором подпись рисовалась в последний раз */
  COLORREF bgcol;          /* цвет центрального пикселя (фон фигуры) */
  ULONGLONG tnext;    /* следующее разрешённое обновление подписи */
  ULONGLONG mvnext;   /* следующее разрешённое перемещение */
  int       was_bumped;   /* фигура уже прижата к стене */
  ULONGLONG snd_next;     /* cooldown звука */
} nonagon_t;

static nonagon_t *g_n;
static void text_win_paint(nonagon_t *n);

static int max_size(void){
  int cx = GetSystemMetrics(SM_CXVIRTUALSCREEN);
  int cy = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  int m = (cx < cy) ? cx : cy;
  int s = m * 3 / 4;
  return (s < MIN_SIZE) ? MIN_SIZE : s;
}

/* выталкивание из пересечения по оси минимального проникновения */
static void avoid_rects(int *x, int *y, int size, const rect2_t *oth, int cnt){
  for (int i = 0; i < cnt; i++) {
    int ox = oth[i].x, oy = oth[i].y, os = oth[i].size;
    if (*x + size <= ox || ox + os <= *x ||
        *y + size <= oy || oy + os <= *y)
      continue;                          /* нет пересечения */
    int pl = (ox + os) - *x;               /* сдвинуть влево */
    int pr = (*x + size) - ox;             /* вправо */
    int pu = (oy + os) - *y;               /* вверх */
    int pd = (*y + size) - oy;             /* вниз */
    int m = pl;
    if (pr < m) m = pr;
    if (pu < m) m = pu;
    if (pd < m) m = pd;
    if (m == pl)       *x -= pl;
    else if (m == pr)  *x += pr;
    else if (m == pu)  *y -= pu;
    else               *y += pd;
  }
}

typedef struct { nonagon_t *n; rect2_t v[64]; int cnt; } others_t;

static BOOL CALLBACK enum_other(HWND hwnd, LPARAM lp)
{
    others_t *o = (others_t *)lp;
    if (o->cnt >= 64) return TRUE;
    if (o->n && hwnd == o->n->hwnd) return TRUE;
    wchar_t cls[64] = {0};
    if (!GetClassNameW(hwnd, cls, 64) || wcscmp(cls, L"NonagonOverlay") != 0)
        return TRUE;
    RECT r;
    if (!GetWindowRect(hwnd, &r)) return TRUE;
    o->v[o->cnt].x = r.left;
    o->v[o->cnt].y = r.top;
    o->v[o->cnt].size = r.right - r.left;
    o->cnt++;
    return TRUE;
}

/* границы экрана + столкновения с чужими инстансами.
   EnumWindows выполняется вне критической секции, не чаще OTH_TTL_MS.
   Если позиция изменилась (упёрлись в стену или в соседа) — «плинк» */
static void clamp_all(nonagon_t *n, int *x, int *y, int size)
{
    int ox = *x, oy = *y;
    if (*x < n->vminx) *x = n->vminx;
    if (*y < n->vminy) *y = n->vminy;
    if (*x > n->vmaxx - size) *x = n->vmaxx - size;
    if (*y > n->vmaxy - size) *y = n->vmaxy - size;

    ULONGLONG now = GetTickCount64();
    rect2_t buf[64];
    int cnt;

    EnterCriticalSection(&n->lock);
    int stale = (now - n->oth_tick >= OTH_TTL_MS);
    cnt = n->oth_cnt;
    if (!stale && cnt)
        memcpy(buf, n->oth, sizeof(rect2_t) * (size_t)cnt);
    LeaveCriticalSection(&n->lock);

    if (stale) {
        others_t o; memset(&o, 0, sizeof o);
        o.n = n;
        EnumWindows(enum_other, (LPARAM)&o);      /* вне CS */
        EnterCriticalSection(&n->lock);
        memcpy(n->oth, o.v, sizeof(rect2_t) * (size_t)o.cnt);
        n->oth_cnt = o.cnt;
        n->oth_tick = now;
        cnt = o.cnt;
        memcpy(buf, o.v, sizeof(rect2_t) * (size_t)cnt);
        LeaveCriticalSection(&n->lock);
    }

    if (cnt) {
        avoid_rects(x, y, size, buf, cnt);
        if (*x < n->vminx) *x = n->vminx;
        if (*y < n->vminy) *y = n->vminy;
        if (*x > n->vmaxx - size) *x = n->vmaxx - size;
        if (*y > n->vmaxy - size) *y = n->vmaxy - size;
    }

    /* звук: первый контакт со стеной или соседом, только при перетаскивании */
    int bumped = (ox != *x || oy != *y);
    EnterCriticalSection(&n->lock);
    int fire = bumped && n->dragging && !n->was_bumped
            && GetTickCount64() >= n->snd_next;
    if (fire) n->snd_next = GetTickCount64() + SND_COOLDOWN_MS;
    n->was_bumped = bumped;
    LeaveCriticalSection(&n->lock);
    if (fire) snd_play();
}

/* центр текстуры: sat=0 → белый при любом hue; читаем BGRA */
static void update_bgcol(nonagon_t *n, const unsigned char *data, int size){
  const unsigned char *p = data + 4 * ((size_t)(size / 2) * size + size / 2);
  n->bgcol = RGB(p[2], p[1], p[0]);
}

static void apply_size(nonagon_t *n, int ns){
  unsigned char *px = render_texture(ns);
  if (!px) return;
  int cx = n->wx + n->size / 2;
  int cy = n->wy + n->size / 2;
  int nx = cx - ns / 2, ny = cy - ns / 2;
  clamp_all(n, &nx, &ny, ns);
  if (n->dragging) {
    n->offx = (int)((double)n->offx * ns / n->size + 0.5);
    n->offy = (int)((double)n->offy * ns / n->size + 0.5);
  }
  HDC scr = GetDC(NULL);
  BITMAPINFO bi = {0};
  bi.bmiHeader.biSize        = sizeof bi.bmiHeader;
  bi.bmiHeader.biWidth       = ns;
  bi.bmiHeader.biHeight      = -ns;
  bi.bmiHeader.biPlanes      = 1;
  bi.bmiHeader.biBitCount    = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  void *pv = NULL;
  HBITMAP bmp = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, &pv, NULL, 0);
  memcpy(pv, px, (size_t)ns * ns * 4);
  update_bgcol(n, px, ns);
  HDC mem = CreateCompatibleDC(scr);
  HGDIOBJ old = SelectObject(mem, bmp);
  POINT src = {0, 0}, dst = {nx, ny};
  SIZE  sz = {ns, ns};
  BLENDFUNCTION bf;
  bf.BlendOp = AC_SRC_OVER; bf.BlendFlags = 0;
  bf.SourceConstantAlpha = 255; bf.AlphaFormat = AC_SRC_ALPHA;
  UpdateLayeredWindow(n->hwnd, scr, &dst, &sz, mem, &src, 0, &bf, ULW_ALPHA);
  SelectObject(mem, old);
  DeleteObject(bmp);
  DeleteDC(mem);
  ReleaseDC(NULL, scr);
  free(px);
  EnterCriticalSection(&n->lock);
  n->size = ns;
  n->wx = nx;
  n->wy = ny;
  LeaveCriticalSection(&n->lock);
  text_win_paint(n);
}

static void zoom_step(nonagon_t *n, int dir){
  int ns = (dir > 0) ? (int)(n->size * ZOOM_STEP + 0.5)
                     : (int)(n->size / ZOOM_STEP + 0.5);
  if (ns < MIN_SIZE) ns = MIN_SIZE;
  int mx = max_size();
  if (ns > mx) ns = mx;
  if (ns != n->size) apply_size(n, ns);
}

static int point_in_nonagon(int x, int y){
  for (int i = 0; i < N_SIDES; i++) {
    int jn = (i + 1) % N_SIDES;
    double cross = (vx[jn] - vx[i]) * ((double)y - vy[i])
                 - (vy[jn] - vy[i]) * ((double)x - vx[i]);
    if (cross < 0) return 0;
  }
  return 1;
}

static LRESULT CALLBACK kbd_hook(int code, WPARAM wp, LPARAM lp){
  if (code == HC_ACTION && g_n && g_n->hwnd && g_n->running) {
    KBDLLHOOKSTRUCT *kb = (KBDLLHOOKSTRUCT *)lp;
    if (!(kb->flags & LLKHF_UP)) {
      if (kb->vkCode == VK_ESCAPE) {
        InterlockedExchange(&g_n->running, 0);
        PostThreadMessageW(g_n->ev_tid, WM_QUIT, 0, 0);
      }
      if (kb->vkCode == VK_OEM_PLUS  || kb->vkCode == VK_ADD ||
          kb->vkCode == VK_OEM_MINUS || kb->vkCode == VK_SUBTRACT) {
        POINT p;
        GetCursorPos(&p);
        if (p.x >= g_n->wx && p.x < g_n->wx + g_n->size &&
            p.y >= g_n->wy && p.y < g_n->wy + g_n->size &&
            point_in_nonagon(p.x - g_n->wx, p.y - g_n->wy)) {
          int dir = (kb->vkCode == VK_OEM_PLUS || kb->vkCode == VK_ADD) ? +1 : -1;
          PostMessageW(g_n->hwnd, WM_APP_ZOOM, 0, dir);
        }
      }
    }
  }
  return CallNextHookEx(NULL, code, wp, lp);
}

static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp){
  nonagon_t *n = (nonagon_t *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
  switch (msg) {
  case WM_MOUSEWHEEL:
    if (n) {
      short d = GET_WHEEL_DELTA_WPARAM(wp);
      zoom_step(n, (d > 0) ? -1 : +1);
    }
    return 0;
  case WM_APP_ZOOM:
    if (n) zoom_step(n, (int)lp);
    return 0;
  case WM_SETCURSOR:
    if (n && LOWORD(lp) == HTCLIENT) {
      POINT pt;
      GetCursorPos(&pt);
      ScreenToClient(hwnd, &pt);
      if (point_in_nonagon(pt.x, pt.y)) {
        SetCursor(LoadCursor(NULL, IDC_HAND));
        return TRUE;
      }
      SetCursor(LoadCursor(NULL, IDC_ARROW));
      return TRUE;
    }
    break;
  case WM_LBUTTONDOWN:
    if (n) {
      POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
      if (!point_in_nonagon(pt.x, pt.y))
        return 0;
      n->dragging = 1;
      n->offx = GET_X_LPARAM(lp);
      n->offy = GET_Y_LPARAM(lp);
      SetCapture(hwnd);
    }
    return 0;
  case WM_MOUSEMOVE:
    if (n && n->dragging && (wp & MK_LBUTTON)) {
      ULONGLONG tm = GetTickCount64();
      if (tm < n->mvnext) return 0;        /* не чаще ~30 Гц */
      n->mvnext = tm + 33;
      POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
      ClientToScreen(hwnd, &pt);
      int nx = pt.x - n->offx;
      int ny = pt.y - n->offy;
      clamp_all(n, &nx, &ny, n->size);
      if (nx != n->wx || ny != n->wy) {
        n->wx = nx; n->wy = ny;
        SetWindowPos(hwnd, NULL, nx, ny, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        text_win_paint(n);
      }
    }
    return 0;
  case WM_LBUTTONUP:
    if (n) { n->dragging = 0; }
    ReleaseCapture();
    return 0;
  case WM_CAPTURECHANGED:
    if (n) n->dragging = 0;
    return 0;
  case WM_RBUTTONUP:
    if (n) InterlockedExchange(&n->running, 0);
    PostQuitMessage(0);
    return 0;
  case WM_PAINT:
    ValidateRect(hwnd, NULL);
    return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

static DWORD WINAPI event_loop(LPVOID arg){
  nonagon_t *n = arg;
  WNDCLASSW wc = {0};
  wc.lpfnWndProc   = wndproc;
  wc.hInstance     = GetModuleHandleW(NULL);
  wc.lpszClassName = L"NonagonOverlay";
  RegisterClassW(&wc);
  n->hwnd = CreateWindowExW(
    WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
    L"NonagonOverlay", L"", WS_POPUP,
    n->wx, n->wy, WIN, WIN, NULL, NULL, wc.hInstance, NULL);
  if (n->hwnd)
    SetWindowLongPtrW(n->hwnd, GWLP_USERDATA, (LONG_PTR)n);
  if (n->hwnd) {
    HDC scr = GetDC(NULL);
    BITMAPINFO bi = {0};
    bi.bmiHeader.biSize        = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth       = WIN;
    bi.bmiHeader.biHeight      = -WIN;
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *pv = NULL;
    HBITMAP bmp = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, &pv, NULL, 0);
    memcpy(pv, n->pixels, (size_t)WIN * WIN * 4);
    HDC mem = CreateCompatibleDC(scr);
    HGDIOBJ old = SelectObject(mem, bmp);
    POINT src = {0, 0}, dst = {n->wx, n->wy};
    SIZE  size = {WIN, WIN};
    BLENDFUNCTION bf;
    bf.BlendOp             = AC_SRC_OVER;
    bf.BlendFlags          = 0;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat         = AC_SRC_ALPHA;
    UpdateLayeredWindow(n->hwnd, scr, &dst, &size, mem, &src, 0, &bf, ULW_ALPHA);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(NULL, scr);
    ShowWindow(n->hwnd, SW_SHOWNOACTIVATE);
  }
  update_bgcol(n, n->pixels, WIN);
  free(n->pixels);
  n->pixels = NULL;
  n->kbhook = SetWindowsHookExW(WH_KEYBOARD_LL, kbd_hook,
                              GetModuleHandleW(NULL), 0);
  SetEvent(n->ready);
  MSG msg;
  while (GetMessageW(&msg, NULL, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  if (n->kbhook) UnhookWindowsHookEx(n->kbhook);
  if (n->hwnd)   DestroyWindow(n->hwnd);
  UnregisterClassW(L"NonagonOverlay", GetModuleHandleW(NULL));
  return 0;
}

void *nonagon_init(void){
  nonagon_t *n = calloc(1, sizeof *n);
  if (!n) return NULL;
  g_n = n;
  n->running = 1;
  InitializeCriticalSection(&n->lock);
  SetProcessDPIAware();
  srand((unsigned)((GetCurrentProcessId() << 16) ^ GetTickCount64()));
  snd_make();
  wav_build(snd_wav);
  n->vminx = GetSystemMetrics(SM_XVIRTUALSCREEN);
  n->vminy = GetSystemMetrics(SM_YVIRTUALSCREEN);
  n->vmaxx = n->vminx + GetSystemMetrics(SM_CXVIRTUALSCREEN);
  n->vmaxy = n->vminy + GetSystemMetrics(SM_CYVIRTUALSCREEN);
  n->wx = (GetSystemMetrics(SM_CXSCREEN) - WIN) / 2;
  n->wy = (GetSystemMetrics(SM_CYSCREEN) - WIN) / 2;
  clamp_all(n, &n->wx, &n->wy, WIN);
  n->pixels = render_texture(WIN);
  if (!n->pixels) {
    DeleteCriticalSection(&n->lock);
    free(n);
    g_n = NULL;
    return NULL;
  }
  n->size = WIN;
  n->ready = CreateEventW(NULL, TRUE, FALSE, NULL);
  n->ev_handle = CreateThread(NULL, 0, event_loop, n, 0, &n->ev_tid);
  WaitForSingleObject(n->ready, INFINITE);
  CloseHandle(n->ready);
  n->ready = NULL;
  if (!n->hwnd) {
    InterlockedExchange(&n->running, 0);
    WaitForSingleObject(n->ev_handle, INFINITE);
    CloseHandle(n->ev_handle);
    DeleteCriticalSection(&n->lock);
    free(n);
    g_n = NULL;
    return NULL;
  }
  WNDCLASSW wt = { 0 };
  wt.lpfnWndProc   = DefWindowProcW;
  wt.hInstance     = GetModuleHandleW(NULL);
  wt.lpszClassName = L"NonagonOverlayText";
  RegisterClassW(&wt);

  n->twnd = CreateWindowExW(
    WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW |
    WS_EX_TOPMOST | WS_EX_NOACTIVATE,
    wt.lpszClassName, L"", WS_POPUP, 0, 0, 1, 1,
    NULL, NULL, wt.hInstance, NULL);

  n->tfont = CreateFontW(-16, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                        ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                        L"Consolas");
  n->tcx = n->tcy = INT_MIN;
  n->tnext = 0;
  n->mvnext = 0;
  text_win_paint(n);
  return n;
}

void nonagon_move(void *handle, int x, int y){
  nonagon_t *n = handle;
  if (!n) return;
  clamp_all(n, &x, &y, n->size);        /* вне CS */
  EnterCriticalSection(&n->lock);
  int changed = (x != n->wx || y != n->wy);
  if (changed) { n->wx = x; n->wy = y; }
  LeaveCriticalSection(&n->lock);
  if (changed){
    SetWindowPos(n->hwnd, NULL, x, y, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    text_win_paint(n);
  }
}

int nonagon_done(void *handle){
  nonagon_t *n = handle;
  if (!n) return 0;
  return InterlockedExchangeAdd(&n->running, 0);
}

void nonagon_close(void *handle){
  nonagon_t *n = handle;
  if (!n) return;
  InterlockedExchange(&n->running, 0);
  PostThreadMessageW(n->ev_tid, WM_QUIT, 0, 0);
  WaitForSingleObject(n->ev_handle, INFINITE);
  CloseHandle(n->ev_handle);
  if (n->twnd)  { DestroyWindow(n->twnd); n->twnd = NULL; }
  if (n->tfont) { DeleteObject(n->tfont); n->tfont = NULL; }
  DeleteCriticalSection(&n->lock);
  free(n);
  g_n = NULL;
}

static COLORREF text_color(nonagon_t *n){
  COLORREF bg = n->bgcol;
  return RGB(255 - GetRValue(bg), 255 - GetGValue(bg), 255 - GetBValue(bg));
}

static void text_win_paint(nonagon_t *n){
  if (!n->twnd) return;
  ULONGLONG tm = GetTickCount64();
  if (tm < n->tnext) return;               /* не чаще ~30 Гц */
  n->tnext = tm + 30;
  int cx = n->wx + n->size / 2;
  int cy = n->wy + n->size / 2;
  if (cx == n->tcx && cy == n->tcy) return;
  n->tcx = cx;  n->tcy = cy;
  wchar_t buf[64];
  swprintf(buf, 64, L"(%d, %d)", cx, cy);
  HDC  sdc = GetDC(NULL);
  HFONT of = (HFONT)SelectObject(sdc, n->tfont);
  SIZE ts;
  GetTextExtentPoint32W(sdc, buf, (int)wcslen(buf), &ts);
  SelectObject(sdc, of);
  const int pad = 8;
  int w = ts.cx + 2 * pad, h = ts.cy + 2 * pad;
  int px = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
  int py = GetSystemMetrics(SM_CYSCREEN) - h - 12;
  BITMAPINFO bi = { 0 };
  bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth       = w;
  bi.bmiHeader.biHeight      = -h;        /* строки сверху вниз */
  bi.bmiHeader.biPlanes      = 1;
  bi.bmiHeader.biBitCount    = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  DWORD *bits = NULL;
  HBITMAP bmp = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, (void **)&bits, NULL, 0);
  HDC  mdc = CreateCompatibleDC(sdc);
  HBITMAP ob = (HBITMAP)SelectObject(mdc, bmp);
  SetBkMode(mdc, TRANSPARENT);
  SetTextColor(mdc, RGB(255, 255, 255));
  TextOutW(mdc, pad, pad, buf, (int)wcslen(buf));
  COLORREF tc = text_color(n);
  for (int i = 0; i < w * h; i++) {
    unsigned a = bits[i] & 0xFF;
    bits[i] = (a << 24)
      | ((GetRValue(tc) * a / 255) << 16)
      | ((GetGValue(tc) * a / 255) << 8)
      |  (GetBValue(tc) * a / 255);
  }
  POINT src = { 0, 0 }, dst = { px, py };
  SIZE  sz  = { w, h };
  BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
  HDC wdc = GetDC(n->twnd);
  UpdateLayeredWindow(n->twnd, wdc, &dst, &sz, mdc, &src, 0, &bf, ULW_ALPHA);
  ReleaseDC(n->twnd, wdc);
  ShowWindow(n->twnd, SW_SHOWNOACTIVATE);
  SelectObject(mdc, ob);
  DeleteObject(bmp);
  DeleteDC(mdc);
  ReleaseDC(NULL, sdc);
}
