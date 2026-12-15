#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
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
#define NBINS     512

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

/* HSV -> RGB, h в градусах 0..360, s и v в 0..1 */
static void hsv_to_rgb(double h, double s, double v,
                       double *r, double *g, double *b)
{
    double c  = v * s;
    double hp = h / 60.0;
    double x  = c * (1.0 - fabs(fmod(hp, 2.0) - 1.0));
    double m  = v - c;
    if      (hp < 1) { *r = c + m; *g = x + m; *b = m; }
    else if (hp < 2) { *r = x + m; *g = c + m; *b = m; }
    else if (hp < 3) { *r = m;     *g = c + m; *b = x + m; }
    else if (hp < 4) { *r = m;     *g = x + m; *b = c + m; }
    else if (hp < 5) { *r = x + m; *g = m;     *b = c + m; }
    else             { *r = c + m; *g = m;     *b = x + m; }
}

/* цвет по шагу градиента: Hue = t * 360, S = 1, V = 1 */
static void rainbow(double t, double *r, double *g, double *b)
{
    hsv_to_rgb(clamp01(t) * 360.0, 1.0, 1.0, r, g, b);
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

    /* размах фигуры вдоль диагонали — для шкалы градиента */
    double smin = 1e9, smax = -1e9;
    for (int i = 0; i < N_SIDES; i++) {
        double s = vx[i] + vy[i];
        if (s < smin) smin = s;
        if (s > smax) smax = s;
    }

    /* проход 1: альфа каждого пикселя (суперсэмплинг) */
    float *amap = malloc(sizeof(float) * WIN * WIN);
    if (!amap) { fprintf(stderr, "no memory\n"); return 1; }
    for (int y = 0; y < WIN; y++)
        for (int x = 0; x < WIN; x++) {
            double accA = 0;
            for (int sy = 0; sy < SS; sy++)
                for (int sx = 0; sx < SS; sx++) {
                    double px = x + (sx + 0.5) / SS;
                    double py = y + (sy + 0.5) / SS;
                    int inside = 1;
                    double dist = 1e9;
                    for (int i = 0; i < N_SIDES; i++) {
                        int j = (i + 1) % N_SIDES;
                        double cross = (vx[j] - vx[i]) * (py - vy[i])
                                     - (vy[j] - vy[i]) * (px - vx[i]);
                        if (cross < 0) inside = 0;
                        double d = seg_dist(px, py, vx[i], vy[i], vx[j], vy[j]);
                        if (d < dist) dist = d;
                    }
                    if (!inside) continue;
                    accA += smoothstep(FADE_NEAR, FADE_FAR, dist);
                }
            amap[y * WIN + x] = (float)(accA / (SS * SS));
        }

    /* гистограмма видимой (альфа-взвешенной) площади по диагонали */
    double hist[NBINS];
    memset(hist, 0, sizeof hist);
    for (int y = 0; y < WIN; y++)
        for (int x = 0; x < WIN; x++) {
            double a = amap[y * WIN + x];
            if (a <= 0) continue;
            double s = (x + 0.5) + (y + 0.5);
            int bin = (int)(((s - smin) / (smax - smin)) * NBINS);
            if (bin < 0) bin = 0;
            if (bin >= NBINS) bin = NBINS - 1;
            hist[bin] += a;
        }

    double total = 0;
    for (int i = 0; i < NBINS; i++) total += hist[i];
    if (total <= 0) total = 1;

    /* LUT: диагональ -> t, чтобы каждый цветовой отрезок
       занимал равную видимую площадь */
    double t_lut[NBINS];
    double cum = 0;
    for (int i = 0; i < NBINS; i++) {
        t_lut[i] = (cum + hist[i] * 0.5) / total;
        cum += hist[i];
    }

    /* проход 2: цвет по LUT, премультиплицированная альфа */
    char *data = calloc((size_t)WIN * WIN * 4, 1);
    for (int y = 0; y < WIN; y++)
        for (int x = 0; x < WIN; x++) {
            double a = amap[y * WIN + x];
            unsigned char *p = (unsigned char *)data + 4 * (y * WIN + x);
            if (a <= 0) continue;
            double s = (x + 0.5) + (y + 0.5);
            int bin = (int)(((s - smin) / (smax - smin)) * NBINS);
            if (bin < 0) bin = 0;
            if (bin >= NBINS) bin = NBINS - 1;
            double r, g, bl;
            rainbow(t_lut[bin], &r, &g, &bl);
            p[0] = (unsigned char)(bl * a * 255 + 0.5);   /* B */
            p[1] = (unsigned char)(g  * a * 255 + 0.5);   /* G */
            p[2] = (unsigned char)(r  * a * 255 + 0.5);   /* R */
            p[3] = (unsigned char)(a  * 255 + 0.5);       /* A */
        }
    free(amap);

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
