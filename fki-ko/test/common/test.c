// SPDX-License-Identifier: GPL-2.0-only
/*
 * Deterministic host-side unit tests for fki_common.c: lazy world-MM hooks, hardirq yield fast path,
 * fki_idle_until deadline routing, lockless fki_net_recv, and file helpers (ASan + UBSan).
 */
#include "host.h"
#include "fki_common.c"

static int bad;
#define CK(ok, ...) do { if (!(ok)) { printf("FAIL:%d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); bad = 1; } } while (0)

int nr_cpu_ids = 4;
static struct task_struct fake_task = { .id = 1 };
struct task_struct *host_current = &fake_task;

/* Event trace for verifying exact call ordering and IRQ/BH/preempt invariants */
enum ev_kind {
	EV_TO_LINUX = 1,
	EV_TO_XNU,
	EV_ARCH_RUNS,
	EV_IRQ_ON,
	EV_ISB,
	EV_IRQ_OFF,
	EV_BH_DIS,
	EV_BH_EN,
	EV_BH_EN_RAW,
	EV_PREEMPT_ON,
	EV_PREEMPT_OFF,
	EV_COND_RESCHED,
	EV_FPSIMD_FORGET,
	EV_HRTIMEOUT,
};

static enum ev_kind trace[128];
static int ntrace;
static int irq_enabled, bh_disabled, preempt_disabled;
static int cur_need_resched, cur_softirq_pending;
static int pulse_raise_resched, pulse_raise_softirq;
static int hook_clear_inside_resched, hook_swap_inside_resched, alt_to_linux_calls, alt_to_xnu_calls;
static int mm_in_linux, fpsimd_forgets, arch_runs_calls;
static fki_u64 fake_counter = 1000, fake_freq = 1000000;

static void rec(enum ev_kind e)
{
	if (ntrace < (int)(sizeof(trace) / sizeof(trace[0])))
		trace[ntrace++] = e;
}

static void hook_to_linux(void)
{
	CK(!irq_enabled && preempt_disabled > 0, "to_linux called with irqs off & preempt disabled");
	CK(!mm_in_linux, "to_linux not nested");
	mm_in_linux = 1;
	rec(EV_TO_LINUX);
}

static void hook_to_xnu(void)
{
	CK(!irq_enabled && preempt_disabled > 0, "to_xnu called with irqs off & preempt disabled");
	CK(mm_in_linux, "to_xnu balances to_linux");
	mm_in_linux = 0;
	rec(EV_TO_XNU);
}

static void alt_to_linux(void) { alt_to_linux_calls++; mm_in_linux = 1; }
static void alt_to_xnu(void) { alt_to_xnu_calls++; mm_in_linux = 0; }

void host_isb(void) { rec(EV_ISB); }
void fki_arch_linux_runs(void (*fn)(void *), void *arg)
{
	arch_runs_calls++;
	rec(EV_ARCH_RUNS);
	fn(arg);
}

void fki_fpsimd_forget(void)
{
	CK(irq_enabled, "fki_fpsimd_forget runs with irqs enabled");
	fpsimd_forgets++;
	rec(EV_FPSIMD_FORGET);
}

void local_irq_enable(void)
{
	irq_enabled = 1;
	rec(EV_IRQ_ON);
	/* Simulate a hardirq arriving during the IRQ-enabled window */
	if (pulse_raise_resched) {
		cur_need_resched = 1;
		pulse_raise_resched = 0;
	}
	if (pulse_raise_softirq) {
		cur_softirq_pending = 1;
		pulse_raise_softirq = 0;
	}
}

void local_irq_disable(void)
{
	irq_enabled = 0;
	rec(EV_IRQ_OFF);
}

void local_bh_disable(void)
{
	bh_disabled++;
	rec(EV_BH_DIS);
}

