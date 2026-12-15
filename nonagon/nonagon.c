#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <X11/extensions/shape.h>

#define N_SIDES   9
#define DIAMETER  234
#define RADIUS    (DIAMETER / 2)
#define WIN       DIAMETER
#define FADE_NEAR 3
#define FADE_FAR  44
#define SS        4            /* суперсэмплинг 4x4 */

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef struct {
    Display *dpy;
    Window w;
    GC gc;
    XImage *img;
    XVisualInfo vinfo;
    int scr, Wscr, Hscr;
    int wx, wy;
    int dragging, offx, offy;
    int running;
    pthread_t ev_thread;      /* <-- вот эта строка */
    pthread_mutex_t lock;
} nonagon_t;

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

/* вершины фиксированы для всех инстансов — глобальные */
static double vx[N_SIDES], vy[N_SIDES];

typedef struct {
    int y0, y1;
    char *data;
} job_t;

static void *render_rows(void *arg)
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
                    angle += 30.0;
                    if (angle < 0)     angle += 360.0;
                    if (angle >= 360.0) angle -= 360.0;
                    double sat = clamp01(dist_c / RADIUS);

                    unsigned char r, g, b;
                    hsv_to_rgb(angle, sat, 1.0, &r, &g, &b);
                    accR += r * alpha;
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
            p[0] = (unsigned char)ib;
            p[1] = (unsigned char)ig;
            p[2] = (unsigned char)ir;
            p[3] = (unsigned char)ia;
        }
    return NULL;
}

static void clamp_pos(nonagon_t *n, int *x, int *y)
{
    if (*x < 0) *x = 0;
    if (*y < 0) *y = 0;
    if (*x > n->Wscr - WIN) *x = n->Wscr - WIN;
    if (*y > n->Hscr - WIN) *y = n->Hscr - WIN;
}

/* фоновый поток событий: Expose, клавиши, мышь, внутреннее перетаскивание */
static void *event_loop(void *arg)
{
    nonagon_t *n = arg;
    for (;;) {
        XEvent ev;
        XNextEvent(n->dpy, &ev);
        if (ev.type == Expose) {
            XPutImage(n->dpy, n->w, n->gc, n->img, 0, 0, 0, 0, WIN, WIN);
        } else if (ev.type == KeyPress) {
            if (XLookupKeysym(&ev.xkey, 0) == XK_Escape) break;
        } else if (ev.type == ButtonPress) {
            if (ev.xbutton.button == 3) break;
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
                int nx = ev.xmotion.x_root - offx;
                int ny = ev.xmotion.y_root - offy;
                pthread_mutex_lock(&n->lock);
                clamp_pos(n, &nx, &ny);
                int changed = (nx != n->wx || ny != n->wy);
                if (changed) { n->wx = nx; n->wy = ny; }
                pthread_mutex_unlock(&n->lock);
                if (changed) {
                    XMoveWindow(n->dpy, n->w, nx, ny);
                    XFlush(n->dpy);
                }
            }
        } else if (ev.type == ButtonRelease) {
            pthread_mutex_lock(&n->lock);
            n->dragging = 0;
            pthread_mutex_unlock(&n->lock);
            XUngrabPointer(n->dpy, CurrentTime);
        }
    }
    pthread_mutex_lock(&n->lock);
    n->running = 0;
    pthread_mutex_unlock(&n->lock);
    return NULL;
}

void nonagon_close(void *handle);

