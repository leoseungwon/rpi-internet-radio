#include <assert.h>
#include "../include/radio_button.h"

int main(void)
{
    assert(radio_button_event(2999, 0, 0, 0, 3000, 9500, 10000) == BTN_EVENT_PRESS);
    assert(radio_button_event(3000, 1, 0, 0, 3000, 9500, 10000) == 0);
    assert(radio_button_event(3000, 0, 0, 0, 3000, 9500, 10000) == BTN_EVENT_SETUP);
    assert(radio_button_event(9500, 1, 0, 0, 3000, 9500, 10000) == BTN_EVENT_WARN);
    assert(radio_button_event(9501, 1, 1, 0, 3000, 9500, 10000) == 0);
    assert(radio_button_event(9999, 0, 1, 0, 3000, 9500, 10000) == BTN_EVENT_SETUP);
    assert(radio_button_event(10000, 1, 1, 0, 3000, 9500, 10000) == BTN_EVENT_RESET);
    assert(radio_button_event(10000, 0, 0, 0, 3000, 9500, 10000) == BTN_EVENT_RESET);
    assert(radio_button_event(11000, 0, 1, 1, 3000, 9500, 10000) == 0);
    return 0;
}
