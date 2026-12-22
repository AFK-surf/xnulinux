// SPDX-License-Identifier: GPL-2.0-only
/* The hosted macOS on a Linux virtual terminal: while its VT is the active one it has the output and the host's keyboards
 * and pointers (XnuInput's input_in). Runs as root; Ctrl-Alt-F<n> leaves for VT n.
 *
 *     xnu-vt --tty /dev/tty8 [--output kms|gpu] [--mode native|native@2|WIDTHxHEIGHT[@2]] [--card /dev/dri/card0]
 *            [--fb /dev/shm/xnu-fb.raw] [--fps 60] [--input /var/tmp/xnu-input]
 *
 * kms copies xnu.ko's fb_dump into a dumb buffer; gpu shows each frame from the hosted system's own memory (xnu-vt-vk.c).
 * --mode asks xnu.ko for a display mode when the VT is entered. The hosted pointer image is not in the frame: an arrow is
 * drawn where the pointer was sent.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <linux/vt.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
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

struct dev { int fd; char name[24]; int abs_min[2], abs_max[2], hires[2]; };

static int tty = -1, drm = -1, input = -1, old_kbmode = K_UNICODE, vt_num;
struct fb_tail { uint64_t seq; uint32_t width, height; };
static int width, height;
static const uint8_t *src;
static const struct fb_tail *tail;
static size_t room;
static uint8_t *prev, *frame;
static const char *ask;
static uint32_t fb_id, crtc_id, conn_id, pitch, mode_w, mode_h, scale, off_x, off_y;
static uint32_t cell;
static size_t dst_size;

/* --output gpu: xnu.ko's struct fb_ctl at fb_pa (XnuDisplay's FramebufferControl), then the scanout, mapped through fki */
struct fb_ctl {
    uint32_t magic, max_width, max_height, want_width, want_height, want_density, width, height, present_beat;
    uint32_t frame_seq, frame_id, frame_width, frame_height, frame_row_bytes;
    uint64_t frame_offset;
    uint32_t frame_ranges, frame_submits, frame_serial, reserved[13];
    struct { uint64_t pa, len; } ranges[];
};
#define FB_CTL_MAGIC 0x4d424658u
#define FB_CTL_SIZE 0x40000
#define HOLD_US 4500   /* and copying and presenting take up to 2.5 ms, of a frame's 8.3 at 120 Hz */
#define FB_CTL_RANGES ((FB_CTL_SIZE - 128) / 16)
static volatile struct fb_ctl *ctl;
static uint64_t fb_pa;   /* where ctl is */
static struct { uint32_t id; void *map; size_t len; unsigned long used; int dmabuf; } surfaces[VKP_SOURCES];   /* dmabuf: -1 none */
static unsigned long surface_clock, waits, recopies, forced, imported;
static pthread_mutex_t gpu_lock = PTHREAD_MUTEX_INITIALIZER;
static int gpu, gpu_on, gpu_wanted;
static drmModeModeInfo mode;
static uint8_t *dst;
static struct dev devs[MAX_DEV];
static int ndev, active, full;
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

static void put(uint16_t type, uint16_t code, int32_t value)
{
    if (nout == (int)(sizeof out / sizeof out[0]))
        die("more than %d input records without a report end", nout);
    out[nout++] = (struct rec){type, code, value};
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
        if (open_already)
            continue;
        snprintf(path, sizeof path, "/dev/input/%s", e->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0 && errno == ENOENT)
            continue;
        if (fd < 0)
            die("%s: %s", path, strerror(errno));
        ioctl(fd, EVIOCGBIT(0, sizeof ev), ev);
        ioctl(fd, EVIOCGBIT(EV_KEY, sizeof key), key);
        ioctl(fd, EVIOCGBIT(EV_REL, sizeof rel), rel);
        ioctl(fd, EVIOCGBIT(EV_ABS, sizeof abs), abs);
        int keyboard = BIT(ev, EV_KEY) && BIT(key, KEY_A) && BIT(key, KEY_ENTER);
        int mouse = BIT(ev, EV_REL) && BIT(rel, REL_X) && BIT(key, BTN_LEFT);
        int tablet = BIT(ev, EV_ABS) && BIT(abs, ABS_X) && BIT(abs, ABS_Y) && BIT(key, BTN_LEFT) && !BIT(abs, ABS_MT_SLOT);
        if (!keyboard && !mouse && !tablet) {
            close(fd);
            continue;
        }
        struct dev *v = &devs[ndev];
        v->fd = fd;
        strcpy(v->name, e->d_name);
        v->hires[0] = BIT(rel, REL_WHEEL_HI_RES);
        v->hires[1] = BIT(rel, REL_HWHEEL_HI_RES);
        for (int a = 0; a < 2 && tablet; a++) {
            struct input_absinfo info;
            if (ioctl(fd, EVIOCGABS(a), &info) || info.maximum <= info.minimum)
                die("%s: no range for its axis %d", path, a);
            v->abs_min[a] = info.minimum;
            v->abs_max[a] = info.maximum;
        }
        if (ioctl(fd, EVIOCGRAB, 1))
            die("%s: grab: %s", path, strerror(errno));
        ndev++;
    }
    closedir(d);
}

