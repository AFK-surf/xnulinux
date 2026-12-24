// SPDX-License-Identifier: GPL-2.0-only
/*
 * Memory of the foreign kernel's that Linux processes map (fki.h): /dev/xnu-shm.
 *
 * A publication is the pages the foreign kernel named, each held with a reference, and a number (shm_gen) no other
 * publication has. A file of the device maps one publication, the one there at its first mmap(). Every file's mappings
 * are in one inode's address space (shm_inode's), whichever node it was opened through. A page goes into a mapping when
 * it is first touched. The withdrawal takes every mapping's pages out again: a page touched after it is a
 * page of zeros of the mapping's own, so a process that has not yet looked reads nothing where the foreign kernel's
 * memory was, and never what that memory holds next.
 *
 * fki_shm_publish() runs with interrupts off and lets no Linux run: it fills shm_pages while shm_n is 0 (nobody reads
 * them then) and sets shm_n and shm_gen under shm_lock. Mappings change under shm_map: a fault putting a page in, the
 * withdrawal taking all out.
 */
#include "fki.h"
#include "fki_internal.h"
#include <linux/fs.h>
#include <linux/gfp.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/wait.h>

static struct page *shm_pages[FKI_SHM_MAX >> PAGE_SHIFT];
static unsigned long shm_n;		/* pages published (0: none) */
static u64 shm_gen;			/* publications so far */
static DEFINE_RAW_SPINLOCK(shm_lock);	/* shm_n, shm_gen */
static DEFINE_MUTEX(shm_map);		/* shm_inode, and pages going into or out of mappings */
static struct inode *shm_inode;		/* the node of the first open(), held until the module goes */
static DECLARE_WAIT_QUEUE_HEAD(shm_wait);

struct shm_file {
	u64 gen;			/* the publication it maps (0: none yet); written under shm_map */
};

/* Pages published now, and which publication into *gen. */
static unsigned long shm_now(u64 *gen)
{
	unsigned long flags, n;

	raw_spin_lock_irqsave(&shm_lock, flags);
	n = shm_n;
	*gen = shm_gen;
	raw_spin_unlock_irqrestore(&shm_lock, flags);
	return n;
}

static vm_fault_t shm_fault(struct vm_fault *vmf)
{
	struct vm_area_struct *vma = vmf->vma;
	struct shm_file *sf = vma->vm_file->private_data;
	struct page *zero = NULL;
	unsigned long n;
	u64 gen;
	int err;

	mutex_lock(&shm_map);
	n = shm_now(&gen);
	if (n && gen == sf->gen && vmf->pgoff < n) {
		err = vm_insert_page(vma, vmf->address, shm_pages[vmf->pgoff]);
	} else {		/* withdrawn */
		zero = alloc_page(GFP_HIGHUSER | __GFP_ZERO);
		err = zero ? vm_insert_page(vma, vmf->address, zero) : -ENOMEM;
		if (zero)
			put_page(zero);		/* the mapping's from here */
	}
	mutex_unlock(&shm_map);
	if (!err || err == -EBUSY)	/* -EBUSY: another thread's fault put it there */
		return VM_FAULT_NOPAGE;
	return err == -ENOMEM ? VM_FAULT_OOM : VM_FAULT_SIGBUS;
}

static const struct vm_operations_struct shm_vm_ops = {
	.fault = shm_fault,
};

static int shm_dev_mmap(struct file *f, struct vm_area_struct *vma)
{
	struct shm_file *sf = f->private_data;
	unsigned long n;
	u64 gen;
	int err = 0;

	if (!(vma->vm_flags & VM_SHARED))
		return -EINVAL;
	mutex_lock(&shm_map);
	n = shm_now(&gen);
	if (sf->gen && (!n || sf->gen != gen))
		err = -ESTALE;
	else if (!n)
		err = -ENXIO;
	else if (vma->vm_pgoff > n || vma_pages(vma) > n - vma->vm_pgoff)
		err = -EINVAL;
	else
		WRITE_ONCE(sf->gen, gen);
	mutex_unlock(&shm_map);
	if (err)
		return err;
	vm_flags_set(vma, VM_MIXEDMAP | VM_DONTEXPAND | VM_DONTDUMP);
	vma->vm_ops = &shm_vm_ops;
	return 0;
}

