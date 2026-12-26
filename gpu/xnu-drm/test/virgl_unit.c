// SPDX-License-Identifier: GPL-2.0-only
/*
 * Deterministic host-side unit tests for xnudrmd_virgl.c:
 * - Low-RAM VKR_HEAP_MEMORY_PERCENT cap (<6 GiB vs >=6 GiB, user override, sysinfo error, 64-bit mem_unit math)
 * - Progressive fence_wait backoff tiers (sched_yield -> usleep(10) -> usleep(50) -> usleep(100), 50 ms cap,
 *   ns==0 immediate poll, stale fence serial rejection) using a deterministic synthetic clock (zero real sleeps)
 * - XNUDRM_GUEST_BLOB dma-buf import path (VIRGL_RENDERER_BLOB_FD_TYPE_DMABUF, fd close on error, -EPERM on map)
 * - XNUDRM_MAP pin/unpin/unmap cleanup matrix (0, -EOPNOTSUPP, fatal error)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/sysinfo.h>
#include <time.h>
#include <unistd.h>
#include <drm/drm.h>
#include <drm/virtgpu_drm.h>
#include <virglrenderer.h>
#include "xnudrm_proto.h"
#include "xnudrmd.h"

/* Deterministic stand-ins injected into xnudrmd_virgl.c */
static int t_sysinfo(struct sysinfo *si);
static int t_clock_gettime(clockid_t clk, struct timespec *ts);
static int t_sched_yield(void);
static int t_usleep(useconds_t usec);
static int t_getrlimit(int res, struct rlimit *rl);
static int t_setrlimit(int res, const struct rlimit *rl);

#define sysinfo(p) t_sysinfo(p)
#define clock_gettime t_clock_gettime
#define sched_yield t_sched_yield
#define usleep t_usleep
#define getrlimit t_getrlimit
#define setrlimit t_setrlimit
#include "../xnudrmd_virgl.c"
#undef sysinfo
#undef clock_gettime
#undef sched_yield
#undef usleep
#undef getrlimit
#undef setrlimit

static int bad;
#define CK(ok, ...) do { if (!(ok)) { printf("FAIL:%d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); bad = 1; } } while (0)

int verbose;

/* ---- deterministic clock, sysinfo, backoff recorder ---- */

static int fake_si_ret;
static struct sysinfo fake_si;
static uint64_t fake_clock_ns;
static uint64_t poll_step_ns;
static int yield_calls;
static int usleep_calls, usleep_10, usleep_50, usleep_100, usleep_other;
static useconds_t usleep_seq[64];
static int usleep_seq_n;

static int t_sysinfo(struct sysinfo *si)
{
	if (fake_si_ret)
		return fake_si_ret;
	*si = fake_si;
	return 0;
}

static int t_clock_gettime(clockid_t clk, struct timespec *ts)
{
	(void)clk;
	ts->tv_sec = (time_t)(fake_clock_ns / 1000000000ULL);
	ts->tv_nsec = (long)(fake_clock_ns % 1000000000ULL);
	return 0;
}

static int t_sched_yield(void)
{
	yield_calls++;
	fake_clock_ns += poll_step_ns;
	return 0;
}

static int t_usleep(useconds_t usec)
{
	usleep_calls++;
	if (usec == 10) usleep_10++;
	else if (usec == 50) usleep_50++;
	else if (usec == 100) usleep_100++;
	else usleep_other++;
	if (usleep_seq_n < (int)(sizeof(usleep_seq) / sizeof(usleep_seq[0])))
		usleep_seq[usleep_seq_n++] = usec;
	fake_clock_ns += (uint64_t)usec * 1000ULL;
	return 0;
}

static int t_getrlimit(int res, struct rlimit *rl) { (void)res; rl->rlim_cur = 1024; rl->rlim_max = 1048576; return 0; }
static int t_setrlimit(int res, const struct rlimit *rl) { (void)res; (void)rl; return 0; }

/* ---- virglrenderer + xnudrmd stubs ---- */

static struct virgl_renderer_callbacks *saved_cb;
static char seen_heap_env[64];
static int seen_heap_env_set;
static int poll_calls;
static int signal_on_poll;
static uint32_t last_fence_ctx, last_fence_ring;
static uint64_t last_fence_id;

