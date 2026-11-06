/* Checks gip_apply_options without a controller: make test-options */
#include <stdio.h>
#include <stdlib.h>

#include "gipbridge.h"
#include "gip.h"

static int failures;

#define CHECK(cond)                                         \
    do {                                                    \
        if (!(cond)) {                                      \
            printf("FAIL line %d: %s\n", __LINE__, #cond);  \
            failures++;                                     \
        }                                                   \
    } while (0)

int main(void)
{
    struct gip_state s;

    /* No options leave everything alone. */
    s = (struct gip_state){GIPB_A | GIPB_LEFT_SHOULDER, 100, 200, 500, -500, 1000, 1000};
    gip_apply_options(&s, &(struct gip_options){0});
    CHECK(s.buttons == (GIPB_A | GIPB_LEFT_SHOULDER));
    CHECK(s.left_trigger == 100 && s.right_trigger == 200);
    CHECK(s.lx == 500 && s.ly == -500 && s.rx == 1000 && s.ry == 1000);

    /* Stick deadzone: inside reads as centred, outside keeps its direction and
     * still reaches full travel. */
    struct gip_options sticks = {.stick_deadzone = 15};
    s = (struct gip_state){.lx = 3000, .ly = -3000, .rx = 148, .ry = 1392};
    gip_apply_options(&s, &sticks);
    CHECK(s.lx == 0 && s.ly == 0 && s.rx == 0 && s.ry == 0);

    s = (struct gip_state){.lx = 32767, .ly = 0, .rx = -32768, .ry = 0};
    gip_apply_options(&s, &sticks);
    CHECK(s.lx == 32767 && s.ly == 0);
    CHECK(s.rx <= -32766 && s.ry == 0);

    s = (struct gip_state){.lx = 15000, .ly = 15000};
    gip_apply_options(&s, &sticks);
    CHECK(s.lx == s.ly && s.lx > 0 && s.lx < 15000);

    /* This controller's corners go past full travel, which must not wrap. */
    s = (struct gip_state){.lx = 32767, .ly = 24000, .rx = -32768, .ry = -24000};
    gip_apply_options(&s, &sticks);
    CHECK(s.lx == 32767 && s.ly > 0);
    CHECK(s.rx == -32768 && s.ry < 0);

    /* Just outside the deadzone is a small movement, not a jump. */
    s = (struct gip_state){.lx = 5200};
    gip_apply_options(&s, &sticks);
    CHECK(s.lx > 0 && s.lx < 1000);

    /* Swap: each input lands on the other, and released stays released. */
    struct gip_options swap = {.bumpers_as_triggers = 1};
    s = (struct gip_state){.buttons = GIPB_LEFT_SHOULDER | GIPB_A};
    gip_apply_options(&s, &swap);
    CHECK(s.left_trigger == 255 && s.right_trigger == 0);
    CHECK(s.buttons == GIPB_A);

    s = (struct gip_state){.buttons = GIPB_RIGHT_SHOULDER, .right_trigger = 255};
    gip_apply_options(&s, &swap);
    CHECK(s.right_trigger == 255 && (s.buttons & GIPB_RIGHT_SHOULDER));

    s = (struct gip_state){.left_trigger = 29, .right_trigger = 30};
    gip_apply_options(&s, &swap);
    CHECK(!(s.buttons & GIPB_LEFT_SHOULDER) && (s.buttons & GIPB_RIGHT_SHOULDER));
    CHECK(s.left_trigger == 0 && s.right_trigger == 0);

    /* A worn left trigger's resting value must not press the bumper it now
     * stands in for: the deadzone runs first. */
    struct gip_options worn = {.trigger_deadzone = {65, 0}, .bumpers_as_triggers = 1};
    s = (struct gip_state){.left_trigger = 160};
    gip_apply_options(&s, &worn);
    CHECK(!(s.buttons & GIPB_LEFT_SHOULDER));

    s = (struct gip_state){.left_trigger = 255, .buttons = GIPB_LEFT_SHOULDER};
    gip_apply_options(&s, &worn);
    CHECK((s.buttons & GIPB_LEFT_SHOULDER) && s.left_trigger == 255);

    if (failures)
        return EXIT_FAILURE;
    printf("all passed\n");
    return EXIT_SUCCESS;
}
