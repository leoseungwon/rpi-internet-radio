# 아날로그 다이얼 인터넷 스트리밍 라디오 통합 Makefile
#
# [수업 방식: Ubuntu VM 크로스 컴파일 (가장 권장)]
#   1) source ~/linux/envsetup      (KERNEL=kernel8, ARCH=arm64, CROSS_COMPILE=aarch64-linux-gnu-)
#   2) make                         (드라이버 5종 .ko + ARM64용 radio_app + 테스트 앱 일괄 빌드)
#   3) ./scripts/deploy_to_pi.sh pi@192.168.137.100
#
#   ※ 만약 라즈베리파이 실행 시 GLIBC 버전 오류가 나면 정적 링크로 빌드:
#      make clean && make STATIC=1
#
# [라즈베리파이 4B 내부 네이티브 빌드 (응용 프로그램만 빠르게 다시 컴파일할 때)]
#   make app tests

# GNU Make 기본 CC(cc)와 충돌하지 않도록 USER_CC 별도 지정
USER_CC ?= $(CROSS_COMPILE)gcc
CFLAGS  := -Wall -Wextra -O2 -Iinclude
LDFLAGS :=

ifeq ($(STATIC),1)
LDFLAGS += -static
endif

# CROSS_COMPILE이 설정되어 있으면(source ~/linux/envsetup 후) 기본 KDIR = ~/linux
ifneq ($(CROSS_COMPILE),)
KDIR ?= $(HOME)/linux
else
KDIR ?= /lib/modules/$(shell uname -r)/build
endif

APP_BIN   := app/radio_app
TEST_BINS := tests/test_rotary tests/test_buzzer tests/test_btn

.PHONY: all drivers app tests test-provisioning check-env clean

all: check-env drivers app tests

check-env:
	@echo "=========================================="
	@echo " ARCH          = $(if $(ARCH),$(ARCH),(host native))"
	@echo " CROSS_COMPILE = $(if $(CROSS_COMPILE),$(CROSS_COMPILE),(none))"
	@echo " USER_CC       = $(USER_CC)"
	@echo " KDIR          = $(KDIR)"
	@echo "=========================================="

drivers:
	$(MAKE) -C drivers KDIR=$(KDIR) all

app: $(APP_BIN)

tests: $(TEST_BINS)

test-provisioning: tests/test_button_gestures tests/test_radio_network
	python3 -m unittest discover -s tests/provisioning -v
	./tests/test_button_gestures
	./tests/test_radio_network

tests/test_button_gestures: tests/test_button_gestures.c include/radio_button.h include/radio_ioctl.h
	$(USER_CC) $(CFLAGS) -o $@ tests/test_button_gestures.c $(LDFLAGS)

tests/test_radio_network: tests/test_radio_network.c app/radio_app.c include/radio_ioctl.h
	$(USER_CC) $(CFLAGS) -o $@ tests/test_radio_network.c $(LDFLAGS)

$(APP_BIN): app/radio_app.c include/radio_ioctl.h
	$(USER_CC) $(CFLAGS) -o $@ app/radio_app.c $(LDFLAGS)

tests/test_rotary: tests/test_rotary.c include/radio_ioctl.h
	$(USER_CC) $(CFLAGS) -o $@ tests/test_rotary.c $(LDFLAGS)

tests/test_buzzer: tests/test_buzzer.c include/radio_ioctl.h
	$(USER_CC) $(CFLAGS) -o $@ tests/test_buzzer.c $(LDFLAGS)

tests/test_btn: tests/test_btn.c include/radio_ioctl.h
	$(USER_CC) $(CFLAGS) -o $@ tests/test_btn.c $(LDFLAGS)

clean:
	$(MAKE) -C drivers KDIR=$(KDIR) clean
	rm -f $(APP_BIN) $(TEST_BINS) tests/test_button_gestures tests/test_radio_network
