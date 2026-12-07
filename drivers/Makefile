obj-m += radio_fnd.o
obj-m += radio_lcd.o
obj-m += radio_rotary.o
obj-m += radio_buzzer.o
obj-m += radio_btn.o

# source ~/linux/envsetup 적용 시 자동으로 ~/linux 커널 소스를 바라봄
ifneq ($(CROSS_COMPILE),)
KDIR ?= $(HOME)/linux
else
KDIR ?= /lib/modules/$(shell uname -r)/build
endif

PWD := $(shell pwd)

all:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean
