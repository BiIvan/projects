#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <X11/extensions/shape.h>

#define N_SIDES   9
#define DIAMETER  234
#define RADIUS    (DIAMETER / 2)
#define WIN       DIAMETER
#define FADE_NEAR 3
#define FADE_FAR  44
#define SS        3            /* суперсэмплинг: 3x3 на пиксель */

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

/* радужный градиент: t=0 — чёрный, t=1 — белый, между — вся радуга */
static void rainbow(double t, double *r, double *g, double *b)
{
    double v = clamp01(t / 0.4);                    /* яркость: 0 -> 1   */
    double h = clamp01((t - 0.30) / 0.40) * 300.0;  /* оттенок: красный -> фиолетовый */
    double s = 1.0 - clamp01((t - 0.70) / 0.30);    /* насыщенность -> 0 = белый */
    double c = v * s;
    double x = c * (1.0 - fabs(fmod(h / 60.0, 2.0) - 1.0));
    double m = v - c;
    if      (h <  60) { *r = c + m; *g = x + m; *b = m; }
    else if (h < 120) { *r = x + m; *g = c + m; *b = m; }
    else if (h < 180) { *r = m;     *g = c + m; *b = x + m; }
    else if (h < 240) { *r = m;     *g = x + m; *b = c + m; }
    else if (h < 300) { *r = x + m; *g = m;     *b = c + m; }
    else              { *r = c + m; *g = m;     *b = x + m; }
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

    /* пиксели фигуры с суперсэмплингом */
    char *data = calloc((size_t)WIN * WIN * 4, 1);
    for (int y = 0; y < WIN; y++)
        for (int x = 0; x < WIN; x++) {
            double accR = 0, accG = 0, accB = 0, accA = 0;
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
                    double alpha = (dist - FADE_NEAR) / (FADE_FAR - FADE_NEAR);
                    if (alpha < 0) alpha = 0;
                    if (alpha > 1) alpha = 1;
                    double t = (px + py) / (2.0 * (WIN - 1));
                    double r, g, b;
                    rainbow(t, &r, &g, &b);
                    accR += r * alpha;      /* premultiplied alpha */
                    accG += g * alpha;
                    accB += b * alpha;
                    accA += alpha;
                }
            accR /= SS * SS; accG /= SS * SS;
            accB /= SS * SS; accA /= SS * SS;
            unsigned char *p = (unsigned char *)data + 4 * (y * WIN + x);
            int ir = (int)(accR * 255 + 0.5);
            int ig = (int)(accG * 255 + 0.5);
            int ib = (int)(accB * 255 + 0.5);
            int ia = (int)(accA * 255 + 0.5);
            if (ir > 255) ir = 255;
            if (ig > 255) ig = 255;
            if (ib > 255) ib = 255;
            p[0] = (unsigned char)ib;   /* B */
            p[1] = (unsigned char)ig;   /* G */
            p[2] = (unsigned char)ir;   /* R */
            p[3] = (unsigned char)ia;   /* A */
        }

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

    XGCValues gcv;
    GC gc = XCreateGC(dpy, w, 0, &gcv);

    /* клики мимо фигуры проходят сквозь окно */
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
            /* выкачиваем очередь: берём самое свежее движение */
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

    XDestroyWindow(dpy, w);
    XFreeGC(dpy, gc);
    XDestroyImage(img);
    XCloseDisplay(dpy);
    return 0;
}