static void close_devices(void)
{
    for (int i = 0; i < ndev; i++)
        close(devs[i].fd);
    ndev = 0;
}

static void gpu_hold(void)
{
    __atomic_store_n(&gpu_wanted, 1, __ATOMIC_RELEASE);
    pthread_mutex_lock(&gpu_lock);
    __atomic_store_n(&gpu_wanted, 0, __ATOMIC_RELEASE);
}

static void pointer(void)
{
    put(EV_ABS, 0, (int)(px * 32767 / (width - 1)));
    put(EV_ABS, 1, (int)(py * 32767 / (height - 1)));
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
    static int raised;
    char value[32];
    if (up == raised)
        return;
    raised = up;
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
}

static void clocks_down(void)
{
    clocks(0);
}

static int read_device(struct dev *v)
{
    struct input_event ev[64];
    ssize_t n;
    while ((n = read(v->fd, ev, sizeof ev)) > 0) {
        for (int i = 0; i < (int)(n / sizeof ev[0]) && active; i++) {
            const struct input_event *e = &ev[i];
            if (e->type == EV_SYN && e->code == SYN_REPORT) {
                flush_input();
            } else if (e->type == EV_KEY && e->value != 2) {   /* the hosted system repeats keys itself */
                int ctrl = BIT(held, KEY_LEFTCTRL) || BIT(held, KEY_RIGHTCTRL), alt = BIT(held, KEY_LEFTALT) || BIT(held, KEY_RIGHTALT);
                int fn = e->code >= KEY_F1 && e->code <= KEY_F10 ? e->code - KEY_F1 + 1 : e->code == KEY_F11 ? 11 : e->code == KEY_F12 ? 12 : 0;
                if (e->value && ctrl && alt && fn) {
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
                double *p = e->code == REL_X ? &px : &py, max = (e->code == REL_X ? width : height) - 1;
                *p += e->value * (double)cell / scale;   /* the pointer's speed on the output is the same in every mode */
                *p = *p < 0 ? 0 : *p > max ? max : *p;
                pointer();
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
                *(a ? &py : &px) = f * ((a ? height : width) - 1);
                pointer();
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

static void draw_arrow(int cx, int cy)
{
    uint32_t sx = off_x + cx * scale, sy = off_y + cy * scale, ex = off_x + width * scale, ey = off_y + height * scale;
    for (int y = 0; y < ARROW_H; y++)
        for (int x = 0; arrow[y][x]; x++) {
            if (arrow[y][x] == ' ')
                continue;
            uint32_t color = arrow[y][x] == 'X' ? 0x00000000 : 0x00ffffff;
            for (uint32_t j = 0; j < cell && sy + y * cell + j < ey; j++) {
                uint32_t *d = (uint32_t *)(dst + (size_t)(sy + y * cell + j) * pitch) + sx + x * cell;
                for (uint32_t k = 0; k < cell && sx + x * cell + k < ex; k++)
                    d[k] = color;
            }
        }
}

static void resize(int w, int h)
{
    if (width) {
        px = px * (w - 1) / (width - 1);
        py = py * (h - 1) / (height - 1);
    } else {
        px = w / 2;
        py = h / 2;
    }
    width = w;
    height = h;
    scale = mode_w / width < mode_h / height ? mode_w / width : mode_h / height;
    off_x = (mode_w - width * scale) / 2;
    off_y = (mode_h - height * scale) / 2;
    memset(dst, 0, dst_size);
    full = 1;
    fprintf(stderr, "xnu-vt: hosted %dx%d x%u on %ux%u\n", width, height, scale, mode_w, mode_h);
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

/* The frame XnuDisplay names at `seq` as a view (of width 0 when it cannot be shown). 0: it changed meanwhile. */
static int frame_view(struct vkp_view *v, uint32_t seq, const char *const *rows)
{
    static struct range ranges[FB_CTL_RANGES];
    uint32_t id = ctl->frame_id, w = ctl->frame_width, h = ctl->frame_height, row = ctl->frame_row_bytes, count = ctl->frame_ranges;
    uint64_t offset = ctl->frame_offset;
    unsigned source = 0;
    size_t len = FB_CTL_SIZE + room;
    if (!id) {
        w = ctl->width;
        h = ctl->height;
        row = w * 4;
        offset = FB_CTL_SIZE;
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
                vkp_source(source, NULL, -1, 0);
                munmap(surfaces[source].map, surfaces[source].len);
                if (surfaces[source].dmabuf >= 0)
                    close(surfaces[source].dmabuf);
            }
            surfaces[source].map = foreign(ranges, count, len);
            surfaces[source].dmabuf = foreign_dmabuf(ranges, count);
            surfaces[source].len = len;
            surfaces[source].id = id;
            vkp_source(source, surfaces[source].map, surfaces[source].dmabuf, len);
            imported++;
        }
        surfaces[source].used = ++surface_clock;
        len = surfaces[source].len;
    }
    if (ctl->frame_seq != seq)
        return 0;
    uint32_t s = w && h ? (mode_w / w < mode_h / h ? mode_w / w : mode_h / h) : 0;
    if (!s || (row & 3) || row < (uint64_t)w * 4 || offset + (uint64_t)(h - 1) * row + (uint64_t)w * 4 > len) {
        *v = (struct vkp_view){0};
        return 1;
    }
    int32_t x = (mode_w - w * s) / 2, y = (mode_h - h * s) / 2;
    *v = (struct vkp_view){.source = source, .offset = offset, .row_pixels = row / 4, .width = w, .height = h, .scale = s, .x = x, .y = y,
        .arrow = rows, .arrow_x = x + (int)(px * (w - 1) / (width > 1 ? width - 1 : 1)) * s,
        .arrow_y = y + (int)(py * (h - 1) / (height > 1 ? height - 1 : 1)) * s, .cell = cell};
    return 1;
}

/* What tells one frame named from another: its surface, as WindowServer draws into another one each time. The name alone does
 * not: XnuDisplay names the frame on screen again on ticks without one. Nor do the swaps: the pointer's are among them. */
struct named { uint32_t seq, id; };

static struct named named_now(void)
{
    struct named n = {.seq = __atomic_load_n(&ctl->frame_seq, __ATOMIC_ACQUIRE)};
    n.id = ctl->frame_id;
    return n;
}

static int is_new(struct named n, struct named shown)
{
    return !(n.seq & 1) && n.id != shown.id;
}

static void *present_main(void *arg)
{
    static const char *rows[ARROW_H + 1];
    struct named last_named = {0};
    uint64_t last_new = 0;
    (void)arg;
    for (int i = 0; i < ARROW_H; i++)
        rows[i] = arrow[i];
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
        struct vkp_view v = {0};
        vkp_frame_begin();
        uint64_t came = now_us();
        /* The frame named, as it is: XnuDisplay names a surface once its frame is finished, and the Metal layer changes a
         * framebuffer's pages in one copy at the end of a later frame, which comes after a newer one is named. Waiting
         * until no swap was under way as well (frame_submits == frame_serial) missed the vertical sync, as at 120 frames
         * a second one nearly always is. The framebuffer dump is drawn over where it is: that one is copied again when it
         * changed meanwhile, and after 12 ms shown as it is. */
        /* The image came at a vertical sync, and the one drawn now is shown a sync or two later. macOS's frames come at a
         * rate of its own: one that is late by less than HOLD_US is waited for, where taking the last one again showed
         * that twice and then dropped one of the two that came in the next frame's time. Not on a still screen. */
        struct named n;
        while (came - last_new < 100000 && !is_new(named_now(), last_named) && now_us() - came < HOLD_US)
            usleep(100);
        for (int tries = 0;; tries++) {
            int final = tries >= 40;
            n = named_now();
            if (!final && (n.seq & 1)) {
                waits++;
                usleep(300);
                continue;
            }
            if (!frame_view(&v, n.seq, rows) && !final)
                continue;
            vkp_frame_copy(&v);
            if (final)
                forced++;
            if (final || v.source || __atomic_load_n(&ctl->frame_seq, __ATOMIC_ACQUIRE) == n.seq)
                break;
            recopies++;
        }
        if (is_new(n, last_named)) {
            last_new = came;
            __atomic_store_n(&last_change, came, __ATOMIC_RELAXED);
        }
        last_named = n;
        vkp_frame_end(&v);
        ctl->present_beat = ctl->present_beat + 1;
        frames++;
        pthread_mutex_unlock(&gpu_lock);
    }
    return NULL;
}

/* The rows that differ from the screen's, or that the arrow left or entered, scaled into the dumb buffer and flushed. */
static void draw(void)
{
    int w, h;
    for (int tries = 0;; tries++) {
        uint64_t before = __atomic_load_n(&tail->seq, __ATOMIC_ACQUIRE);
        w = tail->width;
        h = tail->height;
        if (w > 0 && h > 0 && (size_t)w * h * 4 <= room) {
            memcpy(frame, src, (size_t)w * h * 4);
            if (!(before & 1) && before == __atomic_load_n(&tail->seq, __ATOMIC_ACQUIRE))
                break;
        }
        if (tries == 100)
            return;
    }
    if (w != width || h != height)
        resize(w, h);
    if (!scale)
        return;
    static int ax = -1, ay = -1;
    int cx = (int)px, cy = (int)py, moved = cx != ax || cy != ay;
    int first = -1, last = -1, arrow_rows = (ARROW_H * cell + scale - 1) / scale;
    size_t row = (size_t)width * 4;
    for (int y = 0; y < height; y++)
        if (full || (moved && ((y >= ay && y < ay + arrow_rows) || (y >= cy && y < cy + arrow_rows))) ||
            memcmp(frame + y * row, prev + y * row, row)) {
            if (first < 0)
                first = y;
            last = y;
        }
    if (first < 0)
        return;
    for (int y = first; y <= last; y++) {
        const uint32_t *s = (const uint32_t *)(frame + y * row);
        uint32_t *d = (uint32_t *)(dst + (size_t)(off_y + y * scale) * pitch) + off_x;
        for (int x = 0; x < width; x++)
            for (uint32_t k = 0; k < scale; k++)
                *d++ = s[x];
        for (uint32_t k = 1; k < scale; k++)
            memcpy(dst + (size_t)(off_y + y * scale + k) * pitch + off_x * 4, dst + (size_t)(off_y + y * scale) * pitch + off_x * 4, row * scale);
    }
    memcpy(prev + first * row, frame + first * row, (last - first + 1) * row);
    if (cy <= last && cy + arrow_rows > first)
        draw_arrow(cx, cy);
    ax = cx;
    ay = cy;
    drmModeClip clip = {off_x, off_y + first * scale, off_x + width * scale, off_y + (last + 1) * scale};
    if (full)
        clip = (drmModeClip){0, 0, mode_w, mode_h};
    int r = drmModeDirtyFB(drm, fb_id, &clip, 1);
    if (r && r != -ENOSYS)   /* a driver that scans the buffer out itself has nothing to flush */
        die("drmModeDirtyFB: %s", strerror(-r));
    full = 0;
    frames++;
}

static void acquire(void)
{
    if (drmSetMaster(drm))
        die("drmSetMaster: %s", strerror(errno));
    if (gpu) {
        gpu_hold();
        vkp_acquire();
        gpu_on = 1;
        pthread_mutex_unlock(&gpu_lock);
    } else if (drmModeSetCrtc(drm, crtc_id, fb_id, 0, 0, &conn_id, 1, &mode))
        die("drmModeSetCrtc: %s", strerror(errno));
    open_devices();
    active = full = 1;
    memset(dst, 0, dst_size);
    if (ask) {
        char text[32];
        int n = !strncmp(ask, "native", 6) ? snprintf(text, sizeof text, "%ux%u%s", mode_w, mode_h, ask + 6) : snprintf(text, sizeof text, "%s", ask);
        int fd = open("/sys/module/xnu/parameters/fb_mode", O_WRONLY | O_CLOEXEC);
        if (fd < 0 || write(fd, text, n) != n)
            die("fb_mode %s: %s", text, strerror(errno));
        close(fd);
    }
    fprintf(stderr, "xnu-vt: on the VT: %ux%u, %d input devices%s%s\n", mode_w, mode_h, ndev, ask ? ", asked for " : "", ask ? ask : "");
}

static void release(void)
{
    release_keys();
    close_devices();
    if (gpu) {
        gpu_hold();
        vkp_release();
        gpu_on = 0;
        pthread_mutex_unlock(&gpu_lock);
    }
    if (drmDropMaster(drm))
        die("drmDropMaster: %s", strerror(errno));
    active = 0;
    fprintf(stderr, "xnu-vt: left the VT: %lu frames drawn, %lu input records\n", frames, records);
    if (gpu)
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
    struct drm_mode_create_dumb create = {.width = mode_w, .height = mode_h, .bpp = 32};
    if (drmIoctl(drm, DRM_IOCTL_MODE_CREATE_DUMB, &create))
        die("dumb buffer: %s", strerror(errno));
    pitch = create.pitch;
    if (drmModeAddFB(drm, mode_w, mode_h, 24, 32, pitch, create.handle, &fb_id))
        die("drmModeAddFB: %s", strerror(errno));
    struct drm_mode_map_dumb map = {.handle = create.handle};
    if (drmIoctl(drm, DRM_IOCTL_MODE_MAP_DUMB, &map))
        die("dumb buffer map: %s", strerror(errno));
    dst = mmap(NULL, create.size, PROT_READ | PROT_WRITE, MAP_SHARED, drm, map.offset);
    if (dst == MAP_FAILED)
        die("dumb buffer mmap: %s", strerror(errno));
    dst_size = create.size;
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
    const char *ttypath = NULL, *fbpath = "/dev/shm/xnu-fb.raw", *inpath = "/var/tmp/xnu-input", *card = "/dev/dri/card0";
    const char *output = "kms";
    /* blocked before any thread is made: the VT's signals are read from a descriptor */
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGUSR1); sigaddset(&mask, SIGUSR2); sigaddset(&mask, SIGTERM); sigaddset(&mask, SIGINT);
    sigprocmask(SIG_BLOCK, &mask, NULL);
    int fps = 60;
    for (int i = 1; i < argc; i += 2) {
        if (i + 1 >= argc)
            die("%s: needs a value", argv[i]);
        if (!strcmp(argv[i], "--tty")) ttypath = argv[i + 1];
        else if (!strcmp(argv[i], "--fb")) fbpath = argv[i + 1];
        else if (!strcmp(argv[i], "--input")) inpath = argv[i + 1];
        else if (!strcmp(argv[i], "--card")) card = argv[i + 1];
        else if (!strcmp(argv[i], "--fps")) fps = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--mode")) ask = argv[i + 1];
        else if (!strcmp(argv[i], "--output")) output = argv[i + 1];
        else die("unknown option %s", argv[i]);
    }
    if (!ttypath || sscanf(ttypath, "/dev/tty%d", &vt_num) != 1 || vt_num < 1)
        die("--tty /dev/tty<n>");
    if (fps < 1 || fps > 240)
        die("--fps 1..240");

    if (strcmp(output, "kms") && strcmp(output, "gpu"))
        die("--output kms|gpu");
    if (!strcmp(output, "gpu")) {
        struct range all = {0, FB_CTL_SIZE};
        FILE *f = fopen("/sys/module/xnu/parameters/fb_pa", "r");
        if (!f || fscanf(f, "%llu", (unsigned long long *)&all.pa) != 1 || !all.pa)
            die("xnu.ko's fb_pa: is the hosted system up, with a display?");
        fclose(f);
        fb_pa = all.pa;
        ctl = foreign(&all, 1, all.len);
        if (ctl->magic != FB_CTL_MAGIC || !ctl->max_width || !ctl->max_height)
            die("%#llx is not the hosted display's memory", (unsigned long long)all.pa);
        room = ((size_t)ctl->max_width * ctl->max_height * 4 + 0x3fff) & ~(size_t)0x3fff;
        munmap((void *)ctl, FB_CTL_SIZE);
        all.len = FB_CTL_SIZE + room;
        ctl = foreign(&all, 1, all.len);
        surfaces[0].map = (void *)ctl;
        surfaces[0].len = all.len;
        gpu = 1;
    } else {
        int fb = open(fbpath, O_RDONLY | O_CLOEXEC);
        struct stat st;
        if (fb < 0 || fstat(fb, &st))
            die("%s: %s", fbpath, strerror(errno));
        if ((size_t)st.st_size <= sizeof *tail)
            die("%s: %lld bytes: is the hosted system up, with xnu.ko fb_dump=%s?", fbpath, (long long)st.st_size, fbpath);
        room = st.st_size - sizeof *tail;
        src = mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, fb, 0);
        if (src == MAP_FAILED)
            die("%s: mmap: %s", fbpath, strerror(errno));
        tail = (const struct fb_tail *)(src + room);
        if (!(prev = calloc(1, room)) || !(frame = malloc(room)))
            die("out of memory");
    }
    input = open(inpath, O_WRONLY | O_APPEND | O_CLOEXEC);
    if (input < 0)
        die("%s: %s", inpath, strerror(errno));
    setup_drm(card);
    if (gpu) {
        pthread_t thread;
        vkp_init(drm, conn_id, mode_w, mode_h, (uint32_t)((uint64_t)mode.clock * 1000000 / ((uint64_t)mode.htotal * mode.vtotal)));
        struct range all = {fb_pa, FB_CTL_SIZE + room};
        surfaces[0].dmabuf = foreign_dmabuf(&all, 1);
        vkp_source(0, (void *)ctl, surfaces[0].dmabuf, FB_CTL_SIZE + room);
        if (pthread_create(&thread, NULL, present_main, NULL))
            die("no presenting thread");
    }

    tty = open(ttypath, O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (tty < 0)
        die("%s: %s", ttypath, strerror(errno));
    int sfd = signalfd(-1, &mask, SFD_CLOEXEC);
    struct vt_mode process = {.mode = VT_PROCESS, .relsig = SIGUSR1, .acqsig = SIGUSR2};
    if (ioctl(tty, KDGKBMODE, &old_kbmode) || ioctl(tty, KDSETMODE, KD_GRAPHICS) || ioctl(tty, KDSKBMODE, K_OFF) ||
        ioctl(tty, VT_SETMODE, &process))
        die("%s: taking the VT: %s", ttypath, strerror(errno));
    atexit(leave_tty);
    atexit(clocks_down);
    struct vt_stat state;
    if (ioctl(tty, VT_GETSTATE, &state))
        die("VT_GETSTATE: %s", strerror(errno));
    if (state.v_active == vt_num)
        acquire();

    int tfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC);
    struct itimerspec tick = {{0, 1000000000 / fps}, {0, 1000000000 / fps}};
    if (fps == 1)
        tick = (struct itimerspec){{1, 0}, {1, 0}};
    timerfd_settime(tfd, 0, &tick, NULL);
    fprintf(stderr, "xnu-vt: VT %d, %s, %s\n", vt_num, card, fbpath);
    for (;;) {
        struct pollfd p[2 + MAX_DEV] = {{sfd, POLLIN, 0}, {tfd, POLLIN, 0}};
        for (int i = 0; i < ndev; i++)
            p[2 + i] = (struct pollfd){devs[i].fd, POLLIN, 0};
        int n = ndev;
        if (poll(p, 2 + n, -1) < 0) {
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
            if (p[2 + i].revents && !read_device(&devs[i])) {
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
        if (p[1].revents) {
            uint64_t ticks;
            if (read(tfd, &ticks, sizeof ticks) != sizeof ticks)
                die("timerfd: %s", strerror(errno));
            static unsigned since_scan;
            if (active && (since_scan += ticks) >= (unsigned)fps) {
                since_scan = 0;
                open_devices();
            }
            if (gpu)
                clocks(active && now_us() - __atomic_load_n(&last_change, __ATOMIC_RELAXED) < CLOCKS_US);
            if (active && gpu) {
                int w = ctl->width, h = ctl->height;
                if (w > 0 && h > 0 && (size_t)w * h * 4 <= room && (w != width || h != height)) {
                    gpu_hold();
                    resize(w, h);
                    pthread_mutex_unlock(&gpu_lock);
                }
            } else if (active)
                draw();
        }
    }
}
