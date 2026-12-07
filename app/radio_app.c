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
#include <glob.h>
#include <spawn.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "../include/radio_ioctl.h"

#define MAX_CHANNELS      32
#define MAX_NAME_LEN      16
#define MAX_URL_LEN       256
#define DEFAULT_CH_FILE   "app/channels.txt"
#define POLL_INTERVAL_MS  50
#define TUNE_DELAY_MS     100
#define STOP_GRACE_MS     400
#define INPUT_BATCH_SIZE  16

enum radio_mode {
    MODE_CHANNEL = 0,
    MODE_VOLUME,
    MODE_SLEEP_TIMER,
    MODE_COUNT
};

enum player_state {
    PLAYER_IDLE,
    PLAYER_CONNECTING,
    PLAYER_PLAYING,
    PLAYER_STOPPING
};

struct player {
    pid_t pid;
    int channel;
    enum player_state state;
    int64_t stop_deadline;
};

struct radio_state {
    struct player player;
    enum radio_mode mode;
    int channel;
    int volume;
    int sleep_sec;
    int play_requested;
    int playback_error;
    int alarm_active;
    int64_t tune_after;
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

static volatile sig_atomic_t g_running = 1;

extern char **environ;

static void handle_exit_sig(int sig)
{
    (void)sig;
    g_running = 0;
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

static int64_t monotonic_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int is_local_channel(int channel)
{
    const char *url = channels[channel].url;
    return strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0;
}

static int open_local_audio(const char *path)
{
    struct stat info;
    int fd = open(path, O_RDONLY | O_NONBLOCK);

    if (fd < 0)
        return -1;
    if (fstat(fd, &info) == -1) {
        int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    if (!S_ISREG(info.st_mode) || info.st_size == 0) {
        close(fd);
        errno = EINVAL;
        return -1;
    }
    return fd;
}

static int start_player(struct player *player, int channel)
{
    char *url = channels[channel].url;
    char file_path[64];
    char *stream_args[] = { "mpg123", "-q", "--no-control", "--", url, NULL };
    char *local_args[] = { "mpg123", "-q", "--no-control", "--loop", "-1", "--", file_path, NULL };
    char **args = stream_args;
    posix_spawnattr_t attr;
    int local_fd = -1;
    int error;
    pid_t pid;

    if (is_local_channel(channel)) {
        local_fd = open_local_audio(url);
        if (local_fd == -1) {
            perror(url);
            return -1;
        }
        /* Keep the file available for every loop, even if its path changes. */
        snprintf(file_path, sizeof(file_path), "/proc/self/fd/%d", local_fd);
        args = local_args;
    }

    error = posix_spawnattr_init(&attr);
    if (!error) {
        error = posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
        if (!error)
            error = posix_spawnattr_setpgroup(&attr, 0);
        if (!error)
            error = posix_spawnp(&pid, args[0], NULL, &attr, args, environ);
        posix_spawnattr_destroy(&attr);
    }
    if (local_fd >= 0)
        close(local_fd);
    if (error) {
        fprintf(stderr, "mpg123 실행 실패: %s\n", strerror(error));
        return -1;
    }

    *player = (struct player){ .pid = pid, .channel = channel, .state = PLAYER_CONNECTING };
    printf("[RADIO] 재생 요청: CH%02d %s (%s) [pid=%d]\n",
           channels[channel].num, channels[channel].name, url, (int)pid);
    return 0;
}

static int player_has_audio(pid_t pid)
{
    glob_t devices = {0};
    int active = 0;

    if (glob("/proc/asound/card*/pcm*p/sub*/status", 0, NULL, &devices) == 0) {
        for (size_t i = 0; i < devices.gl_pathc && !active; i++) {
            FILE *status = fopen(devices.gl_pathv[i], "r");
            char line[80];
            long owner = -1;

            if (!status)
                continue;
            if (fgets(line, sizeof(line), status) && strcmp(line, "state: RUNNING\n") == 0 &&
                fgets(line, sizeof(line), status) && sscanf(line, "owner_pid : %ld", &owner) == 1)
                active = owner == (long)pid;
            fclose(status);
        }
    }
    globfree(&devices);
    return active;
}

static void request_player_stop(struct player *player, int64_t now)
{
    if (player->state == PLAYER_STOPPING)
        return;
    kill(-player->pid, SIGTERM);
    player->state = PLAYER_STOPPING;
    player->stop_deadline = now + STOP_GRACE_MS;
}

/* Keep the child unreaped until its process group has been cleaned up. */
static int reap_player(struct player *player)
{
    siginfo_t info = {0};

    if (waitid(P_PID, player->pid, &info, WEXITED | WNOHANG | WNOWAIT) == -1 ||
        info.si_pid == 0)
        return 0;
    kill(-player->pid, SIGKILL);
    if (waitpid(player->pid, NULL, WNOHANG) != player->pid)
        return 0;
    player->pid = 0;
    return 1;
}

/* Return 1 on audio start, -1 on playback failure, or 0 while waiting. */
static int sync_player(struct player *player, int requested_channel,
                       int64_t tune_after, int64_t now)
{
    if (player->pid > 0) {
        if (requested_channel != player->channel)
            request_player_stop(player, now);

        if (reap_player(player)) {
            int intentional = player->state == PLAYER_STOPPING;
            player->state = PLAYER_IDLE;
            if (!intentional)
                return -1;
        } else {
            if (player->state == PLAYER_STOPPING && player->stop_deadline &&
                now >= player->stop_deadline) {
                kill(-player->pid, SIGKILL);
                player->stop_deadline = 0;
            } else if (player->state == PLAYER_CONNECTING && player_has_audio(player->pid)) {
                player->state = PLAYER_PLAYING;
                printf("[RADIO] 재생 중: CH%02d\n", channels[player->channel].num);
                return 1;
            }
            return 0;
        }
    }

    if (requested_channel >= 0 && now >= tune_after)
        return start_player(player, requested_channel);
    return 0;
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

static void update_displays(const struct radio_state *radio)
{
    char line1[24], line2[24];
    int ch_idx = radio->channel;
    int sleep_sec = radio->sleep_sec;
    int playing = radio->play_requested && radio->player.channel == ch_idx &&
                  radio->player.state == PLAYER_PLAYING;

    if (radio->playback_error) {
        fnd_show_str("EE");
        if (is_local_channel(ch_idx))
            lcd_show("FILE ERROR", "CHECK MP3 FILE");
        else
            lcd_show("NET ERROR", "TRY CH99 OFFLINE");
        return;
    }

    snprintf(line1, sizeof(line1), "CH%02d %.11s",
             channels[ch_idx].num, channels[ch_idx].name);

    if (radio->alarm_active) {
        fnd_show_str("00");
        lcd_show(line1, "[ALARM] BTN STOP");
        return;
    }

    switch (radio->mode) {
    case MODE_CHANNEL:
        fnd_show_num(channels[ch_idx].num);
        snprintf(line2, sizeof(line2), "[CH] %s",
                 playing ? "PLAYING" : radio->play_requested ? "CONNECTING" : "PAUSED");
        break;
    case MODE_VOLUME:
        fnd_show_num(radio->volume);
        snprintf(line2, sizeof(line2), "[VOL] %02d%% %s", radio->volume,
                 playing ? "PLAY" : radio->play_requested ? "WAIT" : "STOP");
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

static void handle_button(struct radio_state *radio)
{
    if (radio->alarm_active || radio->playback_error) {
        radio->alarm_active = 0;
        radio->playback_error = 0;
        update_displays(radio);
        buzzer_cmd(BUZ_IOCTL_STOP);
        printf("[RADIO] 알람/경고음 해제\n");
    } else {
        radio->mode = (radio->mode + 1) % MODE_COUNT;
        update_displays(radio);
        buzzer_cmd(BUZ_IOCTL_CLICK);
        printf("[RADIO] 모드 전환 -> %d (0=CH, 1=VOL, 2=TMR)\n", radio->mode);
    }
}

static void handle_rotary(struct radio_state *radio, char event, int timer_step_sec)
{
    unsigned long sound = 0;

    if (event == ROT_EVENT_PUSH) {
        radio->alarm_active = 0;
        radio->play_requested = !radio->play_requested;
        radio->tune_after = 0;
        sound = BUZ_IOCTL_CLICK;
    } else if (event == ROT_EVENT_CW || event == ROT_EVENT_CCW) {
        int direction = event == ROT_EVENT_CW ? 1 : -1;

        switch (radio->mode) {
        case MODE_CHANNEL:
            radio->channel = (radio->channel + direction + num_channels) % num_channels;
            radio->play_requested = 1;
            radio->tune_after = monotonic_ms() + TUNE_DELAY_MS;
            sound = BUZ_IOCTL_CLICK;
            break;
        case MODE_VOLUME:
            radio->volume += direction * 5;
            if (radio->volume < 0)
                radio->volume = 0;
            if (radio->volume > 99)
                radio->volume = 99;
            break;
        case MODE_SLEEP_TIMER:
            radio->sleep_sec += direction * timer_step_sec;
            if (radio->sleep_sec < 0)
                radio->sleep_sec = 0;
            if (radio->sleep_sec > 99 * 60)
                radio->sleep_sec = 99 * 60;
            break;
        default:
            return;
        }
    } else {
        return;
    }

    if (radio->playback_error && !sound)
        sound = BUZ_IOCTL_STOP;
    radio->playback_error = 0;
    update_displays(radio);
    if (sound)
        buzzer_cmd(sound);
    if (!radio->play_requested && event == ROT_EVENT_PUSH)
        printf("[RADIO] 일시정지\n");
    if (radio->mode == MODE_SLEEP_TIMER && event != ROT_EVENT_PUSH)
        printf("[RADIO] 취침 타이머 -> %d초\n", radio->sleep_sec);
}

static void shut_down_player(struct player *player)
{
    int64_t deadline = monotonic_ms() + 2 * STOP_GRACE_MS;

    while (player->pid > 0 && monotonic_ms() < deadline) {
        sync_player(player, -1, 0, monotonic_ms());
        if (player->pid > 0)
            poll(NULL, 0, 20);
    }
    if (player->pid > 0)
        kill(-player->pid, SIGKILL);
}

int main(int argc, char *argv[])
{
    const char *ch_file = DEFAULT_CH_FILE;
    int timer_step_sec = 60;
    struct radio_state radio = { .mode = MODE_CHANNEL, .volume = 70, .play_requested = 1 };
    int applied_volume = radio.volume;
    int64_t last_tick;
    struct sigaction sa_exit;
    struct pollfd pfds[2] = {0};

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

    fd_rot = open("/dev/radio_rotary", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    fd_btn = open("/dev/radio_btn",    O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    fd_fnd = open("/dev/radio_fnd",    O_WRONLY | O_CLOEXEC);
    fd_lcd = open("/dev/radio_lcd",    O_WRONLY | O_CLOEXEC);
    fd_buz = open("/dev/radio_buzzer", O_WRONLY | O_CLOEXEC);

    if (fd_rot < 0 || fd_btn < 0 || fd_fnd < 0 || fd_lcd < 0 || fd_buz < 0) {
        perror("커널 드라이버 open() 실패 (sudo ./scripts/load_drivers.sh 확인)");
        goto cleanup;
    }

    pfds[0].fd = fd_rot; pfds[0].events = POLLIN;
    pfds[1].fd = fd_btn; pfds[1].events = POLLIN;

    update_displays(&radio);
    apply_volume(applied_volume);
    buzzer_cmd(BUZ_IOCTL_CLICK);
    last_tick = monotonic_ms() / 1000;

    printf("[RADIO] 시작 완료 (총 %d개 채널, 타이머 단위=%d초). 종료: Ctrl+C\n",
           num_channels, timer_step_sec);

    while (g_running) {
        char event;
        int playback;
        int64_t now = monotonic_ms() / 1000;

        if (now > last_tick && radio.sleep_sec > 0) {
            radio.sleep_sec -= (int)(now - last_tick);
            if (radio.sleep_sec <= 0) {
                radio.sleep_sec = 0;
                radio.play_requested = 0;
                radio.alarm_active = 1;
                update_displays(&radio);
                buzzer_cmd(BUZ_IOCTL_ALARM);
                printf("[RADIO] 취침 타이머 종료 -> 재생 중지 및 알람 울림\n");
            } else if (radio.mode == MODE_SLEEP_TIMER) {
                update_displays(&radio);
            }
        }
        last_tick = now;

        if (pfds[1].revents & POLLIN) {
            for (int i = 0; i < INPUT_BATCH_SIZE && read(fd_btn, &event, 1) == 1; i++) {
                if (event == BTN_EVENT_PRESS)
                    handle_button(&radio);
            }
        }
        if (pfds[0].revents & POLLIN) {
            for (int i = 0; i < INPUT_BATCH_SIZE && read(fd_rot, &event, 1) == 1; i++)
                handle_rotary(&radio, event, timer_step_sec);
        }
        if (radio.volume != applied_volume) {
            apply_volume(radio.volume);
            applied_volume = radio.volume;
            printf("[RADIO] 볼륨 -> %d%%\n", applied_volume);
        }

        playback = sync_player(&radio.player, radio.play_requested ? radio.channel : -1,
                               radio.tune_after, monotonic_ms());
        if (playback < 0) {
            radio.play_requested = 0;
            radio.playback_error = 1;
            update_displays(&radio);
            buzzer_cmd(BUZ_IOCTL_WARN);
            fprintf(stderr, "[RADIO] CH%02d 재생 실패\n", channels[radio.channel].num);
        } else if (playback > 0) {
            update_displays(&radio);
        }

        if (poll(pfds, 2, POLL_INTERVAL_MS) < 0) {
            if (errno != EINTR) {
                perror("poll 오류");
                break;
            }
            pfds[0].revents = 0;
            pfds[1].revents = 0;
        }
    }

cleanup:
    printf("\n[RADIO] 안전 종료 중...\n");
    buzzer_cmd(BUZ_IOCTL_STOP);
    fnd_show_str("  ");
    lcd_show("INTERNET RADIO", "POWER OFF");
    shut_down_player(&radio.player);

    if (fd_rot >= 0) close(fd_rot);
    if (fd_btn >= 0) close(fd_btn);
    if (fd_fnd >= 0) close(fd_fnd);
    if (fd_lcd >= 0) close(fd_lcd);
    if (fd_buz >= 0) close(fd_buz);
    return 0;
}