static int import_ret;
static struct virgl_renderer_resource_import_blob_args last_import;
static int import_calls, attach_calls, detach_calls, unref_calls, unmap_calls, ctx_destroy_calls;
static int ctx_destroy_before_unpin_ok = 1;
static int pin_ret, pin_calls, unpin_calls;
static int foreign_ret_fd = -1, foreign_held_ret;
static void *fake_map_va = (void *)0x50000000UL;
static uint64_t fake_map_len = 8192;

int virgl_renderer_init(void *cookie, int flags, struct virgl_renderer_callbacks *cb)
{
	(void)cookie; (void)flags;
	saved_cb = cb;
	const char *v = getenv("VKR_HEAP_MEMORY_PERCENT");
	seen_heap_env_set = v != NULL;
	if (v)
		snprintf(seen_heap_env, sizeof(seen_heap_env), "%s", v);
	else
		seen_heap_env[0] = 0;
	return 0;
}

void virgl_renderer_get_cap_set(uint32_t set, uint32_t *max_ver, uint32_t *max_size)
{
	(void)set;
	*max_ver = 0;
	*max_size = 256;
}
void virgl_renderer_fill_caps(uint32_t set, uint32_t version, void *caps) { (void)set; (void)version; memset(caps, 0, 256); }
int virgl_renderer_context_create_with_flags(uint32_t ctx_id, uint32_t ctx_flags, uint32_t nlen, const char *name)
{
	(void)ctx_id; (void)ctx_flags; (void)nlen; (void)name;
	return 0;
}
void virgl_renderer_context_destroy(uint32_t ctx_id)
{
	(void)ctx_id;
	ctx_destroy_calls++;
	if (unpin_calls != 0)
		ctx_destroy_before_unpin_ok = 0;
}
int virgl_renderer_submit_cmd(void *buffer, int ctx_id, int ndw) { (void)buffer; (void)ctx_id; (void)ndw; return 0; }
int virgl_renderer_resource_create_blob(const struct virgl_renderer_resource_create_blob_args *args) { (void)args; return 0; }

int virgl_renderer_resource_import_blob(const struct virgl_renderer_resource_import_blob_args *args)
{
	import_calls++;
	last_import = *args;
	if (!import_ret && args->fd >= 0)
		close(args->fd); /* virglrenderer takes ownership on success */
	return import_ret;
}

void virgl_renderer_ctx_attach_resource(int ctx_id, int res_handle) { (void)ctx_id; (void)res_handle; attach_calls++; }
void virgl_renderer_ctx_detach_resource(int ctx_id, int res_handle) { (void)ctx_id; (void)res_handle; detach_calls++; }
void virgl_renderer_resource_unref(uint32_t res_handle) { (void)res_handle; unref_calls++; }
int virgl_renderer_resource_map(uint32_t res_handle, void **map, uint64_t *out_size)
{
	(void)res_handle;
	*map = fake_map_va;
	*out_size = fake_map_len;
	return 0;
}
int virgl_renderer_resource_unmap(uint32_t res_handle) { (void)res_handle; unmap_calls++; return 0; }

int virgl_renderer_context_create_fence(uint32_t ctx_id, uint32_t flags, uint32_t ring_idx, uint64_t fence_id)
{
	(void)flags;
	last_fence_ctx = ctx_id;
	last_fence_ring = ring_idx;
	last_fence_id = fence_id;
	return 0;
}

void virgl_renderer_context_poll(uint32_t ctx_id)
{
	poll_calls++;
	if (signal_on_poll > 0 && poll_calls == signal_on_poll && saved_cb && saved_cb->write_context_fence)
		saved_cb->write_context_fence(saved_cb, ctx_id, last_fence_ring, last_fence_id);
}

int xnudrmd_foreign(const struct xnudrm_range *rg, uint32_t nr)
{
	(void)rg; (void)nr;
	return foreign_ret_fd;
}
int xnudrmd_foreign_held(const struct xnudrm_range *rg, uint32_t nr)
{
	(void)rg; (void)nr;
	return foreign_held_ret;
}
int xnudrmd_pin(void *va, size_t len)
{
	(void)va; (void)len;
	pin_calls++;
	return pin_ret;
}
void xnudrmd_unpin(void *va) { (void)va; unpin_calls++; }
int xnudrmd_ranges(void *va, size_t len, struct xnudrm_range *rg, uint32_t *nr)
{
	(void)va;
	rg[0] = (struct xnudrm_range){ .pa = 0x40000000ULL, .len = len };
	*nr = 1;
	return 0;
}

