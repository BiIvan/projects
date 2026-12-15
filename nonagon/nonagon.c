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

/* HSV -> RGB: H [0,360], S [0,1], V [0,1] — как в color_wheel */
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

typedef struct {
    int y0, y1;              /* диапазон строк [y0, y1) этого потока */
    const double *vx, *vy;
    char *data;
} job_t;

/* рендер своих строк — тело пиксельного цикла целиком */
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
                        double cross = (j->vx[jn] - j->vx[i]) * (py - j->vy[i])
                                     - (j->vy[jn] - j->vy[i]) * (px - j->vx[i]);
                        if (cross < 0) inside = 0;
                        double d = seg_dist(px, py,
                                            j->vx[i], j->vy[i],
                                            j->vx[jn], j->vy[jn]);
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
            int ir = (int)(accR + 0.5);
            int ig = (int)(accG + 0.5);
            int ib = (int)(accB + 0.5);
            int ia = (int)(accA * 255 + 0.5);
            if (ir > 255) ir = 255;
            if (ig > 255) ig = 255;
            if (ib > 255) ib = 255;
            p[0] = (unsigned char)ib;   /* B */
            p[1] = (unsigned char)ig;   /* G */
            p[2] = (unsigned char)ir;   /* R */
            p[3] = (unsigned char)ia;   /* A */
        }
    return NULL;
}

int main(void)
{
    Display *dpy = XOpenDisplay(NULL);
    if (!dpy) { fprintf(stderr, "cannot open display\n"); return 1; }
    int scr = DefaultScreen(dpy);
    int Wscr = DisplayWidth(dpy, scr), Hscr = DisplayHeight(dpy, scr);

    XVisualInfo vinfo;
    if (!XMatchVisualInfo(dpy, scr, 32, TrueColor, &vinfo)) {
        fprintf(stderr, "no 32-bit visual\n");
        return 1;
    }

    double vx[N_SIDES], vy[N_SIDES];
    for (int i = 0; i < N_SIDES; i++) {
        double a = 2 * M_PI * i / N_SIDES - M_PI / 2;
        vx[i] = RADIUS + RADIUS * cos(a);
        vy[i] = RADIUS + RADIUS * sin(a);
    }

    char *data = calloc((size_t)WIN * WIN * 4, 1);

    /* рендер в 4 потоках по диапазонам строк */
    enum { NTHREADS = 4 };
    pthread_t th[NTHREADS];
    job_t jobs[NTHREADS];
    int chunk = (WIN + NTHREADS - 1) / NTHREADS;
    for (int i = 0; i < NTHREADS; i++) {
        jobs[i].y0 = i * chunk;
        jobs[i].y1 = jobs[i].y0 + chunk;
        if (jobs[i].y1 > WIN) jobs[i].y1 = WIN;
        jobs[i].vx = vx;
        jobs[i].vy = vy;
        jobs[i].data = data;
        if (jobs[i].y0 < jobs[i].y1)
            pthread_create(&th[i], NULL, render_rows, &jobs[i]);
    }
    for (int i = 0; i < NTHREADS; i++)
        if (jobs[i].y0 < jobs[i].y1)
            pthread_join(th[i], NULL);

    XImage *img = XCreateImage(dpy, vinfo.visual, 32, ZPixmap, 0,
                               data, WIN, WIN, 32, WIN * 4);

    XSetWindowAttributes swa;
    memset(&swa, 0, sizeof swa);
    swa.override_redirect = True;
    swa.colormap = XCreateColormap(dpy, RootWindow(dpy, scr), vinfo.visual, AllocNone);
    swa.background_pixmap = None;
    swa.border_pixel = 0;

    int wx = (Wscr - WIN) / 2, wy = (Hscr - WIN) / 2;
    Window w = XCreateWindow(dpy, RootWindow(dpy, scr), wx, wy, WIN, WIN, 0,
                             32, InputOutput, vinfo.visual,
                             CWOverrideRedirect | CWColormap |
                             CWBackPixmap | CWBorderPixel, &swa);

    Atom wt   = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE", False);
    Atom dock = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_DOCK", False);
    XChangeProperty(dpy, w, wt, XA_ATOM, 32, PropModeReplace,
                    (unsigned char *)&dock, 1);

    XGCValues gcv;
    GC gc = XCreateGC(dpy, w, 0, &gcv);

    XPoint pts[N_SIDES];
    for (int i = 0; i < N_SIDES; i++) {
        pts[i].x = (short)vx[i];
        pts[i].y = (short)vy[i];
    }
    Region rgn = XPolygonRegion(pts, N_SIDES, EvenOddRule);
    XShapeCombineRegion(dpy, w, ShapeInput, 0, 0, rgn, ShapeSet);
    XDestroyRegion(rgn);

    XSelectInput(dpy, w, ExposureMask | KeyPressMask |
                          ButtonPressMask | ButtonReleaseMask);
    XMapWindow(dpy, w);
    XGrabKeyboard(dpy, w, True, GrabModeAsync, GrabModeAsync, CurrentTime);
    XPutImage(dpy, w, gc, img, 0, 0, 0, 0, WIN, WIN);
    XFlush(dpy);

    int dragging = 0, offx = 0, offy = 0;
    for (;;) {
        XEvent ev;
        XNextEvent(dpy, &ev);
        if (ev.type == Expose) {
            XPutImage(dpy, w, gc, img, 0, 0, 0, 0, WIN, WIN);
        } else if (ev.type == KeyPress) {
            if (XLookupKeysym(&ev.xkey, 0) == XK_Escape) break;
        } else if (ev.type == ButtonPress) {
            if (ev.xbutton.button == 3) break;
            if (ev.xbutton.button == 1) {
                dragging = 1;
                offx = ev.xbutton.x_root - wx;
                offy = ev.xbutton.y_root - wy;
                XGrabPointer(dpy, w, True,
                             ButtonReleaseMask | PointerMotionMask,
                             GrabModeAsync, GrabModeAsync,
                             None, None, CurrentTime);
            }
        } else if (ev.type == MotionNotify && dragging) {
            XEvent nxt;
            while (XPending(dpy)) {
                XPeekEvent(dpy, &nxt);
                if (nxt.type != MotionNotify) break;
                XNextEvent(dpy, &nxt);
                ev = nxt;
            }
            int nx = ev.xmotion.x_root - offx;
            int ny = ev.xmotion.y_root - offy;
            if (nx < 0) nx = 0;
            if (ny < 0) ny = 0;
            if (nx > Wscr - WIN) nx = Wscr - WIN;
            if (ny > Hscr - WIN) ny = Hscr - WIN;
            if (nx != wx || ny != wy) {
                wx = nx; wy = ny;
                XMoveWindow(dpy, w, wx, wy);
                XFlush(dpy);
            }
        } else if (ev.type == ButtonRelease && dragging) {
            dragging = 0;
            XUngrabPointer(dpy, CurrentTime);
        }
    }

    XUngrabKeyboard(dpy, CurrentTime);
    XDestroyWindow(dpy, w);
    XFreeGC(dpy, gc);
    XDestroyImage(img);
    XCloseDisplay(dpy);
    return 0;
}