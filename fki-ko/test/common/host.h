/* SPDX-License-Identifier: GPL-2.0-only */
/* Minimal Linux stand-ins for testing fki_common.c's world-MM hooks, hardirq yield, net recv, and file helpers. */
#pragma once
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

typedef uint64_t u64;
typedef int64_t s64;
typedef long long host_loff_t;
#define loff_t host_loff_t
typedef int64_t ktime_t;
typedef int netdev_tx_t;

#define __init
#define __exit
#define EXPORT_SYMBOL(x)
#define module_param_array(a, t, n, m)
#define module_init(fn) static void *const _unused_init_##fn __attribute__((unused)) = (void *)(fn)
#define module_exit(fn) static void *const _unused_exit_##fn __attribute__((unused)) = (void *)(fn)
#define MODULE_LICENSE(x)
#define MODULE_DESCRIPTION(x)

#define NR_CPUS 8
#define GFP_KERNEL 0
#define TASK_RUNNING 0
#define TASK_INTERRUPTIBLE 1
#define TASK_IDLE 2
#define HRTIMER_MODE_REL 1
#define NETDEV_TX_OK 0
#define ETH_HLEN 14
#define ETH_DATA_LEN 1500
#define ETH_FRAME_LEN 1514
#define NET_IP_ALIGN 2
#define IFNAMSIZ 16
#define FMODE_WRITE 0x2U
#ifndef O_LARGEFILE
#define O_LARGEFILE 0
#endif

#define min(a, b) ({ __typeof__(a) a_ = (a); __typeof__(b) b_ = (b); a_ < b_ ? a_ : b_; })
#define READ_ONCE(x) (*(const volatile __typeof__(x) *)&(x))
#define WRITE_ONCE(x, v) do { *(volatile __typeof__(x) *)&(x) = (v); } while (0)
#define smp_load_acquire(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define smp_store_release(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#define barrier() __asm__ volatile("" ::: "memory")
#define smp_mb() __atomic_thread_fence(__ATOMIC_SEQ_CST)
void host_isb(void);
#define isb() host_isb()
#define pr_info(fmt, ...) do { if (0) printf(fmt, ##__VA_ARGS__); } while (0)
#define pr_alert(fmt, ...) do { if (0) printf(fmt, ##__VA_ARGS__); } while (0)
#define pr_warn(fmt, ...) do { if (0) printf(fmt, ##__VA_ARGS__); } while (0)
#define pr_err(fmt, ...) do { if (0) printf(fmt, ##__VA_ARGS__); } while (0)

#define MAX_ERRNO 4095
static inline bool IS_ERR(const void *p) { return (uintptr_t)p >= (uintptr_t)-MAX_ERRNO; }

typedef struct { int v; } atomic_t;
static inline int atomic_read(const atomic_t *a) { return a->v; }
static inline void atomic_or(int bits, atomic_t *a) { a->v |= bits; }
static inline int atomic_xchg(atomic_t *a, int v) { int o = a->v; a->v = v; return o; }
static inline void atomic_set_release(atomic_t *a, int v) { a->v = v; }
static inline int atomic_cmpxchg_acquire(atomic_t *a, int o, int n) { int c = a->v; if (c == o) a->v = n; return c; }

#define DEFINE_PER_CPU(type, name) type name[NR_CPUS]
#define per_cpu_ptr(var, cpu) (&(*(var))[(cpu)])
#define for_each_possible_cpu(cpu) for ((cpu) = 0; (cpu) < NR_CPUS; (cpu)++)

extern int nr_cpu_ids;
struct task_struct { int id; };
extern struct task_struct *host_current;
#define current host_current

static inline int smp_processor_id(void) { return 0; }
static inline int cpu_online(int cpu) { return cpu >= 0 && cpu < nr_cpu_ids; }
static inline int num_online_cpus(void) { return nr_cpu_ids; }
static inline int cpumask_of(int cpu) { return cpu; }
static inline int set_cpus_allowed_ptr(struct task_struct *t, int mask) { (void)t; (void)mask; return 0; }
static inline struct task_struct *kthread_create(int (*fn)(void *), void *arg, const char *fmt, ...) { (void)fn; (void)arg; (void)fmt; return current; }
static inline void kthread_bind(struct task_struct *t, int cpu) { (void)t; (void)cpu; }
static inline void get_task_struct(struct task_struct *t) { (void)t; }
static inline void put_task_struct(struct task_struct *t) { (void)t; }
static inline int wake_up_process(struct task_struct *t) { (void)t; return 1; }
static inline int kthread_stop(struct task_struct *t) { (void)t; return 0; }
static inline int kthread_should_stop(void) { return 0; }
static inline int fatal_signal_pending(struct task_struct *t) { (void)t; return 0; }
static inline void set_current_state(int s) { (void)s; }
static inline void __set_current_state(int s) { (void)s; }
static inline void schedule(void) {}
static inline unsigned long msecs_to_jiffies(unsigned int ms) { return ms; }
static inline unsigned long schedule_timeout_idle(unsigned long t) { (void)t; return 0; }

struct firmware { const void *data; size_t size; };
static inline int request_firmware(const struct firmware **fw, const char *name, void *dev) { (void)fw; (void)name; (void)dev; return -ENOENT; }
static inline void release_firmware(const struct firmware *fw) { (void)fw; }
static inline void get_random_bytes(void *buf, size_t len) { memset(buf, 0, len); }
static inline int wait_for_random_bytes(void) { return 0; }

