#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include "../include/radio_ioctl.h"

int main(void)
{
    int fd = open("/dev/radio_rotary", O_RDONLY);
    int counter = 0;
    char ev;

    if (fd < 0) {
        perror("/dev/radio_rotary 열기 실패");
        return 1;
    }
    printf("[TEST] 로터리 인코더 단독 테스트 시작 (종료: Ctrl+C)\n");
    while (read(fd, &ev, 1) == 1) {
        if (ev == ROT_EVENT_CW)
            printf("  -> 시계 방향 (CW +1)  | 누적 = %d\n", ++counter);
        else if (ev == ROT_EVENT_CCW)
            printf("  -> 반시계 방향 (CCW -1) | 누적 = %d\n", --counter);
        else if (ev == ROT_EVENT_PUSH)
            printf("  -> 푸시 스위치 클릭 (SW PUSH)!\n");
    }
    close(fd);
    return 0;
}