void local_bh_enable(void)
{
	CK(irq_enabled, "local_bh_enable MUST NOT run with irqs disabled");
	CK(bh_disabled > 0, "local_bh_enable underflow");
	bh_disabled--;
	if (bh_disabled == 0 && cur_softirq_pending) {
		CK(mm_in_linux || !smp_load_acquire(&fki_world_mm), "softirq flush runs in Linux MM");
		cur_softirq_pending = 0;
	}
	rec(EV_BH_EN);
}

void _local_bh_enable(void)
{
	CK(bh_disabled > 0, "_local_bh_enable underflow");
	bh_disabled--;
	/* Does NOT flush softirqs; safe with irqs disabled */
	rec(EV_BH_EN_RAW);
}

void preempt_enable(void)
{
	CK(preempt_disabled > 0, "preempt_enable underflow");
	preempt_disabled--;
	rec(EV_PREEMPT_ON);
}

void preempt_disable(void)
{
	preempt_disabled++;
	rec(EV_PREEMPT_OFF);
}

int need_resched(void) { return cur_need_resched; }
unsigned int local_softirq_pending(void) { return (unsigned int)cur_softirq_pending; }

void cond_resched(void)
{
	CK(irq_enabled && preempt_disabled == 0 && bh_disabled == 0, "cond_resched context");
	cur_need_resched = 0;
	if (hook_clear_inside_resched)
		fki_set_world_mm_hooks(NULL, NULL);
	if (hook_swap_inside_resched)
		fki_set_world_mm_hooks(alt_to_linux, alt_to_xnu);
	rec(EV_COND_RESCHED);
}

int schedule_hrtimeout_range(ktime_t *expires, u64 delta, int mode)
{
	(void)expires; (void)delta; (void)mode;
	CK(irq_enabled && preempt_disabled == 0, "hrtimeout context");
	rec(EV_HRTIMEOUT);
	return 0;
}

/* Arch/subsys stubs required to link fki_common.c */
fki_u64 fki_counter(void) { return fake_counter; }
fki_u64 fki_counter_frequency(void) { return fake_freq; }
int fki_arch_init(void) { return 0; }
void fki_arch_exit(void) {}
int fki_chan_init(void) { return 0; }
void fki_chan_exit(void) {}
int fki_shm_init(void) { return 0; }
void fki_shm_exit(void) {}
int fki_hostcall_init(void) { return 0; }
void fki_hostcall_exit(void) {}

/* Network queue helpers */
static int net_race_drop_on_dequeue, skb_consumed_count;

bool skb_queue_empty(const struct sk_buff_head *q) { return q->head == NULL; }

void skb_queue_tail(struct sk_buff_head *q, struct sk_buff *skb)
{
	skb->next = NULL;
	if (q->tail)
		q->tail->next = skb;
	else
		q->head = skb;
	q->tail = skb;
	q->qlen++;
}

struct sk_buff *skb_dequeue(struct sk_buff_head *q)
{
	if (net_race_drop_on_dequeue) {
		net_race_drop_on_dequeue = 0;
		struct sk_buff *drop = q->head;
		if (drop) {
			q->head = drop->next;
			if (!q->head) q->tail = NULL;
			q->qlen--;
			free(drop);
		}
		return NULL;
	}
	struct sk_buff *s = q->head;
	if (!s)
		return NULL;
	q->head = s->next;
	if (!q->head)
		q->tail = NULL;
	q->qlen--;
	return s;
}

int skb_copy_bits(const struct sk_buff *skb, int offset, void *to, int len)
{
	if (offset < 0 || len < 0 || (unsigned int)(offset + len) > skb->len)
		return -EFAULT;
	memcpy(to, skb->data + offset, (size_t)len);
	return 0;
}

void dev_consume_skb_any(struct sk_buff *skb)
{
	CK(!irq_enabled, "fki_net_recv consumes skb with irqs disabled");
	skb_consumed_count++;
	free(skb);
}

/* File I/O stubs */
static uint8_t fake_file_data[256];
static size_t fake_file_len;
static size_t fake_read_chunk = 256;
static int fake_read_err_after = -1;
static int fake_read_calls;
static int fake_fsync_ret;

