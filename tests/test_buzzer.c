#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include "../include/radio_ioctl.h"

int main(int argc, char *argv[])
{
    int fd;

    if (argc < 2) {
        printf("사용법: %s <click | alarm | warn | stop>\n", argv[0]);
        return 1;
    }
    fd = open("/dev/radio_buzzer", O_WRONLY);
    if (fd < 0) {
        perror("/dev/radio_buzzer 열기 실패");
        return 1;
    }
    if (strcmp(argv[1], "click") == 0)      { ioctl(fd, BUZ_IOCTL_CLICK); printf("[TEST] 클릭음\n"); }
    else if (strcmp(argv[1], "alarm") == 0) { ioctl(fd, BUZ_IOCTL_ALARM); printf("[TEST] 알람 시작\n"); }
    else if (strcmp(argv[1], "warn") == 0)  { ioctl(fd, BUZ_IOCTL_WARN);  printf("[TEST] 경고음\n"); }
    else if (strcmp(argv[1], "stop") == 0)  { ioctl(fd, BUZ_IOCTL_STOP);  printf("[TEST] 정지\n"); }
    else printf("알 수 없는 명령: %s\n", argv[1]);

    close(fd);
    return 0;
}
