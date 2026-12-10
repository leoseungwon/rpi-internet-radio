#ifndef RADIO_BUTTON_H
#define RADIO_BUTTON_H

#include "radio_ioctl.h"

/* Durations use the same clock units as their thresholds. */
static inline char radio_button_event(unsigned long duration, int held, int warned,
                                      int reset_sent, unsigned long setup,
                                      unsigned long warning, unsigned long reset)
{
    if (reset_sent)
        return 0;
    if (duration >= reset)
        return BTN_EVENT_RESET;
    if (held)
        return duration >= warning && !warned ? BTN_EVENT_WARN : 0;
    return duration >= setup ? BTN_EVENT_SETUP : BTN_EVENT_PRESS;
}

#endif
