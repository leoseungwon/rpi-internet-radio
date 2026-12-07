/*
 * radio_app.c - 아날로그 다이얼 인터넷 스트리밍 라디오 단일 통합 응용 프로그램
 *
 * 실행 방법: ./app/radio_app [app/channels.txt] [--fast-timer]
 */

#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <poll.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/wait.h>

#include "../include/radio_ioctl.h"

#define MAX_CHANNELS      32
#define MAX_NAME_LEN      16
#define MAX_URL_LEN       256
#define DEFAULT_CH_FILE   "app/channels.txt"

enum radio_mode {
    MODE_CHANNEL = 0,
    MODE_VOLUME,
    MODE_SLEEP_TIMER,
    MODE_COUNT
};

struct channel_info {
    int  num;
    char name[MAX_NAME_LEN];
    char url[MAX_URL_LEN];
};

static struct channel_info channels[MAX_CHANNELS];
static int num_channels = 0;

static int fd_rot = -1;
static int fd_btn = -1;
static int fd_fnd = -1;
static int fd_lcd = -1;
static int fd_buz = -1;

static volatile sig_atomic_t g_running          = 1;
static volatile sig_atomic_t g_stream_died      = 0;
static volatile sig_atomic_t g_intentional_stop = 0;
static pid_t                 g_mpg123_pid       = -1;

static void handle_exit_sig(int sig)
{
    (void)sig;
    g_running = 0;
}

static void handle_sigchld(int sig)
{
    int saved_errno = errno;
    int status;
    pid_t pid;

    (void)sig;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        if (pid == g_mpg123_pid) {
            g_mpg123_pid = -1;
            if (!g_intentional_stop)
                g_stream_died = 1;
        }
    }
    errno = saved_errno;
}

static int load_channels(const char *path)
{
    FILE *fp = fopen(path, "r");
    char line[320];

    if (!fp) {
        perror("channels.txt 열기 실패");
        return -1;
    }

    num_channels = 0;
    while (fgets(line, sizeof(line), fp) && num_channels < MAX_CHANNELS) {
        char *p = line, *s1, *s2;
        size_t len;

        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\n' || *p == '\r' || *p == '\0')
            continue;

        len = strlen(p);
        while (len > 0 && (p[len - 1] == '\n' || p[len - 1] == '\r'))
            p[--len] = '\0';

        s1 = strchr(p, '|');
        if (!s1) continue;
        *s1 = '\0';

        s2 = strchr(s1 + 1, '|');
        if (!s2) continue;
        *s2 = '\0';

        channels[num_channels].num = atoi(p);
        snprintf(channels[num_channels].name, MAX_NAME_LEN, "%s", s1 + 1);
        snprintf(channels[num_channels].url,  MAX_URL_LEN,  "%s", s2 + 1);
        num_channels++;
    }

    fclose(fp);
    return (num_channels > 0) ? 0 : -1;
}

static void fnd_show_str(const char *two_chars)
{
    if (fd_fnd >= 0) {
        ssize_t r = write(fd_fnd, two_chars, strlen(two_chars));
        (void)r;
    }
}

static void fnd_show_num(int val)
{
    char buf[8];
    if (val < 0)  val = 0;
    if (val > 99) val = 99;
    snprintf(buf, sizeof(buf), "%02d", val);
    fnd_show_str(buf);
}

static void lcd_show(const char *line1, const char *line2)
{
    char buf[64];
    int n;

    if (fd_lcd < 0) return;
    n = snprintf(buf, sizeof(buf), "%.16s\n%.16s", line1, line2);
    if (n > 0) {
        ssize_t r = write(fd_lcd, buf, (size_t)n);
        (void)r;
    }
}

static void buzzer_cmd(unsigned long cmd)
{
    if (fd_buz >= 0)
        ioctl(fd_buz, cmd);
}

static void stop_mpg123(void)
{
    if (g_mpg123_pid > 0) {
        pid_t target = g_mpg123_pid;
        g_intentional_stop = 1;
        kill(target, SIGTERM);
        waitpid(target, NULL, 0);
        g_mpg123_pid = -1;
        g_intentional_stop = 0;
    }
}

static void play_channel(int ch_idx)
{
    const char *url = channels[ch_idx].url;
    int is_local = (strncmp(url, "http://", 7) != 0 &&
                    strncmp(url, "https://", 8) != 0);
    pid_t pid;

    stop_mpg123();
    g_stream_died = 0;

    pid = fork();
    if (pid < 0) {
        perror("fork 실패");
        return;
    }

    if (pid == 0) {
        if (fd_rot >= 0) close(fd_rot);
        if (fd_btn >= 0) close(fd_btn);
        if (fd_fnd >= 0) close(fd_fnd);
        if (fd_lcd >= 0) close(fd_lcd);
        if (fd_buz >= 0) close(fd_buz);

        if (is_local)
            execlp("mpg123", "mpg123", "-q", "--loop", "-1", url, (char *)NULL);
        else
            execlp("mpg123", "mpg123", "-q", url, (char *)NULL);

        perror("mpg123 실행 실패 (sudo apt install mpg123 확인)");
        _exit(127);
    }

    g_mpg123_pid = pid;
    printf("[RADIO] 재생 시작: CH%02d %s (%s) [pid=%d]\n",
           channels[ch_idx].num, channels[ch_idx].name, url, (int)pid);
}

