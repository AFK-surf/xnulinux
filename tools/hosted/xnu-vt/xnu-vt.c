// SPDX-License-Identifier: GPL-2.0-only
/* The hosted macOS on a Linux virtual terminal: while its VT is the active one it has the output and the host's keyboards
 * and pointers (XnuInput's input_in). Runs as root; Ctrl-Alt-F<n> leaves for VT n, with the keys that are Ctrl and Alt on
 * the desktop too.
 *
 *     xnu-vt --tty /dev/tty8 [--output kms|gpu] [--mode native|native@2|WIDTHxHEIGHT[@2]] [--card /dev/dri/card0]
 *            [--input /var/tmp/xnu-input]
 *
 * Each frame is shown from the hosted system's own memory: gpu copies it on the GPU (xnu-vt-vk.c), kms on the CPU into one of
 * two dumb buffers that take turns on the screen, which any KMS driver has.
 *
 *     xnu-vt --serve SOCKET
 *
 * takes no VT and shows nothing: it gives the frames to a window on the desktop (xnu-view.py), a user's program that has no
 * business in the hosted system's memory (serve).
 * --mode asks xnu.ko for a display mode when the VT is entered. The hosted pointer image is not in the frame: an arrow is
 * drawn where the pointer was sent. While the VT is the active one an Apple keyboard's modifiers are where it has them
 * printed, whatever hid_apple was told to swap for the desktop.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <linux/vt.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include "xnu-vt-vk.h"

#define MAX_DEV 32
#define BIT(a, n) (((a)[(n) / 8] >> ((n) % 8)) & 1)

static void die(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "xnu-vt: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(1);
}

struct rec { uint16_t type, code; int32_t value; } __attribute__((packed));

/* touchpad: a multi-touch pad (a MacBook's): one finger moves the pointer, two scroll, a press is a click (with two
 * fingers on the pad, the right button), and a tap of two fingers is the right button too. res: its units a millimetre;
 * last: where the finger was, have: whether last is of this touch; fingers: how many are on it; button: the one its
 * press sent; touch: when the touch began (seconds), most: the most fingers it had, travel: how far they went (mm),
 * pressed: whether it pressed the pad. scan: the HID usage of the key whose report comes next. */
struct dev {
    int fd; char name[24]; int abs_min[2], abs_max[2], hires[2];
    int keyboard, touchpad, res[2], last[2], have[2], fingers, button, most, pressed, scan;
    double touch, travel;
};

static int tty = -1, drm = -1, input = -1, old_kbmode = K_UNICODE, vt_num;
static int width, height;   /* the desktop's: where the pointer may go */
static size_t room;
static const char *ask;
static uint32_t crtc_id, conn_id, mode_w, mode_h, scale;
static uint32_t cell;

/* xnu.ko's struct fb_ctl at fb_pa (XnuDisplay's FramebufferControl), then the scanout, mapped through fki */
struct fb_ctl {
    uint32_t magic, max_width, max_height, want_width, want_height, want_density, width, height, present_beat;
    uint32_t frame_seq, frame_id, frame_width, frame_height, frame_row_bytes;
    uint64_t frame_offset;
    uint32_t frame_ranges, frame_submits, frame_serial;
    uint32_t desktop[4];   /* x, y, width, height on the display; width 0: all of it */
    uint32_t reserved[9];
    struct { uint64_t pa, len; } ranges[];
};
#define FB_CTL_MAGIC 0x4d424658u
#define FB_CTL_SIZE 0x40000
#define HOLD_US 4500   /* and copying and presenting take up to 2.5 ms, of a frame's 8.3 at 120 Hz */
#define FB_CTL_RANGES ((FB_CTL_SIZE - 128) / 16)
static volatile struct fb_ctl *ctl;
/* The display, and where on it macOS's desktop is: not all of it in a mode that leaves a notch's rows out. The pointer's
 * positions are the desktop's, and so is a frame. width 0: there is no display. */
struct desk { uint32_t x, y, width, height, display_w, display_h; };
static struct desk pointed;   /* width and height's */
static struct { uint32_t id; void *map; size_t len; unsigned long used; int dmabuf; } surfaces[VKP_SOURCES];   /* dmabuf: -1 none */
static unsigned long surface_clock, waits, recopies, forced, imported;
static pthread_mutex_t gpu_lock = PTHREAD_MUTEX_INITIALIZER;
static int gpu, gpu_on, gpu_wanted;   /* gpu: --output gpu; the others hold the presenting thread of either output */
static drmModeModeInfo mode;
/* --output kms: the two buffers, what was last drawn in each, the one on the screen, and whether a flip to it is under way */
static struct { uint32_t fb_id, pitch; uint8_t *map; size_t size; struct vkp_view drawn; } screens[2];
static int front, flipping;
static struct dev devs[MAX_DEV];
static int ndev, active;
static uint8_t held[KEY_MAX / 8 + 1];
static double px, py;
static struct rec out[256];
static int nout;
static unsigned long frames, records;

static uint64_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}

static int clicked;   /* the records not yet sent press or release a button */

static void put(uint16_t type, uint16_t code, int32_t value)
{
    if (nout == (int)(sizeof out / sizeof out[0]))
        die("more than %d input records without a report end", nout);
    out[nout++] = (struct rec){type, code, value};
    clicked |= type == EV_KEY && code >= BTN_LEFT && code <= BTN_MIDDLE;
}

static void flush_input(void)
{
    if (!nout)
        return;
    put(EV_SYN, 0, 0);
    ssize_t n = write(input, out, nout * sizeof out[0]);
    if (n != (ssize_t)(nout * sizeof out[0]))
        die("input write: %s", n < 0 ? strerror(errno) : "short");
    records += nout;
    nout = 0;
}

static void release_keys(void)
{
    for (int k = 0; k <= KEY_MAX; k++)
        if (BIT(held, k)) {
            put(EV_KEY, k, 0);
            held[k / 8] &= ~(1 << (k % 8));
            if (nout > 200)
                flush_input();
        }
    flush_input();
}

/* Keyboards, mice and absolute pointers not open yet (at the VT's start, and those plugged in later); a device with
 * only a power or lid key stays with the system. */
static char refused[MAX_DEV][sizeof devs[0].name];
static int nrefused;

static void open_devices(void)
{
    DIR *d = opendir("/dev/input");
    struct dirent *e;
    if (!d)
        die("/dev/input: %s", strerror(errno));
    while ((e = readdir(d)) && ndev < MAX_DEV) {
        char path[280];
        uint8_t ev[EV_MAX / 8 + 1] = {0}, key[KEY_MAX / 8 + 1] = {0}, rel[REL_MAX / 8 + 1] = {0}, abs[ABS_MAX / 8 + 1] = {0};
        int open_already = 0;
        if (strncmp(e->d_name, "event", 5) || strlen(e->d_name) >= sizeof devs[0].name)
            continue;
        for (int i = 0; i < ndev; i++)
            open_already |= !strcmp(devs[i].name, e->d_name);
        for (int i = 0; i < nrefused; i++)
            open_already |= !strcmp(refused[i], e->d_name);
        if (open_already)
            continue;
        snprintf(path, sizeof path, "/dev/input/%s", e->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0 && errno == ENOENT)
            continue;
        if (fd < 0) {   /* a device whose driver refuses an open (EPIPE from one of a MacBook's under Asahi) stays the system's */
            fprintf(stderr, "xnu-vt: %s: %s: left to the system\n", path, strerror(errno));
            if (nrefused < MAX_DEV)
                strcpy(refused[nrefused++], e->d_name);   /* asked once: the scan each second does not ask again */
            continue;
        }
        ioctl(fd, EVIOCGBIT(0, sizeof ev), ev);
        ioctl(fd, EVIOCGBIT(EV_KEY, sizeof key), key);
        ioctl(fd, EVIOCGBIT(EV_REL, sizeof rel), rel);
        ioctl(fd, EVIOCGBIT(EV_ABS, sizeof abs), abs);
        int keyboard = BIT(ev, EV_KEY) && BIT(key, KEY_A) && BIT(key, KEY_ENTER);
        int mouse = BIT(ev, EV_REL) && BIT(rel, REL_X) && BIT(key, BTN_LEFT);
        int tablet = BIT(ev, EV_ABS) && BIT(abs, ABS_X) && BIT(abs, ABS_Y) && BIT(key, BTN_LEFT) && !BIT(abs, ABS_MT_SLOT);
        int touchpad = BIT(ev, EV_ABS) && BIT(abs, ABS_X) && BIT(abs, ABS_Y) && BIT(key, BTN_LEFT) && BIT(abs, ABS_MT_SLOT) &&
            BIT(key, BTN_TOUCH);
        if (!keyboard && !mouse && !tablet && !touchpad) {
            close(fd);
            continue;
        }
        struct dev *v = &devs[ndev];
        *v = (struct dev){.fd = fd, .keyboard = keyboard, .touchpad = touchpad};
        strcpy(v->name, e->d_name);
        v->hires[0] = BIT(rel, REL_WHEEL_HI_RES);
        v->hires[1] = BIT(rel, REL_HWHEEL_HI_RES);
        for (int a = 0; a < 2 && (tablet || touchpad); a++) {
            struct input_absinfo info;
            if (ioctl(fd, EVIOCGABS(a), &info) || info.maximum <= info.minimum)
                die("%s: no range for its axis %d", path, a);
            v->abs_min[a] = info.minimum;
            v->abs_max[a] = info.maximum;
            v->res[a] = info.resolution > 0 ? info.resolution : (info.maximum - info.minimum) / 100;   /* else: 10 cm across */
            if (v->res[a] < 1)
                v->res[a] = 1;
        }
        int clock = CLOCK_MONOTONIC;   /* the reports' times, as now_us */
        if (ioctl(fd, EVIOCSCLOCKID, &clock))
            die("%s: its clock: %s", path, strerror(errno));
        if (active && ioctl(fd, EVIOCGRAB, 1))
            die("%s: grab: %s", path, strerror(errno));
        ndev++;
    }
    closedir(d);
}