static void reset_state(void)
{
	free(cmdbuf);
	cmdbuf = NULL;
	memset(clients, 0, sizeof(clients));
	memset(res, 0, sizeof(res));
	memset(fences, 0, sizeof(fences));
	fence_serial = 0;
	fake_si_ret = 0;
	fake_si = (struct sysinfo){ .totalram = 8ULL << 30, .mem_unit = 1 };
	fake_clock_ns = 1000000000ULL;
	poll_step_ns = 1000;
	yield_calls = usleep_calls = usleep_10 = usleep_50 = usleep_100 = usleep_other = usleep_seq_n = 0;
	poll_calls = signal_on_poll = 0;
	import_ret = 0;
	memset(&last_import, 0, sizeof(last_import));
	import_calls = attach_calls = detach_calls = unref_calls = unmap_calls = ctx_destroy_calls = 0;
	ctx_destroy_before_unpin_ok = 1;
	pin_ret = pin_calls = unpin_calls = 0;
	foreign_ret_fd = -1;
	foreign_held_ret = 0;
}

static int serve_op(uint32_t op, uint32_t c, uint64_t a0, uint64_t a1, const void *in, uint32_t inlen,
		    struct xnudrm_hdr *rh, uint8_t *out, uint32_t *outlen)
{
	struct xnudrm_hdr h = { .magic = XNUDRM_MAGIC, .op = op, .client = c, .arg0 = a0, .arg1 = a1, .payload_len = inlen };
	*rh = h;
	*outlen = 0;
	vg_serve(&h, in, rh, out, outlen);
	return rh->status;
}

static uint32_t open_venus_client(void)
{
	struct xnudrm_hdr rh;
	uint8_t out[256];
	uint32_t outlen;
	CK(serve_op(XNUDRM_OPEN, 0, XNUDRM_VERSION, 0, NULL, 0, &rh, out, &outlen) == 0, "open");
	uint32_t c = rh.client;
	uint8_t pl[128] = { 0 };
	struct drm_virtgpu_context_init *ci = (void *)pl;
	struct drm_virtgpu_context_set_param *sp = (void *)(pl + 32);
	ci->num_params = 1;
	ci->ctx_set_params = 32;
	sp->param = VIRTGPU_CONTEXT_PARAM_CAPSET_ID;
	sp->value = CAPSET_VENUS;
	CK(serve_op(XNUDRM_IOCTL, c, DRM_COMMAND_BASE + DRM_VIRTGPU_CONTEXT_INIT, 0, pl, sizeof(pl), &rh, out, &outlen) == 0,
	   "context init");
	return c;
}

/* ---- tests ---- */

static void test_low_ram_heap_cap(void)
{
	/* 1. 4 GiB host, env unset -> sets VKR_HEAP_MEMORY_PERCENT=25 before virgl_renderer_init */
	reset_state();
	unsetenv("VKR_HEAP_MEMORY_PERCENT");
	fake_si = (struct sysinfo){ .totalram = 4ULL << 20, .mem_unit = 1024 };
	CK(vg_init() == 0 && seen_heap_env_set && !strcmp(seen_heap_env, "25"), "4 GiB sets 25%%");

	/* 2. Just below 6 GiB (6 GiB - 4096) with mem_unit=4096 -> sets 25 */
	reset_state();
	unsetenv("VKR_HEAP_MEMORY_PERCENT");
	fake_si = (struct sysinfo){ .totalram = ((6ULL << 30) >> 12) - 1, .mem_unit = 4096 };
	CK(vg_init() == 0 && seen_heap_env_set && !strcmp(seen_heap_env, "25"), "6 GiB - 4 KiB sets 25%%");

	/* 3. Exactly 6 GiB with mem_unit=4096 -> does NOT set */
	reset_state();
	unsetenv("VKR_HEAP_MEMORY_PERCENT");
	fake_si = (struct sysinfo){ .totalram = (6ULL << 30) >> 12, .mem_unit = 4096 };
	CK(vg_init() == 0 && !seen_heap_env_set, "exact 6 GiB leaves env unset");

	/* 4. 8 GiB host -> does NOT set */
	reset_state();
	unsetenv("VKR_HEAP_MEMORY_PERCENT");
	fake_si = (struct sysinfo){ .totalram = 8ULL << 30, .mem_unit = 1 };
	CK(vg_init() == 0 && !seen_heap_env_set, "8 GiB leaves env unset");

	/* 5. Low RAM with user override already set -> preserves override */
	reset_state();
	setenv("VKR_HEAP_MEMORY_PERCENT", "50", 1);
	fake_si = (struct sysinfo){ .totalram = 4ULL << 30, .mem_unit = 1 };
	CK(vg_init() == 0 && seen_heap_env_set && !strcmp(seen_heap_env, "50"), "preserves explicit env override");

	/* 6. sysinfo() failure -> leaves env unset */
	reset_state();
	unsetenv("VKR_HEAP_MEMORY_PERCENT");
	fake_si_ret = -1;
	CK(vg_init() == 0 && !seen_heap_env_set, "sysinfo failure leaves env unset");

	unsetenv("VKR_HEAP_MEMORY_PERCENT");
}

