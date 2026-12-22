/* SPDX-License-Identifier: APSL-2.0 */
/*
 * desktop: a small window system for the hosted PureDarwin, on XNU's /dev/fb0 and /dev/xnuinput (bsd/dev/linux64_dev.c):
 * a menu bar, a dock, draggable windows with terminals in them (a pty and /bin/zsh each), a pointer and a keyboard.
 *
 *   desktop [-t SECONDS]      run (for SECONDS, default until the last terminal and window are closed or Quit is clicked)
 *
 * Input events are Linux evdev records: keys (EV_KEY < 0x100) to the focused window, BTN_LEFT and the pointer (EV_ABS
 * 0..32767 across the screen, or EV_REL) for the mouse. Everything is drawn into a back buffer and written to the screen
 * when something changed.
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/ioccom.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <sys/ttycom.h>

struct fbinfo { uint32_t width, height, rowbytes, depth; };
#define FBIO_GETINFO _IOR('F', 1, struct fbinfo)
#define FBIO_GRAB    _IO('F', 2)
#define FBIO_RELEASE _IO('F', 3)
#define FBIO_GETFONT _IOR('F', 4, unsigned char[256 * 16])

#define EV_SYN 0
#define EV_KEY 1
#define EV_REL 2
#define EV_ABS 3
#define BTN_LEFT 0x110

enum { FW = 8, FH = 16, TITLE = 22, BAR = 22, DOCK = 34, COLS = 78, ROWS = 24, MAXWIN = 8 };

static uint32_t *back;
static int fb, inp, W, H, stride;
static unsigned char font[256 * 16];
static int dirty = 1, running = 1;

struct win {
	int used, x, y, w, h;
	char title[32];
	int term, pty, pid;		/* a terminal (pty master, shell pid) or the info window */
	char cells[ROWS][COLS];
	int cx, cy, esc, nparam, param[4];
};
static struct win wins[MAXWIN];
static int order[MAXWIN], norder;	/* back to front */
static int mx, my, mbtn, shift, ctrl;
static int dragging = -1, dragdx, dragdy;

static void px(int x, int y, uint32_t c) { if (x >= 0 && y >= 0 && x < W && y < H) back[y * W + x] = c; }
static void rect(int x, int y, int w, int h, uint32_t c)
{
	for (int j = y < 0 ? 0 : y; j < y + h && j < H; j++)
		for (int i = x < 0 ? 0 : x; i < x + w && i < W; i++)
			back[j * W + i] = c;
}
static void glyph(int x, int y, unsigned char ch, uint32_t c)
{
	const unsigned char *g = font + ch * FH;
	for (int r = 0; r < FH; r++)
		for (int b = 0; b < FW; b++)
			if (g[r] & (1 << b)) px(x + b, y + r, c);
}
static void text(int x, int y, const char *s, uint32_t c)
{
	for (; *s; s++, x += FW) glyph(x, y, (unsigned char)*s, c);
}

static void flush(void)
{
	size_t total = (size_t)W * H * 4, done = 0;
	while (done < total) {
		ssize_t n = pwrite(fb, (char *)back + done, total - done, (off_t)done);
		if (n <= 0) { perror("desktop: write /dev/fb0"); running = 0; return; }
		done += (size_t)n;
	}
}

