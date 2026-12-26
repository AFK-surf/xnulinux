// SPDX-License-Identifier: GPL-2.0-only
/*
 * Deterministic host-side unit tests for fki_hostcall.c's dma-buf export, pinning/unpinning,
 * scatter-gather mapping, mmap, and foreign-held edge cases (ASan + UBSan).
 */
#include "host.h"
#include "fki_hostcall.c"

static int bad;
#define CK(ok, ...) do { if (!(ok)) { printf("FAIL:%d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); bad = 1; } } while (0)

/* ---- host state and fault injection ---- */

static struct mm_struct fake_mm;
static struct task_struct fake_task = { .mm = &fake_mm };
struct task_struct *host_current = &fake_task;

static struct device fake_misc_dev;
static int misc_reg_err, misc_reg_null_dev, dma_mask_calls;
static uint64_t dma_mask_last;
static struct miscdevice *registered_misc;

int misc_register(struct miscdevice *m)
{
	if (misc_reg_err)
		return misc_reg_err;
	m->this_device = misc_reg_null_dev ? NULL : &fake_misc_dev;
	registered_misc = m;
	return 0;
}

void misc_deregister(struct miscdevice *m)
{
	if (registered_misc == m)
		registered_misc = NULL;
	m->this_device = NULL;
}

int dma_coerce_mask_and_coherent(struct device *dev, u64 mask)
{
	dma_mask_calls++;
	dma_mask_last = mask;
	dev->dma_mask = mask;
	return 0;
}

/* copy_from_user / copy_to_user with deterministic fault and TOCTOU mutation hooks */
static int cfu_calls, cfu_fail_on, cfu_mutate_on;
static struct xnu_hostcall_range *cfu_mutate_target;
static struct xnu_hostcall_range cfu_mutate_val;

unsigned long copy_from_user(void *to, const void *from, unsigned long n)
{
	cfu_calls++;
	if (cfu_fail_on && cfu_calls == cfu_fail_on)
		return n;
	if (cfu_mutate_on && cfu_calls == cfu_mutate_on && cfu_mutate_target)
		*cfu_mutate_target = cfu_mutate_val;
	if (!from)
		return n;
	memcpy(to, from, n);
	return 0;
}

unsigned long copy_to_user(void *to, const void *from, unsigned long n)
{
	if (!to)
		return n;
	memcpy(to, from, n);
	return 0;
}

/* Carve-out page table backing fki_foreign_page / fki_foreign_held */
#define CARVE_BASE 0x40000000ULL
#define CARVE_PAGES 16
static struct page carve_pages[CARVE_PAGES];

struct page *fki_foreign_page(unsigned long pa)
{
	if ((pa & (PAGE_SIZE - 1)) || pa < CARVE_BASE)
		return NULL;
	unsigned long idx = (pa - CARVE_BASE) >> PAGE_SHIFT;
	if (idx >= CARVE_PAGES)
		return NULL;
	carve_pages[idx].refcount++;
	return &carve_pages[idx];
}

int fki_foreign_held(unsigned long pa)
{
	if ((pa & (PAGE_SIZE - 1)) || pa < CARVE_BASE)
		return -EFAULT;
	unsigned long idx = (pa - CARVE_BASE) >> PAGE_SHIFT;
	if (idx >= CARVE_PAGES)
		return -EFAULT;
	return carve_pages[idx].refcount > 1;
}

void fki_linux_runs_ext(void (*fn)(void *), void *arg) { fn(arg); }

u64 page_to_phys(struct page *p) { return p->pa; }
void put_page(struct page *p) { p->refcount--; }

/* Normal user pages for pin_user_pages_fast */
#define USER_BASE 0x10000000UL
#define USER_PAGES 16
static struct page user_pages[USER_PAGES];
static long gup_force_ret;
static int unpin_calls, unpin_dirty_calls;

long get_user_pages_remote(struct mm_struct *mm, unsigned long start, unsigned long nr,
			   unsigned int gup_flags, struct page **pages, int *locked)
{
	(void)mm; (void)gup_flags; (void)locked;
	if (start < USER_BASE || ((start - USER_BASE) >> PAGE_SHIFT) + nr > USER_PAGES)
		return 0;
	for (unsigned long i = 0; i < nr; i++) {
		struct page *p = &user_pages[((start - USER_BASE) >> PAGE_SHIFT) + i];
		p->refcount++;
		pages[i] = p;
	}
	return (long)nr;
}

