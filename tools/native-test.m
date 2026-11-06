/*
 * Tests the native library without a game or a controller. It plays the part
 * of gipbridged by writing a state file, and reads the fake controller the way
 * nxnative does. Run with: make test-native
 */
#import <Foundation/Foundation.h>
#import <GameController/GameController.h>

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "gipbridge.h"

static struct gipb_shm *shm;
static volatile int beating = 1;
static int failures;

#define CHECK(cond)                                         \
    do {                                                    \
        if (cond) {                                         \
            printf("ok    %s\n", #cond);                    \
        } else {                                            \
            printf("FAIL  %s (line %d)\n", #cond, __LINE__); \
            failures++;                                     \
        }                                                   \
    } while (0)

static void spin(double seconds)
{
    [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]];
}

static BOOL wait_for(BOOL (^done)(void), double seconds)
{
    NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:seconds];
    while (!done() && deadline.timeIntervalSinceNow > 0)
        spin(0.005);
    return done();
}

static void set_pad(uint16_t buttons, uint8_t lt, uint8_t rt, int16_t lx, int16_t ly, int16_t rx, int16_t ry)
{
    struct gipb_pad *p = &shm->pads[0];
    gipb_write_begin(p);
    p->buttons = buttons;
    p->left_trigger = lt;
    p->right_trigger = rt;
    p->lx = lx;
    p->ly = ly;
    p->rx = rx;
    p->ry = ry;
    p->packet++;
    gipb_write_end(p);
}

