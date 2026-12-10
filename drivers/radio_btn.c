/*
 * radio_btn.c - 택트 버튼 커널 드라이버 (SW 디바운싱 + poll() 지원)
 *
 * 디바이스 파일 : /dev/radio_btn
 * 사용 GPIO    : GPIO 23 (Pin 16, 외장 10kΩ 풀업 저항 Active-Low)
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
#include "../include/radio_button.h"

#define DEVICE_NAME        "radio_btn"
#define CLASS_NAME         "radio_btn_cls"
#define PIN_BTN            23
#define SCAN_INTERVAL_MS   10
#define DEBOUNCE_MS        30
#define EVENT_QUEUE_SIZE   32

static void __iomem *gpio_base;
static dev_t dev_num;
static struct cdev btn_cdev;
static struct class *btn_class;

static struct timer_list scan_timer;
static DECLARE_WAIT_QUEUE_HEAD(btn_wq);
static DEFINE_SPINLOCK(btn_lock);

static char event_q[EVENT_QUEUE_SIZE];
static int q_head, q_tail;
static int raw_state = 1;
static int stable_state = 1;
static unsigned long changed_at;
static unsigned long pressed_at;
static bool warned;
static bool reset_sent;
static unsigned int setup_ms = 3000;
static unsigned int reset_ms = 10000;
module_param(setup_ms, uint, 0444);
module_param(reset_ms, uint, 0444);

static int push_event(char event)
{
    int next = (q_head + 1) % EVENT_QUEUE_SIZE;

    if (next == q_tail)
        return 0;
    event_q[q_head] = event;
    q_head = next;
    return 1;
}

static void btn_scan_cb(struct timer_list *t)
{
    int curr = bcm_gpio_read(gpio_base, PIN_BTN);
    int woke = 0;
    unsigned long flags;
    unsigned long now = jiffies;
    unsigned long duration;
    int held = -1;
    char event;

    spin_lock_irqsave(&btn_lock, flags);
    if (curr != raw_state) {
        raw_state = curr;
        changed_at = now;
    }
    if (stable_state != raw_state &&
        time_after_eq(now, changed_at + msecs_to_jiffies(DEBOUNCE_MS))) {
        stable_state = raw_state;
        if (!stable_state) {
            pressed_at = changed_at;
            warned = reset_sent = false;
        } else {
            held = 0;
        }
    }
    if (!stable_state && !raw_state)
        held = 1;
    if (held >= 0) {
        duration = (held ? now : changed_at) - pressed_at;
        event = radio_button_event(duration, held, warned, reset_sent,
                                   msecs_to_jiffies(setup_ms),
                                   msecs_to_jiffies(reset_ms - 500),
                                   msecs_to_jiffies(reset_ms));
        if (event) {
            woke = push_event(event);
            if (woke && event == BTN_EVENT_RESET)
                reset_sent = true;
            if (woke && event == BTN_EVENT_WARN)
                warned = true;
        }
    }
    spin_unlock_irqrestore(&btn_lock, flags);

    if (woke)
        wake_up_interruptible(&btn_wq);

    mod_timer(&scan_timer, jiffies + msecs_to_jiffies(SCAN_INTERVAL_MS));
}

static ssize_t btn_read(struct file *file, char __user *buf,
                        size_t len, loff_t *off)
{
    char ev;
    unsigned long flags;
    int ret;

    if (len == 0) return 0;

    if (file->f_flags & O_NONBLOCK) {
        spin_lock_irqsave(&btn_lock, flags);
        if (q_head == q_tail) {
            spin_unlock_irqrestore(&btn_lock, flags);
            return -EAGAIN;
        }
        ev = event_q[q_tail];
        q_tail = (q_tail + 1) % EVENT_QUEUE_SIZE;
        spin_unlock_irqrestore(&btn_lock, flags);
    } else {
        ret = wait_event_interruptible(btn_wq, q_head != q_tail);
        if (ret) return ret;
        spin_lock_irqsave(&btn_lock, flags);
        if (q_head == q_tail) {
            spin_unlock_irqrestore(&btn_lock, flags);
            return 0;
        }
        ev = event_q[q_tail];
        q_tail = (q_tail + 1) % EVENT_QUEUE_SIZE;
        spin_unlock_irqrestore(&btn_lock, flags);
    }

    if (copy_to_user(buf, &ev, 1))
        return -EFAULT;
    return 1;
}

static __poll_t btn_poll(struct file *file, poll_table *wait)
{
    __poll_t mask = 0;
    unsigned long flags;

    poll_wait(file, &btn_wq, wait);
    spin_lock_irqsave(&btn_lock, flags);
    if (q_head != q_tail)
        mask |= EPOLLIN | EPOLLRDNORM;
    spin_unlock_irqrestore(&btn_lock, flags);
    return mask;
}

static int btn_open(struct inode *inode, struct file *file) { return 0; }
static int btn_release(struct inode *inode, struct file *file) { return 0; }

static const struct file_operations btn_fops = {
    .owner   = THIS_MODULE,
    .open    = btn_open,
    .release = btn_release,
    .read    = btn_read,
    .poll    = btn_poll,
};

static int __init radio_btn_init(void)
{
    int ret;

    if (setup_ms < 500 || reset_ms > 60500 || reset_ms <= setup_ms + 500)
        return -EINVAL;

    gpio_base = ioremap(BCM2711_GPIO_BASE, BCM2711_GPIO_SIZE);
    if (!gpio_base)
        return -ENOMEM;

    bcm_gpio_set_input(gpio_base, PIN_BTN);
    raw_state = bcm_gpio_read(gpio_base, PIN_BTN);
    stable_state = 1;
    changed_at = jiffies;
    q_head = q_tail = 0;

    ret = alloc_chrdev_region(&dev_num, 0, 1, DEVICE_NAME);
    if (ret < 0)
        goto err_unmap;

    cdev_init(&btn_cdev, &btn_fops);
    ret = cdev_add(&btn_cdev, dev_num, 1);
    if (ret < 0)
        goto err_chrdev;

    btn_class = RADIO_CLASS_CREATE(CLASS_NAME);
    if (IS_ERR(btn_class)) {
        ret = PTR_ERR(btn_class);
        goto err_cdev;
    }

    if (IS_ERR(device_create(btn_class, NULL, dev_num, NULL, DEVICE_NAME))) {
        ret = -ENOMEM;
        goto err_class;
    }

    timer_setup(&scan_timer, btn_scan_cb, 0);
    mod_timer(&scan_timer, jiffies + msecs_to_jiffies(SCAN_INTERVAL_MS));

    pr_info("radio_btn: 로드 완료 (/dev/%s)\n", DEVICE_NAME);
    return 0;

err_class:
    class_destroy(btn_class);
err_cdev:
    cdev_del(&btn_cdev);
err_chrdev:
    unregister_chrdev_region(dev_num, 1);
err_unmap:
    iounmap(gpio_base);
    return ret;
}

static void __exit radio_btn_exit(void)
{
    RADIO_DEL_TIMER_SYNC(&scan_timer);
    device_destroy(btn_class, dev_num);
    class_destroy(btn_class);
    cdev_del(&btn_cdev);
    unregister_chrdev_region(dev_num, 1);
    iounmap(gpio_base);
    pr_info("radio_btn: 언로드 완료\n");
}

module_init(radio_btn_init);
module_exit(radio_btn_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("KNU Embedded Systems Team");
MODULE_DESCRIPTION("BCM2711 Direct Register Tact Button Driver");