/* The devices stay open while the VT is not the active one, only not grabbed: a driver that powers its device down at
 * the last close (a MacBook's touchpad under Asahi) refuses the next open with EPIPE, and the desktop's compositor
 * closes them when it leaves for this VT. On: what they buffered meanwhile is dropped first. */
static void grab_devices(int on)
{
    int kept = 0;
    for (int i = 0; i < ndev; i++) {
        struct input_event drop[64];
        while (on && read(devs[i].fd, drop, sizeof drop) > 0)
            ;
        if (ioctl(devs[i].fd, EVIOCGRAB, on)) {
            if (errno != ENODEV)
                die("%s: grab: %s", devs[i].name, strerror(errno));
            close(devs[i].fd);   /* unplugged meanwhile */
            continue;
        }
        devs[i].have[0] = devs[i].have[1] = devs[i].fingers = devs[i].button = 0;
        devs[kept++] = devs[i];
    }
    ndev = kept;
}

/* The modifiers hid_apple swaps for the desktop (fn and left Control, Option and Command) are not swapped on the VT:
 * macOS expects an Apple keyboard's own. The driver is told so, and the keys are not swapped back here, because it also
 * turns fn with a key into another one (fn-left into Home), by the key that is fn to it. */
#ifndef HID_APPLE
#define HID_APPLE "/sys/module/hid_apple/parameters/"
#endif
static struct { const char *path; char desktop[16]; } swaps[] = {
    {HID_APPLE "swap_fn_leftctrl", ""}, {HID_APPLE "swap_opt_cmd", ""}, {HID_APPLE "swap_ctrl_cmd", ""},
};
static int swaps_off;

/* off: what the desktop has is kept, and 0 written; else it is written back. */
static void set_swaps(int off)
{
    for (size_t i = 0; i < sizeof swaps / sizeof swaps[0]; i++) {
        int fd = open(swaps[i].path, O_RDWR | O_CLOEXEC);
        if (fd < 0 && errno == ENOENT)   /* no Apple keyboard's driver, or one without this swap */
            continue;
        ssize_t n = 0;
        if (fd >= 0 && off && (n = read(fd, swaps[i].desktop, sizeof swaps[i].desktop - 1)) > 0)
            swaps[i].desktop[n] = 0;
        const char *value = off ? "0" : swaps[i].desktop;
        if (fd < 0 || n < 0 || (*value && pwrite(fd, value, strlen(value), 0) < 0))
            fprintf(stderr, "xnu-vt: %s: %s: its keys stay as they are\n", swaps[i].path, strerror(errno));
        if (fd >= 0)
            close(fd);
    }
    swaps_off = off;
}

static void restore_swaps(void)
{
    if (swaps_off)
        set_swaps(0);
}

/* The swaps follow the VT once no key is down (the chord that switched VTs is, at first): a key pressed as one and let
 * go as another would stay down for whoever reads the keyboard next. EVIOCGKEY drops the key reports not read yet, a
 * release among them perhaps: with no key down, what the hosted system still has pressed is let go. */
static void follow_swaps(void)
{
    if (swaps_off == active)
        return;
    for (int i = 0; i < ndev; i++) {
        uint8_t down[KEY_MAX / 8 + 1] = {0};
        if (!devs[i].keyboard || ioctl(devs[i].fd, EVIOCGKEY(sizeof down), down) < 0)   /* (unplugged: none are) */
            continue;
        for (size_t b = 0; b < sizeof down; b++)
            if (down[b])
                return;
    }
    if (active)
        release_keys();
    set_swaps(active);
}

static void gpu_hold(void)
{
    __atomic_store_n(&gpu_wanted, 1, __ATOMIC_RELEASE);
    pthread_mutex_lock(&gpu_lock);
    __atomic_store_n(&gpu_wanted, 0, __ATOMIC_RELEASE);
}

/* The pointer's way from the devices to macOS. A device reports at a rate of its own (a MacBook's pad every 8 ms), XnuInput
 * looks for reports every 4 ms and more, and WindowServer moves a dragged window to the last position it has as it makes a
 * frame: at 120 frames a second one, two or none of the reports are new in it, and the window goes unevenly however well
 * it is drawn. So the positions sent on are the devices' path as it was PATH_BEHIND_US ago, every
 * PATH_TICK_US: between two reports on the line between them, and a little past the last one, by at most half the time
 * between it and the one before, where the next is late. A button's press and release go at the reported position itself.
 *
 * Two fingers' scrolling goes the same way: an application scrolls by what came since its last frame. */
#define PATH_TICK_US 2000
#define PATH_BEHIND_US 5000
#define PATH_REST_US 25000   /* no report for so long: the pointer rests where the last one had it */
static double rx, ry;   /* where the devices have the pointer; px, py: where it was sent */
static struct path {
    struct { uint64_t t; double x, y; } at[3];   /* the last reports, the newest last */
    int on, ended;   /* ended: no report comes after the last, there is nothing past it */
} way, scroll;       /* the pointer's; the scrolling's, in wheel units of 120 a notch */
static double sx, sy, sent_x, sent_y;   /* all that was scrolled, and what of it was sent */
static int path_fd = -1, moved, scrolled;

static void pointer(void)
{
    static int x = -1, y = -1;
    if (!scale)
        return;
    int nx = (int)(px * 32767 / (width - 1)), ny = (int)(py * 32767 / (height - 1));
    if (nx == x && ny == y)
        return;
    put(EV_ABS, 0, x = nx);
    put(EV_ABS, 1, y = ny);
}

/* Ticks every PATH_TICK_US while the pointer or the scrolling is on its way. */
static void path_timer(void)
{
    long ns = way.on || scroll.on ? PATH_TICK_US * 1000 : 0;
    struct itimerspec t = {{0, ns}, {0, ns}};
    if (timerfd_settime(path_fd, 0, &t, NULL))
        die("the pointer's timer: %s", strerror(errno));
}

/* The pointer where the devices have it, at once. */
static void path_rest(void)
{
    px = rx;
    py = ry;
    way.on = 0;
    path_timer();
    pointer();
}

/* A report at `t` has the path at x, y; it came from x0, y0 where it was at rest. */
static void path_add(struct path *p, uint64_t t, double x0, double y0, double x, double y)
{
    int on = p->on;
    if (!on)   /* from rest: the way to the first report takes as long as one between two */
        for (int i = 0; i < 3; i++) {
            p->at[i].t = t - 10000 * (3 - i);
            p->at[i].x = x0;
            p->at[i].y = y0;
        }
    if (t > p->at[2].t) {
        p->at[0] = p->at[1];
        p->at[1] = p->at[2];
    }
    p->at[2].t = t;
    p->at[2].x = x;
    p->at[2].y = y;
    p->on = 1;
    p->ended = 0;
    if (!on)
        path_timer();
}