static void apply_volume(int vol_percent)
{
    char cmd[192];
    int rc;

    if (vol_percent < 0)  vol_percent = 0;
    if (vol_percent > 99) vol_percent = 99;

    snprintf(cmd, sizeof(cmd),
             "amixer -q sset Headphone %d%% 2>/dev/null || "
             "amixer -q sset Master %d%% 2>/dev/null || "
             "amixer -q sset PCM %d%% 2>/dev/null",
             vol_percent, vol_percent, vol_percent);
    rc = system(cmd);
    (void)rc;
}

static void update_displays(enum radio_mode mode, int ch_idx, int volume,
                            int sleep_sec, int is_playing, int net_err,
                            int alarm_active)
{
    char line1[24], line2[24];

    if (net_err) {
        fnd_show_str("EE");
        lcd_show("NET ERROR", "TRY CH99 OFFLINE");
        return;
    }

    snprintf(line1, sizeof(line1), "CH%02d %.11s",
             channels[ch_idx].num, channels[ch_idx].name);

    if (alarm_active) {
        fnd_show_str("00");
        lcd_show(line1, "[ALARM] BTN STOP");
        return;
    }

    switch (mode) {
    case MODE_CHANNEL:
        fnd_show_num(channels[ch_idx].num);
        snprintf(line2, sizeof(line2), "[CH]  %s", is_playing ? "PLAYING" : "PAUSED");
        break;
    case MODE_VOLUME:
        fnd_show_num(volume);
        snprintf(line2, sizeof(line2), "[VOL] %02d%% %s", volume, is_playing ? "PLAY" : "STOP");
        break;
    case MODE_SLEEP_TIMER:
        if (sleep_sec == 0) {
            fnd_show_str("--");
            snprintf(line2, sizeof(line2), "[TMR] OFF");
        } else if (sleep_sec < 60) {
            fnd_show_num(sleep_sec);
            snprintf(line2, sizeof(line2), "[TMR] %02ds LEFT", sleep_sec);
        } else {
            int mins = (sleep_sec + 59) / 60;
            fnd_show_num(mins);
            snprintf(line2, sizeof(line2), "[TMR] %02dm LEFT", mins);
        }
        break;
    default:
        snprintf(line2, sizeof(line2), "READY");
        break;
    }

    lcd_show(line1, line2);
}

static long monotonic_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec;
}