long pin_user_pages_fast(unsigned long start, int nr, unsigned int gup_flags, struct page **pages)
{
	(void)gup_flags;
	if (gup_force_ret < 0)
		return gup_force_ret;
	if (start < USER_BASE || ((start - USER_BASE) >> PAGE_SHIFT) + (unsigned long)nr > USER_PAGES)
		return -EFAULT;
	int give = (gup_force_ret > 0 && gup_force_ret < nr) ? (int)gup_force_ret : nr;
	for (int i = 0; i < give; i++) {
		struct page *p = &user_pages[((start - USER_BASE) >> PAGE_SHIFT) + i];
		p->refcount++;
		p->pinned++;
		pages[i] = p;
	}
	return give;
}

void unpin_user_pages(struct page **pages, unsigned long npages)
{
	unpin_calls++;
	for (unsigned long i = 0; i < npages; i++) {
		pages[i]->pinned--;
		pages[i]->refcount--;
	}
}

void unpin_user_pages_dirty_lock(struct page **pages, unsigned long npages, bool make_dirty)
{
	unpin_dirty_calls++;
	for (unsigned long i = 0; i < npages; i++) {
		if (make_dirty)
			pages[i]->dirty++;
		pages[i]->pinned--;
		pages[i]->refcount--;
	}
}

/* VMA table for vma_lookup */
#define MAX_VMAS 8
static struct vm_area_struct vmas[MAX_VMAS];
static int nvmas;

struct vm_area_struct *vma_lookup(struct mm_struct *mm, unsigned long addr)
{
	(void)mm;
	for (int i = 0; i < nvmas; i++)
		if (addr >= vmas[i].vm_start && addr < vmas[i].vm_end)
			return &vmas[i];
	return NULL;
}

static int vm_insert_fail_at = -1;
static int vm_insert_count;
int vm_insert_page(struct vm_area_struct *vma, unsigned long addr, struct page *page)
{
	unsigned long idx = (addr - vma->vm_start) >> PAGE_SHIFT;
	if (vm_insert_fail_at >= 0 && vm_insert_count == vm_insert_fail_at)
		return -ENOMEM;
	vm_insert_count++;
	if (vma->inserted && idx < vma->inserted_cap)
		vma->inserted[idx] = page;
	return 0;
}

int follow_pfnmap_start(struct follow_pfnmap_args *args) { args->pfn = args->address >> PAGE_SHIFT; return 0; }
void follow_pfnmap_end(struct follow_pfnmap_args *args) { (void)args; }

/* Scatter-gather and DMA mapping stubs */
static int sg_alloc_err, dma_map_err, sg_alloc_live, dma_map_live;
static int sync_cpu_calls, sync_dev_calls;
static enum dma_data_direction last_sync_dir;

void dma_sync_sgtable_for_cpu(struct device *dev, struct sg_table *sgt, enum dma_data_direction dir)
{
	CK(sgt && sgt->mapped && sgt->mapped_dev == dev, "sync_for_cpu on mapped sgt");
	sync_cpu_calls++;
	last_sync_dir = dir;
}

void dma_sync_sgtable_for_device(struct device *dev, struct sg_table *sgt, enum dma_data_direction dir)
{
	CK(sgt && sgt->mapped && sgt->mapped_dev == dev, "sync_for_device on mapped sgt");
	sync_dev_calls++;
	last_sync_dir = dir;
}

int sg_alloc_table_from_pages(struct sg_table *sgt, struct page **pages, unsigned int n_pages,
			      unsigned int offset, unsigned long size, int gfp)
{
	(void)offset; (void)gfp;
	if (sg_alloc_err)
		return sg_alloc_err;
	sgt->pages = calloc(n_pages, sizeof(*pages));
	if (!sgt->pages)
		return -ENOMEM;
	memcpy(sgt->pages, pages, n_pages * sizeof(*pages));
	sgt->n_pages = n_pages;
	sgt->size = size;
	sg_alloc_live++;
	return 0;
}

void sg_free_table(struct sg_table *sgt)
{
	free(sgt->pages);
	sgt->pages = NULL;
	sgt->n_pages = 0;
	sg_alloc_live--;
}

int dma_map_sgtable(struct device *dev, struct sg_table *sgt, enum dma_data_direction dir, unsigned long attrs)
{
	(void)attrs;
	if (dma_map_err)
		return dma_map_err;
	sgt->mapped = 1;
	sgt->mapped_dev = dev;
	sgt->mapped_dir = dir;
	dma_map_live++;
	return 0;
}

void dma_unmap_sgtable(struct device *dev, struct sg_table *sgt, enum dma_data_direction dir, unsigned long attrs)
{
	(void)attrs;
	CK(sgt->mapped && sgt->mapped_dev == dev && sgt->mapped_dir == dir, "unmap_sgtable mismatch");
	sgt->mapped = 0;
	dma_map_live--;
}