/* Where the path was PATH_BEHIND_US before `now`; the step it is on, from at[] of what this returns to the next. */
static int path_then(const struct path *p, uint64_t now, double *x, double *y)
{
    uint64_t then = now - PATH_BEHIND_US;
    int i = then < p->at[1].t ? 0 : 1;
    double span = p->at[i + 1].t - p->at[i].t, most = p->ended ? 1 : 1 + (span / 2 < 8000 ? span / 2 : 8000) / span;
    double f = ((double)then - (double)p->at[i].t) / span;
    f = f < 0 ? 0 : f > most ? most : f;
    *x = p->at[i].x + (p->at[i + 1].x - p->at[i].x) * f;
    *y = p->at[i].y + (p->at[i + 1].y - p->at[i].y) * f;
    return i;
}

/* Scrolls on to x, y. In whole pixels: XnuInput has 3 units a pixel, and macOS takes a part of one for all of it. */
static void scroll_to(double x, double y)
{
    int dx = (int)((x - sent_x) / 3) * 3, dy = (int)((y - sent_y) / 3) * 3;
    if (dx)
        put(EV_REL, REL_HWHEEL_HI_RES, dx);
    if (dy)
        put(EV_REL, REL_WHEEL_HI_RES, dy);
    sent_x += dx;
    sent_y += dy;
}

static void move_to(int axis, double to)
{
    double max = (axis ? height : width) - 1;
    *(axis ? &ry : &rx) = to < 0 ? 0 : to > max ? max : to;
    moved = 1;
}

/* A device's report ends, made at `t`. */
static void path_report(uint64_t t)
{
    static double scroll_was[2];
    if (clicked)
        path_rest();
    else if (moved)
        path_add(&way, t, px, py, rx, ry);
    if (scrolled)
        path_add(&scroll, t, scroll_was[0], scroll_was[1], sx, sy);
    scroll_was[0] = sx;
    scroll_was[1] = sy;
    clicked = moved = scrolled = 0;
}

static void path_tick(void)
{
    uint64_t now = now_us();
    if (way.on && now - way.at[2].t > PATH_REST_US) {
        path_rest();
    } else if (way.on) {
        double x, y;
        path_then(&way, now, &x, &y);
        px = x < 0 ? 0 : x > width - 1 ? width - 1 : x;
        py = y < 0 ? 0 : y > height - 1 ? height - 1 : y;
        pointer();
    }
    if (scroll.on) {
        double x, y;
        int i = path_then(&scroll, now, &x, &y);
        /* gone a little too far past a late report's place, it waits there and does not scroll back */
        if ((x - sent_x) * (scroll.at[i + 1].x - scroll.at[i].x) <= 0)
            x = sent_x;
        if ((y - sent_y) * (scroll.at[i + 1].y - scroll.at[i].y) <= 0)
            y = sent_y;
        scroll_to(x, y);
        if (now - scroll.at[2].t > (scroll.ended ? PATH_BEHIND_US : PATH_REST_US)) {
            scroll.on = 0;
            path_timer();
        }
    }
}

static void acquire(void);
static void release(void);

/* While macOS's screen moves, the host's CPUs run at their highest clock. At the clocks schedutil chose, WindowServer's one
 * busy thread did not make a frame in every vertical sync. Each of the hosted CPUs is a thread of Linux's bound to a CPU,
 * and macOS moves its own threads from one to another: Linux sees a load on each, not the one thread that is late. */
#ifndef CPUFREQ
#define CPUFREQ "/sys/devices/system/cpu/cpufreq"
#endif
#define CLOCKS_US 1000000   /* a screen still for so long gives them back */
#ifndef CLOCKS_LOCK
#define CLOCKS_LOCK "/run/xnu-vt.clocks"   /* shared while a process of these holds them up: the last one gives them back */
#endif
static uint64_t last_change;   /* when the presenting thread last had a new frame */

static void clock_write(const char *policy, const char *file, const char *value)
{
    char path[320];
    snprintf(path, sizeof path, CPUFREQ "/%s/%s", policy, file);
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0 || write(fd, value, strlen(value)) < 0)
        die("%s: %s", path, strerror(errno));
    close(fd);
}

static void clock_read(const char *policy, const char *file, char *value, int size)
{
    char path[320];
    snprintf(path, sizeof path, CPUFREQ "/%s/%s", policy, file);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? -1 : read(fd, value, size - 1);
    if (n < 0)
        die("%s: %s", path, strerror(errno));
    value[n] = 0;
    close(fd);
}

static void clocks(int up)
{
    static int raised, lock = -1;
    char value[32];
    if (up == raised)
        return;
    raised = up;
    if (lock < 0 && (lock = open(CLOCKS_LOCK, O_RDWR | O_CREAT | O_CLOEXEC, 0600)) < 0)
        die(CLOCKS_LOCK ": %s", strerror(errno));
    if (flock(lock, up ? LOCK_SH : LOCK_EX | LOCK_NB)) {
        if (up || errno != EWOULDBLOCK)
            die(CLOCKS_LOCK ": %s", strerror(errno));
        flock(lock, LOCK_UN);   /* another one's screen moves */
        return;
    }
    DIR *d = opendir(CPUFREQ);
    if (!d) {
        if (errno != ENOENT)   /* a host whose clocks are not Linux's to set */
            die(CPUFREQ ": %s", strerror(errno));
        return;
    }
    for (struct dirent *e; (e = readdir(d));)
        if (!strncmp(e->d_name, "policy", 6)) {
            clock_read(e->d_name, up ? "scaling_max_freq" : "cpuinfo_min_freq", value, sizeof value);
            clock_write(e->d_name, "scaling_min_freq", value);
        }
    closedir(d);
    if (!up)
        flock(lock, LOCK_UN);
}

static void clocks_down(void)
{
    clocks(0);
}

/* Output pixels a millimetre of a finger's travel, slow, and how much faster it goes when the finger is quick (a
 * millimetre or more an event); scrolling's pixels a millimetre, as XnuInput's scroll service takes them (wheel units of
 * 120 a 40-pixel notch). */
#define PAD_GAIN 6.0
#define PAD_ACCEL 2.0
#define PAD_SCROLL 12.0
/* A tap: the fingers off the pad within this many seconds of the first touching it, having gone less than this many
 * millimetres, without pressing it (libinput's tap is 180 ms and about 1.3 mm of travel) */
#define TAP_SECONDS 0.25
#define TAP_MM 2.0

static void touchpad_event(struct dev *v, const struct input_event *e)
{
    if (e->type == EV_KEY) {
        int f = e->code == BTN_TOOL_FINGER ? 1 : e->code == BTN_TOOL_DOUBLETAP ? 2 : e->code == BTN_TOOL_TRIPLETAP ? 3 :
            e->code == BTN_TOOL_QUADTAP ? 4 : e->code == BTN_TOOL_QUINTTAP ? 5 : 0;
        if (f && e->value) {
            v->fingers = f;
            v->most = f > v->most ? f : v->most;
            v->have[0] = v->have[1] = 0;   /* the emulated position jumps to another finger when their number changes */
            scroll.ended = 1;
        } else if (e->code == BTN_TOUCH && e->value) {
            v->touch = e->input_event_sec + e->input_event_usec / 1e6;
            v->most = v->fingers;
            v->travel = 0;
            v->pressed = 0;
        } else if (e->code == BTN_TOUCH && !e->value) {
            double now = e->input_event_sec + e->input_event_usec / 1e6;
            if (v->most == 2 && !v->pressed && now - v->touch < TAP_SECONDS && v->travel < TAP_MM && scale) {
                path_rest();
                put(EV_KEY, BTN_RIGHT, 1);   /* a two-finger tap: the right button, down and up */
                flush_input();
                put(EV_KEY, BTN_RIGHT, 0);
            }
            v->fingers = 0;
            scroll.ended = 1;
            v->most = 0;
            v->have[0] = v->have[1] = 0;
        } else if (e->code == BTN_LEFT && e->value != 2 && scale) {
            if (e->value) {
                v->button = v->fingers >= 2 ? BTN_RIGHT : BTN_LEFT;
                v->pressed = 1;
            }
            if (v->button) {
                put(EV_KEY, v->button, e->value);
                if (e->value)   /* held, for release_keys when the VT is left with it down */
                    held[v->button / 8] |= 1 << (v->button % 8);
                else
                    held[v->button / 8] &= ~(1 << (v->button % 8));
            }
            if (!e->value)
                v->button = 0;
        }
        return;
    }
    if (e->type != EV_ABS || (e->code != ABS_X && e->code != ABS_Y) || !v->fingers || !scale)
        return;
    int a = e->code == ABS_Y;
    int was = v->last[a], had = v->have[a];
    v->last[a] = e->value;
    v->have[a] = 1;
    if (!had)
        return;
    double mm = (double)(e->value - was) / v->res[a];
    v->travel += mm < 0 ? -mm : mm;
    if (v->fingers == 1) {
        double fast = mm < 0 ? -mm : mm, pixels = mm * PAD_GAIN * (1 + PAD_ACCEL * (fast > 1 ? 1 : fast));
        move_to(a, (a ? ry : rx) + pixels * (double)cell / scale);
    } else if (v->fingers == 2) {
        /* fingers moving down show what is above, as a MacBook's pad does with natural scrolling */
        *(a ? &sy : &sx) += (a ? mm : -mm) * PAD_SCROLL * 3;
        scrolled = 1;
    }
}

