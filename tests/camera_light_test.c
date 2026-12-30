/* The camera's exposure control against a scene of known light. */
#include "../malum-camera/light.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) ((x) ? (void)0 : (printf("%d: %s\n", __LINE__, #x), exit(1)))

/* green: what one line at gain 1 gives; the lamp is warm. */
static struct light settle(float green, int *changes) {
    struct light l = light_begin();
    *changes = 0;
    for (int i = 0; i < 80; ++i) {
        const float g = green * light_applied(&l);
        struct light_sums s = {g * 0.8f, g, g * 0.5f, 0};
        if (g > 900) s = (struct light_sums){0, 0, 0, 1};
        const int changed = light_follow(&l, s);
        if (i >= 50) *changes += changed;
        CHECK(l.lines >= 4 && l.lines <= 3985 && l.gain < kLightGainSteps && l.brightness >= 1 && l.brightness <= 5);
    }
    return l;
}
int main(void) {
    int changes;
    struct light room = settle(0.0045f, &changes); /* the measured room: 90 at 16 times gain and about 1230 lines of today's length */
    CHECK(changes == 0 && fabsf(room.red - 1.25f) < 0.02f && fabsf(room.blue - 2.0f) < 0.02f);
    CHECK(0.0045f * light_applied(&room) * room.brightness > 140 && (room.lines == 1792 || room.lines == 2988));
    struct light day = settle(0.2f, &changes);
    CHECK(changes == 0 && day.lines == 596 && day.gain <= 3); /* one wave of the mains */
    struct light sun = settle(5, &changes);
    CHECK(changes == 0 && sun.lines < 60 && sun.gain == 0 && 5 * light_applied(&sun) < 300);
    struct light night = settle(0.00001f, &changes);
    CHECK(changes == 0 && night.lines == 2988 && night.gain == kLightGainSteps - 1 && night.brightness > 4.9f);
    static uint16_t gray[64 * 64];
    for (int i = 0; i < 64 * 64; ++i) gray[i] = (16 + 100) * 64;
    const struct light_sums s = light_look(gray, 64, 64);
    CHECK(fabsf(s.red - 100) < 0.01f && fabsf(s.green - 100) < 0.01f && fabsf(s.blue - 100) < 0.01f && s.bright == 0);
    puts("ok");
    return 0;
}
