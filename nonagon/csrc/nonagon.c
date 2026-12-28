#include <math.h>
#include <time.h>
#include <stdio.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/wait.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <X11/extensions/shape.h>

#define SS        4            /* суперсэмплинг 4x4 */
#define N_SIDES   9
#define MIN_SIZE  9
#define FADE_NEAR 3
#define FADE_FAR  44
#define DIAMETER  234
#define WIN       DIAMETER
#define OTH_TTL_MS 100
#define ZOOM_STEP 1.25
#define RADIUS    (DIAMETER / 2)

/* ---------- звук удара об стену: «капля» ---------- */
#define SND_RATE        44100
#define SND_MAX_MS      300
#define SND_COOLDOWN_MS 200

static short snd_pcm[SND_RATE * SND_MAX_MS / 1000];   /* до 0.3 с */
static int   snd_len;
static int   snd_have;
static char  snd_path[64];
static unsigned char snd_wav[44 + sizeof snd_pcm];

static void put32(unsigned char *p, unsigned v){
  p[0] = (unsigned char)v;         p[1] = (unsigned char)(v >> 8);
  p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24);
}

static void put16(unsigned char *p, unsigned v){
  p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8);
}

/* синтез: короткий щелчок (затухающий шум) + растущий тон с затуханием */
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
    double env = exp(-t / tau);                 /* затухание тона */
    double s = (sin(ph) + 0.35 * sin(2 * ph)) * env;
    /* атака: первые ~3 мс — щелчок из затухающего шума */
    if (t < 0.010)
      s += (rand() / (double)RAND_MAX - 0.5) * exp(-t / 0.003) * 0.3;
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

/* воспроизведение без новых зависимостей: aplay, при его отсутствии paplay */
static void snd_play(void){
  if (!snd_have) return;
  pid_t p = fork();
  if (p != 0) return;                     /* родитель не ждёт */
  execlp("aplay",  "aplay",  "-q", snd_path, (char *)NULL);
  execlp("paplay", "paplay", snd_path, (char *)NULL);
  _exit(0);
}

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef struct { int x, y, size; } rect2_t;

typedef struct {
  Display *dpy;
  Window w;
  GC gc;
  XImage *img;
  XVisualInfo vinfo;
  int scr, Wscr, Hscr;
  int wx, wy;
  int size;
  int vminx, vminy, vmaxx, vmaxy;   /* границы рабочего стола (все мониторы) */
  int dragging, offx, offy;
  int running;
  pthread_t ev_thread;
  pthread_mutex_t lock;
  rect2_t oth[64];          /* кэш чужих прямоугольников */
  int oth_cnt;
  long oth_tick;            /* время последнего обновления, мс */
  Window            tw;      /* окно-подпись */
  XFontStruct      *tfont;   /* шрифт */
  unsigned long     tfg;     /* цвет текста */
  int               tcx, tcy;
  long tnext;               /* время следующего разрешённого обновления */
  int  tmap;                /* окно подписи уже показано */
  long mvnext;              /* следующее разрешённое перемещение */
  int  was_bumped;          /* фигура уже прижата к стене */
  long snd_next;            /* cooldown звука */
} nonagon_t;

void nonagon_close(void *handle);
static void text_win_paint(nonagon_t *n);