/* The size of what this file maps or, with nothing mapped yet, could: SEEK_END says it. */
static loff_t shm_dev_llseek(struct file *f, loff_t off, int whence)
{
	struct shm_file *sf = f->private_data;
	u64 gen, mine = READ_ONCE(sf->gen);
	unsigned long n = shm_now(&gen);

	if (mine && mine != gen)
		n = 0;
	return fixed_size_llseek(f, off, whence, (loff_t)n << PAGE_SHIFT);
}

static __poll_t shm_dev_poll(struct file *f, poll_table *pt)
{
	struct shm_file *sf = f->private_data;
	unsigned long n;
	u64 gen, mine;

	poll_wait(f, &shm_wait, pt);
	smp_mb();	/* on the queue, then the state: shm_wake() looks at the queue after the state changed */
	n = shm_now(&gen);
	mine = READ_ONCE(sf->gen);
	if (mine && (!n || mine != gen))
		return EPOLLHUP;
	return n ? EPOLLIN | EPOLLRDNORM : 0;
}

static int shm_dev_open(struct inode *i, struct file *f)
{
	struct shm_file *sf = kzalloc(sizeof(*sf), GFP_KERNEL);

	if (!sf)
		return -ENOMEM;
	f->private_data = sf;
	mutex_lock(&shm_map);
	if (!shm_inode) {
		ihold(i);
		shm_inode = i;
	}
	f->f_mapping = shm_inode->i_mapping;
	mutex_unlock(&shm_map);
	return 0;
}

static int shm_dev_release(struct inode *i, struct file *f)
{
	kfree(f->private_data);
	return 0;
}

static const struct file_operations shm_fops = {
	.owner = THIS_MODULE,
	.open = shm_dev_open,
	.release = shm_dev_release,
	.mmap = shm_dev_mmap,
	.llseek = shm_dev_llseek,
	.poll = shm_dev_poll,
};

static struct miscdevice shm_dev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "xnu-shm",
	.fops = &shm_fops,
	.mode = 0600,
};

/* ---- the foreign kernel's side ---- */

static void shm_wake_body(void *p)
{
	wake_up_interruptible(&shm_wait);
}

/* From inside fki_enter() the wakeup runs on a stack of Linux's (fki_chan.c: chan_wake). */
static void shm_wake(void)
{
	if (!wq_has_sleeper(&shm_wait))
		return;
	if (irqs_disabled())
		fki_linux_runs_ext(shm_wake_body, NULL);
	else
		shm_wake_body(NULL);
}

int fki_shm_publish(fki_u64 pa, unsigned long len)
{
	unsigned long n = len >> PAGE_SHIFT, i, flags;
	u64 gen;

	if (!len || ((pa | len) & ~PAGE_MASK) || len > FKI_SHM_MAX)
		return -EINVAL;
	if (shm_now(&gen))
		return -EBUSY;
	for (i = 0; i < n; i++) {
		shm_pages[i] = fki_foreign_page(pa + (i << PAGE_SHIFT));
		if (!shm_pages[i]) {
			while (i--)
				put_page(shm_pages[i]);
			return -EFAULT;
		}
	}
	raw_spin_lock_irqsave(&shm_lock, flags);
	shm_gen++;
	shm_n = n;
	raw_spin_unlock_irqrestore(&shm_lock, flags);
	shm_wake();
	return 0;
}
EXPORT_SYMBOL(fki_shm_publish);

void fki_shm_withdraw(void)
{
	unsigned long n, i, flags;

	mutex_lock(&shm_map);
	raw_spin_lock_irqsave(&shm_lock, flags);
	n = shm_n;
	shm_n = 0;
	raw_spin_unlock_irqrestore(&shm_lock, flags);
	if (n) {
		if (shm_inode)
			unmap_mapping_range(shm_inode->i_mapping, 0, 0, 1);
		for (i = 0; i < n; i++)
			put_page(shm_pages[i]);
	}
	mutex_unlock(&shm_map);
	if (n)
		shm_wake();
}
EXPORT_SYMBOL(fki_shm_withdraw);

/* ---- module init / exit ---- */

int fki_shm_init(void)
{
	return misc_register(&shm_dev);
}

void fki_shm_exit(void)
{
	misc_deregister(&shm_dev);
	iput(shm_inode);
}
