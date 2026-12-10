/* Exercise playback selection and timer controls without Pi devices. */
#define main radio_app_main
#include "../app/radio_app.c"
#undef main
#include <assert.h>

static void test_sleep_timer(void)
{
    struct radio_state radio = {.mode = MODE_CHANNEL, .play_requested = 1};

    handle_short_press(&radio, 1000);
    assert(radio.mode == MODE_CHANNEL && radio.play_requested);
    flush_button_click(&radio, 1401);
    assert(radio.mode == MODE_VOLUME);
    handle_short_press(&radio, 1500);
    flush_button_click(&radio, 1901);
    assert(radio.mode == MODE_SLEEP_TIMER);
    handle_rotary(&radio, ROT_EVENT_CW, 10);
    tick_sleep_timer(&radio, 5000);
    assert(radio.sleep_set_sec == 10 && !radio.sleep_end_ms && radio.play_requested);

    handle_short_press(&radio, 5100);
    flush_button_click(&radio, 5500);
    assert(radio.mode == MODE_SLEEP_TIMER);
    handle_short_press(&radio, 5500);
    assert(radio.mode == MODE_SLEEP_TIMER && radio.sleep_end_ms == 15500);
    handle_rotary(&radio, ROT_EVENT_CW, 10);
    assert(radio.sleep_set_sec == 10 && radio.sleep_end_ms == 15500);
    tick_sleep_timer(&radio, 6499);
    assert(radio.sleep_left_sec == 10);
    tick_sleep_timer(&radio, 6500);
    assert(radio.sleep_left_sec == 9);

    handle_short_press(&radio, 6600);
    flush_button_click(&radio, 7001);
    assert(radio.mode == MODE_CHANNEL && radio.sleep_end_ms == 15500);
    handle_short_press(&radio, 7100);
    handle_short_press(&radio, 7250);
    assert(radio.mode == MODE_CHANNEL && radio.sleep_end_ms == 15500 && !radio.play_requested);
    handle_short_press(&radio, 7300);
    handle_short_press(&radio, 7400);
    assert(radio.play_requested && radio.sleep_end_ms == 15500);
    handle_short_press(&radio, 7500);
    flush_button_click(&radio, 7901);
    handle_short_press(&radio, 8000);
    flush_button_click(&radio, 8401);
    handle_short_press(&radio, 8500);
    handle_short_press(&radio, 8600);
    assert(radio.mode == MODE_SLEEP_TIMER && !radio.sleep_end_ms && radio.play_requested);
    handle_rotary(&radio, ROT_EVENT_CCW, 10);
    assert(radio.sleep_set_sec == 0);
    handle_short_press(&radio, 8700);
    handle_short_press(&radio, 8800);
    assert(!radio.sleep_end_ms);

    handle_rotary(&radio, ROT_EVENT_CW, 10);
    handle_short_press(&radio, 8900);
    handle_short_press(&radio, 9000);
    tick_sleep_timer(&radio, 18999);
    assert(radio.sleep_left_sec == 1 && radio.play_requested);
    tick_sleep_timer(&radio, 19000);
    assert(!radio.sleep_end_ms && !radio.play_requested && radio.alarm_active);
    handle_short_press(&radio, 19100);
    assert(!radio.alarm_active && !radio.play_requested);
}

static void test_mute_control(void)
{
    struct radio_state radio = {
        .mode = MODE_VOLUME, .volume = 70, .play_requested = 1, .sleep_end_ms = 10000,
    };

    handle_short_press(&radio, 1000);
    handle_short_press(&radio, 1150);
    assert(radio.muted && radio.volume == 70 && radio.play_requested);
    handle_rotary(&radio, ROT_EVENT_CCW, 60);
    assert(radio.muted && radio.volume == 65);
    handle_short_press(&radio, 1200);
    handle_short_press(&radio, 1320);
    assert(!radio.muted && radio.volume == 65 && radio.sleep_end_ms == 10000);
}

int main(void)
{
    struct radio_state radio = {.channel = 0, .play_requested = 1};
    strcpy(channels[0].url, "http://stream.local/example");
    strcpy(channels[1].url, "./backup_demo.mp3");

    assert(requested_channel(&radio) == 0); /* Manual launch still plays. */
    radio.managed_network = 1;
    strcpy(radio.network_state, "BOOTING");
    assert(requested_channel(&radio) == -1);
    strcpy(radio.network_state, "CONNECTED");
    radio.internet_ready = 1;
    assert(requested_channel(&radio) == 0);
    strcpy(radio.network_state, "OFFLINE");
    radio.internet_ready = 0;
    assert(requested_channel(&radio) == -1);
    radio.channel = 1;
    assert(requested_channel(&radio) == 1);
    strcpy(radio.network_state, "SETUP_MODE");
    assert(requested_channel(&radio) == -1);
    strcpy(radio.network_state, "PROVISIONING");
    assert(requested_channel(&radio) == -1);
    strcpy(radio.network_state, "CONNECTED");
    radio.internet_ready = 1;
    radio.play_requested = 0;
    assert(requested_channel(&radio) == -1);
    test_sleep_timer();
    test_mute_control();
    return 0;
}
