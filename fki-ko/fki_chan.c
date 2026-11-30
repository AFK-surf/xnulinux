// SPDX-License-Identifier: GPL-2.0-only
/*
 * Byte channels between the foreign kernel and Linux user processes (fki.h): /dev/xnu-chan0, /dev/xnu-chan1.
 *
 * A channel is two rings of bytes, one each way, each with one producer and one consumer. A ring's head is its
 * producer's to move and its tail its consumer's, so neither side waits for the other to move bytes: the foreign
 * kernel's calls (fki_chan_read, fki_chan_write) run with interrupts off and let no Linux run. The device has one
 * reader and one writer at a time (rd, wr); the foreign kernel sees to its own.
 *
 * What the other side may be waiting for is said when it happens, and only then: bytes into a ring that was empty, room
 * in one that was full, an end opening or closing. To the device's sleepers that is a wakeup, to the foreign kernel a
 * host event (fki_event_raise). Each side moves its own index, then (smp_mb) reads the other's: of a consumer that
 * finds its ring empty and a producer that adds to it, at least one sees what the other did.
 *
 * The ends' state changes, and a producer's head moves, under the channel's spinlock. Bytes become readable only while
 * the end that reads them is open, and an end opens with its ring's tail brought up to the head: it never reads what
 * was written before it opened.
 */
#include "fki.h"
#include "fki_internal.h"
#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include <linux/wait.h>

#define CHAN_RING (1U << 18)		/* bytes each way; a power of two: the indices run free, as u32 */

struct chan_ring {
	u8 *buf;
	u32 head ____cacheline_aligned_in_smp;	/* bytes written, ever: the producer's */
	u32 tail ____cacheline_aligned_in_smp;	/* bytes read, ever: the consumer's */
};

#define ST_DEV		(1U << 0)	/* the device is open */
#define ST_FOREIGN	(1U << 1)	/* the foreign kernel's end is open */
#define ST_DEV_MET	(1U << 2)	/* since the device opened, the foreign end has been open */
#define ST_FOREIGN_MET	(1U << 3)	/* since the foreign end opened, the device has been open */

struct chan {
	struct chan_ring in, out;	/* to the foreign kernel, from it */
	raw_spinlock_t lock;
	unsigned int state;		/* ST_*: written under lock */
	wait_queue_head_t wait;		/* the device's readers, writers and pollers */
	struct mutex rd, wr;
	struct miscdevice dev;
	char name[24];
};
static struct chan chans[FKI_CHANNELS];

static u32 ring_bytes(const struct chan_ring *r)
{
	return smp_load_acquire(&r->head) - READ_ONCE(r->tail);
}

static u32 ring_room(const struct chan_ring *r)
{
	return CHAN_RING - (READ_ONCE(r->head) - smp_load_acquire(&r->tail));
}

/* An end that was open and whose other end, having been open with it, has closed: it reads the end of the stream */
static bool chan_hup(unsigned int state, unsigned int other, unsigned int met)
{
	return (state & (other | met)) == met;
}

/* Open an end, whose ring to read starts empty. -EBUSY: it is open. */
static int chan_end_open(struct chan *c, unsigned int end, unsigned int other, struct chan_ring *rx)
{
	unsigned long flags;
	int err = -EBUSY;

	raw_spin_lock_irqsave(&c->lock, flags);
	if (!(c->state & end)) {
		WRITE_ONCE(rx->tail, rx->head);
		WRITE_ONCE(c->state, c->state | end | (c->state & other ? ST_DEV_MET | ST_FOREIGN_MET : 0));
		err = 0;
	}
	raw_spin_unlock_irqrestore(&c->lock, flags);
	return err;
}

static void chan_end_close(struct chan *c, unsigned int end)
{
	unsigned long flags;

	raw_spin_lock_irqsave(&c->lock, flags);
	WRITE_ONCE(c->state, c->state & ~end);
	raw_spin_unlock_irqrestore(&c->lock, flags);
}

/* The producer's: the n bytes it put at r's head become readable, when the end that reads them is open */
static int chan_publish(struct chan *c, struct chan_ring *r, unsigned int reader, u32 n)
{
	unsigned long flags;
	int err = -EPIPE;

	raw_spin_lock_irqsave(&c->lock, flags);
	if (c->state & reader) {
		smp_store_release(&r->head, r->head + n);
		err = 0;
	}
	raw_spin_unlock_irqrestore(&c->lock, flags);
	return err;
}

/* ---- the device's side ---- */

/* The foreign kernel may be waiting for what the device's side just did */
static void chan_event(struct chan *c)
{
	if (READ_ONCE(c->state) & ST_FOREIGN)
		fki_event_raise(FKI_EVENT_CHAN(c - chans));
}

static bool chan_dev_readable(struct chan *c)
{
	unsigned int state = READ_ONCE(c->state);	/* before the ring: what the foreign end wrote before it closed is read first */

	return ring_bytes(&c->out) || chan_hup(state, ST_FOREIGN, ST_DEV_MET);
}

static bool chan_dev_writable(struct chan *c)	/* or the write is refused: no reason to wait either way */
{
	return ring_room(&c->in) || !(READ_ONCE(c->state) & ST_FOREIGN);
}