/* dma-buf subsystem stubs */
static int dmabuf_export_err, dmabuf_fd_err, dmabuf_attach_err;
static int dmabuf_next_fd = 100;
static struct dma_buf *last_exported_db;
static int last_fd_flags;

void get_dma_buf(struct dma_buf *db) { db->refs++; }

void dma_buf_put(struct dma_buf *db)
{
	CK(db->refs > 0, "dma_buf_put underflow");
	if (--db->refs == 0) {
		db->released++;
		if (db->ops && db->ops->release)
			db->ops->release(db);
		if (db == last_exported_db)
			last_exported_db = NULL;
		free(db);
	}
}

struct dma_buf_attachment *dma_buf_attach(struct dma_buf *db, struct device *dev)
{
	if (dmabuf_attach_err)
		return ERR_PTR(dmabuf_attach_err);
	struct dma_buf_attachment *att = calloc(1, sizeof(*att));
	if (!att)
		return ERR_PTR(-ENOMEM);
	att->dmabuf = db;
	att->dev = dev;
	db->attachments++;
	return att;
}

void dma_buf_detach(struct dma_buf *db, struct dma_buf_attachment *att)
{
	CK(att && att->dmabuf == db && db->attachments > 0, "dma_buf_detach invalid");
	db->attachments--;
	free(att);
}

struct dma_buf *dma_buf_export(struct dma_buf_export_info *exp_info)
{
	if (dmabuf_export_err)
		return ERR_PTR(dmabuf_export_err);
	struct dma_buf *db = calloc(1, sizeof(*db));
	if (!db)
		return ERR_PTR(-ENOMEM);
	db->exp_name = exp_info->exp_name;
	db->owner = exp_info->owner;
	db->ops = exp_info->ops;
	db->size = exp_info->size;
	db->flags = exp_info->flags;
	db->priv = exp_info->priv;
	db->refs = 1;
	last_exported_db = db;
	return db;
}

int dma_buf_fd(struct dma_buf *db, int flags)
{
	(void)db;
	last_fd_flags = flags;
	if (dmabuf_fd_err)
		return dmabuf_fd_err;
	return dmabuf_next_fd++;
}

static void reset(void)
{
	for (int i = 0; i < CARVE_PAGES; i++)
		carve_pages[i] = (struct page){ .pa = CARVE_BASE + ((u64)i << PAGE_SHIFT), .refcount = 1 };
	for (int i = 0; i < USER_PAGES; i++)
		user_pages[i] = (struct page){ .pa = 0x80000000ULL + ((u64)i << PAGE_SHIFT), .refcount = 1 };
	memset(vmas, 0, sizeof(vmas));
	nvmas = 0;
	fake_mm.mmap_locked = 0;
	fake_misc_dev.dma_mask = 0;
	misc_reg_err = misc_reg_null_dev = dma_mask_calls = 0;
	dma_mask_last = 0;
	cfu_calls = cfu_fail_on = cfu_mutate_on = 0;
	cfu_mutate_target = NULL;
	gup_force_ret = 0;
	unpin_calls = unpin_dirty_calls = 0;
	vm_insert_fail_at = -1;
	vm_insert_count = 0;
	sg_alloc_err = dma_map_err = sg_alloc_live = dma_map_live = 0;
	sync_cpu_calls = sync_dev_calls = 0;
	last_sync_dir = DMA_NONE;
	dmabuf_export_err = dmabuf_fd_err = dmabuf_attach_err = 0;
	last_exported_db = NULL;
	last_fd_flags = 0;
}

static int carve_all_refs_one(void)
{
	for (int i = 0; i < CARVE_PAGES; i++)
		if (carve_pages[i].refcount != 1)
			return 0;
	return 1;
}

static int user_all_clean(void)
{
	for (int i = 0; i < USER_PAGES; i++)
		if (user_pages[i].refcount != 1 || user_pages[i].pinned != 0)
			return 0;
	return 1;
}

/* ---- tests ---- */

static void test_init_dma_mask(void)
{
	reset();
	CK(fki_hostcall_init() == 0 && dma_mask_calls == 1 && dma_mask_last == DMA_BIT_MASK(64),
	   "init sets 64-bit DMA mask");
	fki_hostcall_exit();

	reset();
	misc_reg_err = -EBUSY;
	CK(fki_hostcall_init() == -EBUSY && dma_mask_calls == 0, "init failure skips DMA mask");

	reset();
	misc_reg_null_dev = 1;
	CK(fki_hostcall_init() == 0 && dma_mask_calls == 0, "null this_device skips DMA mask");
	fki_hostcall_exit();
}

