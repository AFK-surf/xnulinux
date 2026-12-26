/* SPDX-License-Identifier: GPL-2.0-only */
/* Minimal Linux stand-ins for testing fki_hostcall.c's dma-buf export/pinning/unpinning in user space. */
#pragma once
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/types.h>

typedef unsigned long long __u64;
typedef unsigned long long u64;
typedef long long host_loff_t;
#define loff_t host_loff_t
#define __user
#define EXPORT_SYMBOL(x)
#define MODULE_IMPORT_NS(ns)
#define THIS_MODULE ((void *)0x1)

#define KERNEL_VERSION(a, b, c) (((a) << 16) + ((b) << 8) + (c))
#define LINUX_VERSION_CODE KERNEL_VERSION(6, 14, 0)

#define HZ 250
#define PAGE_SHIFT 12
#define PAGE_SIZE (1UL << PAGE_SHIFT)
#define GFP_KERNEL 0
#define DMA_BIT_MASK(n) (((n) == 64) ? ~0ULL : ((1ULL << (n)) - 1))
#define DMA_BUF_MAGIC 0x444d4142U
#define MISC_DYNAMIC_MINOR 255

#define VM_SHARED     0x00000008UL
#define VM_IO         0x00004000UL
#define VM_PFNMAP     0x00000400UL
#define VM_MIXEDMAP   0x10000000UL
#define VM_DONTEXPAND 0x00040000UL
#define VM_DONTDUMP   0x04000000UL

#define FOLL_WRITE    0x01U
#define FOLL_LONGTERM 0x02U

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define min_t(type, a, b) ({ type a_ = (a); type b_ = (b); a_ < b_ ? a_ : b_; })
#define struct_size(p, member, count) (sizeof(*(p)) + (size_t)(count) * sizeof((p)->member[0]))
#define container_of(ptr, type, member) ((type *)((char *)(ptr) - offsetof(type, member)))
#define READ_ONCE(x) (*(const volatile __typeof__(x) *)&(x))
#define pr_warn_ratelimited(fmt, ...) do { if (0) printf(fmt, ##__VA_ARGS__); } while (0)

#define MAX_ERRNO 4095
static inline bool IS_ERR(const void *p) { return (uintptr_t)p >= (uintptr_t)-MAX_ERRNO; }
static inline long PTR_ERR(const void *p) { return (long)(intptr_t)p; }
static inline void *ERR_PTR(long e) { return (void *)(intptr_t)e; }

struct list_head { struct list_head *next, *prev; };
static inline void INIT_LIST_HEAD(struct list_head *h) { h->next = h; h->prev = h; }
static inline void list_add(struct list_head *n, struct list_head *h)
{
	n->next = h->next;
	n->prev = h;
	h->next->prev = n;
	h->next = n;
}
static inline void list_del(struct list_head *e)
{
	e->prev->next = e->next;
	e->next->prev = e->prev;
	e->next = e->prev = NULL;
}
#define list_entry(ptr, type, member) container_of(ptr, type, member)
#define list_first_entry(ptr, type, member) list_entry((ptr)->next, type, member)
#define list_next_entry(pos, member) list_entry((pos)->member.next, __typeof__(*(pos)), member)
#define list_for_each_entry(pos, head, member) \
	for (pos = list_first_entry(head, __typeof__(*pos), member); \
	     &pos->member != (head); \
	     pos = list_next_entry(pos, member))
#define list_for_each_entry_safe(pos, n, head, member) \
	for (pos = list_first_entry(head, __typeof__(*pos), member), \
	     n = list_next_entry(pos, member); \
	     &pos->member != (head); \
	     pos = n, n = list_next_entry(n, member))

struct mutex { int locked; };
#define DEFINE_MUTEX(name) struct mutex name = { 0 }
static inline void mutex_init(struct mutex *m) { m->locked = 0; }
static inline void mutex_lock(struct mutex *m) { m->locked++; }
static inline void mutex_unlock(struct mutex *m) { m->locked--; }

typedef struct { int locked; } spinlock_t;
#define DEFINE_SPINLOCK(name) spinlock_t name = { 0 }
static inline void spin_lock(spinlock_t *l) { l->locked++; }
static inline void spin_unlock(spinlock_t *l) { l->locked--; }

typedef struct { int unused; } wait_queue_head_t;
#define DECLARE_WAIT_QUEUE_HEAD(name) wait_queue_head_t name = { 0 }
#define wait_event(wq, cond) do { (void)(wq); (void)(cond); } while (0)
#define wait_event_timeout(wq, cond, t) ({ (void)(wq); (void)(t); (cond) ? 1L : 0L; })
#define wait_event_interruptible(wq, cond) ({ (void)(wq); (void)(cond); 0; })
static inline void wake_up(wait_queue_head_t *wq) { (void)wq; }
static inline void wake_up_interruptible(wait_queue_head_t *wq) { (void)wq; }

static inline void local_irq_enable(void) {}
static inline void local_irq_disable(void) {}
static inline void preempt_enable(void) {}
static inline void preempt_disable(void) {}

static inline void *kzalloc(size_t n, int gfp) { (void)gfp; return calloc(1, n); }
static inline void kfree(const void *p) { free((void *)p); }
static inline void *kvmalloc(size_t n, int gfp) { (void)gfp; return malloc(n); }
static inline void *kvzalloc(size_t n, int gfp) { (void)gfp; return calloc(1, n); }
static inline void *kvmalloc_array(size_t n, size_t sz, int gfp) { (void)gfp; return calloc(n, sz); }
static inline void kvfree(const void *p) { free((void *)p); }

unsigned long copy_from_user(void *to, const void *from, unsigned long n);
unsigned long copy_to_user(void *to, const void *from, unsigned long n);