static void test_fence_backoff_and_serials(void)
{
	struct xnudrm_hdr rh;
	uint8_t out[256];
	uint32_t outlen;

	reset_state();
	CK(vg_init() == 0, "vg_init");
	uint32_t c = open_venus_client();

	struct drm_virtgpu_execbuffer eb = { .flags = VIRTGPU_EXECBUF_FENCE_FD_OUT, .fence_fd = -1 };
	CK(serve_op(XNUDRM_IOCTL, c, DRM_COMMAND_BASE + DRM_VIRTGPU_EXECBUFFER, 0, &eb, sizeof(eb), &rh, out, &outlen) == 0,
	   "create fence");
	uint32_t fid = (uint32_t)((struct drm_virtgpu_execbuffer *)out)->fence_fd;
	CK(fid == 1 && last_fence_ctx == c, "fence slot 1 for client");

	/* 1. ns == 0: polls once, zero yields, zero usleeps, returns -XNUDRM_ETIME */
	poll_calls = yield_calls = usleep_calls = 0;
	CK(serve_op(XNUDRM_FENCE_WAIT, c, fid, 0, NULL, 0, &rh, out, &outlen) == -XNUDRM_ETIME &&
	   poll_calls == 1 && yield_calls == 0 && usleep_calls == 0, "ns==0 single poll no backoff");

	/* 2. Signals on 5th poll during Tier 1 (yields 4 times, zero usleep) */
	poll_calls = yield_calls = usleep_calls = 0;
	poll_step_ns = 1000; /* 1 us per yield (< 30 us) */
	signal_on_poll = 5;
	CK(serve_op(XNUDRM_FENCE_WAIT, c, fid, 10000000, NULL, 0, &rh, out, &outlen) == 0 &&
	   poll_calls == 5 && yield_calls == 4 && usleep_calls == 0, "tier 1 signals via sched_yield");
	signal_on_poll = 0;

	/* Already-signalled fence returns immediately on first poll */
	poll_calls = yield_calls = usleep_calls = 0;
	CK(serve_op(XNUDRM_FENCE_WAIT, c, fid, 10000000, NULL, 0, &rh, out, &outlen) == 0 &&
	   poll_calls == 1 && yield_calls == 0 && usleep_calls == 0, "signalled fence immediate");
	CK(serve_op(XNUDRM_FENCE_CLOSE, c, fid, 0, NULL, 0, &rh, out, &outlen) == 0, "close fence");

	/* 3. Stale fence serial cannot signal a reused slot */
	uint64_t stale_id;
	CK(serve_op(XNUDRM_IOCTL, c, DRM_COMMAND_BASE + DRM_VIRTGPU_EXECBUFFER, 0, &eb, sizeof(eb), &rh, out, &outlen) == 0,
	   "create fence A");
	fid = (uint32_t)((struct drm_virtgpu_execbuffer *)out)->fence_fd;
	stale_id = last_fence_id;
	CK(serve_op(XNUDRM_FENCE_CLOSE, c, fid, 0, NULL, 0, &rh, out, &outlen) == 0, "close fence A unwaited");
	CK(serve_op(XNUDRM_IOCTL, c, DRM_COMMAND_BASE + DRM_VIRTGPU_EXECBUFFER, 0, &eb, sizeof(eb), &rh, out, &outlen) == 0,
	   "create fence B in reused slot");
	CK((uint32_t)((struct drm_virtgpu_execbuffer *)out)->fence_fd == fid && last_fence_id != stale_id, "new serial");
	saved_cb->write_context_fence(saved_cb, c, 0, stale_id);
	CK(serve_op(XNUDRM_FENCE_WAIT, c, fid, 0, NULL, 0, &rh, out, &outlen) == -XNUDRM_ETIME, "stale serial ignored");

	/* 4. Tier 1 -> Tier 2 transition by poll count (16 yields, then usleep(10) while elapsed < 30 us) */
	poll_calls = yield_calls = usleep_calls = usleep_10 = usleep_50 = usleep_100 = usleep_other = usleep_seq_n = 0;
	poll_step_ns = 1000; /* 16 yields = 16 us < 30 us */
	uint64_t t0 = fake_clock_ns;
	CK(serve_op(XNUDRM_FENCE_WAIT, c, fid, 50000, NULL, 0, &rh, out, &outlen) == -XNUDRM_ETIME, "50 us timeout");
	CK(yield_calls == 16 && usleep_10 == 4 && usleep_50 == 0 && usleep_100 == 0 && usleep_other == 0 &&
	   fake_clock_ns - t0 == 56000ULL, "poll-count cutoff at 16 yields then usleep(10)");

	/* 5. Tier 1 -> Tier 2 transition by elapsed time (>= 30 us before 16 yields) */
	poll_calls = yield_calls = usleep_calls = usleep_10 = usleep_50 = usleep_100 = usleep_other = usleep_seq_n = 0;
	poll_step_ns = 10000; /* 3 yields = 30 us -> 4th iteration hits now-start >= 30000 -> usleep(10) */
	CK(serve_op(XNUDRM_FENCE_WAIT, c, fid, 50000, NULL, 0, &rh, out, &outlen) == -XNUDRM_ETIME, "30 us cutoff");
	CK(yield_calls == 3 && usleep_10 == 2 && usleep_50 == 0 && usleep_100 == 0, "time cutoff at 30 us");

	/* 6. Full progressive progression across all 4 tiers + 50 ms hard cap for UINT64_MAX */
	poll_calls = yield_calls = usleep_calls = usleep_10 = usleep_50 = usleep_100 = usleep_other = usleep_seq_n = 0;
	poll_step_ns = 1000;
	t0 = fake_clock_ns;
	CK(serve_op(XNUDRM_FENCE_WAIT, c, fid, ~0ULL, NULL, 0, &rh, out, &outlen) == -XNUDRM_ETIME, "UINT64_MAX capped");
	uint64_t elapsed = fake_clock_ns - t0;
	CK(yield_calls == 16, "16 yields in tier 1 (got %d)", yield_calls);
	CK(usleep_10 == 19, "19x usleep(10) in [16 us, 206 us) (got %d)", usleep_10);
	CK(usleep_50 == 36, "36x usleep(50) in [206 us, 2006 us) (got %d)", usleep_50);
	CK(usleep_100 == 480, "480x usleep(100) in [2006 us, 50006 us) (got %d)", usleep_100);
	CK(usleep_other == 0 && elapsed >= 50000000ULL && elapsed <= 50100000ULL,
	   "50 ms cap enforced without overflow (elapsed %llu ns)", (unsigned long long)elapsed);

	CK(serve_op(XNUDRM_CLOSE, c, 0, 0, NULL, 0, &rh, out, &outlen) == 0, "close client");
}

