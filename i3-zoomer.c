/* i3-zoomer - full-screen live zoom for X11/i3, driven by touchpad pinch.
 *
 * Pinch out: the whole screen zooms in around the pointer. Pinch in: back to normal.
 * While zoomed i3-zoomer acts as a tiny compositor: all top-level windows are redirected
 * off-screen and drawn magnified by XRender (scaling runs in the X server / GPU).
 * Mapping is proportional to the pointer: the pixel under the real cursor is always the
 * real pixel there, so clicks land exactly where you see them.
 * When not zoomed, nothing is redirected and i3-zoomer sleeps in XNextEvent (0% CPU).
 *
 * Signals: USR1 zoom in, USR2 zoom out (for i3 key bindings), INT/TERM quit.
 *
 * Safety: if i3-zoomer dies for any reason, the X server drops its redirection and the
 * normal screen comes back. A watchdog (SIGALRM) kills i3-zoomer if the render loop
 * stalls while zoomed, so a hang can never leave you with a frozen screen.
 */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include <X11/extensions/Xrender.h>
#include <X11/extensions/Xrandr.h>
#include <X11/extensions/Xcomposite.h>
#include <X11/extensions/Xdamage.h>
#include <X11/extensions/Xfixes.h>
#include <X11/extensions/shape.h>
#include <X11/extensions/XInput2.h>
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifndef I3_ZOOMER_VERSION
#define I3_ZOOMER_VERSION "0.3.0"
#endif

#define USAGE \
    "usage: i3-zoomer [-r fps] [-h] [-v]\n" \
    "Full-screen pinch-to-zoom for X11. Run it once (e.g. from your i3 config), then\n" \
    "pinch out on the touchpad to zoom around the pointer and pinch in to go back.\n\n" \
    "  -r fps   max redraw rate while zoomed (1-1000, default 60)\n" \
    "  -h       show this help\n" \
    "  -v       show version\n\n" \
    "While zoomed, Escape leaves zoom.\n\n" \
    "signals:  SIGUSR1 zoom in, SIGUSR2 zoom out (bind to keys with pkill -USR1 i3-zoomer)\n"

typedef struct {
    Window id;
    int x, y, w, h;            /* outer geometry incl. border */
    int mapped, alpha;
    XRenderPictFormat *fmt;
    Pixmap pix;
    Picture pic;
    Damage dmg;
} Win;

static Display *dpy;
static Window root, cow;
static int SW, SH, damage_ev, xi_op;
static Win *wins; static int nwins, capw;
static Picture wallpic, backpic, cowpic;   /* wallpic: root wallpaper pixmap, or 0 */
static Pixmap backpix;
static int zoomed, tree_dirty, need_redraw;
static KeyCode esc_key;
static int xcheck(void);

/* While zoomed, Escape (with any modifiers) leaves zoom. Grabbed only while zoomed,
 * so Escape works normally in apps the rest of the time. */
static void esc_grab(int on) {
    if (!esc_key) return;
    if (on) {
        XGrabKey(dpy, esc_key, AnyModifier, root, False, GrabModeAsync, GrabModeAsync);
        if (xcheck()) fputs("i3-zoomer: warning: Escape is grabbed by another program\n", stderr);
    } else {
        XUngrabKey(dpy, esc_key, AnyModifier, root);
    }
}
static double zoom = 1;

static volatile sig_atomic_t sig_in, sig_out, sig_quit;
static void on_sig(int s) {
    if (s == SIGUSR1) sig_in++; else if (s == SIGUSR2) sig_out++; else sig_quit = 1;
}
/* Windows vanish between requests all the time; those errors are expected.
 * We remember the last error so critical calls can be checked with xcheck(). */
static int xerr_code;
static int on_xerr(Display *d, XErrorEvent *e) { (void)d; xerr_code = e->error_code; return 0; }
static int xcheck(void) { XSync(dpy, False); int c = xerr_code; xerr_code = 0; return c; }