static ssize_t chan_dev_read(struct file *f, char __user *buf, size_t n, loff_t *off)
{
	struct chan *c = f->private_data;
	struct chan_ring *r = &c->out;
	u32 tail, k, o, first;
	ssize_t ret;

	if (!n)
		return 0;
	ret = mutex_lock_interruptible(&c->rd);
	if (ret)
		return ret;
	for (;;) {
		unsigned int state = READ_ONCE(c->state);

		k = ring_bytes(r);
		if (k)
			break;
		ret = 0;
		if (chan_hup(state, ST_FOREIGN, ST_DEV_MET))
			goto out;
		ret = -EAGAIN;
		if (f->f_flags & O_NONBLOCK)
			goto out;
		ret = wait_event_interruptible(c->wait, chan_dev_readable(c));
		if (ret)
			goto out;
	}
	tail = r->tail;
	k = min_t(size_t, k, n);
	o = tail & (CHAN_RING - 1);
	first = min(k, CHAN_RING - o);
	ret = -EFAULT;
	if (copy_to_user(buf, r->buf + o, first) || copy_to_user(buf + first, r->buf, k - first))
		goto out;
	smp_store_release(&r->tail, tail + k);
	smp_mb();
	if (READ_ONCE(r->head) - tail == CHAN_RING)	/* it was full */
		chan_event(c);
	ret = k;
out:
	mutex_unlock(&c->rd);
	return ret;
}

/* All of it, waiting for room, unless the file does not block: then what fits now. */
static ssize_t chan_dev_write(struct file *f, const char __user *buf, size_t n, loff_t *off)
{
	struct chan *c = f->private_data;
	struct chan_ring *r = &c->in;
	size_t done = 0;
	ssize_t ret;

	ret = mutex_lock_interruptible(&c->wr);
	if (ret)
		return ret;
	while (done < n) {
		u32 head = r->head, k, o, first;

		ret = -EPIPE;
		if (!(READ_ONCE(c->state) & ST_FOREIGN))
			break;
		k = min_t(size_t, n - done, ring_room(r));
		if (!k) {
			ret = -EAGAIN;
			if (f->f_flags & O_NONBLOCK)
				break;
			ret = wait_event_interruptible(c->wait, chan_dev_writable(c));
			if (ret)
				break;
			continue;
		}
		o = head & (CHAN_RING - 1);
		first = min(k, CHAN_RING - o);
		ret = -EFAULT;
		if (copy_from_user(r->buf + o, buf + done, first) || copy_from_user(r->buf, buf + done + first, k - first))
			break;
		ret = chan_publish(c, r, ST_FOREIGN, k);
		if (ret)
			break;
		done += k;
		smp_mb();
		if (READ_ONCE(r->tail) == head)		/* it was empty */
			chan_event(c);
	}
	mutex_unlock(&c->wr);
	return done ? (ssize_t)done : ret;
}

static __poll_t chan_dev_poll(struct file *f, poll_table *pt)
{
	struct chan *c = f->private_data;
	unsigned int state;
	__poll_t mask = 0;

	poll_wait(f, &c->wait, pt);
	smp_mb();	/* on the queue, then the state and the rings: chan_wake() looks at the queue after they changed */
	state = READ_ONCE(c->state);
	if (ring_bytes(&c->out))
		mask |= EPOLLIN | EPOLLRDNORM;
	if ((state & ST_FOREIGN) && ring_room(&c->in))
		mask |= EPOLLOUT | EPOLLWRNORM;
	if (chan_hup(state, ST_FOREIGN, ST_DEV_MET))
		mask |= EPOLLHUP;
	return mask;
}

static int chan_dev_open(struct inode *i, struct file *f)
{
	struct chan *c = container_of(f->private_data, struct chan, dev);	/* misc_open() left the miscdevice there */
	int err = chan_end_open(c, ST_DEV, ST_FOREIGN, &c->out);

	if (err)
		return err;
	f->private_data = c;
	chan_event(c);
	return stream_open(i, f);
}

static int chan_dev_release(struct inode *i, struct file *f)
{
	struct chan *c = f->private_data;

	chan_end_close(c, ST_DEV | ST_DEV_MET);
	chan_event(c);
	return 0;
}

static const struct file_operations chan_fops = {
	.owner = THIS_MODULE,
	.open = chan_dev_open,
	.release = chan_dev_release,
	.read = chan_dev_read,
	.write = chan_dev_write,
	.poll = chan_dev_poll,
};

/* ---- the foreign kernel's side ---- */

static void chan_wake_body(void *p)
{
	struct chan *c = p;

	wake_up_interruptible(&c->wait);
}

/*
 * The device's sleepers may be waiting for what the foreign kernel just did. From inside fki_enter() the wakeup runs on
 * a stack of Linux's, as fki_hostcall() wakes its service: what it calls (a poller's callback, the scheduler) is not
 * for the foreign kernel's stack.
 */
