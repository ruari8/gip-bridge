/*
 * Shows gipbridged's controllers to a native Mac game as GameController
 * controllers. It's the native counterpart of the Wine XInput DLL: macOS can't
 * see these controllers and only Apple can entitle a system-wide virtual
 * gamepad, so a line in one game's env.txt loads this library into that game.
 *
 * Software controllers made with +controllerWithExtendedGamepad never appear
 * in +[GCController controllers] and have an empty .input, so both are
 * replaced here. Games read either the extended gamepad profile or the newer
 * .input capture, and both are kept up to date. Nothing here writes to the
 * state file: rumble isn't supported yet.
 */
#import <Foundation/Foundation.h>
#import <GameController/GameController.h>
#import <objc/runtime.h>

#include <dlfcn.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "gipbridge.h"

#define POLL_NS              (2 * NSEC_PER_MSEC)
#define HEARTBEAT_TIMEOUT_NS (1500 * NSEC_PER_MSEC)
#define RETRY_OPEN_NS        NSEC_PER_SEC
#define READ_ATTEMPTS        64
#define TRIGGER_THRESHOLD    30 /* XINPUT_GAMEPAD_TRIGGER_THRESHOLD */

static uint64_t now_ns(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

/* Stands in for a GameController protocol object. A selector this file doesn't
 * implement returns 0 rather than crashing the game, and is logged once. */
@interface GBObject : NSObject
@end
@implementation GBObject
- (NSMethodSignature *)methodSignatureForSelector:(SEL)sel
{
    NSMethodSignature *sig = [super methodSignatureForSelector:sel];
    return sig ?: [NSObject instanceMethodSignatureForSelector:@selector(description)];
}
- (void)forwardInvocation:(NSInvocation *)invocation
{
    static NSMutableSet *logged;
    if (!logged)
        logged = [NSMutableSet set];
    NSString *name = [NSString stringWithFormat:@"%@ %@", self.class, NSStringFromSelector(invocation.selector)];
    if (![logged containsObject:name]) {
        [logged addObject:name];
        fprintf(stderr, "gip-bridge: unhandled %s\n", name.UTF8String);
    }
    void *zero = NULL;
    [invocation setReturnValue:&zero];
}
@end

@interface GBElement : GBObject
@property (nonatomic) BOOL pressed;
@property (nonatomic) float value;
@end
@implementation GBElement
+ (instancetype)withValue:(float)value pressed:(BOOL)pressed
{
    GBElement *e = [self new];
    e.value = value;
    e.pressed = pressed;
    return e;
}
- (BOOL)isPressed { return self.pressed; } /* the protocols' getter */
- (id)pressedInput { return self; }
@end

@interface GBDirectionPad : GBObject
@property (nonatomic) GBElement *xAxis, *yAxis, *left, *right, *up, *down;
@end
@implementation GBDirectionPad
+ (instancetype)withX:(float)x y:(float)y
{
    GBDirectionPad *d = [self new];
    d.xAxis = [GBElement withValue:x pressed:x != 0];
    d.yAxis = [GBElement withValue:y pressed:y != 0];
    d.left = [GBElement withValue:x < 0 ? -x : 0 pressed:x < 0];
    d.right = [GBElement withValue:x > 0 ? x : 0 pressed:x > 0];
    d.down = [GBElement withValue:y < 0 ? -y : 0 pressed:y < 0];
    d.up = [GBElement withValue:y > 0 ? y : 0 pressed:y > 0];
    return d;
}
@end

@interface GBInputState : GBObject
@property (nonatomic) NSTimeInterval lastEventTimestamp, lastEventLatency;
@property (nonatomic) NSDictionary *buttons, *dpads, *axes, *switches, *elements;
@end
@implementation GBInputState
@end

@class GBPad;

@interface GBLiveInput : GBObject
@property (nonatomic, weak) GBPad *pad;
@property (nonatomic) dispatch_queue_t queue;
@property (nonatomic, copy) void (^elementValueDidChangeHandler)(id, id);
@end

@interface GBPad : NSObject {
@public
    struct gipb_pad state;
}
@property (nonatomic) GCController *controller;
@property (nonatomic) GBLiveInput *input;
@property (nonatomic, copy) NSString *name;
@property (nonatomic) NSTimeInterval timestamp;
@end
@implementation GBPad
@end

static float stick_value(int16_t v)
{
    float f = v / 32767.0f;
    return f < -1 ? -1 : f;
}

static float trigger_value(uint8_t v)
{
    return v >= TRIGGER_THRESHOLD ? v / 255.0f : 0;
}

@implementation GBLiveInput
- (id)capture
{
    GBPad *pad = self.pad;
    if (!pad)
        return nil;
    const struct gipb_pad *s = &pad->state;
    NSMutableDictionary *buttons = [NSMutableDictionary dictionary];
#define BUTTON(name, bit) buttons[name] = [GBElement withValue:(s->buttons & (bit)) ? 1 : 0 pressed:(s->buttons & (bit)) != 0]
    BUTTON(GCInputButtonA, GIPB_A);
    BUTTON(GCInputButtonB, GIPB_B);
    BUTTON(GCInputButtonX, GIPB_X);
    BUTTON(GCInputButtonY, GIPB_Y);
    BUTTON(GCInputLeftShoulder, GIPB_LEFT_SHOULDER);
    BUTTON(GCInputRightShoulder, GIPB_RIGHT_SHOULDER);
    BUTTON(GCInputLeftThumbstickButton, GIPB_LEFT_THUMB);
    BUTTON(GCInputRightThumbstickButton, GIPB_RIGHT_THUMB);
    BUTTON(GCInputButtonMenu, GIPB_START);
    BUTTON(GCInputButtonOptions, GIPB_BACK);
    BUTTON(GCInputButtonHome, GIPB_GUIDE);
#undef BUTTON
    float lt = trigger_value(s->left_trigger), rt = trigger_value(s->right_trigger);
    buttons[GCInputLeftTrigger] = [GBElement withValue:lt pressed:lt > 0];
    buttons[GCInputRightTrigger] = [GBElement withValue:rt pressed:rt > 0];

    int dx = !!(s->buttons & GIPB_DPAD_RIGHT) - !!(s->buttons & GIPB_DPAD_LEFT);
    int dy = !!(s->buttons & GIPB_DPAD_UP) - !!(s->buttons & GIPB_DPAD_DOWN);

    GBInputState *state = [GBInputState new];
    state.lastEventTimestamp = pad.timestamp;
    state.lastEventLatency = 0;
    state.buttons = buttons;
    state.dpads = @{
        GCInputDirectionPad : [GBDirectionPad withX:dx y:dy],
        GCInputLeftThumbstick : [GBDirectionPad withX:stick_value(s->lx) y:stick_value(s->ly)],
        GCInputRightThumbstick : [GBDirectionPad withX:stick_value(s->rx) y:stick_value(s->ry)],
    };
    return state;
}
@end

static const void *pad_key = &pad_key;

@interface GBController : GCController
@end
@implementation GBController
- (GBPad *)gb_pad { return objc_getAssociatedObject(self, pad_key); }
- (id)input { return [self gb_pad].input; }
- (NSString *)vendorName { return [self gb_pad].name; }
- (NSString *)productCategory { return GCProductCategoryXboxOne; }
- (GCMotion *)motion { return nil; }
- (GCDeviceHaptics *)haptics { return nil; }
- (BOOL)isAttachedToDevice { return YES; }
@end

static GBPad *pads[GIPB_MAX_PADS];
static NSArray *(*real_controllers)(id, SEL);

static NSArray *controllers_with_bridged(id self, SEL _cmd)
{
    NSMutableArray *all = [NSMutableArray arrayWithArray:real_controllers(self, _cmd)];
    for (int i = 0; i < GIPB_MAX_PADS; i++)
        if (pads[i])
            [all addObject:pads[i].controller];
    return all;
}

static void update_profile(GCExtendedGamepad *g, const struct gipb_pad *s)
{
#define BUTTON(element, bit) [element setValue:(s->buttons & (bit)) ? 1 : 0]
    BUTTON(g.buttonA, GIPB_A);
    BUTTON(g.buttonB, GIPB_B);
    BUTTON(g.buttonX, GIPB_X);
    BUTTON(g.buttonY, GIPB_Y);
    BUTTON(g.leftShoulder, GIPB_LEFT_SHOULDER);
    BUTTON(g.rightShoulder, GIPB_RIGHT_SHOULDER);
    BUTTON(g.leftThumbstickButton, GIPB_LEFT_THUMB);
    BUTTON(g.rightThumbstickButton, GIPB_RIGHT_THUMB);
    BUTTON(g.buttonMenu, GIPB_START);
    BUTTON(g.buttonOptions, GIPB_BACK);
    BUTTON(g.buttonHome, GIPB_GUIDE);
#undef BUTTON
    [g.leftTrigger setValue:trigger_value(s->left_trigger)];
    [g.rightTrigger setValue:trigger_value(s->right_trigger)];
    [g.dpad setValueForXAxis:!!(s->buttons & GIPB_DPAD_RIGHT) - !!(s->buttons & GIPB_DPAD_LEFT)
                       yAxis:!!(s->buttons & GIPB_DPAD_UP) - !!(s->buttons & GIPB_DPAD_DOWN)];
    [g.leftThumbstick setValueForXAxis:stick_value(s->lx) yAxis:stick_value(s->ly)];
    [g.rightThumbstick setValueForXAxis:stick_value(s->rx) yAxis:stick_value(s->ry)];
}

static void pad_changed(GBPad *pad, const struct gipb_pad *s)
{
    pad->state = *s;
    pad.timestamp = now_ns() / 1e9;

    /* setValue: runs an element's own handlers, but not valueChangedHandler */
    GCExtendedGamepad *g = pad.controller.extendedGamepad;
    update_profile(g, s);

    if (pad.input.elementValueDidChangeHandler)
        pad.input.elementValueDidChangeHandler(pad.input, g.leftThumbstick);
    if (g.valueChangedHandler)
        g.valueChangedHandler(g, g.leftThumbstick);
}

static void pad_connected(int index, const struct gipb_pad *s)
{
    GCController *controller = [GCController controllerWithExtendedGamepad];
    if (!controller)
        return;
    object_setClass(controller, [GBController class]);

    GBPad *pad = [GBPad new];
    pad.controller = controller;
    pad.input = [GBLiveInput new];
    pad.input.pad = pad;
    pad.name = @(s->name[0] ? s->name : "gip-bridge controller");
    pad.timestamp = now_ns() / 1e9;
    pad->state = *s;
    update_profile(controller.extendedGamepad, s);
    objc_setAssociatedObject(controller, pad_key, pad, OBJC_ASSOCIATION_RETAIN_NONATOMIC);

    pads[index] = pad;
    fprintf(stderr, "gip-bridge: pad %d connected: %s\n", index + 1, pad.name.UTF8String);
    [NSNotificationCenter.defaultCenter postNotificationName:GCControllerDidConnectNotification object:controller];
}

static void pad_disconnected(int index)
{
    GBPad *pad = pads[index];
    pads[index] = nil;
    fprintf(stderr, "gip-bridge: pad %d disconnected\n", index + 1);
    [NSNotificationCenter.defaultCenter postNotificationName:GCControllerDidDisconnectNotification object:pad.controller];
    objc_setAssociatedObject(pad.controller, pad_key, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}

static const struct gipb_shm *shared;
static uint32_t last_heartbeat;
static bool heartbeat_seen;
static uint64_t heartbeat_changed_at, last_open_attempt;

static const struct gipb_shm *open_shared(void)
{
    uint64_t now = now_ns();
    if (last_open_attempt && now - last_open_attempt < RETRY_OPEN_NS)
        return NULL;
    last_open_attempt = now;

    const char *path = getenv(GIPB_STATE_ENV);
    int fd = open(path ? path : GIPB_STATE_PATH_UNIX, O_RDONLY);
    if (fd < 0)
        return NULL;
    struct stat st;
    void *map = MAP_FAILED;
    if (fstat(fd, &st) == 0 && st.st_size >= (off_t)sizeof(struct gipb_shm))
        map = mmap(NULL, sizeof(struct gipb_shm), PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (map == MAP_FAILED)
        return NULL;

    const struct gipb_shm *s = map;
    if (s->magic != GIPB_MAGIC || s->version != GIPB_VERSION) {
        munmap(map, sizeof(struct gipb_shm));
        return NULL;
    }
    last_heartbeat = s->heartbeat;
    heartbeat_seen = false; /* a stopped daemon leaves its file behind */
    heartbeat_changed_at = now;
    return s;
}

/* gipb_read() spins while the writer is mid-update, which would hang the game's
 * main thread for good if the daemon died there, so this one gives up. */
static bool read_pad(const struct gipb_pad *src, struct gipb_pad *dst)
{
    for (int i = 0; i < READ_ATTEMPTS; i++) {
        uint32_t before = __atomic_load_n(&src->seq, __ATOMIC_ACQUIRE);
        *dst = *src;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (!(before & 1) && before == __atomic_load_n(&src->seq, __ATOMIC_RELAXED))
            return true;
    }
    return false;
}

static void poll_state(void)
{
    if (!shared)
        shared = open_shared();

    bool alive = false, stale = false;
    if (shared) {
        uint32_t beat = __atomic_load_n(&shared->heartbeat, __ATOMIC_ACQUIRE);
        uint64_t now = now_ns();
        if (beat != last_heartbeat) {
            last_heartbeat = beat;
            heartbeat_seen = true;
            heartbeat_changed_at = now;
        }
        stale = now - heartbeat_changed_at >= HEARTBEAT_TIMEOUT_NS;
        alive = heartbeat_seen && !stale;
    }

    for (int i = 0; i < GIPB_MAX_PADS; i++) {
        struct gipb_pad s;
        if (alive && !read_pad(&shared->pads[i], &s))
            continue;
        bool connected = alive && s.connected;
        if (connected && !pads[i])
            pad_connected(i, &s);
        else if (!connected && pads[i])
            pad_disconnected(i);
        else if (connected && s.packet != pads[i]->state.packet)
            pad_changed(pads[i], &s);
    }

    /* The daemon may have replaced the file when it restarted. */
    if (stale) {
        munmap((void *)shared, sizeof(struct gipb_shm));
        shared = NULL;
    }
}

static dispatch_source_t poll_timer;

/* Earlier installs put a copy of this library inside the app, which stays
 * there until the next rebuild. Two copies would make every controller appear
 * twice, so the one loaded from env.txt steps aside. */
static bool app_has_own_copy(void)
{
    Dl_info self;
    if (!dladdr((void *)app_has_own_copy, &self))
        return false;
    uint32_t count = _dyld_image_count();
    for (uint32_t i = 0; i < count; i++) {
        const char *name = _dyld_get_image_name(i);
        if (strcmp(name, self.dli_fname) && strstr(name, "/Contents/Frameworks/libgipbridge.dylib"))
            return true;
    }
    return false;
}

__attribute__((constructor)) static void gip_bridge_start(void)
{
    const char *off = getenv("GIPBRIDGE_NATIVE");
    if ((off && !strcmp(off, "0")) || app_has_own_copy())
        return;

    Method controllers = class_getClassMethod([GCController class], @selector(controllers));
    if (!controllers)
        return;
    real_controllers = (void *)method_setImplementation(controllers, (IMP)controllers_with_bridged);

    fprintf(stderr, "gip-bridge: loaded\n");
    poll_timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    dispatch_source_set_timer(poll_timer, DISPATCH_TIME_NOW, POLL_NS, NSEC_PER_MSEC / 2);
    dispatch_source_set_event_handler(poll_timer, ^{ poll_state(); });
    dispatch_resume(poll_timer);
}