struct device { uint64_t dma_mask; };
int dma_coerce_mask_and_coherent(struct device *dev, u64 mask);

struct super_block { unsigned int s_magic; };
struct inode { struct super_block *i_sb; };
struct file { struct inode *f_inode; void *private_data; };
static inline struct inode *file_inode(const struct file *f) { return f->f_inode; }
static inline loff_t noop_llseek(struct file *f, loff_t off, int w) { (void)f; (void)off; (void)w; return 0; }

struct file_operations {
	void *owner;
	int (*open)(struct inode *, struct file *);
	int (*release)(struct inode *, struct file *);
	ssize_t (*read)(struct file *, char *, size_t, loff_t *);
	ssize_t (*write)(struct file *, const char *, size_t, loff_t *);
	long (*unlocked_ioctl)(struct file *, unsigned int, unsigned long);
	loff_t (*llseek)(struct file *, loff_t, int);
};

struct miscdevice {
	int minor;
	const char *name;
	const struct file_operations *fops;
	unsigned short mode;
	struct device *this_device;
};
int misc_register(struct miscdevice *m);
void misc_deregister(struct miscdevice *m);

struct page {
	u64 pa;
	int refcount;
	int pinned;
	int dirty;
};

struct mm_struct { int mmap_locked; };
struct task_struct { struct mm_struct *mm; };
extern struct task_struct *host_current;
#define current host_current

static inline void mmap_read_lock(struct mm_struct *mm) { mm->mmap_locked++; }
static inline void mmap_read_unlock(struct mm_struct *mm) { mm->mmap_locked--; }

struct vm_area_struct {
	unsigned long vm_start, vm_end;
	unsigned long vm_flags;
	unsigned long vm_pgoff;
	struct file *vm_file;
	struct page **inserted;
	unsigned long inserted_cap;
};

struct vm_area_struct *vma_lookup(struct mm_struct *mm, unsigned long addr);
static inline unsigned long vma_pages(const struct vm_area_struct *vma)
{
	return (vma->vm_end - vma->vm_start) >> PAGE_SHIFT;
}
static inline void vm_flags_set(struct vm_area_struct *vma, unsigned long flags)
{
	vma->vm_flags |= flags;
}
int vm_insert_page(struct vm_area_struct *vma, unsigned long addr, struct page *page);

struct follow_pfnmap_args { struct vm_area_struct *vma; unsigned long address; unsigned long pfn; };
int follow_pfnmap_start(struct follow_pfnmap_args *args);
void follow_pfnmap_end(struct follow_pfnmap_args *args);

u64 page_to_phys(struct page *p);
void put_page(struct page *p);
long get_user_pages_remote(struct mm_struct *mm, unsigned long start, unsigned long nr,
			   unsigned int gup_flags, struct page **pages, int *locked);
long pin_user_pages_fast(unsigned long start, int nr, unsigned int gup_flags, struct page **pages);
void unpin_user_pages(struct page **pages, unsigned long npages);
void unpin_user_pages_dirty_lock(struct page **pages, unsigned long npages, bool make_dirty);

enum dma_data_direction { DMA_BIDIRECTIONAL = 0, DMA_TO_DEVICE = 1, DMA_FROM_DEVICE = 2, DMA_NONE = 3 };

struct sg_table {
	struct page **pages;
	unsigned int n_pages;
	unsigned long size;
	int mapped;
	struct device *mapped_dev;
	enum dma_data_direction mapped_dir;
};

int sg_alloc_table_from_pages(struct sg_table *sgt, struct page **pages, unsigned int n_pages,
			      unsigned int offset, unsigned long size, int gfp);
void sg_free_table(struct sg_table *sgt);
int dma_map_sgtable(struct device *dev, struct sg_table *sgt, enum dma_data_direction dir, unsigned long attrs);
void dma_unmap_sgtable(struct device *dev, struct sg_table *sgt, enum dma_data_direction dir, unsigned long attrs);
void dma_sync_sgtable_for_cpu(struct device *dev, struct sg_table *sgt, enum dma_data_direction dir);
void dma_sync_sgtable_for_device(struct device *dev, struct sg_table *sgt, enum dma_data_direction dir);

struct dma_buf;
struct dma_buf_attachment {
	struct dma_buf *dmabuf;
	struct device *dev;
};

struct dma_buf_ops {
	struct sg_table *(*map_dma_buf)(struct dma_buf_attachment *, enum dma_data_direction);
	void (*unmap_dma_buf)(struct dma_buf_attachment *, struct sg_table *, enum dma_data_direction);
	int (*begin_cpu_access)(struct dma_buf *, enum dma_data_direction);
	int (*end_cpu_access)(struct dma_buf *, enum dma_data_direction);
	int (*mmap)(struct dma_buf *, struct vm_area_struct *);
	void (*release)(struct dma_buf *);
};

struct dma_buf_export_info {
	const char *exp_name;
	void *owner;
	const struct dma_buf_ops *ops;
	size_t size;
	int flags;
	void *priv;
};
#define DEFINE_DMA_BUF_EXPORT_INFO(name) struct dma_buf_export_info name = { 0 }

struct dma_buf {
	const char *exp_name;
	void *owner;
	const struct dma_buf_ops *ops;
	size_t size;
	int flags;
	void *priv;
	int refs;
	int attachments;
	int released;
};

void get_dma_buf(struct dma_buf *db);
void dma_buf_put(struct dma_buf *db);
struct dma_buf_attachment *dma_buf_attach(struct dma_buf *db, struct device *dev);
void dma_buf_detach(struct dma_buf *db, struct dma_buf_attachment *att);
struct dma_buf *dma_buf_export(struct dma_buf_export_info *exp_info);
int dma_buf_fd(struct dma_buf *db, int flags);
