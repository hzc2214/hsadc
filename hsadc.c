#include <linux/module.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/uaccess.h>
#include <linux/kfifo.h>
#include <linux/hrtimer.h>
#include <linux/ktime.h>
#include <linux/wait.h>
#include <linux/sched.h>
#include <linux/mm.h>
#include <linux/interrupt.h>
#include <linux/atomic.h>

#define DEVICE_NAME "hsadc"
#define CLASS_NAME  "hsadc_class"
#define FIFO_SIZE   4096
#define SAMPLES_N   16000
#define BUF_ORDER   3                       /* 2^3 = 8 页 */
#define BUF_BYTES   (PAGE_SIZE << BUF_ORDER) /* 8 页共享缓冲 */

struct shared_buf {
    u32 write_count;
    u16 samples[SAMPLES_N];
};

static int sample_hz = 1000;
module_param(sample_hz, int, 0644);
MODULE_PARM_DESC(sample_hz, "sampling frequency in Hz");

static int batch = 1;
module_param(batch, int, 0644);
MODULE_PARM_DESC(batch, "samples produced per timer tick");

static dev_t dev_num;
static struct cdev hsadc_cdev;
static struct class *hsadc_class;
static struct device *hsadc_device;

static DECLARE_KFIFO(sample_fifo, u16, FIFO_SIZE);
static struct hrtimer sample_timer;
static DECLARE_WAIT_QUEUE_HEAD(read_wq);
static u64 period_ns;
static u16 sample_counter;
static struct shared_buf *shbuf;
static struct tasklet_struct sample_tasklet;   /* 下半部 */
static atomic_t pending_ticks = ATOMIC_INIT(0);

/* 下半部（tasklet）：真正的批量采样处理，从中断上半部下沉到这里 */
static void sample_tasklet_fn(struct tasklet_struct *t)
{
    int ticks = atomic_xchg(&pending_ticks, 0);
    int i, j;

    for (j = 0; j < ticks; j++) {
        for (i = 0; i < batch; i++) {
            u16 val = sample_counter++;
            kfifo_put(&sample_fifo, val);
            shbuf->samples[shbuf->write_count % SAMPLES_N] = val;
            smp_wmb();
            shbuf->write_count++;
        }
    }
    wake_up_interruptible(&read_wq);   /* 处理完一批唤醒读者 */
}

/* 上半部（hrtimer 回调）：只记账 + 触发下半部，尽量短 */
static enum hrtimer_restart sample_callback(struct hrtimer *timer)
{
    atomic_inc(&pending_ticks);
    tasklet_schedule(&sample_tasklet);
    hrtimer_forward_now(timer, ns_to_ktime(period_ns));
    return HRTIMER_RESTART;
}

static ssize_t hsadc_read(struct file *file, char __user *ubuf,
                          size_t count, loff_t *off)
{
    int ret;
    unsigned int copied;

    if (kfifo_is_empty(&sample_fifo)) {
        if (file->f_flags & O_NONBLOCK)
            return -EAGAIN;
        ret = wait_event_interruptible(read_wq, !kfifo_is_empty(&sample_fifo));
        if (ret)
            return ret;
    }
    ret = kfifo_to_user(&sample_fifo, ubuf, count, &copied);
    if (ret)
        return ret;
    return copied;
}

static int hsadc_mmap(struct file *file, struct vm_area_struct *vma)
{
    unsigned long size = vma->vm_end - vma->vm_start;
    unsigned long pfn = virt_to_phys(shbuf) >> PAGE_SHIFT;

    if (size > BUF_BYTES)
        return -EINVAL;
    if (remap_pfn_range(vma, vma->vm_start, pfn, size, vma->vm_page_prot))
        return -EAGAIN;
    return 0;
}

static int hsadc_open(struct inode *inode, struct file *file) { return 0; }
static int hsadc_release(struct inode *inode, struct file *file) { return 0; }

static const struct file_operations fops = {
    .owner   = THIS_MODULE,
    .open    = hsadc_open,
    .release = hsadc_release,
    .read    = hsadc_read,
    .mmap    = hsadc_mmap,
};

static int __init hsadc_init(void)
{
    shbuf = (struct shared_buf *)__get_free_pages(GFP_KERNEL | __GFP_ZERO, BUF_ORDER);
    if (!shbuf)
        return -ENOMEM;

    if (alloc_chrdev_region(&dev_num, 0, 1, DEVICE_NAME) < 0)
        goto err_page;
    cdev_init(&hsadc_cdev, &fops);
    if (cdev_add(&hsadc_cdev, dev_num, 1) < 0)
        goto err_region;
    hsadc_class = class_create(CLASS_NAME);
    if (IS_ERR(hsadc_class))
        goto err_cdev;
    hsadc_device = device_create(hsadc_class, NULL, dev_num, NULL, DEVICE_NAME);
    if (IS_ERR(hsadc_device))
        goto err_class;

    INIT_KFIFO(sample_fifo);
    if (sample_hz < 1) sample_hz = 1;
    period_ns = 1000000000ULL / sample_hz;

    atomic_set(&pending_ticks, 0);
    tasklet_setup(&sample_tasklet, sample_tasklet_fn);

    hrtimer_setup(&sample_timer, sample_callback, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
    hrtimer_start(&sample_timer, ns_to_ktime(period_ns), HRTIMER_MODE_REL);

    printk(KERN_INFO "hsadc: loaded, /dev/%s, %d Hz, mmap ready\n", DEVICE_NAME, sample_hz);
    return 0;

err_class:
    class_destroy(hsadc_class);
err_cdev:
    cdev_del(&hsadc_cdev);
err_region:
    unregister_chrdev_region(dev_num, 1);
err_page:
    free_pages((unsigned long)shbuf, BUF_ORDER);
    return -1;
}

static void __exit hsadc_exit(void)
{
    hrtimer_cancel(&sample_timer);
    tasklet_kill(&sample_tasklet);
    device_destroy(hsadc_class, dev_num);
    class_destroy(hsadc_class);
    cdev_del(&hsadc_cdev);
    unregister_chrdev_region(dev_num, 1);
    free_pages((unsigned long)shbuf, BUF_ORDER);
    printk(KERN_INFO "hsadc: unloaded\n");
}

module_init(hsadc_init);
module_exit(hsadc_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("hzc");
MODULE_DESCRIPTION("hrtimer plus kfifo plus mmap sampling driver");