/* The n of the F<n> pressed, 0 for another key: by the key itself where the keyboard tells it (HID usages 0x3a to 0x45).
 * What an Apple keyboard's top row sends without fn or with it, F2 or a brighter screen, is hid_apple's fnmode's choice,
 * and the chord that leaves the VT is to be the same in each. */
static int function_key(const struct dev *v, int code)
{
    if (v->scan >= 0x7003a && v->scan <= 0x70045)
        return v->scan - 0x7003a + 1;
    return code >= KEY_F1 && code <= KEY_F10 ? code - KEY_F1 + 1 : code == KEY_F11 ? 11 : code == KEY_F12 ? 12 : 0;
}

/* What hid_apple makes of a modifier on the desktop: its three swaps, one after the other. */
static int desktop_key(int code)
{
    int fn = atoi(swaps[0].desktop), opt = atoi(swaps[1].desktop), ctrl = atoi(swaps[2].desktop);
    if (fn)
        code = code == KEY_FN ? KEY_LEFTCTRL : code == KEY_LEFTCTRL ? KEY_FN : code;
    if (opt)
        code = code == KEY_LEFTALT ? KEY_LEFTMETA : code == KEY_LEFTMETA ? KEY_LEFTALT : code;
    if (opt && opt != 2)
        code = code == KEY_RIGHTALT ? KEY_RIGHTMETA : code == KEY_RIGHTMETA ? KEY_RIGHTALT : code;
    if (ctrl)
        code = code == KEY_LEFTCTRL ? KEY_LEFTMETA : code == KEY_LEFTMETA ? KEY_LEFTCTRL :
            code == KEY_RIGHTCTRL ? KEY_RIGHTMETA : code == KEY_RIGHTMETA ? KEY_RIGHTCTRL : code;
    return code;
}

/* Whether the keys held are Ctrl and Alt, as they are printed or (`desktop`) as the desktop has them. */
static int ctrl_alt(int desktop)
{
    static const int modifiers[] = {KEY_FN, KEY_LEFTCTRL, KEY_RIGHTCTRL, KEY_LEFTALT, KEY_RIGHTALT, KEY_LEFTMETA, KEY_RIGHTMETA};
    int ctrl = 0, alt = 0;
    for (size_t i = 0; i < sizeof modifiers / sizeof modifiers[0]; i++) {
        if (!BIT(held, modifiers[i]))
            continue;
        int code = desktop ? desktop_key(modifiers[i]) : modifiers[i];
        ctrl |= code == KEY_LEFTCTRL || code == KEY_RIGHTCTRL;
        alt |= code == KEY_LEFTALT || code == KEY_RIGHTALT;
    }
    return ctrl && alt;
}

static int read_device(struct dev *v)
{
    struct input_event ev[64];
    ssize_t n;
    while ((n = read(v->fd, ev, sizeof ev)) > 0) {
        for (int i = 0; i < (int)(n / sizeof ev[0]) && active; i++) {
            const struct input_event *e = &ev[i];
            if (e->type == EV_MSC && e->code == MSC_SCAN) {
                v->scan = e->value;
            } else if (e->type == EV_SYN && e->code == SYN_REPORT) {
                v->scan = 0;
                path_report((uint64_t)e->input_event_sec * 1000000 + (uint64_t)e->input_event_usec);
                flush_input();
            } else if (v->touchpad) {
                touchpad_event(v, e);
            } else if (e->type == EV_KEY && e->value != 2) {   /* the hosted system repeats keys itself */
                int fn = function_key(v, e->code);
                v->scan = 0;
                if (e->value && fn && (ctrl_alt(0) || (swaps_off && ctrl_alt(1)))) {
                    if (fn != vt_num && ioctl(tty, VT_ACTIVATE, fn))
                        die("VT_ACTIVATE %d: %s", fn, strerror(errno));
                    continue;
                }
                if (e->value)
                    held[e->code / 8] |= 1 << (e->code % 8);
                else
                    held[e->code / 8] &= ~(1 << (e->code % 8));
                put(EV_KEY, e->code, e->value);
            } else if (!scale) {
            } else if (e->type == EV_REL && (e->code == REL_X || e->code == REL_Y)) {
                int a = e->code == REL_Y;   /* the pointer's speed on the output is the same in every mode */
                move_to(a, (a ? ry : rx) + e->value * (double)cell / scale);
            } else if (e->type == EV_REL && (e->code == REL_WHEEL_HI_RES || e->code == REL_HWHEEL_HI_RES)) {
                put(EV_REL, e->code, e->value);
            } else if (e->type == EV_REL && (e->code == REL_WHEEL || e->code == REL_HWHEEL)) {
                /* as XnuInput's scrolling by pixels (120 a notch): macOS scales a HID wheel by the rate of its reports */
                int h = e->code == REL_HWHEEL;
                if (!v->hires[h])
                    put(EV_REL, h ? REL_HWHEEL_HI_RES : REL_WHEEL_HI_RES, e->value * 120);
            } else if (e->type == EV_ABS && (e->code == ABS_X || e->code == ABS_Y)) {
                int a = e->code == ABS_Y;
                double f = (double)(e->value - v->abs_min[a]) / (v->abs_max[a] - v->abs_min[a]);
                move_to(a, f * ((a ? height : width) - 1));
            }
        }
    }
    if (n < 0 && errno == ENODEV)
        return 0;
    if (n < 0 && errno != EAGAIN)
        die("%s: read: %s", v->name, strerror(errno));
    return 1;
}

/* The arrow: X its outline, . its body; its tip is the pointer's position. */
static const char *const arrow[] = {
    "X           ", "XX          ", "X.X         ", "X..X        ", "X...X       ", "X....X      ", "X.....X     ",
    "X......X    ", "X.......X   ", "X........X  ", "X.........X ", "X......XXXXX", "X...X..X    ", "X..X X..X   ",
    "X.X  X..X   ", "XX    X..X  ", "X     X..X  ", "       XX   ",
};
#define ARROW_H ((int)(sizeof arrow / sizeof arrow[0]))

/* 0: it changed meanwhile, or a frame is being drawn; `d` is as it was. */
static int desk_now(struct desk *d)
{
    uint32_t seq = __atomic_load_n(&ctl->frame_seq, __ATOMIC_ACQUIRE);
    struct desk n = {ctl->desktop[0], ctl->desktop[1], ctl->desktop[2], ctl->desktop[3], ctl->width, ctl->height};
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if ((seq & 1) || ctl->frame_seq != seq)
        return 0;
    if (!n.width) {
        n.x = n.y = 0;
        n.width = n.display_w;
        n.height = n.display_h;
    }
    if (n.width < 2 || n.height < 2 || (uint64_t)n.x + n.width > n.display_w || (uint64_t)n.y + n.height > n.display_h)
        n = (struct desk){0};
    *d = n;
    return 1;
}

static void resize(struct desk d)
{
    int w = d.width, h = d.height;
    if (width) {
        px = px * (w - 1) / (width - 1);
        py = py * (h - 1) / (height - 1);
    } else {
        px = w / 2;
        py = h / 2;
    }
    rx = px;
    ry = py;
    way.on = scroll.on = 0;
    path_timer();
    width = w;
    height = h;
    pointed = d;
    scale = mode_w / d.display_w < mode_h / d.display_h ? mode_w / d.display_w : mode_h / d.display_h;
    fprintf(stderr, "xnu-vt: hosted %ux%u x%u on %ux%u, the desktop %dx%d at %u,%u\n", d.display_w, d.display_h, scale, mode_w, mode_h,
            width, height, d.x, d.y);
    if (!scale)
        fprintf(stderr, "xnu-vt: the output's mode is smaller than the hosted display's: nothing is drawn\n");
}