ssize_t kernel_read(struct file *f, void *buf, size_t count, loff_t *pos)
{
	(void)f;
	fake_read_calls++;
	if (fake_read_err_after >= 0 && fake_read_calls > fake_read_err_after)
		return -EIO;
	if (*pos < 0 || (size_t)*pos >= fake_file_len)
		return 0;
	size_t avail = fake_file_len - (size_t)*pos;
	size_t n = count < avail ? count : avail;
	if (n > fake_read_chunk)
		n = fake_read_chunk;
	memcpy(buf, fake_file_data + *pos, n);
	*pos += (loff_t)n;
	return (ssize_t)n;
}

ssize_t kernel_write(struct file *f, const void *buf, size_t count, loff_t *pos)
{
	(void)f; (void)buf; (void)pos;
	return (ssize_t)count;
}

int vfs_fsync(struct file *f, int datasync)
{
	(void)f; (void)datasync;
	return fake_fsync_ret;
}

static void reset(void)
{
	ntrace = 0;
	irq_enabled = 0;
	bh_disabled = 0;
	preempt_disabled = 1; /* inside fki_enter(): IRQs off, preemption disabled */
	cur_need_resched = cur_softirq_pending = 0;
	pulse_raise_resched = pulse_raise_softirq = 0;
	hook_clear_inside_resched = hook_swap_inside_resched = 0;
	alt_to_linux_calls = alt_to_xnu_calls = 0;
	mm_in_linux = 0;
	fpsimd_forgets = 0;
	arch_runs_calls = 0;
	fake_counter = 1000;
	skb_queue_purge(&fki_net_rxq);
	net_race_drop_on_dequeue = 0;
	skb_consumed_count = 0;
	fki_set_world_mm_hooks(hook_to_linux, hook_to_xnu);
}

static int has_ev(enum ev_kind e)
{
	for (int i = 0; i < ntrace; i++)
		if (trace[i] == e)
			return 1;
	return 0;
}

/* ---- tests ---- */

static void test_yield_fast_path(void)
{
	reset();
	fki_yield();
	CK(arch_runs_calls == 1, "fast path calls fki_arch_linux_runs once");
	CK(!has_ev(EV_TO_LINUX) && !has_ev(EV_TO_XNU), "fast path skips world-MM switch");
	CK(fpsimd_forgets == 0 && !has_ev(EV_COND_RESCHED), "fast path skips fpsimd_forget and cond_resched");
	CK(!has_ev(EV_BH_EN) && has_ev(EV_BH_EN_RAW), "fast path uses _local_bh_enable");
	CK(ntrace == 6 && trace[0] == EV_ARCH_RUNS && trace[1] == EV_BH_DIS &&
	   trace[2] == EV_IRQ_ON && trace[3] == EV_ISB && trace[4] == EV_IRQ_OFF && trace[5] == EV_BH_EN_RAW,
	   "exact fast-path sequence with isb() between irq enable/disable");
	CK(!irq_enabled && bh_disabled == 0 && preempt_disabled == 1 && !mm_in_linux, "state preserved");
}

static void test_yield_escalate_resched(void)
{
	reset();
	pulse_raise_resched = 1;
	fki_yield();
	CK(arch_runs_calls == 2, "resched escalates to fki_linux_runs");
	CK(has_ev(EV_TO_LINUX) && has_ev(EV_TO_XNU), "slow path brackets world-MM hooks");
	CK(has_ev(EV_BH_EN) && has_ev(EV_COND_RESCHED) && fpsimd_forgets == 1, "slow path flushes BH, rescheds, forgets FP");
	CK(!cur_need_resched && !irq_enabled && bh_disabled == 0 && preempt_disabled == 1 && !mm_in_linux,
	   "post-slow-path invariants");
}