static void test_guest_blob_dmabuf_and_map_pin(void)
{
	struct xnudrm_hdr rh;
	uint8_t out[256];
	uint32_t outlen;

	reset_state();
	CK(vg_init() == 0, "vg_init");
	uint32_t c = open_venus_client();

	/* 1. XNUDRM_GUEST_BLOB imports as VIRGL_RENDERER_BLOB_FD_TYPE_DMABUF */
	int pfd[2];
	CK(pipe(pfd) == 0, "pipe");
	close(pfd[1]);
	foreign_ret_fd = pfd[0];
	struct xnudrm_range rgs[2] = { { 0x40000000ULL, 4096 }, { 0x40010000ULL, 8192 } };
	CK(serve_op(XNUDRM_GUEST_BLOB, c, 0, 0, rgs, sizeof(rgs), &rh, out, &outlen) == 0, "guest blob ok");
	uint32_t gid = (uint32_t)rh.arg0;
	CK(gid == 1 && import_calls == 1 &&
	   last_import.res_handle == gid &&
	   last_import.blob_mem == VIRGL_RENDERER_BLOB_MEM_GUEST_VRAM &&
	   last_import.fd_type == VIRGL_RENDERER_BLOB_FD_TYPE_DMABUF &&
	   last_import.size == 12288 && attach_calls == 1,
	   "guest blob uses DMABUF fd_type and summed size");

	/* Guest blob cannot be mapped back via XNUDRM_MAP */
	CK(serve_op(XNUDRM_MAP, c, gid, 4096, NULL, 0, &rh, out, &outlen) == -EPERM, "guest blob map returns -EPERM");

	/* 2. Failed import_blob closes fd and does not consume resource slot */
	CK(pipe(pfd) == 0, "pipe 2");
	close(pfd[1]);
	foreign_ret_fd = pfd[0];
	import_ret = -EINVAL;
	CK(serve_op(XNUDRM_GUEST_BLOB, c, 0, 0, rgs, sizeof(rgs), &rh, out, &outlen) == -EINVAL, "import error propagated");
	CK(fcntl(pfd[0], F_GETFD) == -1 && errno == EBADF, "failed import closes dmabuf fd");
	CK(res[2].client == 0, "failed import leaves slot free");
	import_ret = 0;

	/* 3. XNUDRM_GUEST_BLOB_HELD validation and forwarding */
	CK(serve_op(XNUDRM_GUEST_BLOB_HELD, c, 0, 0, rgs, 3, &rh, out, &outlen) == -EINVAL, "bad payload size");
	foreign_held_ret = 1;
	CK(serve_op(XNUDRM_GUEST_BLOB_HELD, c, 0, 0, rgs, sizeof(rgs), &rh, out, &outlen) == 0 && rh.arg0 == 1, "held==1");

	/* 4. Host3D blob map/pin matrix: pin=0 (dmabuf/shm pinned), pin=-EOPNOTSUPP (non-dmabuf dev), pin=-ENOMEM */
	struct drm_virtgpu_resource_create_blob cb = {
		.blob_mem = VIRTGPU_BLOB_MEM_HOST3D, .blob_flags = VIRTGPU_BLOB_FLAG_USE_MAPPABLE, .size = 8192,
	};
	CK(serve_op(XNUDRM_IOCTL, c, DRM_COMMAND_BASE + DRM_VIRTGPU_RESOURCE_CREATE_BLOB, 0, &cb, sizeof(cb), &rh, out, &outlen) == 0,
	   "create host3d blob 1");
	uint32_t h1 = ((struct drm_virtgpu_resource_create_blob *)out)->bo_handle;

	/* pin fails with -ENOMEM -> unmaps immediately, resource stays unmapped */
	pin_ret = -ENOMEM;
	CK(serve_op(XNUDRM_MAP, c, h1, 8192, NULL, 0, &rh, out, &outlen) == -ENOMEM && unmap_calls == 1 && res[h1].va == NULL,
	   "pin error unmaps resource");

	/* pin returns -EOPNOTSUPP -> mapped with pinned=0, GEM_CLOSE does not unpin */
	pin_ret = -EOPNOTSUPP;
	CK(serve_op(XNUDRM_MAP, c, h1, 8192, NULL, 0, &rh, out, &outlen) == 0 && res[h1].pinned == 0,
	   "EOPNOTSUPP maps without pin");
	struct drm_gem_close gc = { .handle = h1 };
	CK(serve_op(XNUDRM_IOCTL, c, 0x09, 0, &gc, sizeof(gc), &rh, out, &outlen) == 0 && unpin_calls == 0 && unmap_calls == 2,
	   "GEM_CLOSE skips unpin when !pinned");

	/* pin returns 0 -> mapped with pinned=1; drop_client destroys context BEFORE unpinning */
	CK(serve_op(XNUDRM_IOCTL, c, DRM_COMMAND_BASE + DRM_VIRTGPU_RESOURCE_CREATE_BLOB, 0, &cb, sizeof(cb), &rh, out, &outlen) == 0,
	   "create host3d blob 2");
	uint32_t h2 = ((struct drm_virtgpu_resource_create_blob *)out)->bo_handle;
	pin_ret = 0;
	CK(serve_op(XNUDRM_MAP, c, h2, 8192, NULL, 0, &rh, out, &outlen) == 0 && res[h2].pinned == 1, "pinned map ok");

	CK(serve_op(XNUDRM_CLOSE, c, 0, 0, NULL, 0, &rh, out, &outlen) == 0 &&
	   ctx_destroy_calls == 1 && unpin_calls == 1 && ctx_destroy_before_unpin_ok,
	   "drop_client destroys context before unpinning resources");
}

int main(void)
{
	test_low_ram_heap_cap();
	test_fence_backoff_and_serials();
	test_guest_blob_dmabuf_and_map_pin();
	free(cmdbuf);
	printf("xnudrmd virgl unit: %s\n", bad ? "FAILED" : "pass");
	return bad;
}