int main(void)
{
    @autoreleasepool {
        const char *path = getenv(GIPB_STATE_ENV);
        if (!path) {
            fprintf(stderr, "set %s and load the library with DYLD_INSERT_LIBRARIES\n", GIPB_STATE_ENV);
            return 2;
        }
        int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
        if (fd < 0 || ftruncate(fd, sizeof(*shm)) != 0)
            return 2;
        shm = mmap(NULL, sizeof(*shm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        close(fd);
        shm->version = GIPB_VERSION;
        shm->magic = GIPB_MAGIC;

        dispatch_queue_t q = dispatch_queue_create("heartbeat", NULL);
        dispatch_source_t beat = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, q);
        dispatch_source_set_timer(beat, DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC, 0);
        dispatch_source_set_event_handler(beat, ^{ if (beating) shm->heartbeat++; });
        dispatch_resume(beat);

        __block GCController *connected = nil, *gone = nil;
        id observers[2];
        observers[0] = [NSNotificationCenter.defaultCenter addObserverForName:GCControllerDidConnectNotification object:nil queue:nil usingBlock:^(NSNotification *n) { connected = n.object; }];
        observers[1] = [NSNotificationCenter.defaultCenter addObserverForName:GCControllerDidDisconnectNotification object:nil queue:nil usingBlock:^(NSNotification *n) { gone = n.object; }];

        strcpy(shm->pads[0].name, "Test Pad");
        shm->pads[0].connected = 1;

        CHECK(wait_for(^BOOL { return connected != nil; }, 3));
        if (!connected)
            return 1;
        GCController *c = connected;
        CHECK([GCController.controllers containsObject:c]);
        CHECK([c.vendorName isEqualToString:@"Test Pad"]);
        CHECK(c.extendedGamepad != nil);
        CHECK(c.haptics == nil);
        CHECK(c.motion == nil);

        /* controller_add_gc() sets these and takes the first capture as a gate */
        c.input.queue = dispatch_get_main_queue();
        id<GCDevicePhysicalInputState> initial = [c.input capture];
        NSTimeInterval not_before = initial.lastEventTimestamp + initial.lastEventLatency;
        __block int events = 0;
        c.input.elementValueDidChangeHandler = ^(id<GCDevicePhysicalInput> input, id<GCPhysicalInputElement> el) { (void)input; (void)el; events++; };
        __block int profile_events = 0;
        c.extendedGamepad.valueChangedHandler = ^(GCExtendedGamepad *g, GCControllerElement *e) { (void)g; (void)e; profile_events++; };
        __block int home_events = 0;
        c.extendedGamepad.buttonHome.pressedChangedHandler = ^(GCControllerButtonInput *b, float v, BOOL d) { (void)b; (void)v; (void)d; home_events++; };

        set_pad(GIPB_A | GIPB_DPAD_LEFT | GIPB_LEFT_SHOULDER | GIPB_START, 255, 10, 16384, -32768, 0, 32767);
        CHECK(wait_for(^BOOL { return events >= 1; }, 1));
        CHECK(profile_events >= 1);

        id<GCDevicePhysicalInputState> st = [c.input capture];
        CHECK(st.lastEventTimestamp > not_before);
        CHECK(st.buttons[GCInputButtonA].pressedInput.pressed);
        CHECK(!st.buttons[GCInputButtonB].pressedInput.pressed);
        CHECK(st.buttons[GCInputLeftShoulder].pressedInput.pressed);
        CHECK(st.buttons[GCInputButtonMenu].pressedInput.pressed);
        CHECK(st.buttons[GCInputLeftTrigger].pressedInput.pressed);
        CHECK(!st.buttons[GCInputRightTrigger].pressedInput.pressed); /* below the threshold */
        CHECK(st.buttons[GCInputXboxPaddleOne] == nil);
        id<GCDirectionPadElement> dpad = st.dpads[GCInputDirectionPad];
        CHECK(dpad.left.pressed);
        CHECK(!dpad.right.pressed && !dpad.up.pressed && !dpad.down.pressed);
        id<GCDirectionPadElement> left = st.dpads[GCInputLeftThumbstick], right = st.dpads[GCInputRightThumbstick];
        CHECK(fabsf(left.xAxis.value - 0.5f) < 0.001f);
        CHECK(left.yAxis.value == -1.0f);
        CHECK(right.xAxis.value == 0.0f);
        CHECK(right.yAxis.value == 1.0f);

        GCExtendedGamepad *g = c.extendedGamepad;
        CHECK(g.buttonA.isPressed);
        CHECK(!g.buttonB.isPressed);
        CHECK(g.dpad.left.isPressed);
        CHECK(fabsf(g.leftThumbstick.xAxis.value - 0.5f) < 0.001f);
        CHECK(g.leftTrigger.isPressed);
        CHECK(!g.rightTrigger.isPressed);

        int before_home = home_events;
        set_pad(GIPB_GUIDE, 0, 0, 0, 0, 0, 0);
        CHECK(wait_for(^BOOL { return home_events == before_home + 1; }, 1));
        CHECK(g.buttonHome.isPressed);
        set_pad(0, 0, 0, 0, 0, 0, 0);
        CHECK(wait_for(^BOOL { return home_events == before_home + 2; }, 1));
        CHECK(!g.buttonHome.isPressed);

        /* An unplugged controller goes away and comes back as a new one. */
        shm->pads[0].connected = 0;
        CHECK(wait_for(^BOOL { return gone == c; }, 1));
        CHECK(![GCController.controllers containsObject:c]);
        connected = nil;
        shm->pads[0].connected = 1;
        CHECK(wait_for(^BOOL { return connected != nil; }, 1));
        CHECK(connected != c);

        /* So does one whose daemon stops. */
        GCController *second = connected;
        gone = nil;
        beating = 0;
        CHECK(wait_for(^BOOL { return gone == second; }, 3));
        connected = nil;
        spin(2.5); /* and stays away while the daemon is down */
        CHECK(connected == nil);
        beating = 1;
        CHECK(wait_for(^BOOL { return connected != nil; }, 3));

        /* A selector the library doesn't implement must not crash the game. */
        CHECK(((id<GCDevicePhysicalInput>)connected.input).nextInputState == nil);

        printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
    }
    return failures != 0;
}
