/* i3-zoomer - full-screen live zoom for X11/i3, driven by touchpad pinch.
 *
 * Pinch out: the whole screen zooms in around the pointer. Pinch in: back to normal.
 * While zoomed i3-zoomer acts as a tiny compositor: all top-level windows are redirected
 * off-screen and drawn magnified by XRender (scaling runs in the X server / GPU).
 * Mapping is proportional to the pointer: the pixel under the real cursor is always the
 * real pixel there, so clicks land exactly where you see them.
 * When not zoomed, nothing is redirected and i3-zoomer sleeps in XNextEvent (0% CPU).
 *
 * The cursor is the real hardware cursor at normal size; it always points at the
 * right pixel because the zoom is centred on it. Escape leaves zoom (and still reaches the focused app).
 * Signals: USR1 zoom in, USR2 zoom out, HUP reset zoom (for key bindings), INT/TERM quit.
 *
 * Wayland: no protocol lets a client magnify the screen, so there i3-zoomer reads pinch
 * gestures from `libinput debug-events` and drives the compositor's own zoom
 * (Hyprland, GNOME or KDE Plasma). See wl_main().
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
#include <fcntl.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifndef I3_ZOOMER_VERSION
#define I3_ZOOMER_VERSION "0.5.0"
#endif

#define USAGE \
    "usage: i3-zoomer [-b backend] [-m mod] [-r fps] [-s] [-h] [-v]\n" \
    "Full-screen pinch-to-zoom for X11. Run it once (e.g. from your i3 config), then\n" \
    "pinch out on the touchpad to zoom around the pointer and pinch in to go back.\n\n" \
    "  -b name  x11, hyprland, gnome or kde (default: detected from the session)\n" \
    "  -m mod   only zoom when pinching while holding mod (super, alt, ctrl or shift);\n" \
    "           plain pinches then go to apps (e.g. browser zoom). Default: every pinch\n" \
    "  -r fps   max redraw rate while zoomed (1-1000, default: monitor refresh rate)\n" \
    "  -s       smooth (bilinear) scaling instead of sharp pixels\n" \
    "  -h       show this help\n" \
    "  -v       show version\n\n" \
    "While zoomed, Escape leaves zoom on X11 (the key still reaches the app).\n" \
    "Wayland needs `libinput debug-events` and membership of the input group.\n\n" \
    "signals:  SIGUSR1 zoom in, SIGUSR2 zoom out, SIGHUP reset\n" \
    "          (bind to keys with e.g. pkill -USR1 i3-zoomer)\n"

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
static int filter_smooth;
static const char *filter_name(void) { return filter_smooth ? FilterBilinear : FilterNearest; }
static int xcheck(void);

/* zoom is what is drawn; target is where keyboard/Escape steps animate to.
 * Pinch sets both, so it stays 1:1 with the fingers. */
static double zoom = 1, target = 1;

/* While zoomed we listen to raw pointer motion (to redraw the instant the pointer moves)
 * and raw key presses (Escape leaves zoom). Raw events are only observed, never grabbed,
 * so the keys still reach the focused app. */
static void raw_events(int on) {
    unsigned char m[XIMaskLen(XI_LASTEVENT)] = {0};
    if (on) { XISetMask(m, XI_RawMotion); XISetMask(m, XI_RawKeyPress); }
    XIEventMask em = {XIAllMasterDevices, sizeof m, m};
    XISelectEvents(dpy, root, &em, 1);
}


static volatile sig_atomic_t sig_in, sig_out, sig_reset, sig_quit;
static void on_sig(int s) {
    if (s == SIGUSR1) sig_in++;
    else if (s == SIGUSR2) sig_out++;
    else if (s == SIGHUP) sig_reset = 1;
    else sig_quit = 1;
}
/* Windows vanish between requests all the time; those errors are expected.
 * We remember the last error so critical calls can be checked with xcheck(). */
static int xerr_code;
static int on_xerr(Display *d, XErrorEvent *e) { (void)d; xerr_code = e->error_code; return 0; }
static int xcheck(void) { XSync(dpy, False); int c = xerr_code; xerr_code = 0; return c; }