/* The hosted system's pages at these physical ranges, in order, as fki maps them for a host service. */
struct range { uint64_t pa, len; };
static void *foreign(const struct range *ranges, unsigned count, size_t len)
{
    struct foreign_arg { uint64_t ranges, count; } arg = {(uintptr_t)ranges, count};
    int hc = open("/dev/xnu-hostcall", O_RDWR | O_CLOEXEC);
    if (hc < 0)
        die("/dev/xnu-hostcall: %s", strerror(errno));
    int fd = ioctl(hc, _IOW('X', 4, struct foreign_arg), &arg);   /* XNU_HOSTCALL_FOREIGN */
    if (fd < 0)
        die("the hosted system's memory at %#llx (%u ranges): %s", (unsigned long long)ranges[0].pa, count, strerror(errno));
    close(hc);   /* open, it would count as a service that answers the hosted system's calls */
    void *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED)
        die("the hosted system's memory at %#llx: mmap: %s", (unsigned long long)ranges[0].pa, strerror(errno));
    close(fd);
    return p;
}

/* The same pages as a dma-buf, for a GPU that imports one (vkp_dmabuf); -1 where the GPU takes the mapping itself. */
static int foreign_dmabuf(const struct range *ranges, unsigned count)
{
    if (!vkp_dmabuf())
        return -1;
    struct foreign_arg { uint64_t ranges, count; } arg = {(uintptr_t)ranges, count};
    int hc = open("/dev/xnu-hostcall", O_RDWR | O_CLOEXEC);
    if (hc < 0)
        die("/dev/xnu-hostcall: %s", strerror(errno));
    int fd = ioctl(hc, _IOW('X', 6, struct foreign_arg), &arg);   /* XNU_HOSTCALL_FOREIGN_DMABUF */
    if (fd < 0)
        die("the hosted system's memory at %#llx (%u ranges) as a dma-buf: %s", (unsigned long long)ranges[0].pa, count,
            strerror(errno));
    close(hc);
    return fd;
}

/* The frame XnuDisplay names at `seq` as a view (of width 0 when it cannot be shown), and its desktop's place. 0: it changed
 * meanwhile. */
static int frame_view(struct vkp_view *v, struct desk *d, uint32_t seq, const char *const *rows)
{
    static struct range ranges[FB_CTL_RANGES];
    static struct desk last;
    uint32_t id = ctl->frame_id, w = ctl->frame_width, h = ctl->frame_height, row = ctl->frame_row_bytes, count = ctl->frame_ranges;
    uint64_t offset = ctl->frame_offset;
    unsigned source = 0;
    size_t len = FB_CTL_SIZE + room;
    desk_now(&last);
    *d = last;   /* (the one before, while a frame is drawn) */
    if (!id) {   /* the display's framebuffer, with the desktop where it is */
        w = d->width;
        h = d->height;
        row = d->display_w * 4;
        offset = FB_CTL_SIZE + ((uint64_t)d->y * d->display_w + d->x) * 4;
    } else {
        unsigned oldest = 1;
        for (unsigned i = 1; i < VKP_SOURCES; i++) {
            if (surfaces[i].id == id)
                source = i;
            if (surfaces[i].used < surfaces[oldest].used)
                oldest = i;
        }
        if (!source) {
            if (!count || count > FB_CTL_RANGES)
                return 0;
            len = 0;
            for (uint32_t i = 0; i < count; i++) {
                ranges[i].pa = ctl->ranges[i].pa;
                ranges[i].len = ctl->ranges[i].len;
                len += ranges[i].len;
            }
            if (ctl->frame_seq != seq)
                return 0;
            source = oldest;
            if (surfaces[source].map) {
                if (gpu)
                    vkp_source(source, NULL, -1, 0);
                munmap(surfaces[source].map, surfaces[source].len);
                if (surfaces[source].dmabuf >= 0)
                    close(surfaces[source].dmabuf);
            }
            surfaces[source].map = foreign(ranges, count, len);
            surfaces[source].dmabuf = foreign_dmabuf(ranges, count);
            surfaces[source].len = len;
            surfaces[source].id = id;
            if (gpu)
                vkp_source(source, surfaces[source].map, surfaces[source].dmabuf, len);
            imported++;
        }
        surfaces[source].used = ++surface_clock;
        len = surfaces[source].len;
    }
    if (ctl->frame_seq != seq)
        return 0;
    uint32_t s = !w || !h || !d->width ? 0 : mode_w / d->display_w < mode_h / d->display_h ? mode_w / d->display_w : mode_h / d->display_h;
    if (!s || (row & 3) || row < (uint64_t)w * 4 || (uint64_t)w * h * 4 > room ||
        offset + (uint64_t)(h - 1) * row + (uint64_t)w * 4 > len) {
        *v = (struct vkp_view){0};
        return 1;
    }
    int32_t x = (mode_w - d->display_w * s) / 2 + d->x * s, y = (mode_h - d->display_h * s) / 2 + d->y * s;
    *v = (struct vkp_view){.source = source, .offset = offset, .row_pixels = row / 4, .width = w, .height = h, .x = x, .y = y,
        .out_width = d->width * s, .out_height = d->height * s,
        .arrow = rows, .arrow_x = x + (int)(px * (d->width - 1) / (width > 1 ? width - 1 : 1)) * s,
        .arrow_y = y + (int)(py * (d->height - 1) / (height > 1 ? height - 1 : 1)) * s, .cell = cell};
    return 1;
}

/* What tells one frame named from another: its surface, as WindowServer draws into another one each time. The name alone does
 * not: XnuDisplay names the frame on screen again on ticks without one. Nor do the swaps: the pointer's are among them.
 * (0 is the framebuffer, where frames that XnuDisplay copies follow one another.) */
struct named { uint32_t seq, id; };

static struct named named_now(void)
{
    struct named n = {.seq = __atomic_load_n(&ctl->frame_seq, __ATOMIC_ACQUIRE)};
    n.id = ctl->frame_id;
    return n;
}

static int is_new(struct named n, struct named shown)
{
    return !(n.seq & 1) && (n.id != shown.id || (!n.id && n.seq != shown.seq));
}

/* --output kms: the view into the buffer that is not on the screen. */
static void kms_frame_copy(const struct vkp_view *v)
{
    static uint32_t line[16384];
    uint8_t *to = screens[!front].map;
    uint32_t pitch = screens[!front].pitch;
    struct vkp_view *was = &screens[!front].drawn;
    if (was->x != v->x || was->y != v->y || was->out_width != v->out_width || was->out_height != v->out_height)
        memset(to, 0, screens[!front].size);   /* what is beside the picture */
    *was = *v;
    if (!v->width)
        return;
    const uint8_t *from = (const uint8_t *)surfaces[v->source].map + v->offset;
    const uint32_t *row = NULL;
    for (uint32_t y = 0, drawn = 0; y < v->out_height; y++) {
        uint32_t of = (uint64_t)y * v->height / v->out_height;
        if (!row || of != drawn) {
            row = (const uint32_t *)(from + (size_t)of * v->row_pixels * 4);
            drawn = of;
            if (v->out_width != v->width) {
                uint64_t at = 0, step = ((uint64_t)v->width << 32) / v->out_width;
                for (uint32_t x = 0; x < v->out_width; x++, at += step)
                    line[x] = row[(at + step / 2) >> 32];
                row = line;
            }
        }
        memcpy(to + (size_t)(v->y + y) * pitch + v->x * 4, row, (size_t)v->out_width * 4);
    }
}

/* --serve: the frame into the next slot, its rows one after the other. */
#define SLOTS 3
static uint8_t *slots;
static uint32_t slot;

static void serve_copy(const struct vkp_view *v)
{
    const uint8_t *from = (const uint8_t *)surfaces[v->source].map + v->offset;
    for (uint32_t y = 0; y < v->height; y++)
        memcpy(slots + slot * room + (size_t)y * v->width * 4, from + (size_t)y * v->row_pixels * 4, (size_t)v->width * 4);
}