static void test_foreign_dmabuf_export_and_ops(void)
{
	reset();
	CK(fki_hostcall_init() == 0, "init");

	struct file f = { 0 };
	struct inode ino = { 0 };
	CK(hc_dev_open(&ino, &f) == 0, "open");

	/* Multi-range export: pages 1..2 and pages 5..7 (total 5 pages) */
	struct xnu_hostcall_range rgs[2] = {
		{ CARVE_BASE + 1 * PAGE_SIZE, 2 * PAGE_SIZE },
		{ CARVE_BASE + 5 * PAGE_SIZE, 3 * PAGE_SIZE },
	};
	struct xnu_hostcall_foreign req = { (uintptr_t)rgs, 2 };
	long fd = hc_ioctl(&f, XNU_HOSTCALL_FOREIGN, (unsigned long)&req);
	CK(fd >= 100 && last_exported_db != NULL, "foreign export returns fd (%ld)", fd);
	CK(last_fd_flags == O_CLOEXEC, "dma_buf_fd uses O_CLOEXEC");
	CK(last_exported_db->size == 5 * PAGE_SIZE && last_exported_db->ops == &hc_foreign_dmabuf_ops &&
	   !strcmp(last_exported_db->exp_name, "xnu-foreign") && last_exported_db->owner == THIS_MODULE,
	   "dmabuf metadata");
	CK(carve_pages[1].refcount == 2 && carve_pages[2].refcount == 2 &&
	   carve_pages[5].refcount == 2 && carve_pages[7].refcount == 2 &&
	   carve_pages[0].refcount == 1 && carve_pages[3].refcount == 1, "page refs held");

	/* FOREIGN_HELD reports 1 while exported, 0 for untouched ranges */
	struct dma_buf *db = last_exported_db;
	CK(hc_ioctl(&f, XNU_HOSTCALL_FOREIGN_HELD, (unsigned long)&req) == 1, "held while exported");
	struct xnu_hostcall_range other = { CARVE_BASE, PAGE_SIZE };
	struct xnu_hostcall_foreign req_other = { (uintptr_t)&other, 1 };
	CK(hc_ioctl(&f, XNU_HOSTCALL_FOREIGN_HELD, (unsigned long)&req_other) == 0, "unexported range not held");

	/* begin_cpu_access / end_cpu_access with 0 active mappings is a clean no-op */
	CK(db->ops->begin_cpu_access(db, DMA_FROM_DEVICE) == 0 && sync_cpu_calls == 0, "begin_cpu_access empty");
	CK(db->ops->end_cpu_access(db, DMA_TO_DEVICE) == 0 && sync_dev_calls == 0, "end_cpu_access empty");

	/* map_dma_buf / unmap_dma_buf success, multi-device CPU sync, and error paths */
	struct device gpu_dev = { 0 }, disp_dev = { 0 };
	struct dma_buf_attachment *att = dma_buf_attach(db, &gpu_dev);
	struct dma_buf_attachment *att2 = dma_buf_attach(db, &disp_dev);
	CK(!IS_ERR(att) && !IS_ERR(att2), "attach");

	struct sg_table *sgt = db->ops->map_dma_buf(att, DMA_BIDIRECTIONAL);
	struct sg_table *sgt2 = db->ops->map_dma_buf(att2, DMA_BIDIRECTIONAL);
	CK(!IS_ERR(sgt) && !IS_ERR(sgt2) && sgt->n_pages == 5 && sgt->size == 5 * PAGE_SIZE &&
	   sgt->pages[0] == &carve_pages[1] && sgt->pages[2] == &carve_pages[5] &&
	   sgt->pages[4] == &carve_pages[7] && sg_alloc_live == 2 && dma_map_live == 2,
	   "map_dma_buf order and sgtable");

	/* CPU access syncs all active mappings */
	CK(db->ops->begin_cpu_access(db, DMA_FROM_DEVICE) == 0 && sync_cpu_calls == 2 && last_sync_dir == DMA_FROM_DEVICE,
	   "begin_cpu_access syncs both mapped sgts");
	CK(db->ops->end_cpu_access(db, DMA_TO_DEVICE) == 0 && sync_dev_calls == 2 && last_sync_dir == DMA_TO_DEVICE,
	   "end_cpu_access syncs both mapped sgts");

	/* Unmapping first attachment leaves only second synced */
	db->ops->unmap_dma_buf(att, sgt, DMA_BIDIRECTIONAL);
	CK(sg_alloc_live == 1 && dma_map_live == 1, "unmap_dma_buf cleans up first");
	sync_cpu_calls = sync_dev_calls = 0;
	CK(db->ops->end_cpu_access(db, DMA_BIDIRECTIONAL) == 0 && sync_dev_calls == 1,
	   "end_cpu_access syncs only remaining active mapping");
	db->ops->unmap_dma_buf(att2, sgt2, DMA_BIDIRECTIONAL);
	CK(sg_alloc_live == 0 && dma_map_live == 0, "unmap_dma_buf cleans up second");
	sync_dev_calls = 0;
	CK(db->ops->end_cpu_access(db, DMA_TO_DEVICE) == 0 && sync_dev_calls == 0, "no sync after all unmapped");

	sg_alloc_err = -ENOMEM;
	sgt = db->ops->map_dma_buf(att, DMA_BIDIRECTIONAL);
	CK(IS_ERR(sgt) && PTR_ERR(sgt) == -ENOMEM && sg_alloc_live == 0 && dma_map_live == 0, "sg_alloc error");
	sg_alloc_err = 0;

	dma_map_err = -EIO;
	sgt = db->ops->map_dma_buf(att, DMA_BIDIRECTIONAL);
	CK(IS_ERR(sgt) && PTR_ERR(sgt) == -EIO && sg_alloc_live == 0 && dma_map_live == 0, "dma_map error frees sgt");
	dma_map_err = 0;

	dma_buf_detach(db, att);
	dma_buf_detach(db, att2);

	/* dmabuf mmap: validation, partial offset mapping, and vm_insert_page failure */
	struct page *ins[5] = { 0 };
	struct vm_area_struct vma = { .vm_start = 0x20000000UL, .vm_end = 0x20000000UL + 3 * PAGE_SIZE,
				      .vm_flags = 0, .vm_pgoff = 1, .inserted = ins, .inserted_cap = 5 };
	CK(db->ops->mmap(db, &vma) == -EINVAL, "mmap rejects non-VM_SHARED");
	vma.vm_flags = VM_SHARED;
	vma.vm_pgoff = 6;
	CK(db->ops->mmap(db, &vma) == -EINVAL, "mmap rejects pgoff > n");
	vma.vm_pgoff = 3;
	CK(db->ops->mmap(db, &vma) == -EINVAL, "mmap rejects pgoff + pages > n");
	vma.vm_pgoff = 2;
	CK(db->ops->mmap(db, &vma) == 0 &&
	   (vma.vm_flags & (VM_MIXEDMAP | VM_DONTEXPAND | VM_DONTDUMP)) == (VM_MIXEDMAP | VM_DONTEXPAND | VM_DONTDUMP) &&
	   ins[0] == &carve_pages[5] && ins[1] == &carve_pages[6] && ins[2] == &carve_pages[7],
	   "mmap inserts offset pages with VM_MIXEDMAP");

	vm_insert_count = 0;
	vm_insert_fail_at = 1;
	CK(db->ops->mmap(db, &vma) == -ENOMEM, "mmap propagates vm_insert_page error");
	vm_insert_fail_at = -1;

	/* Releasing dmabuf drops all page refs and FOREIGN_HELD becomes 0 */
	dma_buf_put(db);
	CK(carve_all_refs_one(), "all carve page refs released");
	CK(hc_ioctl(&f, XNU_HOSTCALL_FOREIGN_HELD, (unsigned long)&req) == 0, "not held after release");

	hc_dev_release(&ino, &f);
	fki_hostcall_exit();
}