static long now_ms(void){
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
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

typedef struct {
  int y0, y1;
  int size;
  unsigned char *data;
} job_t;

static void *render_rows(void *arg){
  job_t *j = arg;
  int size = j->size;
  double rad = RADIUS    * size / (double)WIN;
  double fn  = FADE_NEAR * size / (double)WIN;
  double ff  = FADE_FAR  * size / (double)WIN;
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
          if (angle < 0)     angle += 360.0;
          if (angle >= 360.0) angle -= 360.0;
          double sat = clamp01(dist_c / rad);

          unsigned char r, g, b;
          hsv_to_rgb(angle, sat, 1.0, &r, &g, &b);
          accR += r * alpha;
          accG += g * alpha;
          accB += b * alpha;
          accA += alpha;
        }
      double inv = 1.0 / (SS * SS);
      accR *= inv; accG *= inv; accB *= inv; accA *= inv;
      unsigned char *p = (unsigned char *)j->data + 4 * (y * size + x);
      int ir = (int)(accR + 0.5), ig = (int)(accG + 0.5);
      int ib = (int)(accB + 0.5), ia = (int)(accA * 255 + 0.5);
      if (ir > 255) ir = 255;
      if (ig > 255) ig = 255;
      if (ib > 255) ib = 255;
      p[0] = (unsigned char)ib;
      p[1] = (unsigned char)ig;
      p[2] = (unsigned char)ir;
      p[3] = (unsigned char)ia;
    }
  return NULL;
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
  pthread_t th[NTHREADS];
  job_t jobs[NTHREADS];
  int chunk = (size + NTHREADS - 1) / NTHREADS;
  for (int i = 0; i < NTHREADS; i++) {
    jobs[i].y0 = i * chunk;
    jobs[i].y1 = jobs[i].y0 + chunk;
    if (jobs[i].y1 > size) jobs[i].y1 = size;
    jobs[i].data = data;
    jobs[i].size = size;
    if (jobs[i].y0 < jobs[i].y1)
      pthread_create(&th[i], NULL, render_rows, &jobs[i]);
  }
  for (int i = 0; i < NTHREADS; i++)
    if (jobs[i].y0 < jobs[i].y1)
        pthread_join(th[i], NULL);
  return data;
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