#define WATCHDOG_SECS 2
#define ZOOM_MAX 16.0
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
    XRenderSetPictureFilter(dpy, w->pic, filter_name(), NULL, 0);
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
        XRenderSetPictureFilter(dpy, p, filter_name(), NULL, 0);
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
    raw_events(1);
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
    zoom = target = 1;
    if (tree_dirty) rebuild_tree();
    int cx = 0, cy = 0;
    query_pointer(&cx, &cy);
    draw(cx, cy);                     /* exact 1x frame */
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
    raw_events(0);
    alarm(0);
    XSync(dpy, False);
}

static void handle(XEvent *e, double *pinch_base) {
    if (e->type == GenericEvent && e->xcookie.extension == xi_op) {
        if (!XGetEventData(dpy, &e->xcookie)) return;
        int t = e->xcookie.evtype;
        if (t == XI_RawKeyPress) {
            if (zoomed && ((XIRawEvent *)e->xcookie.data)->detail == esc_key) target = 1;
        } else if (t == XI_RawMotion) {
            need_redraw = 1;
        } else if (t == XI_GesturePinchBegin || t == XI_GesturePinchUpdate || t == XI_GesturePinchEnd) {
            XIGesturePinchEvent *g = e->xcookie.data;
            if (t == XI_GesturePinchBegin) *pinch_base = zoom;
            if (isfinite(g->scale) && g->scale > 0) zoom = *pinch_base * g->scale;
            if (zoom > ZOOM_MAX) zoom = ZOOM_MAX;
            if (zoom < 1) zoom = 1;
            target = zoom;
            if (!zoomed && zoom > 1.03) zoom_on();
            if (t == XI_GesturePinchEnd && zoom < 1.1) zoom_off();
            need_redraw = 1;
        }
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
    case MapNotify: case UnmapNotify: case DestroyNotify: case ReparentNotify: case CirculateNotify:
        tree_dirty = 1;
        break;
    }
}

/* ======================================================================== Wayland ===
 * Wayland has no protocol for a client to read the screen and cover it with an
 * input-transparent overlay, so the X11 approach can't work. Instead:
 *   input: pinch gestures from `libinput debug-events` (needs the input group);
 *   output: the compositor's built-in zoom, which is smooth and follows the pointer.
 * Sway and other plain wlroots compositors have no zoom to drive, so they're refused. */
enum { WB_HYPRLAND, WB_GNOME, WB_KDE };
static int wl_backend;
static double wl_applied = 1, wl_last_apply;
static int kde_steps, gnome_on;
static char hypr_sock[sizeof(((struct sockaddr_un *)0)->sun_path)];
#define KDE_STEP 1.2          /* KWin zoom effect's default zoom factor per step */