/* ---- terminals ---- */
static void tclear(struct win *w) { memset(w->cells, ' ', sizeof(w->cells)); w->cx = w->cy = 0; }
static void tscroll(struct win *w)
{
	memmove(w->cells[0], w->cells[1], (ROWS - 1) * COLS);
	memset(w->cells[ROWS - 1], ' ', COLS);
}
static void tput(struct win *w, unsigned char c)
{
	if (w->esc == 1) {
		if (c == '[') { w->esc = 2; w->nparam = 0; memset(w->param, 0, sizeof(w->param)); w->param[0] = 0; }
		else if (c == ']') w->esc = 3;
		else w->esc = 0;
		return;
	}
	if (w->esc == 3) { if (c == 7 || c == '\\') w->esc = 0; return; }
	if (w->esc == 2) {
		if (c >= '0' && c <= '9') { w->param[w->nparam] = w->param[w->nparam] * 10 + (c - '0'); return; }
		if (c == ';') { if (w->nparam < 3) w->nparam++; return; }
		if (c == '?' || c == ' ') return;
		int p0 = w->param[0], p1 = w->param[1];
		w->esc = 0;
		switch (c) {
		case 'J': if (p0 == 2 || p0 == 3) tclear(w); else if (p0 == 0) {
			memset(&w->cells[w->cy][w->cx], ' ', COLS - w->cx);
			for (int r = w->cy + 1; r < ROWS; r++) memset(w->cells[r], ' ', COLS); } break;
		case 'K': if (p0 == 0) memset(&w->cells[w->cy][w->cx], ' ', COLS - w->cx);
			else if (p0 == 2) memset(w->cells[w->cy], ' ', COLS); break;
		case 'H': case 'f': w->cy = (p0 ? p0 - 1 : 0) % ROWS; w->cx = (p1 ? p1 - 1 : 0) % COLS; break;
		case 'A': w->cy -= p0 ? p0 : 1; if (w->cy < 0) w->cy = 0; break;
		case 'B': w->cy += p0 ? p0 : 1; if (w->cy >= ROWS) w->cy = ROWS - 1; break;
		case 'C': w->cx += p0 ? p0 : 1; if (w->cx >= COLS) w->cx = COLS - 1; break;
		case 'D': w->cx -= p0 ? p0 : 1; if (w->cx < 0) w->cx = 0; break;
		case 'G': w->cx = (p0 ? p0 - 1 : 0) % COLS; break;
		case 'P': { int n = p0 ? p0 : 1; if (n > COLS - w->cx) n = COLS - w->cx;
			memmove(&w->cells[w->cy][w->cx], &w->cells[w->cy][w->cx + n], COLS - w->cx - n);
			memset(&w->cells[w->cy][COLS - n], ' ', n); } break;
		}
		return;
	}
	switch (c) {
	case 27: w->esc = 1; return;
	case '\r': w->cx = 0; return;
	case '\n': w->cx = 0; if (++w->cy == ROWS) { tscroll(w); w->cy = ROWS - 1; } return;
	case '\b': if (w->cx) w->cx--; return;
	case '\t': w->cx = (w->cx + 8) & ~7; if (w->cx >= COLS) w->cx = COLS - 1; return;
	case 7: return;
	}
	if (c < 32) return;
	if (w->cx == COLS) { w->cx = 0; if (++w->cy == ROWS) { tscroll(w); w->cy = ROWS - 1; } }
	w->cells[w->cy][w->cx++] = (char)c;
}

static void raise_win(int i)
{
	int k = 0;
	while (k < norder && order[k] != i) k++;
	if (k == norder) return;
	for (; k < norder - 1; k++) order[k] = order[k + 1];
	order[norder - 1] = i;
	dirty = 1;
}
static int new_win(const char *title, int x, int y, int cw, int ch, int term)
{
	int i = 0;
	while (i < MAXWIN && wins[i].used) i++;
	if (i == MAXWIN) return -1;
	struct win *w = &wins[i];
	memset(w, 0, sizeof(*w));
	w->used = 1; w->x = x; w->y = y; w->w = cw; w->h = ch + TITLE; w->term = term; w->pty = -1;
	snprintf(w->title, sizeof(w->title), "%s", title);
	tclear(w);
	order[norder++] = i;
	if (term) {
		/* the pty by hand: this system's libSystem has no forkpty */
		struct winsize ws = { ROWS, COLS, 0, 0 };
		int m = posix_openpt(O_RDWR | O_NOCTTY);
		if (m < 0 || grantpt(m) || unlockpt(m)) { perror("desktop: pty"); w->used = 0; norder--; return -1; }
		char slave[128];
		snprintf(slave, sizeof slave, "%s", ptsname(m));
		ioctl(m, TIOCSWINSZ, &ws);
		w->pty = m;
		int pid = fork();
		if (pid == 0) {
			setsid();
			int s = open(slave, O_RDWR);
			if (s < 0 || ioctl(s, TIOCSCTTY, 0)) _exit(126);
			dup2(s, 0); dup2(s, 1); dup2(s, 2);
			for (int f = 3; f < 64; f++) close(f);
			setenv("TERM", "dumb", 1);
			setenv("PS1", "%n@%m %~ %# ", 1);
			execl("/bin/zsh", "zsh", "-f", "-i", (char *)NULL);
			_exit(127);
		}
		if (pid < 0) { perror("desktop: fork"); close(m); w->used = 0; norder--; return -1; }
		w->pid = pid;
		fcntl(w->pty, F_SETFL, fcntl(w->pty, F_GETFL) | O_NONBLOCK);
	}
	raise_win(i);
	dirty = 1;
	return i;
}
static void close_win(int i)
{
	struct win *w = &wins[i];
	if (w->term && w->pty >= 0) { close(w->pty); kill(w->pid, SIGHUP); waitpid(w->pid, NULL, WNOHANG); }
	w->used = 0;
	int k = 0;
	for (int j = 0; j < norder; j++) if (order[j] != i) order[k++] = order[j];
	norder = k;
	dirty = 1;
}