static void kms_arrow(const struct vkp_view *v)
{
    uint32_t right = v->x + v->out_width, bottom = v->y + v->out_height;
    for (int y = 0; v->width && y < ARROW_H; y++)
        for (int x = 0; arrow[y][x]; x++) {
            if (arrow[y][x] == ' ')
                continue;
            uint32_t color = arrow[y][x] == 'X' ? 0x00000000 : 0x00ffffff, left = v->arrow_x + x * cell, top = v->arrow_y + y * cell;
            for (uint32_t j = top; j < top + cell && j < bottom; j++)
                for (uint32_t k = left; k < left + cell && k < right; k++)
                    ((uint32_t *)(screens[!front].map + (size_t)j * screens[!front].pitch))[k] = color;
        }
}

static void kms_flipped(int fd, unsigned seq, unsigned sec, unsigned usec, void *data)
{
    (void)fd, (void)seq, (void)sec, (void)usec, (void)data;
    flipping = 0;
}

/* Until the last flip is done, at a vertical sync, or `ms` have gone. 0: it is not done. */
static int kms_flip_done(int ms)
{
    drmEventContext events = {.version = 2, .page_flip_handler = kms_flipped};
    struct pollfd p = {drm, POLLIN, 0};
    if (flipping && poll(&p, 1, ms) > 0 && drmHandleEvent(drm, &events))
        die("the vertical sync's event: %s", strerror(errno));
    return !flipping;
}

/* The frame named, copied for the output. The name is as good as the frame: XnuDisplay names a surface once its frame is
 * finished, and the Metal layer changes a framebuffer's pages in one copy at the end of a later frame, which comes after a
 * newer one is named. Waiting until no swap was under way as well (frame_submits == frame_serial) missed the vertical sync,
 * as at 120 frames a second one nearly always is. The framebuffer is drawn over where it is: that one is copied again when
 * it changed meanwhile, and after 12 ms shown as it is. */
static struct named take_frame(struct vkp_view *v, struct desk *d)
{
    static const char *rows[ARROW_H + 1];
    if (!rows[0])
        memcpy(rows, arrow, sizeof arrow);
    for (int tries = 0;; tries++) {
        int final = tries >= 40;
        struct named n = named_now();
        if (!final && (n.seq & 1)) {
            waits++;
            usleep(300);
            continue;
        }
        if (!frame_view(v, d, n.seq, rows) && !final)
            continue;
        if (gpu)
            vkp_frame_copy(v);
        else if (slots)
            serve_copy(v);
        else
            kms_frame_copy(v);
        if (final)
            forced++;
        if (final || v->source || __atomic_load_n(&ctl->frame_seq, __ATOMIC_ACQUIRE) == n.seq)
            return n;
        recopies++;
    }
}

/* One frame of the output's, `shown` the last one's. */
static void present_gpu(struct named *shown, uint64_t *last_new)
{
    struct vkp_view v = {0};
    struct desk d;
    vkp_frame_begin();
    uint64_t came = now_us();
    /* The image came at a vertical sync, and the one drawn now is shown a sync or two later. macOS's frames come at a
     * rate of its own: one that is late by less than HOLD_US is waited for, where taking the last one again showed
     * that twice and then dropped one of the two that came in the next frame's time. Not on a still screen. */
    while (came - *last_new < 100000 && !is_new(named_now(), *shown) && now_us() - came < HOLD_US)
        usleep(100);
    struct named n = take_frame(&v, &d);
    if (is_new(n, *shown)) {
        *last_new = came;
        __atomic_store_n(&last_change, came, __ATOMIC_RELAXED);
    }
    *shown = n;
    vkp_frame_end(&v);
    frames++;
}

/* The same into the dumb buffer that a vertical sync took off the screen. A new frame goes in as soon as it is named, and is
 * on the screen from the next sync. Where only the pointer moved, or the frame on the screen was named again (its last
 * pixels may be new), a new frame is waited for as long as there is still time to copy it: drawn at once, the old one would
 * take the next sync from it. Nothing is drawn on a still screen. */
static void present_kms(struct named *shown)
{
    static uint64_t synced;   /* the flip before was found done; 0: not yet */
    static uint64_t copying;  /* how long a copy takes: the longest lately */
    static double arrow_x, arrow_y;
    if (!kms_flip_done(20))
        return;
    if (!synced)
        synced = now_us();
    uint64_t period = (uint64_t)mode.htotal * mode.vtotal * 1000 / mode.clock, spare = copying + 1500;
    uint64_t until = synced + (period > spare ? period - spare : 0), began = now_us(), now = began;
    struct named n;
    for (;; usleep(200), now = now_us()) {
        n = named_now();
        if (is_new(n, *shown))
            break;
        if (now >= until && ((!(n.seq & 1) && n.seq != shown->seq) || px != arrow_x || py != arrow_y))
            break;
        if (now - began > 10000 || __atomic_load_n(&gpu_wanted, __ATOMIC_ACQUIRE))
            return;
    }
    struct vkp_view v = {0};
    struct desk d;
    now = now_us();
    arrow_x = px;
    arrow_y = py;
    n = take_frame(&v, &d);
    kms_arrow(&v);
    uint64_t took = now_us() - now;
    copying = took > copying ? took : copying - (copying - took) / 16;
    if (is_new(n, *shown))
        __atomic_store_n(&last_change, now, __ATOMIC_RELAXED);
    *shown = n;
    /* Busy: the mode set of acquire() is not on the screen yet. It has no event to wait for, as a flip has, and Asahi's
     * display driver returns from it before; a frame that is there at once comes too early. */
    for (began = now_us(); drmModePageFlip(drm, crtc_id, screens[!front].fb_id, DRM_MODE_PAGE_FLIP_EVENT, NULL); usleep(200))
        if (errno != EBUSY || now_us() - began > 1000000)
            die("drmModePageFlip: %s", strerror(errno));
    front = !front;
    flipping = 1;
    synced = 0;
    frames++;
}

static void ask_mode(const char *text)
{
    int fd = open("/sys/module/xnu/parameters/fb_mode", O_WRONLY | O_CLOEXEC), n = strlen(text);
    if (fd < 0 || write(fd, text, n) != n)
        die("fb_mode %s: %s", text, strerror(errno));
    close(fd);
}

/* The frames to a window's program, one client at a time. It gets a descriptor of SLOTS slots that it can only read, with their
 * size, then one frame for each "n" it sends, the newest there is, or the next one named: {slot, width, height} of its
 * pixels, {x, y, width, height} of their place on the display, and the display's {width, height}. It asks as
 * it draws the one before, so nothing is copied for a window that is not seen; and a slot is written again only after
 * two others, when the client no longer reads it. "m" and a mode (WIDTHxHEIGHT[@2]) asks for that display mode. */
