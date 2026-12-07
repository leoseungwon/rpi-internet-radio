/*
 * radio_buzzer.c - 액티브 부저 비동기 패턴 커널 드라이버 (가점 부품 +5점)
 *
 * 디바이스 파일 : /dev/radio_buzzer
 * 사용 GPIO    : GPIO 18 (Pin 12)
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
#include <linux/spinlock.h>

#include "../include/bcm2711_gpio.h"
#include "../include/radio_ioctl.h"

#define DEVICE_NAME  "radio_buzzer"
#define CLASS_NAME   "radio_buzzer_cls"
#define PIN_BUZZER   18

enum buz_mode { MODE_IDLE = 0, MODE_CLICK, MODE_ALARM, MODE_WARN };

static void __iomem *gpio_base;
static dev_t dev_num;
static struct cdev buz_cdev;
static struct class *buz_class;

static struct timer_list buz_timer;
static DEFINE_SPINLOCK(buz_lock);
static enum buz_mode cur_mode = MODE_IDLE;
static int cur_step;

static void buzzer_timer_cb(struct timer_list *t)
{
    unsigned long flags;

    spin_lock_irqsave(&buz_lock, flags);
    switch (cur_mode) {
    case MODE_CLICK:
        bcm_gpio_write(gpio_base, PIN_BUZZER, 0);
        cur_mode = MODE_IDLE;
        break;
    case MODE_ALARM:
        cur_step++;
        if (cur_step >= 300) {
            bcm_gpio_write(gpio_base, PIN_BUZZER, 0);
            cur_mode = MODE_IDLE;
        } else {
            bcm_gpio_write(gpio_base, PIN_BUZZER, (cur_step % 2 == 0) ? 1 : 0);
            mod_timer(&buz_timer, jiffies + msecs_to_jiffies(200));
        }
        break;
    case MODE_WARN:
        cur_step++;
        if (cur_step == 1) {
            bcm_gpio_write(gpio_base, PIN_BUZZER, 0);
            mod_timer(&buz_timer, jiffies + msecs_to_jiffies(200));
        } else if (cur_step == 2) {
            bcm_gpio_write(gpio_base, PIN_BUZZER, 1);
            mod_timer(&buz_timer, jiffies + msecs_to_jiffies(400));
        } else {
            bcm_gpio_write(gpio_base, PIN_BUZZER, 0);
            cur_mode = MODE_IDLE;
        }
        break;
    default:
        bcm_gpio_write(gpio_base, PIN_BUZZER, 0);
        cur_mode = MODE_IDLE;
        break;
    }
    spin_unlock_irqrestore(&buz_lock, flags);
}

static void buzzer_start_pattern(enum buz_mode mode)
{
    unsigned long flags;

    spin_lock_irqsave(&buz_lock, flags);
    cur_mode = mode;
    cur_step = 0;
    switch (mode) {
    case MODE_IDLE:
        bcm_gpio_write(gpio_base, PIN_BUZZER, 0);
        RADIO_DEL_TIMER(&buz_timer);
        break;
    case MODE_CLICK:
        bcm_gpio_write(gpio_base, PIN_BUZZER, 1);
        mod_timer(&buz_timer, jiffies + msecs_to_jiffies(40));
        break;
    case MODE_ALARM:
        bcm_gpio_write(gpio_base, PIN_BUZZER, 1);
        mod_timer(&buz_timer, jiffies + msecs_to_jiffies(200));
        break;
    case MODE_WARN:
        bcm_gpio_write(gpio_base, PIN_BUZZER, 1);
        mod_timer(&buz_timer, jiffies + msecs_to_jiffies(400));
        break;
    }
    spin_unlock_irqrestore(&buz_lock, flags);
}

static long buz_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
    switch (cmd) {
    case BUZ_IOCTL_STOP:  buzzer_start_pattern(MODE_IDLE);  return 0;
    case BUZ_IOCTL_CLICK: buzzer_start_pattern(MODE_CLICK); return 0;
    case BUZ_IOCTL_ALARM: buzzer_start_pattern(MODE_ALARM); return 0;
    case BUZ_IOCTL_WARN:  buzzer_start_pattern(MODE_WARN);  return 0;
    default: return -EINVAL;
    }
}

static ssize_t buz_write(struct file *file, const char __user *buf,
                         size_t len, loff_t *off)
{
    char ch;
    if (len == 0) return 0;
    if (copy_from_user(&ch, buf, 1)) return -EFAULT;
    if (ch == '0')      buzzer_start_pattern(MODE_IDLE);
    else if (ch == '1') buzzer_start_pattern(MODE_CLICK);
    else if (ch == '2') buzzer_start_pattern(MODE_ALARM);
    else if (ch == '3') buzzer_start_pattern(MODE_WARN);
    return len;
}

static int buz_open(struct inode *inode, struct file *file) { return 0; }
static int buz_release(struct inode *inode, struct file *file) { return 0; }

static const struct file_operations buz_fops = {
    .owner          = THIS_MODULE,
    .open           = buz_open,
    .release        = buz_release,
    .write          = buz_write,
    .unlocked_ioctl = buz_ioctl,
};

static int __init radio_buzzer_init(void)
{
    int ret;

    gpio_base = ioremap(BCM2711_GPIO_BASE, BCM2711_GPIO_SIZE);
    if (!gpio_base)
        return -ENOMEM;

    bcm_gpio_set_output(gpio_base, PIN_BUZZER);
    bcm_gpio_write(gpio_base, PIN_BUZZER, 0);
    timer_setup(&buz_timer, buzzer_timer_cb, 0);

    ret = alloc_chrdev_region(&dev_num, 0, 1, DEVICE_NAME);
    if (ret < 0)
        goto err_unmap;

    cdev_init(&buz_cdev, &buz_fops);
    ret = cdev_add(&buz_cdev, dev_num, 1);
    if (ret < 0)
        goto err_chrdev;

    buz_class = RADIO_CLASS_CREATE(CLASS_NAME);
    if (IS_ERR(buz_class)) {
        ret = PTR_ERR(buz_class);
        goto err_cdev;
    }

    if (IS_ERR(device_create(buz_class, NULL, dev_num, NULL, DEVICE_NAME))) {
        ret = -ENOMEM;
        goto err_class;
    }

    pr_info("radio_buzzer: 로드 완료 (/dev/%s)\n", DEVICE_NAME);
    return 0;

err_class:
    class_destroy(buz_class);
err_cdev:
    cdev_del(&buz_cdev);
err_chrdev:
    unregister_chrdev_region(dev_num, 1);
err_unmap:
    iounmap(gpio_base);
    return ret;
}

static void __exit radio_buzzer_exit(void)
{
    RADIO_DEL_TIMER_SYNC(&buz_timer);
    bcm_gpio_write(gpio_base, PIN_BUZZER, 0);
    device_destroy(buz_class, dev_num);
    class_destroy(buz_class);
    cdev_del(&buz_cdev);
    unregister_chrdev_region(dev_num, 1);
    iounmap(gpio_base);
    pr_info("radio_buzzer: 언로드 완료\n");
}

module_init(radio_buzzer_init);
module_exit(radio_buzzer_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("KNU Embedded Systems Team");
MODULE_DESCRIPTION("BCM2711 Direct Register Active Buzzer Pattern Driver (+5 Bonus)");