static void test_yield_escalate_softirq(void)
{
	reset();
	pulse_raise_softirq = 1;
	fki_yield();
	CK(arch_runs_calls == 2 && has_ev(EV_TO_LINUX) && has_ev(EV_TO_XNU) && has_ev(EV_BH_EN),
	   "deferred softirq triggers full yield and flushes inside Linux MM");
	CK(!cur_softirq_pending && fpsimd_forgets == 1 && !mm_in_linux, "softirq drained and MM restored");
}

static void test_world_mm_snapshot_and_null_hooks(void)
{
	/* Clearing hooks mid-call must still run snapshotted to_xnu to balance to_linux */
	reset();
	cur_need_resched = 1;
	hook_clear_inside_resched = 1;
	fki_yield();
	CK(has_ev(EV_TO_LINUX) && has_ev(EV_TO_XNU) && !mm_in_linux, "snapshotted to_xnu balances to_linux");

	/* Swapping hooks mid-call finishes with original to_xnu and uses new pair on next call */
	reset();
	cur_need_resched = 1;
	hook_swap_inside_resched = 1;
	fki_yield();
	CK(has_ev(EV_TO_LINUX) && has_ev(EV_TO_XNU) && alt_to_linux_calls == 0 && alt_to_xnu_calls == 0 && !mm_in_linux,
	   "swapped hooks keep matched pair during in-flight call");
	hook_swap_inside_resched = 0;
	cur_need_resched = 1;
	fki_yield();
	CK(alt_to_linux_calls == 1 && alt_to_xnu_calls == 1 && !mm_in_linux, "new hook pair active on next call");

	/* Asymmetric hooks safely disable world-MM switching instead of running half a pair */
	reset();
	fki_set_world_mm_hooks(hook_to_linux, NULL);
	cur_need_resched = 1;
	fki_yield();
	CK(!has_ev(EV_TO_LINUX) && !has_ev(EV_TO_XNU) && !mm_in_linux, "asymmetric (fn, NULL) ignored");
	fki_set_world_mm_hooks(NULL, hook_to_xnu);
	cur_need_resched = 1;
	fki_yield();
	CK(!has_ev(EV_TO_LINUX) && !has_ev(EV_TO_XNU) && !mm_in_linux, "asymmetric (NULL, fn) ignored");

	/* NULL hooks work cleanly */
	reset();
	fki_set_world_mm_hooks(NULL, NULL);
	cur_need_resched = 1;
	fki_yield();
	CK(!has_ev(EV_TO_LINUX) && !has_ev(EV_TO_XNU) && has_ev(EV_COND_RESCHED), "null hooks safe");
}

static void test_idle_until_routing(void)
{
	/* Deadline already passed -> routes through fki_yield() fast path */
	reset();
	fki_idle_until(500, 1000000, NULL);
	CK(arch_runs_calls == 1 && !has_ev(EV_TO_LINUX) && !has_ev(EV_HRTIMEOUT),
	   "past deadline uses yield fast path");

	/* Past deadline with pending softirq -> escalates via fki_yield() */
	reset();
	pulse_raise_softirq = 1;
	fki_idle_until(1000, 1000000, NULL);
	CK(arch_runs_calls == 2 && has_ev(EV_TO_LINUX) && has_ev(EV_TO_XNU) && !cur_softirq_pending,
	   "equal deadline escalates on pending softirq");

	/* Future deadline -> full fki_linux_runs(fki_idle_body) */
	reset();
	fki_idle_until(2000, 1000000, NULL);
	CK(arch_runs_calls == 1 && has_ev(EV_TO_LINUX) && has_ev(EV_TO_XNU) && has_ev(EV_HRTIMEOUT) && fpsimd_forgets == 1,
	   "future deadline enters full idle");
}