#define WATCHDOG_SECS 2
static void on_alarm(int s) { (void)s; _exit(3); }   /* async-signal-safe; server restores screen */

static double now(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

static void win_release(Win *w) {
    if (w->pic) XRenderFreePicture(dpy, w->pic);
    if (w->pix) XFreePixmap(dpy, w->pix);
    w->pic = 0; w->pix = 0;
}

static void win_free_all(void) {
    for (int i = 0; i < nwins; i++) {
        win_release(&wins[i]);
        if (wins[i].dmg) XDamageDestroy(dpy, wins[i].dmg);
    }
    nwins = 0;
}

/* Rebuild the stacking list (bottom to top). Only runs on structural changes. */
static void rebuild_tree(void) {
    Window r, p, *kids = NULL; unsigned n = 0;
    win_free_all();
    if (!XQueryTree(dpy, root, &r, &p, &kids, &n)) return;
    if ((int)n > capw) {
        Win *nw = realloc(wins, (n + 32) * sizeof *wins);
        if (!nw) { XFree(kids); tree_dirty = 0; return; }
        wins = nw; capw = n + 32;
    }
    for (unsigned i = 0; i < n; i++) {
        if (kids[i] == cow) continue;
        XWindowAttributes a;
        if (!XGetWindowAttributes(dpy, kids[i], &a)) continue;
        if (a.class != InputOutput || a.map_state != IsViewable) continue;
        Win *w = &wins[nwins++];
        memset(w, 0, sizeof *w);
        w->id = kids[i];
        w->x = a.x; w->y = a.y;
        w->w = a.width + 2 * a.border_width; w->h = a.height + 2 * a.border_width;
        w->fmt = XRenderFindVisualFormat(dpy, a.visual);
        w->alpha = w->fmt && w->fmt->type == PictTypeDirect && w->fmt->direct.alphaMask;
        w->mapped = 1;
        w->dmg = XDamageCreate(dpy, w->id, XDamageReportNonEmpty);
    }
    if (kids) XFree(kids);
    tree_dirty = 0;
    need_redraw = 1;
}

/* Monitors (RandR 1.5). Only the monitor under the pointer is zoomed; the others are
 * drawn live at 1x. With no monitor info the whole X screen counts as one monitor. */
#define MAX_MON 16
typedef struct { int x, y, w, h; } Rect;
static Rect mons[MAX_MON];
static int nmons;

static void load_monitors(void) {
    nmons = 0;
    int n = 0;
    XRRMonitorInfo *mi = XRRGetMonitors(dpy, root, True, &n);
    for (int i = 0; mi && i < n && nmons < MAX_MON; i++)
        if (mi[i].width > 0 && mi[i].height > 0)
            mons[nmons++] = (Rect){mi[i].x, mi[i].y, mi[i].width, mi[i].height};
    if (mi) XRRFreeMonitors(mi);
    if (nmons == 0) mons[nmons++] = (Rect){0, 0, SW, SH};
}

static void ensure_pic(Win *w) {
    if (w->pic || !w->fmt) return;
    w->pix = XCompositeNameWindowPixmap(dpy, w->id);
    if (!w->pix) return;
    w->pic = XRenderCreatePicture(dpy, w->pix, w->fmt, 0, NULL);
    XRenderSetPictureFilter(dpy, w->pic, FilterNearest, NULL, 0);
}

/* Draw one monitor's area. Screen point p shows source c + (p - c)/z: the pixel under
 * the pointer is the real one, and since c is inside the monitor the source never leaves
 * it. z = 1 gives the identity (unzoomed monitors). */
static void draw_monitor(const Rect *m, double z, int cx, int cy) {
    double inv = 1.0 / z, ox = cx * (1 - inv), oy = cy * (1 - inv);
    int mx1 = m->x + m->w, my1 = m->y + m->h;

    /* wallpaper (if any), then windows bottom to top. We never read the root window
     * itself: with the overlay up it would read back our own previous frame. */
    if (wallpic) {
        XTransform t = {{{XDoubleToFixed(inv), 0, XDoubleToFixed(ox)},
                         {0, XDoubleToFixed(inv), XDoubleToFixed(oy)},
                         {0, 0, XDoubleToFixed(1)}}};
        XRenderSetPictureTransform(dpy, wallpic, &t);
        XRenderComposite(dpy, PictOpSrc, wallpic, None, backpic,
                         m->x, m->y, 0, 0, m->x, m->y, m->w, m->h);
    }
    for (int i = 0; i < nwins; i++) {
        Win *w = &wins[i];
        /* where this window lands after zoom, clipped to the monitor */
        int dx0 = (int)floor((w->x - ox) * z), dy0 = (int)floor((w->y - oy) * z);
        int dx1 = (int)ceil((w->x + w->w - ox) * z), dy1 = (int)ceil((w->y + w->h - oy) * z);
        if (dx0 < m->x) dx0 = m->x;
        if (dy0 < m->y) dy0 = m->y;
        if (dx1 > mx1) dx1 = mx1;
        if (dy1 > my1) dy1 = my1;
        if (dx0 >= dx1 || dy0 >= dy1) continue;

        ensure_pic(w);
        if (!w->pic) continue;
        XTransform wt = {{{XDoubleToFixed(inv), 0, XDoubleToFixed(ox - w->x)},
                          {0, XDoubleToFixed(inv), XDoubleToFixed(oy - w->y)},
                          {0, 0, XDoubleToFixed(1)}}};
        XRenderSetPictureTransform(dpy, w->pic, &wt);
        XRenderComposite(dpy, w->alpha ? PictOpOver : PictOpSrc, w->pic, None, backpic,
                         dx0, dy0, 0, 0, dx0, dy0, dx1 - dx0, dy1 - dy0);
    }
}

/* The zoomed monitor is the smallest one containing the pointer: monitors can overlap
 * (mirrored outputs, or a big virtual monitor around real ones). Everything else is
 * drawn at 1x first, then the active monitor is drawn zoomed on top. */
static void draw(int cx, int cy) {
    const Rect *act = NULL;
    for (int i = 0; i < nmons; i++) {
        const Rect *m = &mons[i];
        if (cx >= m->x && cx < m->x + m->w && cy >= m->y && cy < m->y + m->h &&
            (!act || (long)m->w * m->h < (long)act->w * act->h))
            act = m;
    }
    Rect screen = {0, 0, SW, SH};
    int act_covers_screen = act && act->x <= 0 && act->y <= 0 &&
                            act->x + act->w >= SW && act->y + act->h >= SH;
    XRenderColor black = {0, 0, 0, 0xffff};
    if (!act_covers_screen || zoom <= 1) {
        XRenderFillRectangle(dpy, PictOpSrc, backpic, &black, 0, 0, SW, SH);
        draw_monitor(&screen, 1.0, cx, cy);
    }
    if (act && zoom > 1) {
        XRenderFillRectangle(dpy, PictOpSrc, backpic, &black, act->x, act->y, act->w, act->h);
        draw_monitor(act, zoom, cx, cy);
    }
    XRenderComposite(dpy, PictOpSrc, backpic, None, cowpic, 0, 0, 0, 0, 0, 0, SW, SH);
    XFlush(dpy);
}

static int query_pointer(int *x, int *y) {
    Window r, c; int wx, wy; unsigned m;
    return XQueryPointer(dpy, root, &r, &c, x, y, &wx, &wy, &m);
}

static Picture wallpaper_picture(XRenderPictFormat *fmt) {
    Atom prop = XInternAtom(dpy, "_XROOTPMAP_ID", True), type;
    if (prop == None) return 0;
    int f; unsigned long n, after; unsigned char *data = NULL; Picture p = 0;
    if (XGetWindowProperty(dpy, root, prop, 0, 1, False, XA_PIXMAP, &type, &f, &n, &after, &data) == Success
        && data && type == XA_PIXMAP && f == 32 && n == 1) {
        Pixmap pm = *(Pixmap *)data;
        XRenderPictureAttributes pa = {.repeat = RepeatNormal};
        p = XRenderCreatePicture(dpy, pm, fmt, CPRepeat, &pa);
        XRenderSetPictureFilter(dpy, p, FilterNearest, NULL, 0);
        if (xcheck()) p = 0;   /* stale/odd pixmap: just use black */
    }
    if (data) XFree(data);
    return p;
}

/* No-flash order: put the overlay up (it starts transparent, showing the current screen),
 * then redirect windows underneath it, then paint the first frame, all while other
 * clients are paused by the server grab. The screen never shows the bare root window. */
static void zoom_on(void) {
    if (zoomed) return;
    int scr = DefaultScreen(dpy);
    XRenderPictFormat *fmt = XRenderFindVisualFormat(dpy, DefaultVisual(dpy, scr));
    if (!fmt) { fputs("i3-zoomer: no render format for default visual\n", stderr); zoom = 1; return; }

    xcheck();
    load_monitors();
    wallpic = wallpaper_picture(fmt);
    backpix = XCreatePixmap(dpy, root, SW, SH, DefaultDepth(dpy, scr));
    backpic = XRenderCreatePicture(dpy, backpix, fmt, 0, NULL);

    XGrabServer(dpy);
    cow = XCompositeGetOverlayWindow(dpy, root);
    if (!cow || xcheck()) goto fail;
    XSetWindowBackgroundPixmap(dpy, cow, None);          /* never clear to black */
    XserverRegion empty = XFixesCreateRegion(dpy, NULL, 0);
    XFixesSetWindowShapeRegion(dpy, cow, ShapeInput, 0, 0, empty);   /* clicks pass through */
    XFixesDestroyRegion(dpy, empty);
    cowpic = XRenderCreatePicture(dpy, cow, fmt, 0, NULL);

    XCompositeRedirectSubwindows(dpy, root, CompositeRedirectManual);
    if (xcheck()) {   /* usually BadAccess: another compositor is running */
        fputs("i3-zoomer: cannot redirect windows (another compositor running?)\n", stderr);
        XRenderFreePicture(dpy, cowpic); cowpic = 0;
        XCompositeReleaseOverlayWindow(dpy, root);
        goto fail;
    }
    rebuild_tree();
    zoomed = 1;
    int cx = SW / 2, cy = SH / 2;
    query_pointer(&cx, &cy);
    draw(cx, cy);
    XUngrabServer(dpy);
    XSync(dpy, False);
    need_redraw = 0;
    esc_grab(1);
    alarm(WATCHDOG_SECS);
    return;

fail:
    XUngrabServer(dpy);
    XRenderFreePicture(dpy, backpic); XFreePixmap(dpy, backpix);
    if (wallpic) XRenderFreePicture(dpy, wallpic);
    backpic = 0; backpix = 0; wallpic = 0; cow = 0;
    XSync(dpy, False);
    zoom = 1;
}

/* Reverse: paint an exact 1x frame first, so the overlay already matches the real
 * screen, then unredirect and drop the overlay in one grabbed step. */
static void zoom_off(void) {
    if (!zoomed) return;
    zoom = 1;
    if (tree_dirty) rebuild_tree();
    draw(0, 0);
    XGrabServer(dpy);
    XCompositeUnredirectSubwindows(dpy, root, CompositeRedirectManual);
    XSync(dpy, False);
    XCompositeReleaseOverlayWindow(dpy, root);
    XUngrabServer(dpy);
    win_free_all();
    if (wallpic) XRenderFreePicture(dpy, wallpic);
    XRenderFreePicture(dpy, backpic);
    XRenderFreePicture(dpy, cowpic);
    XFreePixmap(dpy, backpix);
    wallpic = backpic = cowpic = 0; backpix = 0;
    cow = 0; zoomed = 0;
    esc_grab(0);
    alarm(0);
    XSync(dpy, False);
}

static void handle(XEvent *e, double *pinch_base) {
    if (e->type == GenericEvent && e->xcookie.extension == xi_op) {
        if (!XGetEventData(dpy, &e->xcookie)) return;
        XIGesturePinchEvent *g = e->xcookie.data;
        if (g->evtype == XI_GesturePinchBegin) *pinch_base = zoom;
        if (isfinite(g->scale) && g->scale > 0) zoom = *pinch_base * g->scale;
        if (zoom > 16) zoom = 16;
        if (zoom < 1) zoom = 1;
        if (!zoomed && zoom > 1.03) zoom_on();
        if (g->evtype == XI_GesturePinchEnd && zoom < 1.1) zoom_off();
        need_redraw = 1;
        XFreeEventData(dpy, &e->xcookie);
        return;
    }
    if (!zoomed) {
        if (e->type == ConfigureNotify && e->xconfigure.window == root) {
            SW = e->xconfigure.width; SH = e->xconfigure.height;
        }
        return;
    }
    if (e->type == damage_ev + XDamageNotify) {
        XDamageSubtract(dpy, ((XDamageNotifyEvent *)e)->damage, None, None);
        need_redraw = 1;
        return;
    }
    switch (e->type) {
    case ConfigureNotify:
        if (e->xconfigure.window == root) {   /* monitor/resolution change */
            zoom_off();
            SW = e->xconfigure.width; SH = e->xconfigure.height;
            break;
        }
        for (int i = 0; i < nwins; i++)
            if (wins[i].id == e->xconfigure.window) {
                Win *w = &wins[i];
                int nw = e->xconfigure.width + 2 * e->xconfigure.border_width;
                int nh = e->xconfigure.height + 2 * e->xconfigure.border_width;
                if (nw != w->w || nh != w->h) win_release(w);   /* new backing pixmap */
                w->x = e->xconfigure.x; w->y = e->xconfigure.y; w->w = nw; w->h = nh;
                need_redraw = 1;
            }
        tree_dirty = 1;   /* may also be a restack */
        break;
    case KeyPress:
        if (e->xkey.keycode == esc_key) zoom_off();
        break;
    case MapNotify: case UnmapNotify: case DestroyNotify: case ReparentNotify: case CirculateNotify:
        tree_dirty = 1;
        break;
    }
}

int main(int argc, char **argv) {
    double fps = 60;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-r") && i + 1 < argc) {
            char *end; errno = 0;
            fps = strtod(argv[++i], &end);
            if (errno || *end || !isfinite(fps) || fps < 1 || fps > 1000) {
                fputs("i3-zoomer: -r wants a number between 1 and 1000\n", stderr); return 1;
            }
        }
        else if (!strcmp(argv[i], "-p")) ; /* compat: pinch is always on */
        else if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--version")) { puts("i3-zoomer " I3_ZOOMER_VERSION); return 0; }
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) { fputs(USAGE, stdout); return 0; }
        else { fputs(USAGE, stderr); return 1; }
    }
    dpy = XOpenDisplay(NULL);
    if (!dpy) { fputs("i3-zoomer: cannot open display\n", stderr); return 1; }
    XSetErrorHandler(on_xerr);
    int scr = DefaultScreen(dpy);
    root = RootWindow(dpy, scr);
    SW = DisplayWidth(dpy, scr); SH = DisplayHeight(dpy, scr);

    int ev, er, maj, min;
    if (!XRenderQueryExtension(dpy, &ev, &er)) { fputs("i3-zoomer: no XRender\n", stderr); return 1; }
    maj = 0; min = 4;
    if (!XCompositeQueryExtension(dpy, &ev, &er) || (XCompositeQueryVersion(dpy, &maj, &min), maj == 0 && min < 2)) {
        fputs("i3-zoomer: no Composite 0.2+\n", stderr); return 1;
    }
    if (!XDamageQueryExtension(dpy, &damage_ev, &er)) { fputs("i3-zoomer: no Damage\n", stderr); return 1; }
    if (!XFixesQueryExtension(dpy, &ev, &er)) { fputs("i3-zoomer: no XFixes\n", stderr); return 1; }
    maj = 2; min = 4;
    if (!XQueryExtension(dpy, "XInputExtension", &xi_op, &ev, &er) ||
        XIQueryVersion(dpy, &maj, &min) != Success || maj * 100 + min < 204) {
        fputs("i3-zoomer: X server lacks XInput 2.4 gestures\n", stderr); return 1;
    }

    /* Single instance: two i3-zoomer instances would fight over the overlay window. */
    Atom lock = XInternAtom(dpy, "_I3_ZOOMER_LOCK", False);
    XGrabServer(dpy);
    if (XGetSelectionOwner(dpy, lock) != None) {
        XUngrabServer(dpy);
        fputs("i3-zoomer: already running\n", stderr); return 1;
    }
    Window lockwin = XCreateSimpleWindow(dpy, root, -1, -1, 1, 1, 0, 0, 0);
    XSetSelectionOwner(dpy, lock, lockwin, CurrentTime);
    XUngrabServer(dpy);

    /* Passive grab on root: every touchpad pinch comes to us. */
    unsigned char m[XIMaskLen(XI_LASTEVENT)] = {0};
    XISetMask(m, XI_GesturePinchBegin); XISetMask(m, XI_GesturePinchUpdate); XISetMask(m, XI_GesturePinchEnd);
    XIEventMask em = {XIAllMasterDevices, sizeof m, m};
    XIGrabModifiers mods = {XIAnyModifier, 0};
    xcheck();
    int gr = XIGrabPinchGestureBegin(dpy, XIAllMasterDevices, root, XIGrabModeAsync, XIGrabModeAsync, False, &em, 1, &mods);
    if (gr != 0 || mods.status != 0 || xcheck()) {
        fputs("i3-zoomer: cannot grab touchpad pinch (another program holds it?)\n", stderr); return 1;
    }
    XSelectInput(dpy, root, SubstructureNotifyMask | StructureNotifyMask);
    esc_key = XKeysymToKeycode(dpy, XK_Escape);

    struct sigaction sa = {.sa_handler = on_sig};
    sigaction(SIGUSR1, &sa, NULL); sigaction(SIGUSR2, &sa, NULL);
    sigaction(SIGINT, &sa, NULL); sigaction(SIGTERM, &sa, NULL);
    struct sigaction al = {.sa_handler = on_alarm};
    sigaction(SIGALRM, &al, NULL);

    double frame = 1.0 / fps, next = now(), pinch_base = 1;
    int lx = -1, ly = -1, xfd = ConnectionNumber(dpy);

    while (!sig_quit) {
        while (sig_in)  { sig_in--;  if (!zoomed) { zoom = 1; zoom_on(); } zoom *= 1.5; need_redraw = 1; }
        while (sig_out) { sig_out--; zoom /= 1.5; need_redraw = 1; if (zoom < 1.1) zoom_off(); }
        if (zoom > 16) zoom = 16;

        while (XPending(dpy)) {
            XEvent e;
            XNextEvent(dpy, &e);
            handle(&e, &pinch_base);
        }
        if (!zoomed) {   /* idle: sleep until X traffic or a signal (poll returns EINTR) */
            struct pollfd p = {xfd, POLLIN, 0};
            poll(&p, 1, -1);
            continue;
        }
        if (tree_dirty) rebuild_tree();

        Window r, c; int cx, cy, x, y; unsigned mm;
        XQueryPointer(dpy, root, &r, &c, &cx, &cy, &x, &y, &mm);
        if (cx != lx || cy != ly) { need_redraw = 1; lx = cx; ly = cy; }
        if (need_redraw) { draw(cx, cy); need_redraw = 0; }
        XSync(dpy, False);          /* bound latency; also proves the server is responding */
        alarm(WATCHDOG_SECS);       /* feed watchdog */

        next += frame;
        double d = next - now();
        if (d < 0) { next = now(); d = 0; }
        struct pollfd p = {xfd, POLLIN, 0};
        poll(&p, 1, (int)(d * 1000));
    }
    zoom_off();
    XCloseDisplay(dpy);
    return 0;
}
