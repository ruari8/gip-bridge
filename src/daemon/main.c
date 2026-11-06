/*
 * gipbridged: drives Xbox One / Series (GIP) controllers that macOS ignores
 * and publishes their state to a shared file that the Wine XInput DLL reads.
 */
#include <errno.h>
#include <fcntl.h>
#include <libusb.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "gip.h"
#include "gipbridge.h"

#define READ_TIMEOUT_MS    20
#define TICK_MS            100
#define SCAN_EVERY_TICKS   10
#define RUMBLE_IDLE_MS     1000
#define MAX_IGNORED        16

struct usb_target {
    uint8_t config_value;
    uint8_t interface;
    uint8_t ep_in;
    uint8_t ep_out;
};

enum slot_state { SLOT_FREE, SLOT_RUNNING, SLOT_FINISHED };

struct slot {
    enum slot_state state;
    int index;
    uint8_t bus, address;
    libusb_device *dev;
    struct usb_target target;
    pthread_t thread;
};

static struct gipb_shm *shm;
static struct slot slots[GIPB_MAX_PADS];
static pthread_mutex_t slots_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile sig_atomic_t running = 1;
static int verbose;
static struct gip_options options;

/* Devices we failed to open, so we do not retry them every scan. */
static struct { uint8_t bus, address, seen; } ignored[MAX_IGNORED];
static int ignored_count;

static void log_msg(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "gipbridged: ");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static void on_signal(int sig)
{
    (void)sig;
    running = 0;
}

