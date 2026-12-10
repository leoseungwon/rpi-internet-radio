/*
 * radio_rotary.c - 로터리 인코더 커널 드라이버 (가점 부품 +5점)
 *
 * 디바이스 파일 : /dev/radio_rotary
 * 사용 GPIO    : CLK=5 (Pin 29), DT=6 (Pin 31), SW=13 (Pin 33)
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/uaccess.h>
#include <linux/timer.h>
#include <linux/jiffies.h>
#include <linux/wait.h>
#include <linux/poll.h>
#include <linux/spinlock.h>

#include "../include/bcm2711_gpio.h"
#include "../include/radio_ioctl.h"

#define DEVICE_NAME         "radio_rotary"
#define CLASS_NAME          "radio_rotary_cls"

#define PIN_CLK             5
#define PIN_DT              6
#define PIN_SW              13

#define SCAN_INTERVAL_MS    2
#define SW_DEBOUNCE_MS      180
#define STEPS_PER_DETENT    4
#define EVENT_QUEUE_SIZE    64

static const int rotary_pins[] = { PIN_CLK, PIN_DT, PIN_SW };
static u8 saved_pulls[ARRAY_SIZE(rotary_pins)];

static const s8 gray_table[16] = {
     0, +1, -1,  0,
    -1,  0,  0, +1,
    +1,  0,  0, -1,
     0, -1, +1,  0
};

static void __iomem *gpio_base;
static dev_t dev_num;
static struct cdev rot_cdev;
static struct class *rot_class;

static struct timer_list scan_timer;
static DECLARE_WAIT_QUEUE_HEAD(rot_wq);
static DEFINE_SPINLOCK(rot_lock);

static char event_q[EVENT_QUEUE_SIZE];
static int q_head, q_tail;
static u8 prev_ab;
static int step_accum;
static int prev_sw = 1;
static unsigned long last_sw_jiffies;

static void queue_push_locked(char ev)
{
    int next = (q_head + 1) % EVENT_QUEUE_SIZE;
    if (next != q_tail) {
        event_q[q_head] = ev;
        q_head = next;
    }
}

static void rotary_scan_cb(struct timer_list *t)
{
    int clk = bcm_gpio_read(gpio_base, PIN_CLK);
    int dt  = bcm_gpio_read(gpio_base, PIN_DT);
    int sw  = bcm_gpio_read(gpio_base, PIN_SW);
    u8 curr_ab = (u8)((clk << 1) | dt);
    int woke = 0;
    unsigned long flags;

    spin_lock_irqsave(&rot_lock, flags);

    if (curr_ab != prev_ab) {
        s8 delta = gray_table[(prev_ab << 2) | curr_ab];
        prev_ab = curr_ab;
        step_accum += delta;

        if (step_accum >= STEPS_PER_DETENT) {
            queue_push_locked(ROT_EVENT_CW);
            step_accum = 0;
            woke = 1;
        } else if (step_accum <= -STEPS_PER_DETENT) {
            queue_push_locked(ROT_EVENT_CCW);
            step_accum = 0;
            woke = 1;
        }
    }

    if (prev_sw == 1 && sw == 0) {
        if (time_after(jiffies, last_sw_jiffies + msecs_to_jiffies(SW_DEBOUNCE_MS))) {
            last_sw_jiffies = jiffies;
            queue_push_locked(ROT_EVENT_PUSH);
            woke = 1;
        }
    }
    prev_sw = sw;

    spin_unlock_irqrestore(&rot_lock, flags);

    if (woke)
        wake_up_interruptible(&rot_wq);

    mod_timer(&scan_timer, jiffies + msecs_to_jiffies(SCAN_INTERVAL_MS));
}

static ssize_t rot_read(struct file *file, char __user *buf,
                        size_t len, loff_t *off)
{
    char ev;
    unsigned long flags;
    int ret;

    if (len == 0)
        return 0;

    if (file->f_flags & O_NONBLOCK) {
        spin_lock_irqsave(&rot_lock, flags);
        if (q_head == q_tail) {
            spin_unlock_irqrestore(&rot_lock, flags);
            return -EAGAIN;
        }
        ev = event_q[q_tail];
        q_tail = (q_tail + 1) % EVENT_QUEUE_SIZE;
        spin_unlock_irqrestore(&rot_lock, flags);
    } else {
        ret = wait_event_interruptible(rot_wq, q_head != q_tail);
        if (ret)
            return ret;
        spin_lock_irqsave(&rot_lock, flags);
        if (q_head == q_tail) {
            spin_unlock_irqrestore(&rot_lock, flags);
            return 0;
        }
        ev = event_q[q_tail];
        q_tail = (q_tail + 1) % EVENT_QUEUE_SIZE;
        spin_unlock_irqrestore(&rot_lock, flags);
    }

    if (copy_to_user(buf, &ev, 1))
        return -EFAULT;
    return 1;
}

static __poll_t rot_poll(struct file *file, poll_table *wait)
{
    __poll_t mask = 0;
    unsigned long flags;

    poll_wait(file, &rot_wq, wait);
    spin_lock_irqsave(&rot_lock, flags);
    if (q_head != q_tail)
        mask |= EPOLLIN | EPOLLRDNORM;
    spin_unlock_irqrestore(&rot_lock, flags);
    return mask;
}

static int rot_open(struct inode *inode, struct file *file) { return 0; }
static int rot_release(struct inode *inode, struct file *file) { return 0; }

static const struct file_operations rot_fops = {
    .owner   = THIS_MODULE,
    .open    = rot_open,
    .release = rot_release,
    .read    = rot_read,
    .poll    = rot_poll,
};

static void rotary_restore_pulls(void)
{
    size_t i;

    for (i = 0; i < ARRAY_SIZE(rotary_pins); i++)
        bcm_gpio_set_pull(gpio_base, rotary_pins[i], saved_pulls[i]);
}

static int __init radio_rotary_init(void)
{
    size_t i;
    int ret;

    gpio_base = ioremap(BCM2711_GPIO_BASE, BCM2711_GPIO_SIZE);
    if (!gpio_base)
        return -ENOMEM;

    for (i = 0; i < ARRAY_SIZE(rotary_pins); i++) {
        bcm_gpio_set_input(gpio_base, rotary_pins[i]);
        saved_pulls[i] = bcm_gpio_set_pull(gpio_base, rotary_pins[i],
                                          BCM2711_PULL_UP);
    }

    prev_ab = (u8)((bcm_gpio_read(gpio_base, PIN_CLK) << 1) |
                    bcm_gpio_read(gpio_base, PIN_DT));
    prev_sw = bcm_gpio_read(gpio_base, PIN_SW);
    last_sw_jiffies = jiffies;
    q_head = q_tail = 0;
    step_accum = 0;

    ret = alloc_chrdev_region(&dev_num, 0, 1, DEVICE_NAME);
    if (ret < 0)
        goto err_unmap;

    cdev_init(&rot_cdev, &rot_fops);
    ret = cdev_add(&rot_cdev, dev_num, 1);
    if (ret < 0)
        goto err_chrdev;

    rot_class = RADIO_CLASS_CREATE(CLASS_NAME);
    if (IS_ERR(rot_class)) {
        ret = PTR_ERR(rot_class);
        goto err_cdev;
    }

    if (IS_ERR(device_create(rot_class, NULL, dev_num, NULL, DEVICE_NAME))) {
        ret = -ENOMEM;
        goto err_class;
    }

    timer_setup(&scan_timer, rotary_scan_cb, 0);
    mod_timer(&scan_timer, jiffies + msecs_to_jiffies(SCAN_INTERVAL_MS));

    pr_info("radio_rotary: 로드 완료 (/dev/%s)\n", DEVICE_NAME);
    return 0;

err_class:
    class_destroy(rot_class);
err_cdev:
    cdev_del(&rot_cdev);
err_chrdev:
    unregister_chrdev_region(dev_num, 1);
err_unmap:
    rotary_restore_pulls();
    iounmap(gpio_base);
    return ret;
}

static void __exit radio_rotary_exit(void)
{
    RADIO_DEL_TIMER_SYNC(&scan_timer);
    device_destroy(rot_class, dev_num);
    class_destroy(rot_class);
    cdev_del(&rot_cdev);
    unregister_chrdev_region(dev_num, 1);
    rotary_restore_pulls();
    iounmap(gpio_base);
    pr_info("radio_rotary: 언로드 완료\n");
}

module_init(radio_rotary_init);
module_exit(radio_rotary_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("KNU Embedded Systems Team");
MODULE_DESCRIPTION("BCM2711 Direct Register Rotary Encoder Driver (+5 Bonus)");
