#ifndef _RADIO_IOCTL_H_
#define _RADIO_IOCTL_H_

/*
 * 커널 드라이버 <-> 사용자 응용 프로그램(radio_app, tests) 공용 프로토콜 정의
 */

#ifdef __KERNEL__
#include <linux/ioctl.h>
#else
#include <sys/ioctl.h>
#endif

/* 1. 액티브 부저 (/dev/radio_buzzer) ioctl 패턴 명령 */
#define BUZ_MAGIC        'B'
#define BUZ_IOCTL_STOP   _IO(BUZ_MAGIC, 0) /* 즉시 무음 (알람/경고 해제) */
#define BUZ_IOCTL_CLICK  _IO(BUZ_MAGIC, 1) /* 짧은 클릭음 (40ms) */
#define BUZ_IOCTL_ALARM  _IO(BUZ_MAGIC, 2) /* 취침 타이머 종료 알람 (반복) */
#define BUZ_IOCTL_WARN   _IO(BUZ_MAGIC, 3) /* Wi-Fi/스트림 끊김 경고음 (장음 2회) */

/* 2. 1602 LCD (/dev/radio_lcd) ioctl 명령 */
#define LCD_MAGIC        'L'
#define LCD_IOCTL_CLEAR  _IO(LCD_MAGIC, 0) /* 화면 전체 지우기 */

/* 3. 입력 이벤트 바이트 코드 */
#define ROT_EVENT_CW     '+'  /* 시계 방향 1클릭 */
#define ROT_EVENT_CCW    '-'  /* 반시계 방향 1클릭 */
#define ROT_EVENT_PUSH   'P'  /* 로터리 푸시 스위치 SW 클릭 */
#define BTN_EVENT_PRESS  'B'  /* 택트 버튼 클릭 */
#define BTN_EVENT_SETUP  'H'  /* 설정 길이만큼 누르고 놓음 */
#define BTN_EVENT_WARN   'W'  /* 초기화 임계값에 접근 */
#define BTN_EVENT_RESET  'R'  /* 초기화 길이만큼 유지 */

#endif /* _RADIO_IOCTL_H_ */