static struct gipb_shm *open_state_file(const char *path)
{
    int fd = open(path, O_RDWR | O_CREAT, 0644);
    if (fd < 0) {
        log_msg("cannot open %s: %s", path, strerror(errno));
        return NULL;
    }
    /* Never truncate below the current size: a Wine process may already
     * have the file mapped from a previous run. */
    if (ftruncate(fd, sizeof(struct gipb_shm)) != 0) {
        log_msg("cannot size %s: %s", path, strerror(errno));
        close(fd);
        return NULL;
    }
    void *map = mmap(NULL, sizeof(struct gipb_shm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (map == MAP_FAILED) {
        log_msg("cannot map %s: %s", path, strerror(errno));
        return NULL;
    }
    struct gipb_shm *s = map;
    for (int i = 0; i < GIPB_MAX_PADS; i++) {
        gipb_write_begin(&s->pads[i]);
        s->pads[i].connected = 0;
        gipb_write_end(&s->pads[i]);
    }
    s->version = GIPB_VERSION;
    __atomic_store_n(&s->magic, GIPB_MAGIC, __ATOMIC_RELEASE);
    return s;
}

static int find_gip_interface(libusb_device *dev, struct usb_target *out)
{
    struct libusb_config_descriptor *cfg;
    if (libusb_get_config_descriptor(dev, 0, &cfg) != 0)
        return -1;

    int found = -1;
    for (int i = 0; i < cfg->bNumInterfaces && found < 0; i++) {
        if (cfg->interface[i].num_altsetting < 1)
            continue;
        const struct libusb_interface_descriptor *alt = &cfg->interface[i].altsetting[0];
        if (alt->bInterfaceClass != GIP_IF_CLASS ||
            alt->bInterfaceSubClass != GIP_IF_SUBCLASS ||
            alt->bInterfaceProtocol != GIP_IF_PROTOCOL)
            continue;

        out->ep_in = out->ep_out = 0;
        for (int e = 0; e < alt->bNumEndpoints; e++) {
            const struct libusb_endpoint_descriptor *ep = &alt->endpoint[e];
            if ((ep->bmAttributes & 0x03) != LIBUSB_TRANSFER_TYPE_INTERRUPT)
                continue;
            if (ep->bEndpointAddress & LIBUSB_ENDPOINT_IN) {
                if (!out->ep_in)
                    out->ep_in = ep->bEndpointAddress;
            } else if (!out->ep_out) {
                out->ep_out = ep->bEndpointAddress;
            }
        }
        if (out->ep_in && out->ep_out) {
            out->config_value = cfg->bConfigurationValue;
            out->interface = alt->bInterfaceNumber;
            found = 0;
        }
    }
    libusb_free_config_descriptor(cfg);
    return found;
}

static void dump(const char *dir, const uint8_t *buf, int len)
{
    if (!verbose)
        return;
    fprintf(stderr, "gipbridged: %s", dir);
    for (int i = 0; i < len; i++)
        fprintf(stderr, " %02x", buf[i]);
    fputc('\n', stderr);
}

static int send_packet(libusb_device_handle *h, uint8_t ep, uint8_t *buf, int len)
{
    int sent = 0;
    dump(">>", buf, len);
    int r = libusb_interrupt_transfer(h, ep, buf, len, &sent, 1000);
    if (r != 0)
        log_msg("send failed: %s", libusb_error_name(r));
    return r;
}

static void send_init(libusb_device_handle *h, const struct usb_target *t,
                      uint16_t vid, uint16_t pid, uint8_t *seq)
{
    for (size_t i = 0; i < gip_init_packet_count; i++) {
        const struct gip_init_packet *p = &gip_init_packets[i];
        if ((p->vendor_id && p->vendor_id != vid) || (p->product_id && p->product_id != pid))
            continue;
        uint8_t buf[GIP_MAX_PACKET];
        memcpy(buf, p->data, p->len);
        buf[2] = (*seq)++;
        send_packet(h, t->ep_out, buf, p->len);
    }
}

static void send_rumble(libusb_device_handle *h, const struct usb_target *t,
                        uint8_t *seq, uint16_t low, uint16_t high)
{
    uint8_t pkt[GIP_MAX_PACKET];
    size_t len = gip_rumble_packet((*seq)++, low, high, pkt);
    send_packet(h, t->ep_out, pkt, (int)len);
}

static void publish(struct gipb_pad *pad, const struct gip_state *raw)
{
    struct gip_state st = *raw;
    gip_apply_options(&st, &options);

    gipb_write_begin(pad);
    pad->buttons = st.buttons;
    pad->left_trigger = st.left_trigger;
    pad->right_trigger = st.right_trigger;
    pad->lx = st.lx;
    pad->ly = st.ly;
    pad->rx = st.rx;
    pad->ry = st.ry;
    pad->packet++;
    gipb_write_end(pad);
}

static void *pad_thread(void *arg)
{
    struct slot *s = arg;
    struct gipb_pad *pad = &shm->pads[s->index];
    const struct usb_target *t = &s->target;
    libusb_device_handle *h = NULL;
    int open_failed = 1;
    struct libusb_device_descriptor desc;
    libusb_get_device_descriptor(s->dev, &desc);

    int r = libusb_open(s->dev, &h);
    if (r != 0) {
        log_msg("cannot open %04x:%04x: %s", desc.idVendor, desc.idProduct, libusb_error_name(r));
        goto done;
    }
    int current = -1;
    libusb_get_configuration(h, &current);
    if (current != t->config_value && (r = libusb_set_configuration(h, t->config_value)) != 0) {
        log_msg("cannot configure %04x:%04x: %s", desc.idVendor, desc.idProduct, libusb_error_name(r));
        goto done;
    }
    if ((r = libusb_claim_interface(h, t->interface)) != 0) {
        /* Typically macOS's own driver owns it (official Microsoft pads). */
        log_msg("skipping %04x:%04x: %s", desc.idVendor, desc.idProduct, libusb_error_name(r));
        goto done;
    }

    char name[64] = "";
    unsigned char product[48] = "", maker[48] = "";
    if (desc.iManufacturer)
        libusb_get_string_descriptor_ascii(h, desc.iManufacturer, maker, sizeof(maker));
    if (desc.iProduct)
        libusb_get_string_descriptor_ascii(h, desc.iProduct, product, sizeof(product));
    snprintf(name, sizeof(name), "%s%s%s", maker, maker[0] ? " " : "", product);
    log_msg("pad %d: %s (%04x:%04x)", s->index + 1, name, desc.idVendor, desc.idProduct);

    open_failed = 0;
    uint8_t seq = 1;
    send_init(h, t, desc.idVendor, desc.idProduct, &seq);

    struct gip_state st = { 0 };
    gipb_write_begin(pad);
    memset((char *)pad + sizeof(pad->seq), 0, sizeof(*pad) - sizeof(pad->seq));
    pad->vendor_id = desc.idVendor;
    pad->product_id = desc.idProduct;
    memcpy(pad->name, name, sizeof(pad->name));
    pad->connected = 1;
    gipb_write_end(pad);

    uint32_t rumble_seen = __atomic_load_n(&pad->rumble_seq, __ATOMIC_ACQUIRE);
    uint32_t polls_seen = 0;
    uint64_t polls_changed_at = now_ms();
    uint16_t want_low = 0, want_high = 0, sent_low = 0, sent_high = 0;

    while (running) {
        uint8_t buf[GIP_MAX_PACKET], ack[GIP_MAX_PACKET];
        int n = 0;
        r = libusb_interrupt_transfer(h, t->ep_in, buf, sizeof(buf), &n, READ_TIMEOUT_MS);
        if (r == 0 && n > 0) {
            size_t ack_len;
            dump("<<", buf, n);
            enum gip_result res = gip_handle_packet(buf, (size_t)n, &st, ack, &ack_len);
            if (ack_len)
                send_packet(h, t->ep_out, ack, (int)ack_len);
            if (res == GIP_ANNOUNCED) /* controller reset itself; start it again */
                send_init(h, t, desc.idVendor, desc.idProduct, &seq);
            else if (res == GIP_STATE_CHANGED)
                publish(pad, &st);
        } else if (r != 0 && r != LIBUSB_ERROR_TIMEOUT && r != LIBUSB_ERROR_OVERFLOW) {
            log_msg("pad %d disconnected (%s)", s->index + 1, libusb_error_name(r));
            break;
        }

        /* Rumble requested by the game. Games often resend the same
         * values every frame, so only changes go to the controller. */
        uint32_t rumble_now = __atomic_load_n(&pad->rumble_seq, __ATOMIC_ACQUIRE);
        if (rumble_now != rumble_seen) {
            rumble_seen = rumble_now;
            want_low = pad->rumble_low;
            want_high = pad->rumble_high;
        }

        /* A game that quits or hangs mid-rumble must not leave it buzzing */
        uint32_t polls = __atomic_load_n(&pad->client_polls, __ATOMIC_RELAXED);
        if (polls != polls_seen) {
            polls_seen = polls;
            polls_changed_at = now_ms();
        } else if (now_ms() - polls_changed_at > RUMBLE_IDLE_MS) {
            want_low = want_high = 0;
        }

        if (want_low != sent_low || want_high != sent_high) {
            send_rumble(h, t, &seq, want_low, want_high);
            sent_low = want_low;
            sent_high = want_high;
        }
    }

    if (sent_low || sent_high)
        send_rumble(h, t, &seq, 0, 0);
    gipb_write_begin(pad);
    pad->connected = 0;
    gipb_write_end(pad);
    libusb_release_interface(h, t->interface);

done:
    if (h)
        libusb_close(h);
    if (open_failed && r != LIBUSB_ERROR_NO_DEVICE && running) {
        pthread_mutex_lock(&slots_lock);
        if (ignored_count < MAX_IGNORED) {
            ignored[ignored_count].bus = s->bus;
            ignored[ignored_count].address = s->address;
            ignored[ignored_count].seen = 1;
            ignored_count++;
        }
        pthread_mutex_unlock(&slots_lock);
    }
    libusb_unref_device(s->dev);
    pthread_mutex_lock(&slots_lock);
    s->state = SLOT_FINISHED;
    pthread_mutex_unlock(&slots_lock);
    return NULL;
}

static int is_known(uint8_t bus, uint8_t address)
{
    for (int i = 0; i < GIPB_MAX_PADS; i++) {
        if (slots[i].state != SLOT_FREE && slots[i].bus == bus && slots[i].address == address)
            return 1;
    }
    for (int i = 0; i < ignored_count; i++) {
        if (ignored[i].bus == bus && ignored[i].address == address) {
            ignored[i].seen = 1;
            return 1;
        }
    }
    return 0;
}

static void reap_finished(void)
{
    for (int i = 0; i < GIPB_MAX_PADS; i++) {
        pthread_mutex_lock(&slots_lock);
        int finished = slots[i].state == SLOT_FINISHED;
        pthread_mutex_unlock(&slots_lock);
        if (finished) {
            pthread_join(slots[i].thread, NULL);
            slots[i].state = SLOT_FREE;
        }
    }
}

static void scan(libusb_context *ctx)
{
    libusb_device **list;
    ssize_t count = libusb_get_device_list(ctx, &list);
    if (count < 0)
        return;

    pthread_mutex_lock(&slots_lock);
    for (int i = 0; i < ignored_count; i++)
        ignored[i].seen = 0;

    for (ssize_t d = 0; d < count; d++) {
        libusb_device *dev = list[d];
        uint8_t bus = libusb_get_bus_number(dev), address = libusb_get_device_address(dev);
        struct usb_target target;
        if (is_known(bus, address) || find_gip_interface(dev, &target) != 0)
            continue;

        int free_slot = -1;
        for (int i = 0; i < GIPB_MAX_PADS && free_slot < 0; i++) {
            if (slots[i].state == SLOT_FREE)
                free_slot = i;
        }
        if (free_slot < 0)
            break;

        struct slot *s = &slots[free_slot];
        s->state = SLOT_RUNNING;
        s->index = free_slot;
        s->bus = bus;
        s->address = address;
        s->target = target;
        s->dev = libusb_ref_device(dev);
        if (pthread_create(&s->thread, NULL, pad_thread, s) != 0) {
            libusb_unref_device(dev);
            s->state = SLOT_FREE;
        }
    }

    /* Forget ignored devices that were unplugged; their address is reused. */
    int kept = 0;
    for (int i = 0; i < ignored_count; i++) {
        if (ignored[i].seen)
            ignored[kept++] = ignored[i];
    }
    ignored_count = kept;
    pthread_mutex_unlock(&slots_lock);

    libusb_free_device_list(list, 1);
}

static int list_devices(libusb_context *ctx)
{
    libusb_device **list;
    ssize_t count = libusb_get_device_list(ctx, &list);
    int found = 0;
    for (ssize_t d = 0; d < count; d++) {
        struct libusb_device_descriptor desc;
        struct usb_target t;
        if (libusb_get_device_descriptor(list[d], &desc) != 0 || find_gip_interface(list[d], &t) != 0)
            continue;
        printf("%04x:%04x  bus %d address %d  interface %d  in 0x%02x out 0x%02x\n",
               desc.idVendor, desc.idProduct, libusb_get_bus_number(list[d]),
               libusb_get_device_address(list[d]), t.interface, t.ep_in, t.ep_out);
        found++;
    }
    if (count >= 0)
        libusb_free_device_list(list, 1);
    if (!found)
        printf("no GIP controllers found\n");
    return found ? 0 : 1;
}

/* Reads the state file like the Wine DLL does and prints it live. */
static int monitor(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        log_msg("cannot open %s: is gipbridged running?", path);
        return 1;
    }
    const struct gipb_shm *s = mmap(NULL, sizeof(*s), PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (s == MAP_FAILED || s->magic != GIPB_MAGIC) {
        log_msg("%s is not a gip-bridge state file", path);
        return 1;
    }
    signal(SIGINT, on_signal);
    while (running) {
        printf("\r");
        for (int i = 0; i < GIPB_MAX_PADS; i++) {
            struct gipb_pad p;
            gipb_read(&s->pads[i], &p);
            if (p.connected)
                printf("[%d] btn %04x LT %3u RT %3u L %6d %6d R %6d %6d  ", i + 1, p.buttons,
                       p.left_trigger, p.right_trigger, p.lx, p.ly, p.rx, p.ry);
        }
        printf("\033[K");
        fflush(stdout);
        usleep(50 * 1000);
    }
    printf("\n");
    return 0;
}

/* Rumbles every connected pad for a second, the same way a game would. */
static int rumble_test(const char *path)
{
    int fd = open(path, O_RDWR);
    if (fd < 0) {
        log_msg("cannot open %s: is gipbridged running?", path);
        return 1;
    }
    struct gipb_shm *s = mmap(NULL, sizeof(*s), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (s == MAP_FAILED || s->magic != GIPB_MAGIC) {
        log_msg("%s is not a gip-bridge state file", path);
        return 1;
    }

    int found = 0;
    for (int step = 0; step < 2; step++) {
        uint16_t level = step == 0 ? 40000 : 0;
        for (int i = 0; i < GIPB_MAX_PADS; i++) {
            struct gipb_pad *pad = &s->pads[i];
            if (!__atomic_load_n(&pad->connected, __ATOMIC_ACQUIRE))
                continue;
            found = 1;
            pad->rumble_low = level;
            pad->rumble_high = level;
            __atomic_add_fetch(&pad->rumble_seq, 1, __ATOMIC_RELEASE);
        }
        /* Keep polling so the daemon's idle guard does not cut it short */
        for (int t = 0; step == 0 && t < 20; t++) {
            for (int i = 0; i < GIPB_MAX_PADS; i++)
                __atomic_add_fetch(&s->pads[i].client_polls, 1, __ATOMIC_RELAXED);
            usleep(50 * 1000);
        }
    }
    if (!found)
        log_msg("no controllers connected");
    else
        printf("sent 1 second of rumble (close any running game first, it overrides this)\n");
    return found ? 0 : 1;
}

static void usage(void)
{
    fprintf(stderr,
            "usage: gipbridged [-v] [--state PATH] [--lt-deadzone PCT] [--rt-deadzone PCT]\n"
            "                  [--stick-deadzone PCT] [--bumpers-as-triggers]\n"
            "                  [--list | --monitor | --test-rumble]\n"
            "  -v                 log every USB packet\n"
            "  --lt-deadzone PCT  ignore the left trigger below PCT%% of its travel\n"
            "  --rt-deadzone PCT  same for the right trigger\n"
            "  --stick-deadzone PCT  ignore both sticks below PCT%% of their travel\n"
            "  --bumpers-as-triggers  swap LB with LT and RB with RT\n"
            "  --state PATH       shared state file (default %s, or $%s)\n"
            "  --list             print connected GIP controllers and exit\n"
            "  --monitor          show live input from a running gipbridged\n"
            "  --test-rumble      rumble connected controllers for one second\n",
            GIPB_STATE_PATH_UNIX, GIPB_STATE_ENV);
}

int main(int argc, char **argv)
{
    const char *state_path = getenv(GIPB_STATE_ENV);
    int list_only = 0, monitor_only = 0, rumble_only = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) {
            verbose = 1;
        } else if (!strcmp(argv[i], "--list")) {
            list_only = 1;
        } else if (!strcmp(argv[i], "--monitor")) {
            monitor_only = 1;
        } else if (!strcmp(argv[i], "--test-rumble")) {
            rumble_only = 1;
        } else if ((!strcmp(argv[i], "--lt-deadzone") || !strcmp(argv[i], "--rt-deadzone")) && i + 1 < argc) {
            int percent = atoi(argv[i + 1]);
            if (percent < 0 || percent > 95) {
                log_msg("%s must be between 0 and 95", argv[i]);
                return 2;
            }
            options.trigger_deadzone[argv[i][2] == 'r'] = (unsigned)percent;
            i++;
        } else if (!strcmp(argv[i], "--stick-deadzone") && i + 1 < argc) {
            int percent = atoi(argv[i + 1]);
            if (percent < 0 || percent > 95) {
                log_msg("%s must be between 0 and 95", argv[i]);
                return 2;
            }
            options.stick_deadzone = (unsigned)percent;
            i++;
        } else if (!strcmp(argv[i], "--bumpers-as-triggers")) {
            options.bumpers_as_triggers = 1;
        } else if (!strcmp(argv[i], "--state") && i + 1 < argc) {
            state_path = argv[++i];
        } else {
            usage();
            return 2;
        }
    }
    if (!state_path)
        state_path = GIPB_STATE_PATH_UNIX;
    if (monitor_only)
        return monitor(state_path);
    if (rumble_only)
        return rumble_test(state_path);

    libusb_context *ctx;
    int r = libusb_init(&ctx);
    if (r != 0) {
        log_msg("libusb_init failed: %s", libusb_error_name(r));
        return 1;
    }
    if (list_only) {
        r = list_devices(ctx);
        libusb_exit(ctx);
        return r;
    }

    shm = open_state_file(state_path);
    if (!shm)
        return 1;

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    log_msg("running; state file %s", state_path);

    for (unsigned tick = 0; running; tick++) {
        if (tick % SCAN_EVERY_TICKS == 0) {
            reap_finished();
            scan(ctx);
        }
        __atomic_add_fetch(&shm->heartbeat, 1, __ATOMIC_RELEASE);
        usleep(TICK_MS * 1000);
    }

    for (int i = 0; i < GIPB_MAX_PADS; i++) {
        if (slots[i].state != SLOT_FREE)
            pthread_join(slots[i].thread, NULL);
    }
    libusb_exit(ctx);
    log_msg("stopped");
    return 0;
}
