/*
 * radio_lcd.c - 1602 LCD (16핀 병렬 4-bit 모드) 직접 레지스터 제어 커널 드라이버
 *
 * 디바이스 파일 : /dev/radio_lcd
 * 사용 GPIO    : RS=24, E=25, D4=12, D5=16, D6=20, D7=21, RW=GND 고정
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
#include "../include/radio_ioctl.h"

#define DEVICE_NAME  "radio_lcd"
#define CLASS_NAME   "radio_lcd_cls"

#define PIN_RS       24
#define PIN_E        25
#define PIN_D4       12
#define PIN_D5       16
#define PIN_D6       20
#define PIN_D7       21
#define LCD_COLS     16

static void __iomem *gpio_base;
static dev_t dev_num;
static struct cdev lcd_cdev;
static struct class *lcd_class;
static DEFINE_MUTEX(lcd_lock);

static void lcd_send_nibble(u8 nibble)
{
    bcm_gpio_write(gpio_base, PIN_D4, (nibble >> 0) & 0x1);
    bcm_gpio_write(gpio_base, PIN_D5, (nibble >> 1) & 0x1);
    bcm_gpio_write(gpio_base, PIN_D6, (nibble >> 2) & 0x1);
    bcm_gpio_write(gpio_base, PIN_D7, (nibble >> 3) & 0x1);

    udelay(1);
    bcm_gpio_write(gpio_base, PIN_E, 1);
    udelay(2);
    bcm_gpio_write(gpio_base, PIN_E, 0);
    udelay(50);
}

static void lcd_send_byte(u8 data, int is_char)
{
    bcm_gpio_write(gpio_base, PIN_RS, is_char ? 1 : 0);
    lcd_send_nibble((data >> 4) & 0x0F);
    lcd_send_nibble(data & 0x0F);
}

static void lcd_cmd(u8 cmd)
{
    lcd_send_byte(cmd, 0);
    if (cmd == 0x01 || cmd == 0x02)
        mdelay(2);
}

static void lcd_putc(char c)
{
    if (c < 0x20 || c > 0x7E)
        c = ' ';
    lcd_send_byte((u8)c, 1);
}

static void lcd_write_line(int row, const char *str)
{
    int i, ended = 0;

    lcd_cmd(row == 0 ? 0x80 : 0xC0);
    for (i = 0; i < LCD_COLS; i++) {
        if (!ended && str[i] != '\0')
            lcd_putc(str[i]);
        else {
            ended = 1;
            lcd_putc(' ');
        }
    }
}

static void lcd_hw_init(void)
{
    bcm_gpio_write(gpio_base, PIN_RS, 0);
    bcm_gpio_write(gpio_base, PIN_E, 0);
    mdelay(20);

    lcd_send_nibble(0x03);
    mdelay(5);
    lcd_send_nibble(0x03);
    udelay(150);
    lcd_send_nibble(0x03);
    udelay(150);
    lcd_send_nibble(0x02);
    udelay(150);

    lcd_cmd(0x28);
    lcd_cmd(0x0C);
    lcd_cmd(0x06);
    lcd_cmd(0x01);
}

static ssize_t lcd_write(struct file *file, const char __user *buf,
                         size_t len, loff_t *off)
{
    char kbuf[64];
    char line1[LCD_COLS + 1] = {0};
    char line2[LCD_COLS + 1] = {0};
    size_t copy_len;
    int i, l1 = 0, l2 = 0, on_second = 0;

    if (len == 0)
        return 0;

    copy_len = min(len, sizeof(kbuf) - 1);
    if (copy_from_user(kbuf, buf, copy_len))
        return -EFAULT;
    kbuf[copy_len] = '\0';

    for (i = 0; i < (int)copy_len; i++) {
        if (kbuf[i] == '\r')
            continue;
        if (kbuf[i] == '\n') {
            if (!on_second) {
                on_second = 1;
                continue;
            }
            break;
        }
        if (!on_second) {
            if (l1 < LCD_COLS) line1[l1++] = kbuf[i];
        } else {
            if (l2 < LCD_COLS) line2[l2++] = kbuf[i];
        }
    }

    mutex_lock(&lcd_lock);
    lcd_write_line(0, line1);
    lcd_write_line(1, line2);
    mutex_unlock(&lcd_lock);

    return len;
}

static long lcd_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
    if (cmd == LCD_IOCTL_CLEAR) {
        mutex_lock(&lcd_lock);
        lcd_cmd(0x01);
        mutex_unlock(&lcd_lock);
        return 0;
    }
    return -EINVAL;
}

static int lcd_open(struct inode *inode, struct file *file) { return 0; }
static int lcd_release(struct inode *inode, struct file *file) { return 0; }

static const struct file_operations lcd_fops = {
    .owner          = THIS_MODULE,
    .open           = lcd_open,
    .release        = lcd_release,
    .write          = lcd_write,
    .unlocked_ioctl = lcd_ioctl,
};

static int __init radio_lcd_init(void)
{
    int ret;

    gpio_base = ioremap(BCM2711_GPIO_BASE, BCM2711_GPIO_SIZE);
    if (!gpio_base)
        return -ENOMEM;

    bcm_gpio_set_output(gpio_base, PIN_RS);
    bcm_gpio_set_output(gpio_base, PIN_E);
    bcm_gpio_set_output(gpio_base, PIN_D4);
    bcm_gpio_set_output(gpio_base, PIN_D5);
    bcm_gpio_set_output(gpio_base, PIN_D6);
    bcm_gpio_set_output(gpio_base, PIN_D7);

    lcd_hw_init();
    lcd_write_line(0, "INTERNET RADIO");
    lcd_write_line(1, "DRIVER READY");

    ret = alloc_chrdev_region(&dev_num, 0, 1, DEVICE_NAME);
    if (ret < 0)
        goto err_unmap;

    cdev_init(&lcd_cdev, &lcd_fops);
    ret = cdev_add(&lcd_cdev, dev_num, 1);
    if (ret < 0)
        goto err_chrdev;

    lcd_class = RADIO_CLASS_CREATE(CLASS_NAME);
    if (IS_ERR(lcd_class)) {
        ret = PTR_ERR(lcd_class);
        goto err_cdev;
    }

    if (IS_ERR(device_create(lcd_class, NULL, dev_num, NULL, DEVICE_NAME))) {
        ret = -ENOMEM;
        goto err_class;
    }

    pr_info("radio_lcd: 로드 완료 (/dev/%s)\n", DEVICE_NAME);
    return 0;

err_class:
    class_destroy(lcd_class);
err_cdev:
    cdev_del(&lcd_cdev);
err_chrdev:
    unregister_chrdev_region(dev_num, 1);
err_unmap:
    iounmap(gpio_base);
    return ret;
}

static void __exit radio_lcd_exit(void)
{
    lcd_cmd(0x01);
    device_destroy(lcd_class, dev_num);
    class_destroy(lcd_class);
    cdev_del(&lcd_cdev);
    unregister_chrdev_region(dev_num, 1);
    iounmap(gpio_base);
    pr_info("radio_lcd: 언로드 완료\n");
}

module_init(radio_lcd_init);
module_exit(radio_lcd_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("KNU Embedded Systems Team");
MODULE_DESCRIPTION("BCM2711 Direct Register 1602 LCD 4-bit Driver");
