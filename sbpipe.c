// SPDX-License-Identifier: GPL-2.0
/*
 * sbpipe - character device hoat dong nhu pipe (phat trien tu simplebuf)
 *
 * Moi thiet bi (/dev/sbpipe0, /dev/sbpipe1) co:
 *   - ring buffer rieng, dung luong "capacity" byte
 *   - 1 mutex rieng bao ve: buf, head, count, writers
 *   - 2 wait queue rieng: rq (reader cho du lieu), wq (writer cho cho trong)
 *
 * Bat bien (luon dung khi khong giu lock):
 *   0 <= count <= capacity,  0 <= head < capacity
 *   tail = (head + count) % capacity   (vi tri ghi tiep theo)
 *   writers = so file dang mo voi FMODE_WRITE
 *
 * Hai bien dich "co y gay loi" de chung minh bo test phat hien duoc loi:
 *   -DSBPIPE_BUG_NOLOCK     : bo lock
 *   -DSBPIPE_BUG_SLEEPLOCK  : ngu trong khi dang giu mutex
 * (xem sbpipe_nolock.c, sbpipe_sleeplock.c)
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/mutex.h>
#include <linux/wait.h>
#include <linux/poll.h>
#include <linux/err.h>
#include <linux/version.h>

#define DRV_NAME   "sbpipe"
#define NR_DEVS    2
#define ATOMIC_MAX 64			/* write <= 64 byte: luu tron ven mot lan */
#define CAP_MAX    (1U << 20)

/* class_create() doi chu ky tu kernel 6.4: (owner, name) -> (name) */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
#define sb_class_create(name)	class_create(name)
#else
#define sb_class_create(name)	class_create(THIS_MODULE, name)
#endif

static unsigned int capacity = 4096;
module_param(capacity, uint, 0444);
MODULE_PARM_DESC(capacity, "ring buffer size per device in bytes (64..1048576, default 4096)");

struct sbpipe_dev {
	unsigned char     *buf;
	unsigned int       head;	/* chi so byte cu nhat (doc tu day) */
	unsigned int       count;	/* so byte dang co trong buffer */
	unsigned int       writers;	/* so file dang mo de ghi */
	struct mutex       lock;
	wait_queue_head_t  rq;		/* reader ngu o day */
	wait_queue_head_t  wq;		/* writer ngu o day */
};

static struct sbpipe_dev *sb_devs;
static dev_t sb_devt;
static struct cdev sb_cdev;
static struct class *sb_class;

/* ---- lock helpers (de co the bien dich ban "co y gay loi") ---- */
#if defined(SBPIPE_BUG_NOLOCK)
#define SB_LOCK(d)        ((void)(d), 0)
#define SB_LOCK_UNINT(d)  ((void)(d))
#define SB_UNLOCK(d)      ((void)(d))
#else
#define SB_LOCK(d)        mutex_lock_interruptible(&(d)->lock)
#define SB_LOCK_UNINT(d)  mutex_lock(&(d)->lock)
#define SB_UNLOCK(d)      mutex_unlock(&(d)->lock)
#endif

/*
 * SB_SLEEP: nha lock -> ngu cho den khi cond dung -> lay lai lock.
 * Tra ve 0 (dang giu lock) hoac -ERESTARTSYS (KHONG con giu lock).
 * Dieu kien duoc kiem tra lai boi vong while o noi goi.
 */
#if defined(SBPIPE_BUG_SLEEPLOCK)
/* BUG co y: ngu khi dang giu mutex -> phia danh thuc khong lay duoc lock */
#define SB_SLEEP(d, q, cond)						
({									
	int __r = wait_event_interruptible((q), (cond));		
	if (__r)							
		SB_UNLOCK(d);						
	__r ? -ERESTARTSYS : 0;						
})
#else
#define SB_SLEEP(d, q, cond)						
({									
	int __r;							
	SB_UNLOCK(d);							
	__r = wait_event_interruptible((q), (cond));			
	if (!__r)							
		__r = SB_LOCK(d);					
	__r ? -ERESTARTSYS : 0;						
})
#endif