struct timespec64 { int64_t tv_sec; long tv_nsec; };
static inline void ktime_get_real_ts64(struct timespec64 *ts) { ts->tv_sec = 0; ts->tv_nsec = 0; }
static inline ktime_t ns_to_ktime(u64 ns) { return (ktime_t)ns; }
static inline u64 div64_u64(u64 a, u64 b) { return a / b; }

typedef struct { void (*func)(void *); void *info; } call_single_data_t;
static inline void INIT_CSD(call_single_data_t *csd, void (*func)(void *), void *info) { csd->func = func; csd->info = info; }
static inline int smp_call_function_single_async(int cpu, call_single_data_t *csd) { (void)cpu; (void)csd; return 0; }

/* Instrumented IRQ / BH / preempt / scheduler hooks */
void local_irq_enable(void);
void local_irq_disable(void);
void local_bh_disable(void);
void local_bh_enable(void);
void _local_bh_enable(void);
void preempt_enable(void);
void preempt_disable(void);
int need_resched(void);
unsigned int local_softirq_pending(void);
void cond_resched(void);
int schedule_hrtimeout_range(ktime_t *expires, u64 delta, int mode);

/* Network stubs */
struct sk_buff {
	struct sk_buff *next;
	unsigned int len;
	uint8_t data[2048];
	int protocol;
	int consumed;
};
struct sk_buff_head { struct sk_buff *head, *tail; unsigned int qlen; };
struct net_device_stats { unsigned long tx_dropped, tx_packets, tx_bytes, rx_dropped, rx_packets, rx_bytes; };
struct net_device;
struct net_device_ops {
	int (*ndo_open)(struct net_device *);
	int (*ndo_stop)(struct net_device *);
	netdev_tx_t (*ndo_start_xmit)(struct sk_buff *, struct net_device *);
	int (*ndo_set_mac_address)(struct net_device *, void *);
	int (*ndo_validate_addr)(struct net_device *);
};
struct net_device {
	char name[IFNAMSIZ];
	const struct net_device_ops *netdev_ops;
	struct net_device_stats stats;
	unsigned int min_mtu, max_mtu;
};

static inline void skb_queue_head_init(struct sk_buff_head *q) { q->head = q->tail = NULL; q->qlen = 0; }
static inline unsigned int skb_queue_len(const struct sk_buff_head *q) { return q->qlen; }
bool skb_queue_empty(const struct sk_buff_head *q);
void skb_queue_tail(struct sk_buff_head *q, struct sk_buff *skb);
struct sk_buff *skb_dequeue(struct sk_buff_head *q);
int skb_copy_bits(const struct sk_buff *skb, int offset, void *to, int len);
void dev_consume_skb_any(struct sk_buff *skb);
static inline void dev_kfree_skb_any(struct sk_buff *skb) { free(skb); }
static inline struct sk_buff *netdev_alloc_skb(struct net_device *d, unsigned int len) { (void)d; (void)len; return calloc(1, sizeof(struct sk_buff)); }
static inline void skb_reserve(struct sk_buff *skb, int len) { (void)skb; (void)len; }
static inline void skb_put_data(struct sk_buff *skb, const void *data, unsigned int len) { memcpy(skb->data, data, len); skb->len = len; }
static inline int eth_type_trans(struct sk_buff *skb, struct net_device *d) { (void)skb; (void)d; return 0; }
static inline int netif_rx(struct sk_buff *skb) { free(skb); return 0; }
static inline void netif_start_queue(struct net_device *d) { (void)d; }
static inline void netif_stop_queue(struct net_device *d) { (void)d; }
static inline int eth_mac_addr(struct net_device *d, void *p) { (void)d; (void)p; return 0; }
static inline int eth_validate_addr(struct net_device *d) { (void)d; return 0; }
static inline struct net_device *alloc_etherdev(int sz) { (void)sz; return calloc(1, sizeof(struct net_device)); }
static inline void free_netdev(struct net_device *d) { free(d); }
static inline int register_netdev(struct net_device *d) { (void)d; return 0; }
static inline void unregister_netdev(struct net_device *d) { (void)d; }
static inline void skb_queue_purge(struct sk_buff_head *q) { struct sk_buff *s; while ((s = skb_dequeue(q))) free(s); }
static inline void eth_hw_addr_random(struct net_device *d) { (void)d; }
static inline void strscpy(char *dst, const char *src, size_t n) { strncpy(dst, src, n - 1); dst[n - 1] = 0; }

/* File backing store stubs */
struct inode { loff_t i_size; };
struct address_space { struct inode *host; };
struct file { struct address_space *f_mapping; unsigned int f_mode; };

static inline loff_t i_size_read(const struct inode *i) { return i->i_size; }
static inline struct file *filp_open(const char *p, int f, int m) { (void)p; (void)f; (void)m; return (struct file *)(intptr_t)-ENOENT; }
static inline int filp_close(struct file *f, void *id) { (void)f; (void)id; return 0; }
ssize_t kernel_read(struct file *f, void *buf, size_t count, loff_t *pos);
ssize_t kernel_write(struct file *f, const void *buf, size_t count, loff_t *pos);
int vfs_fsync(struct file *f, int datasync);

static inline void *kvmalloc(size_t n, int gfp) { (void)gfp; return malloc(n); }
static inline void kvfree(const void *p) { free((void *)p); }