int main(int argc, char *argv[])
{
    const char *ch_file = DEFAULT_CH_FILE;
    int timer_step_sec = 60;

    enum radio_mode mode = MODE_CHANNEL;
    int cur_ch = 0, volume = 70, sleep_sec = 0;
    int is_playing = 1, net_err = 0, alarm_active = 0;
    long last_tick;

    struct sigaction sa_exit, sa_chld;
    struct pollfd pfds[2];

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--fast-timer") == 0)
            timer_step_sec = 10;
        else
            ch_file = argv[i];
    }

    if (load_channels(ch_file) < 0) {
        fprintf(stderr, "방송국 목록 로드 실패: %s\n", ch_file);
        return 1;
    }

    memset(&sa_exit, 0, sizeof(sa_exit));
    sa_exit.sa_handler = handle_exit_sig;
    sigaction(SIGINT,  &sa_exit, NULL);
    sigaction(SIGTERM, &sa_exit, NULL);

    memset(&sa_chld, 0, sizeof(sa_chld));
    sa_chld.sa_handler = handle_sigchld;
    sa_chld.sa_flags   = SA_NOCLDSTOP;
    sigaction(SIGCHLD, &sa_chld, NULL);

    fd_rot = open("/dev/radio_rotary", O_RDONLY | O_NONBLOCK);
    fd_btn = open("/dev/radio_btn",    O_RDONLY | O_NONBLOCK);
    fd_fnd = open("/dev/radio_fnd",    O_WRONLY);
    fd_lcd = open("/dev/radio_lcd",    O_WRONLY);
    fd_buz = open("/dev/radio_buzzer", O_WRONLY);

    if (fd_rot < 0 || fd_btn < 0 || fd_fnd < 0 || fd_lcd < 0 || fd_buz < 0) {
        perror("커널 드라이버 open() 실패 (sudo ./scripts/load_drivers.sh 확인)");
        goto cleanup;
    }

    pfds[0].fd = fd_rot; pfds[0].events = POLLIN;
    pfds[1].fd = fd_btn; pfds[1].events = POLLIN;

    apply_volume(volume);
    play_channel(cur_ch);
    buzzer_cmd(BUZ_IOCTL_CLICK);
    update_displays(mode, cur_ch, volume, sleep_sec, is_playing, net_err, alarm_active);
    last_tick = monotonic_sec();

    printf("[RADIO] 시작 완료 (총 %d개 채널, 타이머 단위=%d초). 종료: Ctrl+C\n",
           num_channels, timer_step_sec);

    while (g_running) {
        int ret = poll(pfds, 2, 1000);
        long now = monotonic_sec();

        if (ret < 0 && errno != EINTR) {
            perror("poll 오류");
            break;
        }

        if (g_stream_died) {
            g_stream_died = 0;
            is_playing = 0;
            net_err = 1;
            alarm_active = 1;
            printf("[RADIO] 스트림 끊김 감지! LCD NET ERROR + 부저 경고음 출력\n");
            buzzer_cmd(BUZ_IOCTL_WARN);
            update_displays(mode, cur_ch, volume, sleep_sec, is_playing, net_err, alarm_active);
        }

        if (now > last_tick) {
            long elapsed = now - last_tick;
            last_tick = now;

            if (sleep_sec > 0) {
                sleep_sec -= (int)elapsed;
                if (sleep_sec <= 0) {
                    sleep_sec = 0;
                    is_playing = 0;
                    alarm_active = 1;
                    stop_mpg123();
                    buzzer_cmd(BUZ_IOCTL_ALARM);
                    printf("[RADIO] 취침 타이머 종료 -> 재생 중지 및 알람 울림\n");
                    update_displays(mode, cur_ch, volume, sleep_sec, is_playing, net_err, alarm_active);
                } else if (mode == MODE_SLEEP_TIMER) {
                    update_displays(mode, cur_ch, volume, sleep_sec, is_playing, net_err, alarm_active);
                }
            }
        }

        if (ret > 0 && (pfds[1].revents & POLLIN)) {
            char ev;
            while (read(fd_btn, &ev, 1) == 1) {
                if (ev != BTN_EVENT_PRESS) continue;
                if (alarm_active || net_err) {
                    alarm_active = 0;
                    net_err = 0;
                    buzzer_cmd(BUZ_IOCTL_STOP);
                    printf("[RADIO] 알람/경고음 해제\n");
                } else {
                    mode = (enum radio_mode)((mode + 1) % MODE_COUNT);
                    buzzer_cmd(BUZ_IOCTL_CLICK);
                    printf("[RADIO] 모드 전환 -> %d (0=CH, 1=VOL, 2=TMR)\n", mode);
                }
                update_displays(mode, cur_ch, volume, sleep_sec, is_playing, net_err, alarm_active);
            }
        }

        if (ret > 0 && (pfds[0].revents & POLLIN)) {
            char ev;
            while (read(fd_rot, &ev, 1) == 1) {
                if (ev == ROT_EVENT_PUSH) {
                    net_err = 0;
                    if (alarm_active) {
                        alarm_active = 0;
                        buzzer_cmd(BUZ_IOCTL_STOP);
                    }
                    if (is_playing) {
                        stop_mpg123();
                        is_playing = 0;
                        printf("[RADIO] 일시정지\n");
                    } else {
                        play_channel(cur_ch);
                        is_playing = 1;
                    }
                    buzzer_cmd(BUZ_IOCTL_CLICK);
                } else if (ev == ROT_EVENT_CW || ev == ROT_EVENT_CCW) {
                    int dir = (ev == ROT_EVENT_CW) ? +1 : -1;
                    net_err = 0;

                    if (mode == MODE_CHANNEL) {
                        cur_ch = (cur_ch + dir + num_channels) % num_channels;
                        play_channel(cur_ch);
                        is_playing = 1;
                        buzzer_cmd(BUZ_IOCTL_CLICK);
                    } else if (mode == MODE_VOLUME) {
                        volume += dir * 5;
                        if (volume < 0)  volume = 0;
                        if (volume > 99) volume = 99;
                        apply_volume(volume);
                        printf("[RADIO] 볼륨 -> %d%%\n", volume);
                    } else if (mode == MODE_SLEEP_TIMER) {
                        sleep_sec += dir * timer_step_sec;
                        if (sleep_sec < 0)       sleep_sec = 0;
                        if (sleep_sec > 99 * 60) sleep_sec = 99 * 60;
                        printf("[RADIO] 취침 타이머 -> %d초\n", sleep_sec);
                    }
                }
                update_displays(mode, cur_ch, volume, sleep_sec, is_playing, net_err, alarm_active);
            }
        }
    }

cleanup:
    printf("\n[RADIO] 안전 종료 중...\n");
    stop_mpg123();
    buzzer_cmd(BUZ_IOCTL_STOP);
    fnd_show_str("  ");
    lcd_show("INTERNET RADIO", "POWER OFF");

    if (fd_rot >= 0) close(fd_rot);
    if (fd_btn >= 0) close(fd_btn);
    if (fd_fnd >= 0) close(fd_fnd);
    if (fd_lcd >= 0) close(fd_lcd);
    if (fd_buz >= 0) close(fd_buz);
    return 0;
}
