/* nonagon.c — девятиугольник с диагональным градиентом
 * чёрный -> белый поверх экрана, восстановление фона по любой клавише
 * или кнопке мыши. Чистый Xlib, без cairo/gdk.
 * Сборка: gcc nonagon.c -o nonagon -lX11 -lm
 */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/XKBlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <unistd.h>

#define N_SIDES 9
#define RADIUS  280

static void draw_nonagon(Display *dpy, Window w, int W, int H)
{
    int R = H / 3;
    int cx = W / 2, cy = H / 2;
    XPoint pts[N_SIDES];
    for (int i = 0; i < N_SIDES; i++) {
        double a = 2 * M_PI * i / N_SIDES - M_PI / 2;
        pts[i].x = (short)(cx + R * cos(a));
        pts[i].y = (short)(cy + R * sin(a));
    }
    Region rgn = XPolygonRegion(pts, N_SIDES, EvenOddRule);

    XGCValues gcv;
    GC gc = XCreateGC(dpy, w, 0, &gcv);
    XSetRegion(dpy, gc, rgn);

    int ymin = H, ymax = 0, xmin = W, xmax = 0;
    for (int i = 0; i < N_SIDES; i++) {
        if (pts[i].y < ymin) ymin = pts[i].y;
        if (pts[i].y > ymax) ymax = pts[i].y;
        if (pts[i].x < xmin) xmin = pts[i].x;
        if (pts[i].x > xmax) xmax = pts[i].x;
    }
    /* вертикальный градиент построчно внутри области многоугольника */
    for (int y = ymin; y <= ymax; y++) {
        double t = (double)(y - ymin) / (ymax - ymin);
        int r = (int)(40 + 200 * t);
        int g = (int)(40 + 200 * t);
        int b = (int)(160 + 60 * t);
        XSetForeground(dpy, gc, (r << 16) | (g << 8) | b);
        XFillRectangle(dpy, w, gc, xmin, y, xmax - xmin, 1);
    }
    XDestroyRegion(rgn);
    XFreeGC(dpy, gc);
}

int main(void)
{
    Display *dpy = XOpenDisplay(NULL);
    if (!dpy) { fprintf(stderr, "cannot open display\n"); return 1; }
    int scr = DefaultScreen(dpy);
    int W = DisplayWidth(dpy, scr);
    int H = DisplayHeight(dpy, scr);

    XSetWindowAttributes swa;
    memset(&swa, 0, sizeof swa);
    swa.override_redirect = True;      /* окно без рамки, поверх всего */

    Window w = XCreateWindow(dpy, RootWindow(dpy, scr), 0, 0, W, H, 0,
                             CopyFromParent, InputOutput, CopyFromParent,
                             CWOverrideRedirect, &swa);
    XSelectInput(dpy, w, ExposureMask | KeyPressMask | ButtonPressMask);
    XMapWindow(dpy, w);
    XSetInputFocus(dpy, w, RevertToNone, CurrentTime);  /* чтобы ловить клавиши */

    int drawn = 0;
    for (;;) {
        XEvent ev;
        XNextEvent(dpy, &ev);
        if (ev.type == Expose && ev.xexpose.count == 0 && !drawn) {
            draw_nonagon(dpy, w, W, H);
            drawn = 1;
        } else if (ev.type == KeyPress || ev.type == ButtonPress) {
            break;
        }
    }
    XDestroyWindow(dpy, w);
    XCloseDisplay(dpy);
    return 0;
}