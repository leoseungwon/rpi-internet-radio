/*
 * radio_fnd.c - 7-Segment x 2 + 74HC595 x 2 직렬(Daisy-Chain) 커널 드라이버
 *
 * 디바이스 파일 : /dev/radio_fnd
 * 사용 GPIO    : DS=GPIO 17 (Pin 11), SHCP=GPIO 27 (Pin 13), STCP=GPIO 22 (Pin 15)
 * 회로 연결    : IC1(십의 자리) QH'(Pin 9) -> IC2(일의 자리) DS(Pin 14)
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/uaccess.h>
#include <linux/delay.h>
#include <linux/mutex.h>

#include "../include/bcm2711_gpio.h"

#define DEVICE_NAME       "radio_fnd"
#define CLASS_NAME        "radio_fnd_cls"

#define PIN_DS            17
#define PIN_SHCP          27
#define PIN_STCP          22

/* 0 = Common Cathode(공통 음극), 1 = Common Anode(공통 양극) */
#define FND_COMMON_ANODE  0

static const u8 seg_digits[10] = {
    0x3F, 0x06, 0x5B, 0x4F, 0x66,
    0x6D, 0x7D, 0x07, 0x7F, 0x6F
};

#define SEG_DASH  0x40
#define SEG_BLANK 0x00
#define SEG_ERR   0x79

static void __iomem *gpio_base;
static dev_t dev_num;
static struct cdev fnd_cdev;
static struct class *fnd_class;
static DEFINE_MUTEX(fnd_lock);

static u8 char_to_seg(char ch)
{
    u8 pat;

    if (ch >= '0' && ch <= '9')
        pat = seg_digits[ch - '0'];
    else if (ch == '-')
        pat = SEG_DASH;
    else if (ch == 'E' || ch == 'e')
        pat = SEG_ERR;
    else
        pat = SEG_BLANK;

#if FND_COMMON_ANODE
    pat = (u8)(~pat);
#endif
    return pat;
}

static void fnd_shift_out_16bit(u8 tens_seg, u8 ones_seg)
{
    u16 data = ((u16)ones_seg << 8) | tens_seg;
    int i;

    bcm_gpio_write(gpio_base, PIN_STCP, 0);
    for (i = 15; i >= 0; i--) {
        bcm_gpio_write(gpio_base, PIN_SHCP, 0);
        bcm_gpio_write(gpio_base, PIN_DS, (data >> i) & 0x1);
        udelay(1);
        bcm_gpio_write(gpio_base, PIN_SHCP, 1);
        udelay(1);
    }
    bcm_gpio_write(gpio_base, PIN_STCP, 1);
    udelay(1);
    bcm_gpio_write(gpio_base, PIN_STCP, 0);
}

static ssize_t fnd_write(struct file *file, const char __user *buf,
                         size_t len, loff_t *off)
{
    char kbuf[8];
    size_t copy_len;
    char c_tens = ' ', c_ones = ' ';

    if (len == 0)
        return 0;

    copy_len = min(len, sizeof(kbuf) - 1);
    if (copy_from_user(kbuf, buf, copy_len))
        return -EFAULT;
    kbuf[copy_len] = '\0';

    while (copy_len > 0 && (kbuf[copy_len - 1] == '\n' || kbuf[copy_len - 1] == '\r'))
        kbuf[--copy_len] = '\0';

    if (copy_len == 1) {
        c_tens = '0';
        c_ones = kbuf[0];
    } else if (copy_len >= 2) {
        c_tens = kbuf[0];
        c_ones = kbuf[1];
    }

    mutex_lock(&fnd_lock);
    fnd_shift_out_16bit(char_to_seg(c_tens), char_to_seg(c_ones));
    mutex_unlock(&fnd_lock);

    return len;
}

static int fnd_open(struct inode *inode, struct file *file) { return 0; }
static int fnd_release(struct inode *inode, struct file *file) { return 0; }

static const struct file_operations fnd_fops = {
    .owner   = THIS_MODULE,
    .open    = fnd_open,
    .release = fnd_release,
    .write   = fnd_write,
};

static int __init radio_fnd_init(void)
{
    int ret;

    gpio_base = ioremap(BCM2711_GPIO_BASE, BCM2711_GPIO_SIZE);
    if (!gpio_base)
        return -ENOMEM;

    bcm_gpio_set_output(gpio_base, PIN_DS);
    bcm_gpio_set_output(gpio_base, PIN_SHCP);
    bcm_gpio_set_output(gpio_base, PIN_STCP);
    fnd_shift_out_16bit(char_to_seg(' '), char_to_seg(' '));

    ret = alloc_chrdev_region(&dev_num, 0, 1, DEVICE_NAME);
    if (ret < 0)
        goto err_unmap;

    cdev_init(&fnd_cdev, &fnd_fops);
    ret = cdev_add(&fnd_cdev, dev_num, 1);
    if (ret < 0)
        goto err_chrdev;

    fnd_class = RADIO_CLASS_CREATE(CLASS_NAME);
    if (IS_ERR(fnd_class)) {
        ret = PTR_ERR(fnd_class);
        goto err_cdev;
    }

    if (IS_ERR(device_create(fnd_class, NULL, dev_num, NULL, DEVICE_NAME))) {
        ret = -ENOMEM;
        goto err_class;
    }

    pr_info("radio_fnd: 로드 완료 (/dev/%s)\n", DEVICE_NAME);
    return 0;

err_class:
    class_destroy(fnd_class);
err_cdev:
    cdev_del(&fnd_cdev);
err_chrdev:
    unregister_chrdev_region(dev_num, 1);
err_unmap:
    iounmap(gpio_base);
    return ret;
}

static void __exit radio_fnd_exit(void)
{
    fnd_shift_out_16bit(char_to_seg(' '), char_to_seg(' '));
    device_destroy(fnd_class, dev_num);
    class_destroy(fnd_class);
    cdev_del(&fnd_cdev);
    unregister_chrdev_region(dev_num, 1);
    iounmap(gpio_base);
    pr_info("radio_fnd: 언로드 완료\n");
}

module_init(radio_fnd_init);
module_exit(radio_fnd_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("KNU Embedded Systems Team");
MODULE_DESCRIPTION("BCM2711 Direct Register 74HC595x2 7-Segment Driver");