static void test_net_recv_lockless_and_no_mm_switch(void)
{
	uint8_t buf[64];

	/* Empty queue returns 0 without even calling fki_arch_linux_runs */
	reset();
	CK(fki_net_recv(buf, sizeof(buf)) == 0 && arch_runs_calls == 0 && !has_ev(EV_TO_LINUX),
	   "empty rxq returns 0 locklessly");

	/* Non-empty queue runs fki_arch_linux_runs directly without world-MM switch or fpsimd_forget */
	reset();
	struct sk_buff *skb = calloc(1, sizeof(*skb));
	skb->len = 16;
	memset(skb->data, 0xab, 16);
	skb_queue_tail(&fki_net_rxq, skb);
	memset(buf, 0, sizeof(buf));
	CK(fki_net_recv(buf, sizeof(buf)) == 16 && buf[0] == 0xab && buf[15] == 0xab, "receives frame");
	CK(arch_runs_calls == 1 && !has_ev(EV_TO_LINUX) && !has_ev(EV_TO_XNU) && fpsimd_forgets == 0 &&
	   skb_consumed_count == 1, "skips world-MM and fpsimd_forget");

	/* Too small buffer -> -EMSGSIZE and consumes skb */
	reset();
	skb = calloc(1, sizeof(*skb));
	skb->len = 32;
	skb_queue_tail(&fki_net_rxq, skb);
	CK(fki_net_recv(buf, 16) == -EMSGSIZE && skb_consumed_count == 1, "short buffer returns -EMSGSIZE");

	/* Race: queue non-empty on empty check, emptied before skb_dequeue -> returns 0 */
	reset();
	skb = calloc(1, sizeof(*skb));
	skb->len = 16;
	skb_queue_tail(&fki_net_rxq, skb);
	net_race_drop_on_dequeue = 1;
	CK(fki_net_recv(buf, sizeof(buf)) == 0 && arch_runs_calls == 1, "dequeue race returns 0");
}

static void test_file_helpers(void)
{
	struct inode ino = { .i_size = 12345 };
	struct address_space map = { .host = &ino };
	struct file f = { .f_mapping = &map, .f_mode = FMODE_WRITE };
	uint8_t out[64];

	CK(fki_file_size(NULL) == 0 && fki_file_size(&f) == 12345, "fki_file_size");
	CK(fki_file_pread(NULL, out, 16, 0) == -EBADF, "pread null");
	CK(fki_file_fsync(NULL) == -EBADF, "fsync null");
	fake_fsync_ret = -EIO;
	CK(fki_file_fsync(&f) == -EIO, "fsync error propagated");
	fake_fsync_ret = 0;
	CK(fki_file_fsync(&f) == 0, "fsync ok");

	/* Short reads loop to completion */
	for (size_t i = 0; i < 40; i++)
		fake_file_data[i] = (uint8_t)(i + 1);
	fake_file_len = 40;
	fake_read_chunk = 7;
	fake_read_err_after = -1;
	fake_read_calls = 0;
	memset(out, 0, sizeof(out));
	CK(fki_file_pread(&f, out, 30, 5) == 30 && out[0] == 6 && out[29] == 35 && fake_read_calls == 5,
	   "pread loops across short reads");

	/* EOF mid-read returns bytes read */
	fake_read_calls = 0;
	CK(fki_file_pread(&f, out, 64, 30) == 10 && out[0] == 31 && out[9] == 40, "pread stops at EOF");

	/* Error after partial read returns partial count; immediate error returns -EIO */
	fake_read_calls = 0;
	fake_read_err_after = 2;
	CK(fki_file_pread(&f, out, 30, 0) == 14, "pread returns partial count before error");
	fake_read_calls = 0;
	fake_read_err_after = 0;
	CK(fki_file_pread(&f, out, 30, 0) == -EIO, "pread returns immediate error");
}

int main(void)
{
	test_yield_fast_path();
	test_yield_escalate_resched();
	test_yield_escalate_softirq();
	test_world_mm_snapshot_and_null_hooks();
	test_idle_until_routing();
	test_net_recv_lockless_and_no_mm_switch();
	test_file_helpers();
	printf("fki common: %s\n", bad ? "FAILED" : "pass");
	return bad;
}