static void test_foreign_error_paths(void)
{
	reset();
	CK(fki_hostcall_init() == 0, "init");

	struct file f = { 0 };
	struct inode ino = { 0 };
	CK(hc_dev_open(&ino, &f) == 0, "open");

	/* Invalid inputs */
	struct xnu_hostcall_range r = { CARVE_BASE, PAGE_SIZE };
	struct xnu_hostcall_foreign req = { (uintptr_t)&r, 0 };
	CK(hc_ioctl(&f, XNU_HOSTCALL_FOREIGN, (unsigned long)&req) == -EINVAL, "count==0");
	req.count = HC_PIN_MAX + 1;
	CK(hc_ioctl(&f, XNU_HOSTCALL_FOREIGN, (unsigned long)&req) == -EINVAL, "count > HC_PIN_MAX");

	req.count = 1;
	r = (struct xnu_hostcall_range){ CARVE_BASE + 8, PAGE_SIZE };
	CK(hc_ioctl(&f, XNU_HOSTCALL_FOREIGN, (unsigned long)&req) == -EINVAL, "unaligned pa");
	r = (struct xnu_hostcall_range){ CARVE_BASE, 128 };
	CK(hc_ioctl(&f, XNU_HOSTCALL_FOREIGN, (unsigned long)&req) == -EINVAL, "unaligned len");
	r = (struct xnu_hostcall_range){ CARVE_BASE, 0 };
	CK(hc_ioctl(&f, XNU_HOSTCALL_FOREIGN, (unsigned long)&req) == -EINVAL, "zero len");
	r = (struct xnu_hostcall_range){ CARVE_BASE, ((u64)HC_PIN_MAX + 1) << PAGE_SHIFT };
	CK(hc_ioctl(&f, XNU_HOSTCALL_FOREIGN, (unsigned long)&req) == -EINVAL, "len > HC_PIN_MAX");

	/* Non-carveout page in second range releases first range's page refs */
	struct xnu_hostcall_range bad_rgs[2] = {
		{ CARVE_BASE, 2 * PAGE_SIZE },
		{ CARVE_BASE + CARVE_PAGES * PAGE_SIZE, PAGE_SIZE },
	};
	req = (struct xnu_hostcall_foreign){ (uintptr_t)bad_rgs, 2 };
	CK(hc_ioctl(&f, XNU_HOSTCALL_FOREIGN, (unsigned long)&req) == -EFAULT && carve_all_refs_one(),
	   "non-carveout page cleans up partial refs");
	CK(hc_ioctl(&f, XNU_HOSTCALL_FOREIGN_HELD, (unsigned long)&req) == -EFAULT, "held rejects non-carveout");

	/* TOCTOU: user shrinks range between pass 1 and pass 2 (m->n != n) */
	struct xnu_hostcall_range toctou = { CARVE_BASE, 3 * PAGE_SIZE };
	req = (struct xnu_hostcall_foreign){ (uintptr_t)&toctou, 1 };
	cfu_calls = 0; cfu_mutate_on = 3; cfu_mutate_target = &toctou;
	cfu_mutate_val = (struct xnu_hostcall_range){ CARVE_BASE, 1 * PAGE_SIZE };
	CK(hc_ioctl(&f, XNU_HOSTCALL_FOREIGN, (unsigned long)&req) == -EFAULT && carve_all_refs_one(),
	   "TOCTOU shrink caught");

	/* TOCTOU: user grows range between pass 1 and pass 2 (m->n >= n) */
	toctou = (struct xnu_hostcall_range){ CARVE_BASE, 2 * PAGE_SIZE };
	cfu_calls = 0; cfu_mutate_on = 3; cfu_mutate_target = &toctou;
	cfu_mutate_val = (struct xnu_hostcall_range){ CARVE_BASE, 5 * PAGE_SIZE };
	CK(hc_ioctl(&f, XNU_HOSTCALL_FOREIGN, (unsigned long)&req) == -EFAULT && carve_all_refs_one(),
	   "TOCTOU grow caught");
	cfu_mutate_on = 0;

	/* dma_buf_export failure frees hc_foreign and page refs */
	r = (struct xnu_hostcall_range){ CARVE_BASE, 2 * PAGE_SIZE };
	req = (struct xnu_hostcall_foreign){ (uintptr_t)&r, 1 };
	dmabuf_export_err = -ENOMEM;
	CK(hc_ioctl(&f, XNU_HOSTCALL_FOREIGN, (unsigned long)&req) == -ENOMEM && carve_all_refs_one(),
	   "dma_buf_export error frees pages");
	dmabuf_export_err = 0;

	/* dma_buf_fd failure puts dmabuf -> calls release -> frees pages once (no double free) */
	dmabuf_fd_err = -EMFILE;
	CK(hc_ioctl(&f, XNU_HOSTCALL_FOREIGN, (unsigned long)&req) == -EMFILE &&
	   last_exported_db == NULL && carve_all_refs_one(),
	   "dma_buf_fd error releases dmabuf cleanly");
	dmabuf_fd_err = 0;

	hc_dev_release(&ino, &f);
	fki_hostcall_exit();
}