static int sbpipe_open(struct inode *inode, struct file *filp)
{
	struct sbpipe_dev *d = &sb_devs[iminor(inode) - MINOR(sb_devt)];

	stream_open(inode, filp);	/* luong tuan tu: lseek -> ESPIPE */
	filp->private_data = d;

	SB_LOCK_UNINT(d);
	if (filp->f_mode & FMODE_WRITE)
		d->writers++;
	SB_UNLOCK(d);
	return 0;
}

static int sbpipe_release(struct inode *inode, struct file *filp)
{
	struct sbpipe_dev *d = filp->private_data;

	SB_LOCK_UNINT(d);
	if (filp->f_mode & FMODE_WRITE)
		d->writers--;
	SB_UNLOCK(d);

	/* reader dang ngu phai thay writers == 0 de tra ve EOF */
	if (filp->f_mode & FMODE_WRITE)
		wake_up_interruptible(&d->rq);
	return 0;
}

static ssize_t sbpipe_read(struct file *filp, char __user *ubuf,
			   size_t len, loff_t *ppos)
{
	struct sbpipe_dev *d = filp->private_data;
	size_t n, first;
	int ret;

	if (len == 0)
		return 0;

	if (SB_LOCK(d))
		return -ERESTARTSYS;

	while (d->count == 0) {
		if (d->writers == 0) {		/* het file */
			SB_UNLOCK(d);
			return 0;
		}
		if (filp->f_flags & O_NONBLOCK) {
			SB_UNLOCK(d);
			return -EAGAIN;
		}
		ret = SB_SLEEP(d, d->rq,
			       READ_ONCE(d->count) > 0 ||
			       READ_ONCE(d->writers) == 0);
		if (ret)
			return ret;
	}

	n = min_t(size_t, len, d->count);
	first = min_t(size_t, n, capacity - d->head);

	/* chi cap nhat head/count SAU khi copy thanh cong -> EFAULT khong doi buffer */
	if (copy_to_user(ubuf, d->buf + d->head, first) ||
	    (n > first && copy_to_user(ubuf + first, d->buf, n - first))) {
		SB_UNLOCK(d);
		return -EFAULT;
	}
	d->head = (d->head + n) % capacity;
	d->count -= n;
	SB_UNLOCK(d);

	wake_up_interruptible(&d->wq);		/* da giai phong cho trong */
	return n;
}

static ssize_t sbpipe_write(struct file *filp, const char __user *ubuf,
			    size_t len, loff_t *ppos)
{
	struct sbpipe_dev *d = filp->private_data;
	size_t need, space, n, tail, first;
	int ret;

	if (len == 0)
		return 0;

	/* <= 64 byte: phai du cho cho CA len byte; > 64 byte: chi can 1 byte */
	need = (len <= ATOMIC_MAX) ? len : 1;

	if (SB_LOCK(d))
		return -ERESTARTSYS;

	while ((space = capacity - d->count) < need) {
		if (filp->f_flags & O_NONBLOCK) {
			SB_UNLOCK(d);
			return -EAGAIN;
		}
		ret = SB_SLEEP(d, d->wq, capacity - READ_ONCE(d->count) >= need);
		if (ret)
			return ret;
	}

	n = min_t(size_t, len, space);
	tail = (d->head + d->count) % capacity;
	first = min_t(size_t, n, capacity - tail);

	/* chi tang count SAU khi copy thanh cong */
	if (copy_from_user(d->buf + tail, ubuf, first) ||
	    (n > first && copy_from_user(d->buf, ubuf + first, n - first))) {
		SB_UNLOCK(d);
		return -EFAULT;
	}
	d->count += n;
	SB_UNLOCK(d);

	wake_up_interruptible(&d->rq);		/* da co du lieu moi */
	return n;
}