/* Создать и показать фигуру. Возвращает дескриптор или NULL. */
void *nonagon_init(void)
{
    XInitThreads();                       /* Xlib: разрешаем многопоточность */

    nonagon_t *n = calloc(1, sizeof(nonagon_t));
    if (!n) return NULL;
    pthread_mutex_init(&n->lock, NULL);
    n->running = 1;

    n->dpy = XOpenDisplay(NULL);
    if (!n->dpy) { free(n); return NULL; }
    n->scr  = DefaultScreen(n->dpy);
    n->Wscr = DisplayWidth(n->dpy, n->scr);
    n->Hscr = DisplayHeight(n->dpy, n->scr);

    if (!XMatchVisualInfo(n->dpy, n->scr, 32, TrueColor, &n->vinfo)) {
        XCloseDisplay(n->dpy);
        free(n);
        return NULL;
    }

    for (int i = 0; i < N_SIDES; i++) {
        double a = 2 * M_PI * i / N_SIDES - M_PI / 2;
        vx[i] = RADIUS + RADIUS * cos(a);
        vy[i] = RADIUS + RADIUS * sin(a);
    }

    /* рендер в 4 потока */
    char *data = calloc((size_t)WIN * WIN * 4, 1);
    enum { NTHREADS = 4 };
    pthread_t th[NTHREADS];
    job_t jobs[NTHREADS];
    int chunk = (WIN + NTHREADS - 1) / NTHREADS;
    for (int i = 0; i < NTHREADS; i++) {
        jobs[i].y0 = i * chunk;
        jobs[i].y1 = jobs[i].y0 + chunk;
        if (jobs[i].y1 > WIN) jobs[i].y1 = WIN;
        jobs[i].data = data;
        if (jobs[i].y0 < jobs[i].y1)
            pthread_create(&th[i], NULL, render_rows, &jobs[i]);
    }
    for (int i = 0; i < NTHREADS; i++)
        if (jobs[i].y0 < jobs[i].y1)
            pthread_join(th[i], NULL);

    n->img = XCreateImage(n->dpy, n->vinfo.visual, 32, ZPixmap, 0,
                          data, WIN, WIN, 32, WIN * 4);

    XSetWindowAttributes swa;
    memset(&swa, 0, sizeof swa);
    swa.override_redirect = True;
    swa.colormap = XCreateColormap(n->dpy, RootWindow(n->dpy, n->scr),
                                   n->vinfo.visual, AllocNone);
    swa.background_pixmap = None;
    swa.border_pixel = 0;

    n->wx = (n->Wscr - WIN) / 2;
    n->wy = (n->Hscr - WIN) / 2;
    n->w = XCreateWindow(n->dpy, RootWindow(n->dpy, n->scr),
                         n->wx, n->wy, WIN, WIN, 0, 32, InputOutput,
                         n->vinfo.visual,
                         CWOverrideRedirect | CWColormap |
                         CWBackPixmap | CWBorderPixel, &swa);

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
    XMapWindow(n->dpy, n->w);
    XGrabKeyboard(n->dpy, n->w, True, GrabModeAsync, GrabModeAsync, CurrentTime);
    XPutImage(n->dpy, n->w, n->gc, n->img, 0, 0, 0, 0, WIN, WIN);
    XFlush(n->dpy);

    if (pthread_create(&n->ev_thread, NULL, event_loop, n) != 0) {
        nonagon_close(n);
        return NULL;
    }
    return n;
}

/* Программный перенос окна. Координаты — левый верхний угол фигуры. */
void nonagon_move(void *handle, int x, int y)
{
    nonagon_t *n = handle;
    if (!n) return;
    pthread_mutex_lock(&n->lock);
    if (!n->running) { pthread_mutex_unlock(&n->lock); return; }
    clamp_pos(n, &x, &y);
    int changed = (x != n->wx || y != n->wy);
    if (changed) { n->wx = x; n->wy = y; }
    pthread_mutex_unlock(&n->lock);
    if (changed) {
        XMoveWindow(n->dpy, n->w, x, y);
        XFlush(n->dpy);
    }
}

/* 1 — фигура ещё жива, 0 — Esc/правый клик уже закрыли её */
int nonagon_done(void *handle)
{
    nonagon_t *n = handle;
    if (!n) return 0;
    pthread_mutex_lock(&n->lock);
    int r = n->running;
    pthread_mutex_unlock(&n->lock);
    return r;
}

/* Полная очистка. Идемпотентна: можно звать и после закрытия из Esc. */
void nonagon_close(void *handle)
{
    nonagon_t *n = handle;
    if (!n) return;
    pthread_join(n->ev_thread, NULL);
    XUngrabKeyboard(n->dpy, CurrentTime);
    XUngrabPointer(n->dpy, CurrentTime);   /* если перетаскивание не успело кончиться */
    XDestroyWindow(n->dpy, n->w);
    XFreeGC(n->dpy, n->gc);
    XDestroyImage(n->img);
    XCloseDisplay(n->dpy);
    pthread_mutex_destroy(&n->lock);
    free(n);
}