/* ---- drawing ---- */
static void arrow(int x, int y)
{
	static const char *a[] = {
		"X          ", "XX         ", "X.X        ", "X..X       ", "X...X      ", "X....X     ", "X.....X    ",
		"X......X   ", "X.......X  ", "X........X ", "X.....XXXXX", "X..X..X    ", "X.X X..X   ", "XX  X..X   ",
		"X    X..X  ", "     X..X  ", "      XX   " };
	for (int r = 0; r < 17; r++)
		for (int c = 0; a[r][c]; c++)
			if (a[r][c] == 'X') px(x + c, y + r, 0x000000); else if (a[r][c] == '.') px(x + c, y + r, 0xffffff);
}
static const int dockx = 8;
static void draw(void)
{
	for (int y = 0; y < H; y++) {
		uint32_t g = 0x203a5c + ((y * 0x30 / H) << 8) + ((y * 0x40 / H) << 0);
		for (int x = 0; x < W; x++) back[y * W + x] = g;
	}
	for (int k = 0; k < norder; k++) {
		struct win *w = &wins[order[k]];
		int focus = k == norder - 1;
		rect(w->x + 4, w->y + 4, w->w, w->h, 0x101820);	/* shadow */
		rect(w->x - 1, w->y - 1, w->w + 2, w->h + 2, 0x000000);
		rect(w->x, w->y, w->w, TITLE, focus ? 0x4a6a9a : 0x6a6a72);
		text(w->x + 28, w->y + 3, w->title, 0xffffff);
		rect(w->x + 6, w->y + 5, 12, 12, 0xd04040);
		rect(w->x, w->y + TITLE, w->w, w->h - TITLE, 0x101010);
		if (w->term) {
			for (int r = 0; r < ROWS; r++)
				for (int c = 0; c < COLS; c++)
					if (w->cells[r][c] != ' ') glyph(w->x + 4 + c * FW, w->y + TITLE + 2 + r * FH, (unsigned char)w->cells[r][c], 0xd8d8d8);
			if (focus) rect(w->x + 4 + w->cx * FW, w->y + TITLE + 2 + w->cy * FH + FH - 2, FW, 2, 0x70e070);
		} else {
			struct utsname u; uname(&u);
			char b[96]; time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
			snprintf(b, sizeof b, "%s %s %s", u.sysname, u.release, u.machine); text(w->x + 10, w->y + TITLE + 10, b, 0xd8d8d8);
			snprintf(b, sizeof b, "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec); text(w->x + 10, w->y + TITLE + 34, b, 0x70e070);
			text(w->x + 10, w->y + TITLE + 58, "XNU on Linux, x86_64", 0x9aa8c0);
		}
	}
	rect(0, 0, W, BAR, 0x181c24);
	text(10, 3, "XnuLinux", 0xffffff);
	{ char b[16]; time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
	  snprintf(b, sizeof b, "%02d:%02d", tm.tm_hour, tm.tm_min); text(W - 60, 3, b, 0xffffff); }
	rect(0, H - DOCK, W, DOCK, 0x181c24);
	rect(dockx, H - DOCK + 5, 96, 24, 0x3a5a8a); text(dockx + 8, H - DOCK + 9, "Terminal", 0xffffff);
	rect(dockx + 104, H - DOCK + 5, 72, 24, 0x3a5a8a); text(dockx + 112, H - DOCK + 9, "System", 0xffffff);
	rect(W - 80, H - DOCK + 5, 72, 24, 0x8a3a3a); text(W - 72, H - DOCK + 9, "Quit", 0xffffff);
	arrow(mx, my);
}

/* ---- input ---- */
static const char kmap[] = "\0\0" "1234567890-=\0\0" "qwertyuiop[]\0\0" "asdfghjkl;'`\0\\" "zxcvbnm,./";
static const char kmap_sh[] = "\0\0" "!@#$%^&*()_+\0\0" "QWERTYUIOP{}\0\0" "ASDFGHJKL:\"~\0|" "ZXCVBNM<>?";
static void send_key(int code, int down)
{
	if (code == 42 || code == 54) { shift = down; return; }
	if (code == 29 || code == 97) { ctrl = down; return; }
	if (!down || norder == 0) return;
	struct win *w = &wins[order[norder - 1]];
	if (!w->term) return;
	char out[4]; int n = 0;
	int c = 0;
	if (code >= 2 && code < (int)sizeof(kmap) - 1) c = (shift ? kmap_sh : kmap)[code];
	if (code == 57) c = ' ';
	if (code == 28) c = '\r';
	if (code == 14) c = 0x7f;
	if (code == 15) c = '\t';
	if (code == 1) c = 27;
	if (c) {
		if (ctrl && c >= 'a' && c <= 'z') c -= 96;
		else if (ctrl && c >= 'A' && c <= 'Z') c -= 64;
		out[n++] = (char)c;
	} else if (code >= 103 && code <= 108 && code != 104 && code != 109 && code != 107) {
		out[n++] = 27; out[n++] = '[';
		out[n++] = code == 103 ? 'A' : code == 108 ? 'B' : code == 106 ? 'C' : 'D';
	}
	if (n && write(w->pty, out, (size_t)n) < 0) { /* the shell has gone */ }
}
static void click(void)
{
	if (my >= H - DOCK) {
		if (mx >= dockx && mx < dockx + 96) new_win("Terminal", 40 + 30 * norder, BAR + 20 + 24 * norder, COLS * FW + 8, ROWS * FH + 4, 1);
		else if (mx >= dockx + 104 && mx < dockx + 176) new_win("System", W - 360, BAR + 30, 300, 100, 0);
		else if (mx >= W - 80 && mx < W - 8) running = 0;
		return;
	}
	for (int k = norder - 1; k >= 0; k--) {
		int i = order[k]; struct win *w = &wins[i];
		if (mx >= w->x && mx < w->x + w->w && my >= w->y && my < w->y + w->h) {
			raise_win(i);
			if (my < w->y + TITLE) {
				if (mx >= w->x + 4 && mx < w->x + 20) close_win(i);
				else { dragging = i; dragdx = mx - w->x; dragdy = my - w->y; }
			}
			return;
		}
	}
}
static void event(int type, int code, int value)
{
	if (type == EV_ABS) {
		if (code == 0) mx = value * (W - 1) / 32767;
		if (code == 1) my = value * (H - 1) / 32767;
		dirty = 1;
	} else if (type == EV_REL) {
		if (code == 0) mx += value;
		if (code == 1) my += value;
		if (mx < 0) mx = 0; if (my < 0) my = 0; if (mx >= W) mx = W - 1; if (my >= H) my = H - 1;
		dirty = 1;
	} else if (type == EV_KEY) {
		if (code == BTN_LEFT) {
			mbtn = value;
			if (value) click(); else dragging = -1;
			dirty = 1;
		} else if (code < 0x100) send_key(code, value != 0);
	}
	if (dragging >= 0 && mbtn) {
		struct win *w = &wins[dragging];
		w->x = mx - dragdx; w->y = my - dragdy;
		if (w->y < BAR) w->y = BAR;
		dirty = 1;
	}
}

int main(int argc, char **argv)
{
	int limit = 0;
	if (argc == 3 && !strcmp(argv[1], "-t")) limit = atoi(argv[2]);
	fb = open("/dev/fb0", O_RDWR);
	inp = open("/dev/xnuinput", O_RDONLY | O_NONBLOCK);
	if (fb < 0 || inp < 0) { perror("desktop: open /dev/fb0, /dev/xnuinput"); return 1; }
	struct fbinfo fi;
	if (ioctl(fb, FBIO_GETINFO, &fi) || ioctl(fb, FBIO_GETFONT, font)) { perror("desktop: ioctl"); return 1; }
	if (fi.depth != 32 || fi.rowbytes != fi.width * 4) { fprintf(stderr, "desktop: need a packed 32-bit screen\n"); return 1; }
	W = (int)fi.width; H = (int)fi.height; stride = (int)fi.rowbytes;
	back = calloc((size_t)W * H, 4);
	if (!back) return 1;
	signal(SIGPIPE, SIG_IGN);
	mx = W / 2; my = H / 2;
	ioctl(fb, FBIO_GRAB);
	new_win("System", W - 340, BAR + 30, 300, 100, 0);
	new_win("Terminal", 30, BAR + 20, COLS * FW + 8, ROWS * FH + 4, 1);
	time_t start = time(NULL), shown = 0;
	while (running && norder > 0 && (!limit || time(NULL) - start < limit)) {
		struct { uint16_t type, code; int32_t value; } ev[32];
		ssize_t n;
		while ((n = read(inp, ev, sizeof ev)) > 0)
			for (size_t i = 0; i < (size_t)n / 8; i++) event(ev[i].type, ev[i].code, ev[i].value);
		if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) { perror("desktop: read /dev/xnuinput"); break; }
		for (int i = 0; i < MAXWIN; i++) {
			struct win *w = &wins[i];
			if (!w->used || !w->term) continue;
			char buf[512]; ssize_t r;
			while ((r = read(w->pty, buf, sizeof buf)) > 0) { for (ssize_t k = 0; k < r; k++) tput(w, (unsigned char)buf[k]); dirty = 1; }
			if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) { close_win(i); }
		}
		if (time(NULL) != shown) { shown = time(NULL); dirty = 1; }
		if (dirty) { dirty = 0; draw(); flush(); }
		usleep(10000);
	}
	ioctl(fb, FBIO_RELEASE);
	for (int i = 0; i < MAXWIN; i++) if (wins[i].used) close_win(i);
	return 0;
}