static void test_pin_unpin_dmabuf_and_normal(void)
{
	reset();
	CK(fki_hostcall_init() == 0, "init");

	struct file f = { 0 };
	struct inode ino = { 0 };
	CK(hc_dev_open(&ino, &f) == 0, "open");

	/* Setup VMAs:
	 * [USER_BASE, USER_BASE + 8*PAGE): normal anon memory
	 * [0x30000000, 0x30004000): non-dmabuf VM_PFNMAP device VMA
	 * [0x31000000, 0x31004000): dmabuf VM_PFNMAP VMA
	 * [0x32000000, 0x32002000): dmabuf VM_PFNMAP VMA with NULL private_data
	 * [0x33000000, 0x33002000): normal anon adjacent to [0x33002000, 0x33004000) dmabuf
	 */
	struct super_block sb_dmabuf = { .s_magic = DMA_BUF_MAGIC };
	struct super_block sb_other = { .s_magic = 0x12345678U };
	struct inode ino_dmabuf = { .i_sb = &sb_dmabuf };
	struct inode ino_other = { .i_sb = &sb_other };
	struct dma_buf *ext_db = calloc(1, sizeof(*ext_db));
	ext_db->refs = 1;
	struct file file_dmabuf = { .f_inode = &ino_dmabuf, .private_data = ext_db };
	struct file file_dmabuf_null = { .f_inode = &ino_dmabuf, .private_data = NULL };
	struct file file_other = { .f_inode = &ino_other, .private_data = ext_db };

	vmas[nvmas++] = (struct vm_area_struct){ .vm_start = USER_BASE, .vm_end = USER_BASE + 8 * PAGE_SIZE, .vm_flags = VM_SHARED };
	vmas[nvmas++] = (struct vm_area_struct){ .vm_start = 0x30000000UL, .vm_end = 0x30004000UL, .vm_flags = VM_PFNMAP, .vm_file = &file_other };
	vmas[nvmas++] = (struct vm_area_struct){ .vm_start = 0x31000000UL, .vm_end = 0x31004000UL, .vm_flags = VM_PFNMAP, .vm_file = &file_dmabuf };
	vmas[nvmas++] = (struct vm_area_struct){ .vm_start = 0x32000000UL, .vm_end = 0x32002000UL, .vm_flags = VM_PFNMAP, .vm_file = &file_dmabuf_null };
	vmas[nvmas++] = (struct vm_area_struct){ .vm_start = 0x33000000UL, .vm_end = 0x33002000UL, .vm_flags = VM_SHARED };
	vmas[nvmas++] = (struct vm_area_struct){ .vm_start = 0x33002000UL, .vm_end = 0x33004000UL, .vm_flags = VM_IO, .vm_file = &file_dmabuf };

	/* 1. Validation edge cases */
	struct xnu_hostcall_range r;
	r = (struct xnu_hostcall_range){ USER_BASE, 0 };
	CK(hc_ioctl(&f, XNU_HOSTCALL_PIN, (unsigned long)&r) == -EINVAL, "pin len==0");
	r = (struct xnu_hostcall_range){ USER_BASE + 4, PAGE_SIZE };
	CK(hc_ioctl(&f, XNU_HOSTCALL_PIN, (unsigned long)&r) == -EINVAL, "pin unaligned va");
	r = (struct xnu_hostcall_range){ ~0ULL - PAGE_SIZE + 1, 2 * PAGE_SIZE };
	CK(hc_ioctl(&f, XNU_HOSTCALL_PIN, (unsigned long)&r) == -EINVAL, "pin va+len overflow");
	r = (struct xnu_hostcall_range){ ~0ULL - PAGE_SIZE + 1, PAGE_SIZE };
	CK(hc_ioctl(&f, XNU_HOSTCALL_PIN, (unsigned long)&r) == -EINVAL, "pin va+len wraps to 0");

	/* 2. Non-dmabuf device VMA -> -EOPNOTSUPP */
	r = (struct xnu_hostcall_range){ 0x30000000UL, 4 * PAGE_SIZE };
	CK(hc_ioctl(&f, XNU_HOSTCALL_PIN, (unsigned long)&r) == -EOPNOTSUPP && ext_db->refs == 1 && ext_db->attachments == 0,
	   "non-dmabuf device VMA refused");

	/* 3. dmabuf VMA with NULL private_data -> -EOPNOTSUPP */
	r = (struct xnu_hostcall_range){ 0x32000000UL, 2 * PAGE_SIZE };
	CK(hc_ioctl(&f, XNU_HOSTCALL_PIN, (unsigned long)&r) == -EOPNOTSUPP, "dmabuf null priv refused");

	/* 4. dmabuf VMA range spilling past vm_end -> -EOPNOTSUPP, no ref leak */
	r = (struct xnu_hostcall_range){ 0x31000000UL, 5 * PAGE_SIZE };
	CK(hc_ioctl(&f, XNU_HOSTCALL_PIN, (unsigned long)&r) == -EOPNOTSUPP && ext_db->refs == 1 && ext_db->attachments == 0,
	   "dmabuf range past vm_end refused");

	/* 5. Range crossing from anon VMA into dmabuf VMA -> -EOPNOTSUPP, no ref leak */
	r = (struct xnu_hostcall_range){ 0x33000000UL, 4 * PAGE_SIZE };
	CK(hc_ioctl(&f, XNU_HOSTCALL_PIN, (unsigned long)&r) == -EOPNOTSUPP && ext_db->refs == 1 && ext_db->attachments == 0,
	   "mixed anon+dmabuf range refused");

	/* 6. dmabuf pin with hc_dev.this_device == NULL -> -EOPNOTSUPP and put_dma_buf */
	struct device *saved_dev = hc_dev.this_device;
	hc_dev.this_device = NULL;
	r = (struct xnu_hostcall_range){ 0x31000000UL, 4 * PAGE_SIZE };
	CK(hc_ioctl(&f, XNU_HOSTCALL_PIN, (unsigned long)&r) == -EOPNOTSUPP && ext_db->refs == 1 && ext_db->attachments == 0,
	   "null hc_dev.this_device puts dmabuf");
	hc_dev.this_device = saved_dev;

	/* 7. dma_buf_attach failure -> error propagated, kfree + dma_buf_put */
	dmabuf_attach_err = -EBUSY;
	CK(hc_ioctl(&f, XNU_HOSTCALL_PIN, (unsigned long)&r) == -EBUSY && ext_db->refs == 1 && ext_db->attachments == 0,
	   "dma_buf_attach error cleans up");
	dmabuf_attach_err = 0;

	/* 8. Successful dmabuf pin (full and sub-range) + unpin */
	r = (struct xnu_hostcall_range){ 0x31001000UL, 2 * PAGE_SIZE };
	CK(hc_ioctl(&f, XNU_HOSTCALL_PIN, (unsigned long)&r) == 0 && ext_db->refs == 2 && ext_db->attachments == 1,
	   "dmabuf sub-range pin attaches");
	CK(hc_ioctl(&f, XNU_HOSTCALL_UNPIN, (unsigned long)&r) == 0 && ext_db->refs == 1 && ext_db->attachments == 0,
	   "dmabuf unpin detaches and puts");
	CK(hc_ioctl(&f, XNU_HOSTCALL_UNPIN, (unsigned long)&r) == -ENOENT, "double unpin returns -ENOENT");

	/* 9. Normal page-backed pin + partial GUP failure + unpin */
	gup_force_ret = 2;
	r = (struct xnu_hostcall_range){ USER_BASE, 4 * PAGE_SIZE };
	CK(hc_ioctl(&f, XNU_HOSTCALL_PIN, (unsigned long)&r) == -EFAULT && unpin_calls == 1 && user_all_clean(),
	   "partial pin unpins obtained pages");
	gup_force_ret = 0;

	CK(hc_ioctl(&f, XNU_HOSTCALL_PIN, (unsigned long)&r) == 0 && user_pages[0].pinned == 1 && user_pages[3].pinned == 1,
	   "normal pin succeeds");
	CK(hc_ioctl(&f, XNU_HOSTCALL_UNPIN, (unsigned long)&r) == 0 && unpin_dirty_calls == 1 &&
	   user_pages[0].dirty == 1 && user_all_clean(),
	   "normal unpin marks dirty and cleans up");

	/* 10. File release cleans up BOTH outstanding dmabuf pin and normal pin */
	r = (struct xnu_hostcall_range){ 0x31000000UL, 4 * PAGE_SIZE };
	CK(hc_ioctl(&f, XNU_HOSTCALL_PIN, (unsigned long)&r) == 0, "leave dmabuf pinned");
	r = (struct xnu_hostcall_range){ USER_BASE, 2 * PAGE_SIZE };
	CK(hc_ioctl(&f, XNU_HOSTCALL_PIN, (unsigned long)&r) == 0, "leave normal pinned");
	CK(ext_db->refs == 2 && ext_db->attachments == 1 && user_pages[0].pinned == 1, "both active before close");

	hc_dev_release(&ino, &f);
	CK(ext_db->refs == 1 && ext_db->attachments == 0 && user_all_clean() && fake_mm.mmap_locked == 0,
	   "release cleans up both dmabuf and normal pins");

	dma_buf_put(ext_db);
	fki_hostcall_exit();
}

int main(void)
{
	test_init_dma_mask();
	test_foreign_dmabuf_export_and_ops();
	test_foreign_error_paths();
	test_pin_unpin_dmabuf_and_normal();
	printf("fki hostcall dmabuf: %s\n", bad ? "FAILED" : "pass");
	return bad;
}