static int read_others(nonagon_t *n, rect2_t *out, int max){
  Window root = DefaultRootWindow(n->dpy), dummy;
  Window *kids = NULL;
  unsigned int nkids = 0;
  if (!XQueryTree(n->dpy, root, &root, &dummy, &kids, &nkids))
    return 0;
  int cnt = 0;
  for (unsigned int i = 0; i < nkids && cnt < max; i++) {
    if (kids[i] == n->w) continue;
    XClassHint ch; memset(&ch, 0, sizeof ch);
    if (!XGetClassHint(n->dpy, kids[i], &ch)) continue;
    int ours = ch.res_class && strcmp(ch.res_class, "NonagonOverlay") == 0;
    if (ch.res_name)  XFree(ch.res_name);
    if (ch.res_class) XFree(ch.res_class);
    if (!ours) continue;
    XWindowAttributes wa;
    if (!XGetWindowAttributes(n->dpy, kids[i], &wa)) continue;
    if (wa.map_state != IsViewable) continue;
    out[cnt].x = wa.x;
    out[cnt].y = wa.y;
    out[cnt].size = wa.width;
    cnt++;
  }
  if (kids) XFree(kids);
  return cnt;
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

/* clamp_pos вызывается ТОЛЬКО вне n->lock:
   внутри делает XQueryTree и другие Xlib-вызовы.
   Если позиция изменилась (упёрлись в стену или в соседа) — «плинк» */
static void clamp_pos(nonagon_t *n, int *x, int *y, int size){
  int ox = *x, oy = *y;
  if (*x < n->vminx) *x = n->vminx;
  if (*y < n->vminy) *y = n->vminy;
  if (*x > n->vmaxx - size) *x = n->vmaxx - size;
  if (*y > n->vmaxy - size) *y = n->vmaxy - size;
  long tm = now_ms();
  rect2_t buf[64];
  int cnt;
  pthread_mutex_lock(&n->lock);
  int stale = (tm - n->oth_tick >= OTH_TTL_MS);
  cnt = n->oth_cnt;
  if (!stale && cnt)
    memcpy(buf, n->oth, sizeof(rect2_t) * (size_t)cnt);
  pthread_mutex_unlock(&n->lock);
  if (stale) {
    cnt = read_others(n, buf, 64);          /* Xlib-вызовы, вне блокировки */
    pthread_mutex_lock(&n->lock);
    memcpy(n->oth, buf, sizeof(rect2_t) * (size_t)cnt);
    n->oth_cnt = cnt;
    n->oth_tick = tm;
    pthread_mutex_unlock(&n->lock);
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
  int fire;
  pthread_mutex_lock(&n->lock);
  fire = bumped && n->dragging && !n->was_bumped && tm >= n->snd_next;
  if (fire) n->snd_next = tm + SND_COOLDOWN_MS;
  n->was_bumped = bumped;
  pthread_mutex_unlock(&n->lock);
  if (fire) snd_play();
}

/* перерендер под новый размер: вызывается только из event_loop */
static void apply_size(nonagon_t *n, int ns){
  pthread_mutex_lock(&n->lock);
  int old = n->size;
  pthread_mutex_unlock(&n->lock);
  unsigned char *px = render_texture(ns);
  if (!px) return;
  int cx = n->wx + old / 2;
  int cy = n->wy + old / 2;
  int nx = cx - ns / 2, ny = cy - ns / 2;
  clamp_pos(n, &nx, &ny, ns);
  pthread_mutex_lock(&n->lock);
  if (n->dragging) {
    n->offx = (int)((double)n->offx * ns / old + 0.5);
    n->offy = (int)((double)n->offy * ns / old + 0.5);
  }
  n->size = ns;
  n->wx = nx;
  n->wy = ny;
  pthread_mutex_unlock(&n->lock);
  /* XImage владеет буфером: XDestroyImage позже освободит старый data */
  XImage *newimg = XCreateImage(n->dpy, n->vinfo.visual, 32, ZPixmap, 0,
                                (char *)px, ns, ns, 32, ns * 4);
  if (!newimg) { free(px); return; }
  XImage *oldimg = n->img;
  n->img = newimg;
  if (oldimg) XDestroyImage(oldimg);
  XResizeWindow(n->dpy, n->w, ns, ns);
  XMoveWindow(n->dpy, n->w, nx, ny);
  text_win_paint(n);
  XPoint pts[N_SIDES];
  for (int i = 0; i < N_SIDES; i++) {
    pts[i].x = (short)vx[i];
    pts[i].y = (short)vy[i];
  }
  Region rgn = XPolygonRegion(pts, N_SIDES, EvenOddRule);
  XShapeCombineRegion(n->dpy, n->w, ShapeInput, 0, 0, rgn, ShapeSet);
  XDestroyRegion(rgn);
  XPutImage(n->dpy, n->w, n->gc, n->img, 0, 0, 0, 0, ns, ns);
  XFlush(n->dpy);
}

static void zoom_step(nonagon_t *n, int dir){
  pthread_mutex_lock(&n->lock);
  int size = n->size;
  pthread_mutex_unlock(&n->lock);
  int ns = (dir > 0) ? (int)(size * ZOOM_STEP + 0.5)
                     : (int)(size / ZOOM_STEP + 0.5);
  if (ns < MIN_SIZE) ns = MIN_SIZE;
  int cx = n->vmaxx - n->vminx, cy = n->vmaxy - n->vminy;
  int m = (cx < cy) ? cx : cy;
  int mx = m * 3 / 4;
  if (mx < MIN_SIZE) mx = MIN_SIZE;
  if (ns > mx) ns = mx;
  if (ns != size) apply_size(n, ns);
}

static int cursor_over(nonagon_t *n, int *dx, int *dy){
  Window rr, cr;
  int rx, ry, cwx, cwy;
  unsigned mask;
  if (!XQueryPointer(n->dpy, DefaultRootWindow(n->dpy),
                     &rr, &cr, &rx, &ry, &cwx, &cwy, &mask))
    return 0;
  pthread_mutex_lock(&n->lock);
  int wx = n->wx, wy = n->wy, size = n->size;
  pthread_mutex_unlock(&n->lock);
  if (rx < wx || rx >= wx + size || ry < wy || ry >= wy + size)
    return 0;
  *dx = rx - wx;
  *dy = ry - wy;
  return point_in_nonagon(*dx, *dy);
}

static void *event_loop(void *arg){
  nonagon_t *n = arg;
  int fd = ConnectionNumber(n->dpy);
  int grabbed = 0;
  for (;;) {
    while (XPending(n->dpy)) {
      XEvent ev;
      XNextEvent(n->dpy, &ev);
      if (ev.type == Expose) {
        pthread_mutex_lock(&n->lock);
        int size = n->size;
        pthread_mutex_unlock(&n->lock);
        XPutImage(n->dpy, n->w, n->gc, n->img, 0, 0, 0, 0, size, size);
      } else if (ev.type == KeyPress) {
        /* обе колонки раскладки: с Shift и без */
        KeySym k0 = XLookupKeysym(&ev.xkey, 0);
        KeySym k1 = XLookupKeysym(&ev.xkey, 1);
        if (k0 == XK_Escape || k1 == XK_Escape) goto done;
        int dir = 0;
        if (k0 == XK_plus  || k1 == XK_plus  ||
            k0 == XK_equal || k1 == XK_equal ||
            k0 == XK_KP_Add)
          dir = +1;
        if (k0 == XK_minus || k1 == XK_minus || k0 == XK_KP_Subtract)
          dir = -1;
        if (dir && n->running) {
          int dx, dy;
          if (cursor_over(n, &dx, &dy))
            zoom_step(n, dir);
        }
      } else if (ev.type == ButtonPress) {
        if (ev.xbutton.button == 3) goto done;
        if (ev.xbutton.button == 4) zoom_step(n, -1);
        if (ev.xbutton.button == 5) zoom_step(n, +1);
        if (ev.xbutton.button == 1) {
          pthread_mutex_lock(&n->lock);
          n->dragging = 1;
          n->offx = ev.xbutton.x_root - n->wx;
          n->offy = ev.xbutton.y_root - n->wy;
          pthread_mutex_unlock(&n->lock);
          XGrabPointer(n->dpy, n->w, True,
                       ButtonReleaseMask | PointerMotionMask,
                       GrabModeAsync, GrabModeAsync,
                       None, None, CurrentTime);
        }
      } else if (ev.type == MotionNotify) {
        pthread_mutex_lock(&n->lock);
        int dragging = n->dragging, offx = n->offx, offy = n->offy;
        pthread_mutex_unlock(&n->lock);
        if (dragging) {
          XEvent nxt;
          while (XPending(n->dpy)) {
            XPeekEvent(n->dpy, &nxt);
            if (nxt.type != MotionNotify) break;
            XNextEvent(n->dpy, &nxt);
            ev = nxt;
          }
          long tm = now_ms();
          if (tm < n->mvnext) {           /* не чаще ~30 Гц */
            XFlush(n->dpy);               /* осушить очередь запросов */
            continue;
          }
          n->mvnext = tm + 33;
          int nx = ev.xmotion.x_root - offx;
          int ny = ev.xmotion.y_root - offy;
          pthread_mutex_lock(&n->lock);
          int size = n->size;
          pthread_mutex_unlock(&n->lock);
          clamp_pos(n, &nx, &ny, size);
          pthread_mutex_lock(&n->lock);
          int changed = (nx != n->wx || ny != n->wy);
          if (changed) { n->wx = nx; n->wy = ny; }
          pthread_mutex_unlock(&n->lock);
          if (changed) {
            XMoveWindow(n->dpy, n->w, nx, ny);
            XFlush(n->dpy);
            text_win_paint(n);
          }
        }
      } else if (ev.type == ButtonRelease) {
        pthread_mutex_lock(&n->lock);
        n->dragging = 0;
        pthread_mutex_unlock(&n->lock);
        XUngrabPointer(n->dpy, CurrentTime);
      }
    }

    /* клавиатура: захват только пока курсор над фигурой */
    int dx, dy;
    if (n->running && cursor_over(n, &dx, &dy)) {
      if (!grabbed) {
        XGrabKeyboard(n->dpy, n->w, True,
                      GrabModeAsync, GrabModeAsync, CurrentTime);
        grabbed = 1;
      }
    } else if (grabbed) {
      XUngrabKeyboard(n->dpy, CurrentTime);
      grabbed = 0;
    }

    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(fd, &fds);
    struct timeval tv = {0, 50000};   /* 50 мс */
    select(fd + 1, &fds, NULL, NULL, &tv);
  }
done:
  if (grabbed) XUngrabKeyboard(n->dpy, CurrentTime);
  pthread_mutex_lock(&n->lock);
  n->running = 0;
  pthread_mutex_unlock(&n->lock);
  return NULL;
}

/* цвет центрального пикселя текстуры (BGRA).
   Центр: sat = 0 → белый, значит текст выйдет чёрным.
   Гвард нужен, чтобы неправильный порядок инициализации не ронял процесс */
static void center_rgb(nonagon_t *n, unsigned char *r,
                       unsigned char *g, unsigned char *b){
  if (!n->img || !n->img->data) { *r = 255; *g = 255; *b = 255; return; }
  unsigned char *d = (unsigned char *)n->img->data;
  unsigned char *p = d + 4 * ((size_t)(n->size / 2) * n->size + n->size / 2);
  *r = p[2]; *g = p[1]; *b = p[0];   /* BGRA */
}

void *nonagon_init(void){
  XInitThreads();
  nonagon_t *n = calloc(1, sizeof(nonagon_t));
  if (!n) return NULL;
  pthread_mutex_init(&n->lock, NULL);
  /* свой «голос» на каждый процесс: сид от PID и времени */
  srand((unsigned)((getpid() << 16) ^ (unsigned)time(NULL)));
  snd_make();
  int wl = wav_build(snd_wav);
  snprintf(snd_path, sizeof snd_path, "/tmp/nonagon_bump_%d.wav", (int)getpid());
  FILE *f = fopen(snd_path, "wb");
  if (f) { fwrite(snd_wav, 1, (size_t)wl, f); fclose(f); snd_have = 1; }
  n->running = 1;
  n->dpy = XOpenDisplay(NULL);
  if (!n->dpy) { pthread_mutex_destroy(&n->lock); free(n); return NULL; }
  n->scr  = DefaultScreen(n->dpy);
  n->Wscr = DisplayWidth(n->dpy, n->scr);   /* весь рабочий стол, все мониторы */
  n->Hscr = DisplayHeight(n->dpy, n->scr);
  n->vminx = 0;  n->vminy = 0;
  n->vmaxx = n->Wscr;  n->vmaxy = n->Hscr;
  if (!XMatchVisualInfo(n->dpy, n->scr, 32, TrueColor, &n->vinfo)) {
    XCloseDisplay(n->dpy);
    pthread_mutex_destroy(&n->lock);
    free(n);
    return NULL;
  }
  n->size = WIN;
  unsigned char *data = render_texture(WIN);
  if (!data) {
    XCloseDisplay(n->dpy);
    pthread_mutex_destroy(&n->lock);
    free(n);
    return NULL;
  }
  n->img = XCreateImage(n->dpy, n->vinfo.visual, 32, ZPixmap, 0,
                        (char *)data, WIN, WIN, 32, WIN * 4);
  if (!n->img) {
    free(data);
    XCloseDisplay(n->dpy);
    pthread_mutex_destroy(&n->lock);
    free(n);
    return NULL;
  }
  /* ---------- цвет текста: инверсия центра текстуры ---------- */
  unsigned char br, bgc, bb;
  center_rgb(n, &br, &bgc, &bb);          /* img уже существует */
  Colormap cmap = DefaultColormap(n->dpy, n->scr);
  XColor c;
  c.flags = DoRed | DoGreen | DoBlue;
  c.red   = (unsigned short)(0xFFFF - ((unsigned)br  << 8));
  c.green = (unsigned short)(0xFFFF - ((unsigned)bgc << 8));
  c.blue  = (unsigned short)(0xFFFF - ((unsigned)bb  << 8));
  if (!XAllocColor(n->dpy, cmap, &c)) {   /* цвет может кончиться — fallback */
    c.red = 0xFFFF; c.green = 0xFFFF; c.blue = 0xFFFF;
    XAllocColor(n->dpy, cmap, &c);
  }
  n->tfg = c.pixel;
  n->tcx = n->tcy = INT_MIN;
  n->tnext = 0;
  n->mvnext = 0;
  XSetWindowAttributes swa;
  memset(&swa, 0, sizeof swa);
  swa.override_redirect = True;
  swa.colormap = XCreateColormap(n->dpy, RootWindow(n->dpy, n->scr),
                                n->vinfo.visual, AllocNone);
  swa.background_pixmap = None;
  swa.border_pixel = 0;
  n->wx = (n->Wscr - WIN) / 2;
  n->wy = (n->Hscr - WIN) / 2;
  clamp_pos(n, &n->wx, &n->wy, WIN);
  n->w = XCreateWindow(n->dpy, RootWindow(n->dpy, n->scr),
                       n->wx, n->wy, WIN, WIN, 0, 32, InputOutput,
                       n->vinfo.visual,
                       CWOverrideRedirect | CWColormap |
                       CWBackPixmap | CWBorderPixel, &swa);
  if (!n->w) {
    XDestroyImage(n->img);
    XCloseDisplay(n->dpy);
    pthread_mutex_destroy(&n->lock);
    free(n);
    return NULL;
  }
  XClassHint ch;
  ch.res_name  = (char *)"nonagon";
  ch.res_class = (char *)"NonagonOverlay";
  XSetClassHint(n->dpy, n->w, &ch);
  Atom wt   = XInternAtom(n->dpy, "_NET_WM_WINDOW_TYPE", False);
  Atom dock = XInternAtom(n->dpy, "_NET_WM_WINDOW_TYPE_DOCK", False);
  XChangeProperty(n->dpy, n->w, wt, XA_ATOM, 32, PropModeReplace,
                  (unsigned char *)&dock, 1);
  XGCValues gcv;
  n->gc = XCreateGC(n->dpy, n->w, 0, &gcv);
  XPoint pts[N_SIDES];
  for (int i = 0; i < N_SIDES; i++) {
    pts[i].x = (short)vx[i];
    pts[i].y = (short)vy[i];
  }
  Region rgn = XPolygonRegion(pts, N_SIDES, EvenOddRule);
  XShapeCombineRegion(n->dpy, n->w, ShapeInput, 0, 0, rgn, ShapeSet);
  XDestroyRegion(rgn);
  XSelectInput(n->dpy, n->w, ExposureMask | KeyPressMask |
                             ButtonPressMask | ButtonReleaseMask);
  /* ---------- окно-подпись с координатами ---------- */
  XSetWindowAttributes sa;
  memset(&sa, 0, sizeof sa);
  sa.override_redirect = True;
  sa.colormap = XCreateColormap(n->dpy, RootWindow(n->dpy, n->scr),
                                n->vinfo.visual, AllocNone);
  sa.border_pixel = 0;                       /* обязательно для depth 32 */
  n->tw = XCreateWindow(n->dpy, RootWindow(n->dpy, n->scr), 0, 0, 1, 1, 0,
                        32, InputOutput, n->vinfo.visual,
                        CWOverrideRedirect | CWColormap | CWBorderPixel, &sa);
  n->tfont = XLoadQueryFont(n->dpy, "-misc-fixed-medium-r-normal--14-*");
  if (!n->tfont) n->tfont = XLoadQueryFont(n->dpy, "fixed");
  XMapWindow(n->dpy, n->w);
  XPutImage(n->dpy, n->w, n->gc, n->img, 0, 0, 0, 0, WIN, WIN);
  text_win_paint(n);
  XFlush(n->dpy);
  /* поток событий — последним, когда всё остальное готово */
  if (pthread_create(&n->ev_thread, NULL, event_loop, n) != 0) {
    nonagon_close(n);
    return NULL;
  }
  return n;
}

void nonagon_move(void *handle, int x, int y){
  nonagon_t *n = handle;
  if (!n) return;
  pthread_mutex_lock(&n->lock);
  int running = n->running, size = n->size;
  pthread_mutex_unlock(&n->lock);
  if (!running) return;
  clamp_pos(n, &x, &y, size);                /* вне блокировки */
  pthread_mutex_lock(&n->lock);
  int changed = (x != n->wx || y != n->wy);
  if (changed) { n->wx = x; n->wy = y; }
  pthread_mutex_unlock(&n->lock);
  if (changed) {
    XMoveWindow(n->dpy, n->w, x, y);
    text_win_paint(n);
    XFlush(n->dpy);
  }
}

int nonagon_done(void *handle){
  nonagon_t *n = handle;
  if (!n) return 0;
  pthread_mutex_lock(&n->lock);
  int r = n->running;
  pthread_mutex_unlock(&n->lock);
  return r;
}

void nonagon_close(void *handle){
  nonagon_t *n = handle;
  if (!n) return;
  pthread_join(n->ev_thread, NULL);
  XUngrabKeyboard(n->dpy, CurrentTime);
  XUngrabPointer(n->dpy, CurrentTime);
  XDestroyWindow(n->dpy, n->w);
  if (n->tw) XDestroyWindow(n->dpy, n->tw);
  if (n->tfont) XFreeFont(n->dpy, n->tfont);
  XFreeGC(n->dpy, n->gc);
  XDestroyImage(n->img);        /* заодно освобождает буфер data */
  XCloseDisplay(n->dpy);
  pthread_mutex_destroy(&n->lock);
  free(n);
}

static void text_win_paint(nonagon_t *n){
  if (!n->tw || !n->tfont) return;
  long tm = now_ms();
  if (tm < n->tnext) return;               /* не чаще ~30 Гц */
  n->tnext = tm + 30;
  pthread_mutex_lock(&n->lock);
  int wx = n->wx, wy = n->wy, size = n->size;
  pthread_mutex_unlock(&n->lock);
  int cx = wx + size / 2, cy = wy + size / 2;
  if (cx == n->tcx && cy == n->tcy) return;
  n->tcx = cx;  n->tcy = cy;
  char buf[64];
  snprintf(buf, sizeof buf, "(%d, %d)", cx, cy);
  int len = (int)strlen(buf);
  int dir, asc, dsc;
  XCharStruct cs;
  XTextExtents(n->tfont, buf, len, &dir, &asc, &dsc, &cs);
  const int pad = 8;
  int w = cs.width + 2 * pad, h = asc + dsc + 2 * pad;
  int px = (DisplayWidth(n->dpy, n->scr) - w) / 2;
  int py = DisplayHeight(n->dpy, n->scr) - h - 12;
  /* рисуем прямо в 32-битный pixmap: фон прозрачный, глифы — цветом */
  Pixmap mp = XCreatePixmap(n->dpy, n->tw, w, h, 32);
  GC mgc = XCreateGC(n->dpy, mp, 0, NULL);
  unsigned char br, bgc, bb;
  center_rgb(n, &br, &bgc, &bb);
  XSetForeground(n->dpy, mgc, 0);              /* всё прозрачно */
  XFillRectangle(n->dpy, mp, mgc, 0, 0, w, h);
  unsigned long fg = 0xFF000000UL
                   | ((unsigned long)(255 - br) << 16)
                   | ((unsigned long)(255 - bgc) << 8)
                   | (unsigned long)(255 - bb);
  XSetForeground(n->dpy, mgc, fg);
  XSetFont(n->dpy, mgc, n->tfont->fid);
  XDrawString(n->dpy, mp, mgc, pad, pad + asc, buf, len);
  XImage *img = XGetImage(n->dpy, mp, 0, 0, w, h, AllPlanes, ZPixmap);
  XFreeGC(n->dpy, mgc);
  XFreePixmap(n->dpy, mp);
  if (!img) return;
  XMoveResizeWindow(n->dpy, n->tw, px, py, w, h);
  XGCValues gcv;
  GC gc = XCreateGC(n->dpy, n->tw, 0, &gcv);
  XPutImage(n->dpy, n->tw, gc, img, 0, 0, 0, 0, w, h);
  XFreeGC(n->dpy, gc);
  XDestroyImage(img);                        /* освободит буфер */
  if (!n->tmap) { XMapRaised(n->dpy, n->tw); n->tmap = 1; }
  XFlush(n->dpy);
}