static __poll_t sbpipe_poll(struct file *filp, poll_table *wait)
{
	struct sbpipe_dev *d = filp->private_data;
	__poll_t mask = 0;

	poll_wait(filp, &d->rq, wait);
	poll_wait(filp, &d->wq, wait);

	SB_LOCK_UNINT(d);
	if ((filp->f_mode & FMODE_READ) && d->count > 0)
		mask |= EPOLLIN | EPOLLRDNORM;
	if ((filp->f_mode & FMODE_READ) && d->count == 0 && d->writers == 0)
		mask |= EPOLLHUP;
	if ((filp->f_mode & FMODE_WRITE) && d->count < capacity)
		mask |= EPOLLOUT | EPOLLWRNORM;
	SB_UNLOCK(d);

	return mask;
}

static const struct file_operations sbpipe_fops = {
	.owner   = THIS_MODULE,	/* rmmod bi tu choi khi con file dang mo */
	.open    = sbpipe_open,
	.release = sbpipe_release,
	.read    = sbpipe_read,
	.write   = sbpipe_write,
	.poll    = sbpipe_poll,
};

static int __init sbpipe_init(void)
{
	int ret, i;

	if (capacity < ATOMIC_MAX || capacity > CAP_MAX) {
		pr_err(DRV_NAME ": capacity must be in [%u, %u]\n", ATOMIC_MAX, CAP_MAX);
		return -EINVAL;
	}

	sb_devs = kcalloc(NR_DEVS, sizeof(*sb_devs), GFP_KERNEL);
	if (!sb_devs)
		return -ENOMEM;

	for (i = 0; i < NR_DEVS; i++) {
		sb_devs[i].buf = kmalloc(capacity, GFP_KERNEL);
		if (!sb_devs[i].buf) {
			ret = -ENOMEM;
			goto err_bufs;
		}
		mutex_init(&sb_devs[i].lock);
		init_waitqueue_head(&sb_devs[i].rq);
		init_waitqueue_head(&sb_devs[i].wq);
	}

	ret = alloc_chrdev_region(&sb_devt, 0, NR_DEVS, DRV_NAME);
	if (ret)
		goto err_bufs;

	cdev_init(&sb_cdev, &sbpipe_fops);
	sb_cdev.owner = THIS_MODULE;
	ret = cdev_add(&sb_cdev, sb_devt, NR_DEVS);
	if (ret)
		goto err_region;

	sb_class = sb_class_create(DRV_NAME);
	if (IS_ERR(sb_class)) {
		ret = PTR_ERR(sb_class);
		goto err_cdev;
	}

	for (i = 0; i < NR_DEVS; i++) {
		struct device *dev = device_create(sb_class, NULL,
				MKDEV(MAJOR(sb_devt), MINOR(sb_devt) + i),
				NULL, DRV_NAME "%d", i);
		if (IS_ERR(dev)) {
			ret = PTR_ERR(dev);
			goto err_devices;
		}
	}

	pr_info(DRV_NAME ": loaded, major=%d capacity=%u\n", MAJOR(sb_devt), capacity);
	return 0;

err_devices:
	while (--i >= 0)
		device_destroy(sb_class, MKDEV(MAJOR(sb_devt), MINOR(sb_devt) + i));
	class_destroy(sb_class);
err_cdev:
	cdev_del(&sb_cdev);
err_region:
	unregister_chrdev_region(sb_devt, NR_DEVS);
err_bufs:
	for (i = 0; i < NR_DEVS; i++)
		kfree(sb_devs[i].buf);
	kfree(sb_devs);
	return ret;
}

static void __exit sbpipe_exit(void)
{
	int i;

	for (i = 0; i < NR_DEVS; i++)
		device_destroy(sb_class, MKDEV(MAJOR(sb_devt), MINOR(sb_devt) + i));
	class_destroy(sb_class);
	cdev_del(&sb_cdev);
	unregister_chrdev_region(sb_devt, NR_DEVS);
	for (i = 0; i < NR_DEVS; i++)
		kfree(sb_devs[i].buf);
	kfree(sb_devs);
	pr_info(DRV_NAME ": unloaded\n");
}

module_init(sbpipe_init);
module_exit(sbpipe_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("sbpipe: pipe-like character device (ring buffer, mutex, wait queue, poll)");