static void chan_wake(struct chan *c)
{
	if (!wq_has_sleeper(&c->wait))
		return;
	if (irqs_disabled())
		fki_linux_runs_ext(chan_wake_body, c);
	else
		chan_wake_body(c);
}

int fki_chan_open(unsigned int chan)
{
	struct chan *c = &chans[chan < FKI_CHANNELS ? chan : 0];
	int err;

	if (chan >= FKI_CHANNELS)
		return -ENODEV;
	err = chan_end_open(c, ST_FOREIGN, ST_DEV, &c->in);
	if (!err)
		chan_wake(c);
	return err;
}
EXPORT_SYMBOL(fki_chan_open);

void fki_chan_close(unsigned int chan)
{
	if (chan >= FKI_CHANNELS)
		return;
	chan_end_close(&chans[chan], ST_FOREIGN | ST_FOREIGN_MET);
	chan_wake(&chans[chan]);
}
EXPORT_SYMBOL(fki_chan_close);

long fki_chan_read(unsigned int chan, void *buf, unsigned long len)
{
	struct chan *c = &chans[chan < FKI_CHANNELS ? chan : 0];
	struct chan_ring *r = &c->in;
	u32 tail = r->tail, k, o, first;

	if (chan >= FKI_CHANNELS)
		return -ENODEV;
	if (!(READ_ONCE(c->state) & ST_FOREIGN))
		return -EBADF;
	k = min_t(unsigned long, len, ring_bytes(r));
	if (!k)
		return 0;
	o = tail & (CHAN_RING - 1);
	first = min(k, CHAN_RING - o);
	memcpy(buf, r->buf + o, first);
	memcpy(buf + first, r->buf, k - first);
	smp_store_release(&r->tail, tail + k);
	smp_mb();
	if (READ_ONCE(r->head) - tail == CHAN_RING)	/* it was full */
		chan_wake(c);
	return k;
}
EXPORT_SYMBOL(fki_chan_read);

long fki_chan_write(unsigned int chan, const void *buf, unsigned long len)
{
	struct chan *c = &chans[chan < FKI_CHANNELS ? chan : 0];
	struct chan_ring *r = &c->out;
	unsigned int state = READ_ONCE(c->state);
	u32 head = r->head, k, o, first;
	int err;

	if (chan >= FKI_CHANNELS)
		return -ENODEV;
	if (!(state & ST_FOREIGN))
		return -EBADF;
	if (!(state & ST_DEV))
		return -EPIPE;
	k = min_t(unsigned long, len, ring_room(r));
	if (!k)
		return 0;
	o = head & (CHAN_RING - 1);
	first = min(k, CHAN_RING - o);
	memcpy(r->buf + o, buf, first);
	memcpy(r->buf, buf + first, k - first);
	err = chan_publish(c, r, ST_DEV, k);
	if (err)
		return err;
	smp_mb();
	if (READ_ONCE(r->tail) == head)			/* it was empty */
		chan_wake(c);
	return k;
}
EXPORT_SYMBOL(fki_chan_write);

unsigned int fki_chan_state(unsigned int chan, unsigned long *in, unsigned long *out)
{
	unsigned int state;

	*in = *out = 0;
	if (chan >= FKI_CHANNELS)
		return 0;
	state = READ_ONCE(chans[chan].state);	/* before the rings: with FKI_CHAN_HUP, *in is all there will be to read */
	if (!(state & ST_FOREIGN))
		return 0;
	*in = ring_bytes(&chans[chan].in);
	if (state & ST_DEV)
		*out = ring_room(&chans[chan].out);
	return (state & ST_DEV ? FKI_CHAN_OPEN : 0) | (chan_hup(state, ST_DEV, ST_FOREIGN_MET) ? FKI_CHAN_HUP : 0);
}
EXPORT_SYMBOL(fki_chan_state);

/* ---- module init / exit ---- */

void fki_chan_exit(void)
{
	struct chan *c;

	for (c = chans; c < chans + FKI_CHANNELS; c++) {
		if (c->dev.this_device)
			misc_deregister(&c->dev);
		c->dev.this_device = NULL;
		vfree(c->in.buf);
		vfree(c->out.buf);
		c->in.buf = c->out.buf = NULL;
	}
}

int fki_chan_init(void)
{
	struct chan *c;
	int err;

	for (c = chans; c < chans + FKI_CHANNELS; c++) {
		raw_spin_lock_init(&c->lock);
		init_waitqueue_head(&c->wait);
		mutex_init(&c->rd);
		mutex_init(&c->wr);
		c->in.buf = vzalloc(CHAN_RING);
		c->out.buf = vzalloc(CHAN_RING);
		err = -ENOMEM;
		if (!c->in.buf || !c->out.buf)
			goto fail;
		snprintf(c->name, sizeof(c->name), "xnu-chan%d", (int)(c - chans));
		c->dev.minor = MISC_DYNAMIC_MINOR;
		c->dev.name = c->name;
		c->dev.fops = &chan_fops;
		c->dev.mode = 0600;
		err = misc_register(&c->dev);
		if (err) {
			c->dev.this_device = NULL;
			goto fail;
		}
	}
	return 0;
fail:
	fki_chan_exit();
	return err;
}
