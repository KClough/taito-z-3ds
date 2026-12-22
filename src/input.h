#ifndef TZ_INPUT_H
#define TZ_INPUT_H
#include "tz.h"
typedef struct {
    float steer;                 /* -1 left .. 1 right */
    float stick_x, stick_y;      /* Night Striker: -1..1, y up = 1 */
    bool gas, brake, low_gear, turbo, start, coin, service, test, fire, fire2;
} tz_controls;
void tz_input_apply(tz_machine *m, const tz_controls *c);
#endif
