#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include "../include/radio_ioctl.h"

int main(void)
{
    int fd = open("/dev/radio_btn", O_RDONLY);
    int count = 0;
    char ev;

    if (fd < 0) {
        perror("/dev/radio_btn 열기 실패");
        return 1;
    }
    printf("[TEST] 택트 버튼 단독 테스트 시작 (종료: Ctrl+C)\n");
    while (read(fd, &ev, 1) == 1) {
        if (ev == BTN_EVENT_PRESS)
            printf("  -> 버튼 클릭 감지! (누적 %d회)\n", ++count);
    }
    close(fd);
    return 0;
}