static void serve(const char *path, int sfd)
{
    struct sockaddr_un at = {.sun_family = AF_UNIX};
    char dir[sizeof at.sun_path];
    struct stat st;
    if (strlen(path) >= sizeof at.sun_path)
        die("%s: too long for a socket", path);
    strcpy(at.sun_path, path);
    strcpy(dir, path);
    int l = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0), mem = memfd_create("xnu-frames", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    unlink(path);
    umask(0177);
    if (l < 0 || mem < 0 || bind(l, (struct sockaddr *)&at, sizeof at) || listen(l, 4))
        die("%s: %s", path, strerror(errno));
    if (stat(dirname(dir), &st) || lchown(path, st.st_uid, st.st_gid))   /* whose directory it is in may use it */
        die("%s: its owner: %s", path, strerror(errno));
    if (ftruncate(mem, SLOTS * room) ||
        (slots = mmap(NULL, SLOTS * room, PROT_READ | PROT_WRITE, MAP_SHARED, mem, 0)) == MAP_FAILED ||
        fcntl(mem, F_ADD_SEALS, F_SEAL_FUTURE_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL))
        die("the frames' memory: %s", strerror(errno));
    fprintf(stderr, "xnu-vt: frames at %s\n", path);
    struct named shown = {0};
    uint64_t asked = 0;   /* when; 0: not */
    for (int client = -1;;) {
        uint64_t now = now_us(), change = now - last_change;
        clocks(client >= 0 && change < CLOCKS_US);
        /* a frame is looked for every 250 us, on a still screen every 4 ms; without a question, only the clocks wait */
        struct timespec wait = {0, asked ? change < CLOCKS_US ? 250000 : 4000000 : 100000000};
        struct pollfd p[2] = {{sfd, POLLIN, 0}, {client < 0 ? l : client, POLLIN, 0}};
        if (ppoll(p, 2, client >= 0 && (asked || change < CLOCKS_US) ? &wait : NULL, NULL) < 0)
            die("poll: %s", strerror(errno));
        if (p[0].revents) {
            unlink(path);
            return;
        }
        if (client < 0) {
            uint64_t size = room;
            union { char room[CMSG_SPACE(sizeof(int))]; struct cmsghdr head; } control = {0};
            struct iovec io = {&size, sizeof size};
            struct msghdr m = {.msg_iov = &io, .msg_iovlen = 1, .msg_control = &control, .msg_controllen = sizeof control};
            control.head = (struct cmsghdr){.cmsg_len = CMSG_LEN(sizeof(int)), .cmsg_level = SOL_SOCKET, .cmsg_type = SCM_RIGHTS};
            memcpy(CMSG_DATA(&control.head), &mem, sizeof mem);
            client = accept4(l, NULL, NULL, SOCK_CLOEXEC);
            if (client >= 0 && sendmsg(client, &m, MSG_NOSIGNAL) < 0) {   /* gone already */
                close(client);
                client = -1;
            }
            shown = (struct named){0};
            asked = 0;
            continue;
        }
        if (p[1].revents) {
            char said[16] = "";   /* the longest that fb_mode takes, after the m */
            unsigned w, h, density = 1, end = 0;
            if (recv(client, said, sizeof said - 1, 0) <= 0) {
                close(client);
                client = -1;
                asked = 0;
                continue;
            }
            if (said[0] == 'n') {
                asked = now_us();
            } else if (sscanf(said, "m%5ux%5u%n@%1u%n", &w, &h, &end, &density, &end) < 2 || said[end] || w > mode_w || h > mode_h) {
                fprintf(stderr, "xnu-vt: the window asked for \"%s\": not a mode up to %ux%u\n", said, mode_w, mode_h);
            } else {
                fprintf(stderr, "xnu-vt: the window asked for the mode %s\n", said + 1);
                ask_mode(said + 1);
            }
        }
        if (!asked)
            continue;
        ctl->present_beat = ctl->present_beat + 1;
        struct named n = named_now();
        /* the same surface named again may have its last pixels only now, but a new one is waited for first */
        if ((n.seq & 1) || n.seq == shown.seq || (n.id == shown.id && now_us() - asked < HOLD_US))
            continue;
        struct vkp_view v = {0};
        struct desk d;
        slot = (slot + 1) % SLOTS;
        n = take_frame(&v, &d);
        if (is_new(n, shown))
            last_change = now_us();
        shown = n;
        if (!v.width)
            continue;
        const uint32_t frame[9] = {slot, v.width, v.height, d.x, d.y, d.width, d.height, d.display_w, d.display_h};
        if (send(client, frame, sizeof frame, MSG_NOSIGNAL) < 0) {
            close(client);
            client = -1;
        }
        asked = 0;
    }
}

static void *present_main(void *arg)
{
    struct named shown = {0};
    uint64_t last_new = 0;
    (void)arg;
    for (;;) {
        if (__atomic_load_n(&gpu_wanted, __ATOMIC_ACQUIRE)) {
            usleep(1000);
            continue;
        }
        pthread_mutex_lock(&gpu_lock);
        if (!gpu_on) {
            pthread_mutex_unlock(&gpu_lock);
            usleep(10000);
            continue;
        }
        if (gpu)
            present_gpu(&shown, &last_new);
        else
            present_kms(&shown);
        ctl->present_beat = ctl->present_beat + 1;
        pthread_mutex_unlock(&gpu_lock);
    }
    return NULL;
}

static void acquire(void)
{
    if (drmSetMaster(drm))
        die("drmSetMaster: %s", strerror(errno));
    gpu_hold();
    if (gpu)
        vkp_acquire();
    else if (drmModeSetCrtc(drm, crtc_id, screens[front].fb_id, 0, 0, &conn_id, 1, &mode))
        die("drmModeSetCrtc: %s", strerror(errno));
    gpu_on = 1;
    pthread_mutex_unlock(&gpu_lock);
    active = 1;
    grab_devices(1);
    open_devices();
    if (ask) {
        char text[32];
        if (!strncmp(ask, "native", 6))
            snprintf(text, sizeof text, "%ux%u%s", mode_w, mode_h, ask + 6);
        else
            snprintf(text, sizeof text, "%s", ask);
        ask_mode(text);
    }
    fprintf(stderr, "xnu-vt: on the VT: %ux%u, %d input devices%s%s\n", mode_w, mode_h, ndev, ask ? ", asked for " : "", ask ? ask : "");
}

static void release(void)
{
    way.on = scroll.on = 0;
    path_timer();
    release_keys();
    grab_devices(0);
    gpu_hold();
    if (gpu)
        vkp_release();
    else if (!kms_flip_done(1000))
        fprintf(stderr, "xnu-vt: no vertical sync in a second\n");
    gpu_on = 0;
    pthread_mutex_unlock(&gpu_lock);
    if (drmDropMaster(drm))
        die("drmDropMaster: %s", strerror(errno));
    active = 0;
    fprintf(stderr, "xnu-vt: left the VT: %lu frames drawn, %lu input records\n", frames, records);
    fprintf(stderr, "xnu-vt: %lu surfaces imported, %lu waits for a frame, %lu copies made again, %lu frames shown as they were\n",
            imported, waits, recopies, forced);
}

static void setup_drm(const char *card)
{
    drm = open(card, O_RDWR | O_CLOEXEC);
    if (drm < 0)
        die("%s: %s", card, strerror(errno));
    drmDropMaster(drm);   /* the first opener is made master; it is taken on the VT */
    drmModeRes *res = drmModeGetResources(drm);
    if (!res)
        die("%s: no KMS resources", card);
    drmModeConnector *conn = NULL;
    for (int i = 0; i < res->count_connectors && !conn; i++) {
        drmModeConnector *c = drmModeGetConnector(drm, res->connectors[i]);
        if (c && c->connection == DRM_MODE_CONNECTED && c->count_modes)
            conn = c;
        else if (c)
            drmModeFreeConnector(c);
    }
    if (!conn)
        die("%s: no connected output", card);
    conn_id = conn->connector_id;
    mode = conn->modes[0];
    for (int i = 0; i < conn->count_modes; i++)
        if (conn->modes[i].type & DRM_MODE_TYPE_PREFERRED)
            mode = conn->modes[i];
    mode_w = mode.hdisplay;
    mode_h = mode.vdisplay;
    for (int i = 0; i < conn->count_encoders && !crtc_id; i++) {
        drmModeEncoder *enc = drmModeGetEncoder(drm, conn->encoders[i]);
        for (int c = 0; enc && c < res->count_crtcs && !crtc_id; c++)
            if (enc->possible_crtcs & (1u << c))
                crtc_id = res->crtcs[c];
        drmModeFreeEncoder(enc);
    }
    if (!crtc_id)
        die("%s: no CRTC for the output", card);
    cell = mode_w / 1280 ? mode_w / 1280 : 1;
    for (int i = 0; i < 2 && !gpu; i++) {
        struct drm_mode_create_dumb create = {.width = mode_w, .height = mode_h, .bpp = 32};
        if (drmIoctl(drm, DRM_IOCTL_MODE_CREATE_DUMB, &create))
            die("dumb buffer: %s", strerror(errno));
        screens[i].pitch = create.pitch;
        screens[i].size = create.size;
        if (drmModeAddFB(drm, mode_w, mode_h, 24, 32, create.pitch, create.handle, &screens[i].fb_id))
            die("drmModeAddFB: %s", strerror(errno));
        struct drm_mode_map_dumb map = {.handle = create.handle};
        if (drmIoctl(drm, DRM_IOCTL_MODE_MAP_DUMB, &map))
            die("dumb buffer map: %s", strerror(errno));
        screens[i].map = mmap(NULL, create.size, PROT_READ | PROT_WRITE, MAP_SHARED, drm, map.offset);
        if (screens[i].map == MAP_FAILED)
            die("dumb buffer mmap: %s", strerror(errno));
        memset(screens[i].map, 0, create.size);
    }
    drmModeFreeConnector(conn);
    drmModeFreeResources(res);
}

static void leave_tty(void)
{
    if (tty < 0)
        return;
    struct vt_mode automatic = {.mode = VT_AUTO};
    ioctl(tty, VT_SETMODE, &automatic);
    ioctl(tty, KDSKBMODE, old_kbmode);
    ioctl(tty, KDSETMODE, KD_TEXT);
}

