#ifndef _BCM2711_GPIO_H_
#define _BCM2711_GPIO_H_

/*
 * BCM2711 (Raspberry Pi 4B) GPIO 물리 레지스터 직접 제어 공용 헤더
 *
 * - 외부 라이브러리(gpiod, WiringPi) 및 커널 내장 드라이버 미사용
 * - ioremap(0xFE200000, ...)으로 매핑한 가상 주소를 통해
 *   GPFSEL0~2, GPSET0, GPCLR0, GPLEV0 레지스터를 직접 제어한다.
 */

#include <linux/io.h>
#include <linux/types.h>
#include <linux/version.h>

/* Raspberry Pi 4B (BCM2711) GPIO 물리 베이스 주소 */
#define BCM2711_GPIO_BASE   0xFE200000UL
#define BCM2711_GPIO_SIZE   0xF4UL

/* 레지스터 오프셋 (바이트 단위) */
#define GPIO_GPFSEL0        0x00  /* GPIO 0 ~ 9   기능 선택 (핀당 3비트) */
#define GPIO_GPFSEL1        0x04  /* GPIO 10 ~ 19 기능 선택 (핀당 3비트) */
#define GPIO_GPFSEL2        0x08  /* GPIO 20 ~ 29 기능 선택 (핀당 3비트) */
#define GPIO_GPSET0         0x1C  /* GPIO 0 ~ 31  출력 HIGH 설정 (Write-1) */
#define GPIO_GPCLR0         0x28  /* GPIO 0 ~ 31  출력 LOW  설정 (Write-1) */
#define GPIO_GPLEV0         0x34  /* GPIO 0 ~ 31  현재 핀 레벨 읽기 */
#define GPIO_GPPUPPDN0      0xE4  /* GPIO 0 ~ 15  풀 저항 설정 (핀당 2비트) */

#define BCM2711_PULL_UP     0x1U

/* Linux 6.4+ class_create 인자 호환 매크로 (수업 커널 6.1 / 6.6+ 모두 지원) */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
#define RADIO_CLASS_CREATE(name) class_create(name)
#else
#define RADIO_CLASS_CREATE(name) class_create(THIS_MODULE, name)
#endif

/* Linux 6.15+ timer_delete / timer_delete_sync 호환 매크로 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 15, 0)
#define RADIO_DEL_TIMER(t)      timer_delete(t)
#define RADIO_DEL_TIMER_SYNC(t) timer_delete_sync(t)
#else
#define RADIO_DEL_TIMER(t)      del_timer(t)
#define RADIO_DEL_TIMER_SYNC(t) del_timer_sync(t)
#endif

/* 특정 GPIO 핀을 입력(000) 모드로 설정 */
static inline void bcm_gpio_set_input(void __iomem *base, int pin)
{
    u32 offset = (pin / 10) * 4;
    u32 shift  = (pin % 10) * 3;
    u32 val    = ioread32(base + offset);

    val &= ~(0x7U << shift);
    iowrite32(val, base + offset);
}

/* 풀 저항을 설정하고 이전 설정값을 반환한다. */
static inline u32 bcm_gpio_set_pull(void __iomem *base, int pin, u32 pull)
{
    u32 offset = GPIO_GPPUPPDN0 + (pin / 16) * 4;
    u32 shift = (pin % 16) * 2;
    u32 val = ioread32(base + offset);
    u32 previous = (val >> shift) & 0x3U;

    val = (val & ~(0x3U << shift)) | ((pull & 0x3U) << shift);
    iowrite32(val, base + offset);
    return previous;
}

/* 특정 GPIO 핀을 출력(001) 모드로 설정 */
static inline void bcm_gpio_set_output(void __iomem *base, int pin)
{
    u32 offset = (pin / 10) * 4;
    u32 shift  = (pin % 10) * 3;
    u32 val    = ioread32(base + offset);

    val &= ~(0x7U << shift);
    val |=  (0x1U << shift);
    iowrite32(val, base + offset);
}

/* 출력 핀에 HIGH(1) 또는 LOW(0) 쓰기 (GPSET0/GPCLR0는 원자적 Write-1 동작) */
static inline void bcm_gpio_write(void __iomem *base, int pin, int value)
{
    if (value)
        iowrite32(1U << pin, base + GPIO_GPSET0);
    else
        iowrite32(1U << pin, base + GPIO_GPCLR0);
}

/* 입력 핀의 현재 논리 레벨 읽기 (0 또는 1) */
static inline int bcm_gpio_read(void __iomem *base, int pin)
{
    u32 val = ioread32(base + GPIO_GPLEV0);
    return (val >> pin) & 0x1;
}

#endif /* _BCM2711_GPIO_H_ */