static int run_cmd(char *const argv[]) {
    pid_t p = fork();
    if (p == 0) {
        int fd = open("/dev/null", O_WRONLY);
        if (fd >= 0) dup2(fd, 1);
        execvp(argv[0], argv);
        _exit(127);
    }
    if (p < 0) return -1;
    int st;
    while (waitpid(p, &st, 0) < 0) if (errno != EINTR) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int hypr_init(void) {
    const char *sig = getenv("HYPRLAND_INSTANCE_SIGNATURE"), *rt = getenv("XDG_RUNTIME_DIR");
    if (!sig || !*sig || strchr(sig, '/')) return -1;
    int n = -1;
    if (rt && *rt) {
        n = snprintf(hypr_sock, sizeof hypr_sock, "%s/hypr/%s/.socket.sock", rt, sig);
        if (n > 0 && n < (int)sizeof hypr_sock && access(hypr_sock, F_OK) == 0) return 0;
    }
    n = snprintf(hypr_sock, sizeof hypr_sock, "/tmp/hypr/%s/.socket.sock", sig);   /* Hyprland < 0.40 */
    return (n > 0 && n < (int)sizeof hypr_sock && access(hypr_sock, F_OK) == 0) ? 0 : -1;
}

static int hypr_cmd(const char *cmd) {
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    memcpy(a.sun_path, hypr_sock, sizeof a.sun_path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    char reply[64] = {0};
    int ok = connect(fd, (struct sockaddr *)&a, sizeof a) == 0 &&
             write(fd, cmd, strlen(cmd)) == (ssize_t)strlen(cmd) &&
             read(fd, reply, sizeof reply - 1) > 0 && !strncmp(reply, "ok", 2);
    close(fd);
    return ok ? 0 : -1;
}

static void kde_shortcut(const char *name) {
    char arg[64];
    snprintf(arg, sizeof arg, "string:%s", name);
    char *argv[] = {"dbus-send", "--session", "--type=method_call", "--dest=org.kde.kglobalaccel",
                    "/component/kwin", "org.kde.kglobalaccel.Component.invokeShortcut", arg, NULL};
    if (run_cmd(argv) != 0) fprintf(stderr, "i3-zoomer: dbus-send %s failed\n", name);
}

static void gsettings_set(const char *schema, const char *key, const char *val) {
    char *argv[] = {"gsettings", "set", (char *)schema, (char *)key, (char *)val, NULL};
    if (run_cmd(argv) != 0) fprintf(stderr, "i3-zoomer: gsettings set %s %s failed\n", key, val);
}

/* Push zoom z to the compositor. Spawning helpers (GNOME, KDE) is throttled to 20/s
 * unless final. Returns 1 if a newer value is still waiting to be pushed. */
static int wl_apply(double z, int final) {
    if (fabs(z - wl_applied) < 1e-3) return 0;
    double t = now();
    if (!final && wl_backend != WB_HYPRLAND && t - wl_last_apply < 0.05) return 1;
    wl_last_apply = t;
    char v[400];
    switch (wl_backend) {
    case WB_HYPRLAND:
        snprintf(v, sizeof v, "keyword cursor:zoom_factor %.3f", z);
        if (hypr_cmd(v) != 0) fputs("i3-zoomer: Hyprland didn't accept the zoom command\n", stderr);
        break;
    case WB_GNOME:
        if (z > 1.001) {
            if (!gnome_on) {
                gsettings_set("org.gnome.desktop.a11y.applications", "screen-magnifier-enabled", "true");
                gnome_on = 1;
            }
            snprintf(v, sizeof v, "%.2f", z);
            gsettings_set("org.gnome.desktop.a11y.magnifier", "mag-factor", v);
        } else if (gnome_on) {
            gsettings_set("org.gnome.desktop.a11y.magnifier", "mag-factor", "1.0");
            gsettings_set("org.gnome.desktop.a11y.applications", "screen-magnifier-enabled", "false");
            gnome_on = 0;
        }
        break;
    case WB_KDE: {   /* KWin zooms in fixed steps; follow the pinch step by step */
        int want = z <= 1.001 ? 0 : (int)lround(log(z) / log(KDE_STEP));
        if (want == 0 && kde_steps != 0) { kde_shortcut("view_actual_size"); kde_steps = 0; }
        while (kde_steps < want) { kde_shortcut("view_zoom_in"); kde_steps++; }
        while (kde_steps > want) { kde_shortcut("view_zoom_out"); kde_steps--; }
        break;
    }
    }
    wl_applied = z;
    return 0;
}

/* One line of `libinput debug-events` output, e.g.
 *  " event7   GESTURE_PINCH_UPDATE    +1.234s	2  0.12/ 0.34 ( 0.20/ 0.50 unaccelerated)  1.23 @  0.45"
 * The pinch scale (relative to the gesture start) is the number before '@'. */
static int li_devices;   /* DEVICE_ADDED lines seen: 0 means libinput can't open anything */
static void wl_line(const char *l, double *base) {
    if (strstr(l, "DEVICE_ADDED")) {
        li_devices++;
    } else if (strstr(l, "GESTURE_PINCH_BEGIN")) {
        *base = zoom;
    } else if (strstr(l, "GESTURE_PINCH_UPDATE")) {
        const char *at = strrchr(l, '@');
        if (!at) return;
        const char *p = at;
        while (p > l && p[-1] == ' ') p--;
        while (p > l && p[-1] != ' ' && p[-1] != '\t') p--;
        char *end;
        double sc = strtod(p, &end);
        if (end == p || !isfinite(sc) || sc <= 0) return;
        zoom = *base * sc;
        if (zoom > ZOOM_MAX) zoom = ZOOM_MAX;
        if (zoom < 1) zoom = 1;
    } else if (strstr(l, "GESTURE_PINCH_END")) {
        if (zoom < 1.1) zoom = 1;
        wl_apply(zoom, 1);
    }
}

static pid_t li_pid;
static int li_start(void) {
    const char *cmd = getenv("I3_ZOOMER_LIBINPUT_CMD");   /* tests feed recorded events */
    if (!cmd || !*cmd) cmd = "exec libinput debug-events";
    int p[2];
    if (pipe(p) < 0) return -1;
    li_pid = fork();
    if (li_pid == 0) {
        setpgid(0, 0);
        dup2(p[1], 1);
        close(p[0]); close(p[1]);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    close(p[1]);
    if (li_pid < 0) { close(p[0]); return -1; }
    fcntl(p[0], F_SETFD, FD_CLOEXEC);
    return p[0];
}

static int wl_main(const char *backend) {
    if (!strcmp(backend, "hyprland")) {
        wl_backend = WB_HYPRLAND;
        if (hypr_init() != 0) { fputs("i3-zoomer: can't find the Hyprland IPC socket "
                                      "(is HYPRLAND_INSTANCE_SIGNATURE set?)\n", stderr); return 1; }
    } else if (!strcmp(backend, "gnome")) wl_backend = WB_GNOME;
    else if (!strcmp(backend, "kde")) wl_backend = WB_KDE;
    else { fprintf(stderr, "i3-zoomer: unknown backend '%s'\n", backend); return 1; }

    /* single instance */
    char lockp[512];
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && *rt) snprintf(lockp, sizeof lockp, "%s/i3-zoomer.lock", rt);
    else snprintf(lockp, sizeof lockp, "/tmp/i3-zoomer-%u.lock", (unsigned)getuid());
    int lk = open(lockp, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lk < 0 || flock(lk, LOCK_EX | LOCK_NB) != 0) { fputs("i3-zoomer: already running\n", stderr); return 1; }

    struct sigaction sa = {.sa_handler = on_sig};
    sigaction(SIGUSR1, &sa, NULL); sigaction(SIGUSR2, &sa, NULL); sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGINT, &sa, NULL); sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    int fd = li_start();
    if (fd < 0) { perror("i3-zoomer: starting libinput"); return 1; }

    char buf[16384];
    size_t len = 0;
    double base = 1, deadline = now() + 3;   /* libinput must report devices by then */
    int pending = 0, rc = 0;
    static const char hint[] =
        "  Install libinput's tools (Debian/Ubuntu: libinput-tools, Arch/Fedora: libinput) and\n"
        "  add yourself to the input group: sudo usermod -aG input $USER, then log out and in.\n";
    while (!sig_quit) {
        while (sig_in)  { sig_in--;  zoom = fmin(zoom * 1.5, ZOOM_MAX); pending = wl_apply(zoom, 1); }
        while (sig_out) { sig_out--; zoom = zoom / 1.5 < 1.1 ? 1 : zoom / 1.5; pending = wl_apply(zoom, 1); }
        if (sig_reset)  { sig_reset = 0; zoom = 1; pending = wl_apply(zoom, 1); }

        int timeout = pending ? 50 : -1;
        if (!li_devices) {
            int left = (int)ceil((deadline - now()) * 1000);
            if (left <= 0) {
                fprintf(stderr, "i3-zoomer: libinput sees no input devices (no permission?).\n%s", hint);
                rc = 1;
                break;
            }
            if (timeout < 0 || left < timeout) timeout = left;
        }
        struct pollfd p = {fd, POLLIN, 0};
        int r = poll(&p, 1, timeout);
        if (r < 0) { if (errno == EINTR) continue; break; }
        if (r == 0) { pending = wl_apply(zoom, 0); continue; }

        if (len >= sizeof buf - 1) len = 0;   /* absurdly long line: drop it */
        ssize_t n = read(fd, buf + len, sizeof buf - 1 - len);
        if (n < 0) { if (errno == EINTR) continue; break; }
        if (n == 0) {
            fprintf(stderr, "i3-zoomer: `libinput debug-events` stopped.\n%s", hint);
            rc = 1;
            break;
        }
        len += n;
        buf[len] = 0;
        char *line = buf, *nl;
        while ((nl = strchr(line, '\n'))) { *nl = 0; wl_line(line, &base); line = nl + 1; }
        len = strlen(line);
        memmove(buf, line, len + 1);
        pending = wl_apply(zoom, 0);
    }
    zoom = 1;
    wl_apply(1, 1);                           /* leave the compositor unzoomed */
    if (li_pid > 0) { kill(-li_pid, SIGTERM); waitpid(li_pid, NULL, 0); }
    return rc;
}

/* x11 unless this is a Wayland session; NULL for an unsupported Wayland compositor. */
static const char *detect_backend(void) {
    const char *wd = getenv("WAYLAND_DISPLAY"), *st = getenv("XDG_SESSION_TYPE");
    if (!(wd && *wd) && !(st && !strcmp(st, "wayland"))) return "x11";
    const char *hy = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    if (hy && *hy) return "hyprland";
    const char *de = getenv("XDG_CURRENT_DESKTOP");
    if (de && strstr(de, "GNOME")) return "gnome";
    if (de && strstr(de, "KDE")) return "kde";
    return NULL;
}

/* Passive pinch grab on root for one device id. With mod, grab mod plus every
 * Caps/Num Lock combination so the locks don't matter. Returns 1 on success. */
static int grab_pinch(int dev, unsigned char *mask, int masklen, unsigned mod) {
    XIEventMask em = {dev, masklen, mask};
    XIGrabModifiers mods[4] = {{XIAnyModifier, 0}};
    int n = 1;
    if (mod) {
        unsigned locks[4] = {0, LockMask, Mod2Mask, LockMask | Mod2Mask};
        for (int i = 0; i < 4; i++) mods[i] = (XIGrabModifiers){(int)(mod | locks[i]), 0};
        n = 4;
    }
    xcheck();
    int r = XIGrabPinchGestureBegin(dpy, dev, root, XIGrabModeAsync, XIGrabModeAsync, False, &em, n, mods);
    int bad = 0;
    for (int i = 0; i < n; i++) bad |= mods[i].status;
    if (r != 0 || bad || xcheck()) {
        XIUngrabPinchGestureBegin(dpy, dev, root, n, mods);
        xcheck();
        return 0;
    }
    return 1;
}

/* Highest refresh rate of any active CRTC, so the magnified view keeps up with the
 * display. Falls back to 60 Hz. */
static double refresh_rate(void) {
    double best = 0;
    XRRScreenResources *res = XRRGetScreenResourcesCurrent(dpy, root);
    if (!res) return 60;
    for (int c = 0; c < res->ncrtc; c++) {
        XRRCrtcInfo *ci = XRRGetCrtcInfo(dpy, res, res->crtcs[c]);
        if (!ci) continue;
        for (int m = 0; ci->mode && m < res->nmode; m++) {
            XRRModeInfo *mi = &res->modes[m];
            if (mi->id == ci->mode && mi->hTotal && mi->vTotal) {
                double hz = (double)mi->dotClock / ((double)mi->hTotal * mi->vTotal);
                if (hz > best) best = hz;
            }
        }
        XRRFreeCrtcInfo(ci);
    }
    XRRFreeScreenResources(res);
    return (best >= 20 && best <= 1000) ? best : 60;
}

int main(int argc, char **argv) {
    double fps = 0;                    /* 0: use the monitor refresh rate */
    unsigned grab_mod = 0;             /* 0: every pinch */
    const char *backend = NULL;        /* NULL: detect */
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-r") && i + 1 < argc) {
            char *end; errno = 0;
            fps = strtod(argv[++i], &end);
            if (errno || *end || !isfinite(fps) || fps < 1 || fps > 1000) {
                fputs("i3-zoomer: -r wants a number between 1 and 1000\n", stderr); return 1;
            }
        }
        else if (!strcmp(argv[i], "-m") && i + 1 < argc) {
            const char *m = argv[++i];
            if (!strcmp(m, "super") || !strcmp(m, "mod4")) grab_mod = Mod4Mask;
            else if (!strcmp(m, "alt") || !strcmp(m, "mod1")) grab_mod = Mod1Mask;
            else if (!strcmp(m, "ctrl") || !strcmp(m, "control")) grab_mod = ControlMask;
            else if (!strcmp(m, "shift")) grab_mod = ShiftMask;
            else { fputs("i3-zoomer: -m wants super, alt, ctrl or shift\n", stderr); return 1; }
        }
        else if (!strcmp(argv[i], "-s")) filter_smooth = 1;
        else if ((!strcmp(argv[i], "-b") || !strcmp(argv[i], "--backend")) && i + 1 < argc) backend = argv[++i];
        else if (!strcmp(argv[i], "-p")) ; /* compat: pinch is always on */
        else if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--version")) { puts("i3-zoomer " I3_ZOOMER_VERSION); return 0; }
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) { fputs(USAGE, stdout); return 0; }
        else { fputs(USAGE, stderr); return 1; }
    }
    if (!backend) backend = detect_backend();
    if (!backend) {
        fputs("i3-zoomer: this Wayland compositor isn't supported. Wayland doesn't let apps\n"
              "  magnify the screen, so i3-zoomer drives the compositor's own zoom: supported are\n"
              "  Hyprland, GNOME and KDE Plasma (or force one with -b). Sway has no zoom feature.\n", stderr);
        return 1;
    }
    if (strcmp(backend, "x11")) {
        if (grab_mod) { fputs("i3-zoomer: -m only works on X11 (Wayland hides key state)\n", stderr); return 1; }
        return wl_main(backend);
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
    /* Grabbing only the master pointer is not enough: apps that select gesture events on
     * the touchpad (slave) device itself, as browsers do, would still get every pinch and
     * zoom along with us. A grab on XIAllDevices also covers the slave, so the pinch is
     * ours alone. Modifier state is tracked on master devices, so with -m we keep the
     * master grab too. Both grabs firing for one pinch is harmless: the zoom is computed
     * from the gesture's absolute scale, so a duplicate event changes nothing. */
    int all_ok = grab_pinch(XIAllDevices, m, sizeof m, grab_mod);
    int master_ok = (!all_ok || grab_mod) ? grab_pinch(XIAllMasterDevices, m, sizeof m, grab_mod) : 0;
    if (!all_ok && !master_ok) {
        fputs("i3-zoomer: cannot grab touchpad pinch (another program holds it?)\n", stderr); return 1;
    }
    if (!all_ok) fputs("i3-zoomer: warning: could only grab pinch on the master pointer; "
                       "some apps may zoom along\n", stderr);
    XSelectInput(dpy, root, SubstructureNotifyMask | StructureNotifyMask);
    esc_key = XKeysymToKeycode(dpy, XK_Escape);
    if (fps == 0) fps = refresh_rate();

    struct sigaction sa = {.sa_handler = on_sig};
    sigaction(SIGUSR1, &sa, NULL); sigaction(SIGUSR2, &sa, NULL);
    sigaction(SIGINT, &sa, NULL); sigaction(SIGTERM, &sa, NULL); sigaction(SIGHUP, &sa, NULL);
    struct sigaction al = {.sa_handler = on_alarm};
    sigaction(SIGALRM, &al, NULL);

    double frame = 1.0 / fps, last_draw = 0, pinch_base = 1;
    int lx = -1, ly = -1, xfd = ConnectionNumber(dpy);

    while (!sig_quit) {
        while (sig_in)  { sig_in--;  if (!zoomed) { zoom = target = 1; zoom_on(); } target *= 1.5; }
        while (sig_out) { sig_out--; target /= 1.5; }
        if (sig_reset) { sig_reset = 0; target = 1; }
        if (target > ZOOM_MAX) target = ZOOM_MAX;
        if (target < 1) target = 1;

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

        /* keyboard / Escape steps glide to the target (~150 ms) */
        int animating = fabs(target - zoom) > 1e-3;
        if (animating) {
            zoom += (target - zoom) * 0.3;
            if (fabs(target - zoom) < 0.01) zoom = target;
            need_redraw = 1;
        }
        if (zoom <= 1.0 + 1e-3 && target <= 1.0) { zoom_off(); continue; }

        /* raw motion wakes us instantly; this also catches warps (no raw event) */
        int cx, cy;
        if (query_pointer(&cx, &cy) && (cx != lx || cy != ly)) { lx = cx; ly = cy; need_redraw = 1; }

        double t = now();
        if (need_redraw && t - last_draw >= frame * 0.9) {
            draw(lx, ly);
            XSync(dpy, False);      /* bound latency; also proves the server is responding */
            need_redraw = 0;
            last_draw = t;
        }
        alarm(WATCHDOG_SECS);       /* feed watchdog */

        /* sleep until the next frame if something is pending, else until X traffic
         * (pointer motion, damage, gestures) or a signal; 50 ms cap catches pointer warps */
        int timeout = (need_redraw || animating) ? (int)ceil((last_draw + frame - now()) * 1000) : 50;
        if (timeout < 0) timeout = 0;
        if (XPending(dpy)) continue;
        struct pollfd p = {xfd, POLLIN, 0};
        poll(&p, 1, timeout);
    }
    zoom_off();
    XCloseDisplay(dpy);
    return 0;
}