int main(int argc, char **argv)
{
    const char *ttypath = NULL, *socket_path = NULL, *inpath = "/var/tmp/xnu-input", *card = "/dev/dri/card0";
    const char *output = "kms";
    /* blocked before any thread is made: the VT's signals are read from a descriptor */
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGUSR1); sigaddset(&mask, SIGUSR2); sigaddset(&mask, SIGTERM); sigaddset(&mask, SIGINT);
    sigprocmask(SIG_BLOCK, &mask, NULL);
    for (int i = 1; i < argc; i += 2) {
        if (i + 1 >= argc)
            die("%s: needs a value", argv[i]);
        if (!strcmp(argv[i], "--tty")) ttypath = argv[i + 1];
        else if (!strcmp(argv[i], "--input")) inpath = argv[i + 1];
        else if (!strcmp(argv[i], "--card")) card = argv[i + 1];
        else if (!strcmp(argv[i], "--mode")) ask = argv[i + 1];
        else if (!strcmp(argv[i], "--serve")) socket_path = argv[i + 1];
        else if (!strcmp(argv[i], "--output")) output = argv[i + 1];
        else die("unknown option %s", argv[i]);
    }
    if (!socket_path && (!ttypath || sscanf(ttypath, "/dev/tty%d", &vt_num) != 1 || vt_num < 1))
        die("--tty /dev/tty<n>");
    if (strcmp(output, "kms") && strcmp(output, "gpu"))
        die("--output kms|gpu");
    gpu = !strcmp(output, "gpu");
    struct range all = {0, FB_CTL_SIZE};
    FILE *f = fopen("/sys/module/xnu/parameters/fb_pa", "r");
    if (!f || fscanf(f, "%llu", (unsigned long long *)&all.pa) != 1 || !all.pa)
        die("xnu.ko's fb_pa: is the hosted system up, with a display?");
    fclose(f);
    ctl = foreign(&all, 1, all.len);
    int sfd = signalfd(-1, &mask, SFD_CLOEXEC);
    struct pollfd ended = {sfd, POLLIN, 0};
    while (socket_path && ctl->magic != FB_CTL_MAGIC)   /* started with the hosted system, before its display is there */
        if (poll(&ended, 1, 500))
            return 0;
    if (ctl->magic != FB_CTL_MAGIC || !ctl->max_width || !ctl->max_height)
        die("%#llx is not the hosted display's memory", (unsigned long long)all.pa);
    room = ((size_t)ctl->max_width * ctl->max_height * 4 + 0x3fff) & ~(size_t)0x3fff;
    munmap((void *)ctl, FB_CTL_SIZE);
    all.len = FB_CTL_SIZE + room;
    ctl = foreign(&all, 1, all.len);
    surfaces[0].map = (void *)ctl;
    surfaces[0].len = all.len;
    if (socket_path) {
        mode_w = ctl->max_width;
        mode_h = ctl->max_height;
        atexit(clocks_down);
        serve(socket_path, sfd);
        return 0;
    }
    input = open(inpath, O_WRONLY | O_APPEND | O_CLOEXEC);
    if (input < 0)
        die("%s: %s", inpath, strerror(errno));
    path_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (path_fd < 0)
        die("timerfd: %s", strerror(errno));
    setup_drm(card);
    if (gpu) {
        vkp_init(drm, conn_id, mode_w, mode_h, (uint32_t)((uint64_t)mode.clock * 1000000 / ((uint64_t)mode.htotal * mode.vtotal)));
        surfaces[0].dmabuf = foreign_dmabuf(&all, 1);
        vkp_source(0, (void *)ctl, surfaces[0].dmabuf, FB_CTL_SIZE + room);
    }
    pthread_t thread;
    if (pthread_create(&thread, NULL, present_main, NULL))
        die("no presenting thread");

    tty = open(ttypath, O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (tty < 0)
        die("%s: %s", ttypath, strerror(errno));
    struct vt_mode process = {.mode = VT_PROCESS, .relsig = SIGUSR1, .acqsig = SIGUSR2};
    if (ioctl(tty, KDGKBMODE, &old_kbmode) || ioctl(tty, KDSETMODE, KD_GRAPHICS) || ioctl(tty, KDSKBMODE, K_OFF) ||
        ioctl(tty, VT_SETMODE, &process))
        die("%s: taking the VT: %s", ttypath, strerror(errno));
    atexit(leave_tty);
    atexit(clocks_down);
    atexit(restore_swaps);
    struct vt_stat state;
    if (ioctl(tty, VT_GETSTATE, &state))
        die("VT_GETSTATE: %s", strerror(errno));
    /* A device plugged in is a new file there. Not looked for by opening every device again and again: an open and close of one
     * that is not taken (a MacBook has several) can last, and the pointer stands still meanwhile. */
    int plugged = inotify_init1(IN_CLOEXEC);
    if (plugged < 0 || inotify_add_watch(plugged, "/dev/input", IN_CREATE) < 0)
        die("inotify, /dev/input: %s", strerror(errno));
    open_devices();   /* while the desktop still has them open (grab_devices) */
    if (state.v_active == vt_num)
        acquire();

    int tfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC);
    struct itimerspec tick = {{0, 16666667}, {0, 16666667}};   /* the hosted display's mode and the clocks are looked at */
    timerfd_settime(tfd, 0, &tick, NULL);
    fprintf(stderr, "xnu-vt: VT %d, %s, %s\n", vt_num, card, output);
    for (;;) {
        struct pollfd p[4 + MAX_DEV] = {{sfd, POLLIN, 0}, {tfd, POLLIN, 0}, {path_fd, POLLIN, 0}, {plugged, POLLIN, 0}};
        int n = active ? ndev : 0;   /* the devices stay open between the VT's turns, unread */
        for (int i = 0; i < n; i++)
            p[4 + i] = (struct pollfd){devs[i].fd, POLLIN, 0};
        if (poll(p, 4 + n, -1) < 0) {
            if (errno == EINTR)
                continue;
            die("poll: %s", strerror(errno));
        }
        if (p[0].revents) {
            struct signalfd_siginfo si;
            if (read(sfd, &si, sizeof si) != sizeof si)
                die("signalfd: %s", strerror(errno));
            if (si.ssi_signo == SIGUSR1) {
                if (active)
                    release();
                if (ioctl(tty, VT_RELDISP, 1))
                    die("VT_RELDISP: %s", strerror(errno));
                continue;
            } else if (si.ssi_signo == SIGUSR2) {
                if (ioctl(tty, VT_RELDISP, VT_ACKACQ))
                    die("VT_RELDISP ack: %s", strerror(errno));
                if (!active)
                    acquire();
                continue;
            } else {
                if (active)
                    release();
                return 0;
            }
        }
        int gone = 0;
        for (int i = 0; i < n && active; i++)
            if (p[4 + i].revents && !read_device(&devs[i])) {
                close(devs[i].fd);
                devs[i].fd = -1;
                gone = 1;
            }
        if (gone && active) {
            int kept = 0;
            for (int i = 0; i < ndev; i++)
                if (devs[i].fd >= 0)
                    devs[kept++] = devs[i];
            ndev = kept;
            nout = 0;
            release_keys();
        }
        if (p[3].revents) {   /* plugged in; while the VT is not the active one, acquire opens it */
            char events[4096];
            if (read(plugged, events, sizeof events) < 0)
                die("inotify: %s", strerror(errno));
            if (active)
                open_devices();
        }
        if (p[2].revents) {   /* after the devices: with their last report */
            uint64_t ticks;
            if (read(path_fd, &ticks, sizeof ticks) == sizeof ticks && active) {   /* (not read: stopped meanwhile) */
                path_tick();
                flush_input();
            }
        }
        if (p[1].revents) {
            uint64_t ticks;
            if (read(tfd, &ticks, sizeof ticks) != sizeof ticks)
                die("timerfd: %s", strerror(errno));
            clocks(active && now_us() - __atomic_load_n(&last_change, __ATOMIC_RELAXED) < CLOCKS_US);
            follow_swaps();
            if (active) {
                struct desk d;
                if (desk_now(&d) && d.width && memcmp(&d, &pointed, sizeof d)) {
                    gpu_hold();
                    resize(d);
                    pthread_mutex_unlock(&gpu_lock);
                }
            }
        }
    }
}
