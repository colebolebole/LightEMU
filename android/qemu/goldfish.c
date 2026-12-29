/*
 * The screen, touch panel with keys, and battery of Google's Android 4.x emulator.
 * Registers are as used by the drivers in the emulator's Linux 3.10 kernel.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "app.h"
#include "system/address-spaces.h"
#include "ui/console.h"
#include "ui/input.h"
#include "ui/surface.h"
#include "hw/display/framebuffer.h"
#include "standard-headers/linux/input-event-codes.h"

/* ---- Screen ---- */

#define TYPE_GOLDFISH_FB "goldfish-fb"
OBJECT_DECLARE_SIMPLE_TYPE(GoldfishFb, GOLDFISH_FB)

enum {
    FB_WIDTH = 0x00, FB_HEIGHT = 0x04, FB_INT_STATUS = 0x08, FB_INT_ENABLE = 0x0c,
    FB_SET_BASE = 0x10, FB_SET_ROTATION = 0x14, FB_SET_BLANK = 0x18,
    FB_WIDTH_MM = 0x1c, FB_HEIGHT_MM = 0x20, FB_FORMAT = 0x24,
};
enum { FB_INT_VSYNC = 1, FB_INT_BASE_DONE = 2 };
enum { FORMAT_RGBX_8888 = 2, FORMAT_RGB_565 = 4 };
#define FRAME_NS (NANOSECONDS_PER_SECOND / 60)

struct GoldfishFb {
    SysBusDevice parent;
    MemoryRegion io;
    MemoryRegionSection section;
    qemu_irq irq;
    QemuConsole *con;
    QEMUTimer *frame;
    uint32_t width, height, width_mm, height_mm, depth;
    uint32_t base, pending, enabled;
    bool blank, moved, redraw;
};

static void fb_irq(GoldfishFb *s)
{
    qemu_set_irq(s->irq, (s->pending & s->enabled) != 0);
}

/* The driver waits for this after each new frame, which paces the guest to the frame rate. */
static void fb_frame(void *opaque)
{
    GoldfishFb *s = opaque;

    s->pending |= FB_INT_BASE_DONE;
    fb_irq(s);
}

static void fb_line_565(void *opaque, uint8_t *dst, const uint8_t *src, int width, int step)
{
    uint32_t *d = (uint32_t *)dst;

    for (int i = 0; i < width; i++) {
        uint32_t p = lduw_le_p(src + i * 2);
        uint32_t r = p >> 11, g = p >> 5 & 63, b = p & 31;

        d[i] = (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
    }
}

static void fb_line_rgbx(void *opaque, uint8_t *dst, const uint8_t *src, int width, int step)
{
    uint32_t *d = (uint32_t *)dst;

    for (int i = 0; i < width; i++) {
        d[i] = src[i * 4] << 16 | src[i * 4 + 1] << 8 | src[i * 4 + 2];
    }
}

static bool fb_update(void *opaque)
{
    GoldfishFb *s = opaque;
    DisplaySurface *surface = qemu_console_surface(s->con);
    int first = 0, last = 0, row = s->width * s->depth / 8;

    if (s->blank || !s->base) {
        if (s->redraw) {
            memset(surface_data(surface), 0, surface_stride(surface) * s->height);
            qemu_console_update_full(s->con);
            s->redraw = false;
        }
        return true;
    }
    if (s->moved) {
        framebuffer_update_memory_section(&s->section, get_system_memory(), s->base, s->height, row);
        s->moved = false;
        s->redraw = true;
    }
    framebuffer_update_display(surface, &s->section, s->width, s->height, row,
                               surface_stride(surface), 4, s->redraw,
                               s->depth == 32 ? fb_line_rgbx : fb_line_565, s, &first, &last);
    s->redraw = false;
    if (first >= 0) {
        qemu_console_update(s->con, 0, first, s->width, last - first + 1);
    }
    return true;
}

static void fb_invalidate(void *opaque)
{
    GOLDFISH_FB(opaque)->redraw = true;
}

static const GraphicHwOps fb_console_ops = {
    .invalidate = fb_invalidate,
    .gfx_update = fb_update,
};

static uint64_t fb_read(void *opaque, hwaddr at, unsigned size)
{
    GoldfishFb *s = opaque;
    uint32_t v;

    switch (at) {
    case FB_WIDTH: return s->width;
    case FB_HEIGHT: return s->height;
    case FB_WIDTH_MM: return s->width_mm;
    case FB_HEIGHT_MM: return s->height_mm;
    case FB_FORMAT: return s->depth == 32 ? FORMAT_RGBX_8888 : FORMAT_RGB_565;
    case FB_INT_STATUS:
        v = s->pending & s->enabled;
        s->pending &= ~v;
        fb_irq(s);
        return v;
    }
    qemu_log_mask(LOG_GUEST_ERROR, "goldfish-fb: read at 0x%x\n", (unsigned)at);
    return 0;
}

static void fb_write(void *opaque, hwaddr at, uint64_t v, unsigned size)
{
    GoldfishFb *s = opaque;

    switch (at) {
    case FB_INT_ENABLE:
        s->enabled = v;
        fb_irq(s);
        break;
    case FB_SET_BASE:
        s->moved |= s->base != v;
        s->base = v;
        if (!timer_pending(s->frame)) {
            timer_mod(s->frame, (qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / FRAME_NS + 1) * FRAME_NS);
        }
        break;
    case FB_SET_BLANK:
        s->blank = v;
        s->redraw = true;
        break;
    case FB_SET_ROTATION: /* the driver only ever sets 0 */
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "goldfish-fb: write at 0x%x\n", (unsigned)at);
    }
}

static const MemoryRegionOps fb_ops = {
    .read = fb_read,
    .write = fb_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void fb_reset(DeviceState *dev)
{
    GoldfishFb *s = GOLDFISH_FB(dev);

    timer_del(s->frame);
    s->base = s->pending = s->enabled = 0;
    s->blank = false;
    s->redraw = true;
    fb_irq(s);
}

static void fb_realize(DeviceState *dev, Error **errp)
{
    GoldfishFb *s = GOLDFISH_FB(dev);

    if (s->depth != 16 && s->depth != 32) {
        error_setg(errp, "goldfish-fb: depth must be 16 or 32");
        return;
    }
    memory_region_init_io(&s->io, OBJECT(dev), &fb_ops, s, "goldfish-fb", 0x100);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->io);
    sysbus_init_irq(SYS_BUS_DEVICE(dev), &s->irq);
    s->frame = timer_new_ns(QEMU_CLOCK_VIRTUAL, fb_frame, s);
    s->con = qemu_graphic_console_create(dev, 0, &fb_console_ops, s);
    qemu_console_resize(s->con, s->width, s->height);
}

static const Property fb_properties[] = {
    DEFINE_PROP_UINT32("width", GoldfishFb, width, 480),
    DEFINE_PROP_UINT32("height", GoldfishFb, height, 800),
    DEFINE_PROP_UINT32("width-mm", GoldfishFb, width_mm, 52),
    DEFINE_PROP_UINT32("height-mm", GoldfishFb, height_mm, 87),
    DEFINE_PROP_UINT32("depth", GoldfishFb, depth, 16),
};

static void fb_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = fb_realize;
    dc->user_creatable = false;
    device_class_set_legacy_reset(dc, fb_reset);
    device_class_set_props(dc, fb_properties);
}

/* ---- Touch panel and keys ---- */

#define TYPE_GOLDFISH_EVENTS "goldfish-events"
OBJECT_DECLARE_SIMPLE_TYPE(GoldfishEvents, GOLDFISH_EVENTS)

enum { EVENTS_READ = 0x00, EVENTS_PAGE = 0x00, EVENTS_LEN = 0x04, EVENTS_DATA = 0x08 };
enum { PAGE_NAME = 0, PAGE_BITS = 0x10000, PAGE_ABS = 0x20000 };
#define QUEUE 3072 /* 32-bit values, three to an event */
#define RESERVE (3 * (6 * MAX_FINGERS + 2)) /* the longest report */

struct GoldfishEvents {
    SysBusDevice parent;
    MemoryRegion io;
    qemu_irq irq;
    uint32_t width, height;
    uint32_t page;
    QemuInputHandlerState *input;
    uint8_t data[(ABS_MT_TRACKING_ID + 1) * 16]; /* room for the largest answer, the axes */
    uint32_t len;
    uint32_t queue[QUEUE];
    unsigned head, count;
    bool ready;
    struct { bool down; int id; } slots[MAX_FINGERS]; /* what the guest was last told */
    int last_number;
    int fingers_down;
    Finger mouse; /* of QEMU's own input, which has only one */
    bool mouse_down, mouse_moved;
};

/* Only what the phone has: with letter keys, Android would hide its on-screen keyboard. */
static const uint16_t phone_keys[] = {
    KEY_HOME, KEY_HOMEPAGE, KEY_BACK, KEY_MENU, KEY_SEARCH, KEY_POWER, KEY_VOLUMEUP, KEY_VOLUMEDOWN,
    BTN_TOUCH,
};

static const uint8_t axes[] = { ABS_MT_SLOT, ABS_MT_POSITION_X, ABS_MT_POSITION_Y, ABS_MT_TRACKING_ID };

static bool phone_has(unsigned key)
{
    for (int i = 0; i < ARRAY_SIZE(phone_keys); i++) {
        if (phone_keys[i] == key) {
            return true;
        }
    }
    return false;
}

static void events_put(GoldfishEvents *s, uint32_t type, uint32_t code, uint32_t value)
{
    const uint32_t event[3] = { type, code, value };

    if (!s->ready || s->count + 3 > QUEUE) {
        return;
    }
    for (int i = 0; i < 3; i++) {
        s->queue[(s->head + s->count++) % QUEUE] = event[i];
    }
    qemu_set_irq(s->irq, 1);
}

/*
 * Says where all fingers are, in the way that the driver knows ("protocol B"): each finger has a slot for as long as it is
 * down, and a number there that no finger before had.
 */
static void events_fingers(GoldfishEvents *s, const Finger *f, int n)
{
    bool kept[MAX_FINGERS] = { false }, same = true;
    int slot[MAX_FINGERS];

    for (int i = 0; i < n; i++) {
        slot[i] = -1;
        for (int k = 0; k < MAX_FINGERS; k++) {
            if (s->slots[k].down && s->slots[k].id == f[i].id) {
                slot[i] = k;
                kept[k] = true;
            }
        }
        same &= slot[i] >= 0;
    }
    same &= n == s->fingers_down;
    /* Leave out movements that come too fast, but never a finger that comes or goes: it would stay down for good. */
    if (same && (!n || s->count > QUEUE - 3 * RESERVE)) {
        return;
    }
    for (int k = 0; k < MAX_FINGERS; k++) {
        if (s->slots[k].down && !kept[k]) {
            events_put(s, EV_ABS, ABS_MT_SLOT, k);
            events_put(s, EV_ABS, ABS_MT_TRACKING_ID, -1);
            s->slots[k].down = false;
        }
    }
    for (int i = 0; i < n; i++) {
        bool new = slot[i] < 0;

        for (int k = 0; new && slot[i] < 0; k++) { /* there is one: n is at most MAX_FINGERS */
            if (!s->slots[k].down) {
                slot[i] = k;
                s->slots[k].down = true;
                s->slots[k].id = f[i].id;
            }
        }
        events_put(s, EV_ABS, ABS_MT_SLOT, slot[i]);
        if (new) {
            s->last_number = (s->last_number + 1) & 0xffff;
            events_put(s, EV_ABS, ABS_MT_TRACKING_ID, s->last_number);
        }
        events_put(s, EV_ABS, ABS_MT_POSITION_X, CLAMP(f[i].x, 0, (int)s->width - 1));
        events_put(s, EV_ABS, ABS_MT_POSITION_Y, CLAMP(f[i].y, 0, (int)s->height - 1));
    }
    if (!n != !s->fingers_down) {
        events_put(s, EV_KEY, BTN_TOUCH, n != 0);
    }
    events_put(s, EV_SYN, SYN_REPORT, 0);
    s->fingers_down = n;
}

static void events_input(DeviceState *dev, QemuConsole *src, QemuInputEvent *e)
{
    GoldfishEvents *s = GOLDFISH_EVENTS(dev);

    switch (e->type) {
    case INPUT_EVENT_KIND_KEY:
        if (phone_has(e->key.key)) {
            events_put(s, EV_KEY, e->key.key, e->key.down);
        }
        break;
    case INPUT_EVENT_KIND_BTN:
        if (e->btn.button == INPUT_BUTTON_LEFT) {
            s->mouse_down = e->btn.down;
            s->mouse_moved = true;
        }
        break;
    case INPUT_EVENT_KIND_ABS:
        *(e->abs.axis == INPUT_AXIS_X ? &s->mouse.x : &s->mouse.y) =
            qemu_input_scale_axis(e->abs.value, INPUT_EVENT_ABS_MIN, INPUT_EVENT_ABS_MAX, 0,
                                  (e->abs.axis == INPUT_AXIS_X ? s->width : s->height) - 1);
        s->mouse_moved = true;
        break;
    default:
        break;
    }
}

static void events_sync(DeviceState *dev)
{
    GoldfishEvents *s = GOLDFISH_EVENTS(dev);

    if (s->mouse_moved) {
        s->mouse_moved = false;
        events_fingers(s, &s->mouse, s->mouse_down);
    } else {
        events_put(s, EV_SYN, SYN_REPORT, 0);
    }
}

static GoldfishEvents *panel;

void goldfish_touch(const Finger *fingers, int n)
{
    if (panel) {
        events_fingers(panel, fingers, MIN(n, MAX_FINGERS));
    }
}

void goldfish_key(int code, bool down)
{
    if (panel && phone_has(code)) {
        events_put(panel, EV_KEY, code, down);
        events_put(panel, EV_SYN, SYN_REPORT, 0);
    }
}

static const QemuInputHandler events_handler = {
    .name = "Galaxy Light touch panel",
    .mask = INPUT_EVENT_MASK_KEY | INPUT_EVENT_MASK_BTN | INPUT_EVENT_MASK_ABS,
    .event = events_input,
    .sync = events_sync,
};

static void events_page(GoldfishEvents *s, uint32_t page)
{
    QEMU_BUILD_BUG_ON(sizeof(s->data) < KEY_CNT / 8);

    memset(s->data, 0, sizeof(s->data));
    s->page = page;
    s->len = 0;
    switch (page) {
    case PAGE_NAME: /* Samsung's system has a qwerty2.idc that says this is a touch screen */
        s->len = strlen("qwerty2");
        memcpy(s->data, "qwerty2", s->len);
        break;
    case PAGE_BITS | EV_SYN:
        s->data[0] = 1 << EV_SYN | 1 << EV_KEY | 1 << EV_ABS;
        s->len = 1;
        break;
    case PAGE_BITS | EV_KEY:
        for (int i = 0; i < ARRAY_SIZE(phone_keys); i++) {
            s->data[phone_keys[i] / 8] |= 1 << phone_keys[i] % 8;
            s->len = MAX(s->len, phone_keys[i] / 8 + 1);
        }
        break;
    case PAGE_BITS | EV_ABS:
        for (int i = 0; i < ARRAY_SIZE(axes); i++) {
            s->data[axes[i] / 8] |= 1 << axes[i] % 8;
            s->len = MAX(s->len, axes[i] / 8 + 1);
        }
        break;
    case PAGE_ABS | EV_ABS: /* minimum, maximum, fuzz, flat */
        stl_le_p(s->data + ABS_MT_POSITION_X * 16 + 4, s->width - 1);
        stl_le_p(s->data + ABS_MT_POSITION_Y * 16 + 4, s->height - 1);
        stl_le_p(s->data + ABS_MT_TRACKING_ID * 16 + 4, 0xffff);
        stl_le_p(s->data + ABS_MT_SLOT * 16 + 4, MAX_FINGERS - 1); /* the driver makes room for as many */
        s->len = (ABS_MT_TRACKING_ID + 1) * 16;
        s->ready = true; /* the driver's last question before it listens */
        break;
    }
}

static uint64_t events_read(void *opaque, hwaddr at, unsigned size)
{
    GoldfishEvents *s = opaque;
    uint32_t v = 0;

    if (at == EVENTS_READ) {
        if (s->count) {
            v = s->queue[s->head];
            s->head = (s->head + 1) % QUEUE;
            s->count--;
        }
        qemu_set_irq(s->irq, s->count != 0);
    } else if (at == EVENTS_LEN) {
        v = s->len;
    } else {
        for (unsigned i = 0; i < size && at - EVENTS_DATA + i < sizeof(s->data); i++) {
            v |= (uint32_t)s->data[at - EVENTS_DATA + i] << i * 8;
        }
    }
    return v;
}

static void events_write(void *opaque, hwaddr at, uint64_t v, unsigned size)
{
    if (at == EVENTS_PAGE) {
        events_page(opaque, v);
    }
}

static const MemoryRegionOps events_ops = {
    .read = events_read,
    .write = events_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl.min_access_size = 1, /* names and bits are read by the byte */
    .impl.max_access_size = 4,
};

static void events_reset(DeviceState *dev)
{
    GoldfishEvents *s = GOLDFISH_EVENTS(dev);

    s->head = s->count = 0;
    s->fingers_down = 0;
    memset(s->slots, 0, sizeof(s->slots));
    s->ready = false;
    events_page(s, PAGE_NAME);
    qemu_set_irq(s->irq, 0);
}

static void events_realize(DeviceState *dev, Error **errp)
{
    GoldfishEvents *s = GOLDFISH_EVENTS(dev);

    memory_region_init_io(&s->io, OBJECT(dev), &events_ops, s, "goldfish-events", 0x1000);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->io);
    sysbus_init_irq(SYS_BUS_DEVICE(dev), &s->irq);
    panel = s;
    s->input = qemu_input_handler_register(dev, &events_handler);
}

static const Property events_properties[] = {
    DEFINE_PROP_UINT32("width", GoldfishEvents, width, 480),
    DEFINE_PROP_UINT32("height", GoldfishEvents, height, 800),
};

static void events_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    dc->realize = events_realize;
    dc->user_creatable = false;
    device_class_set_legacy_reset(dc, events_reset);
    device_class_set_props(dc, events_properties);
}

/* ---- Battery: full and on the charger until the app can pass on the real one ---- */

#define TYPE_GOLDFISH_BATTERY "goldfish-battery"
OBJECT_DECLARE_SIMPLE_TYPE(GoldfishBattery, GOLDFISH_BATTERY)

struct GoldfishBattery {
    SysBusDevice parent;
    MemoryRegion io;
    qemu_irq irq;
};

static uint64_t battery_read(void *opaque, hwaddr at, unsigned size)
{
    switch (at) {
    case 0x08: return 1;   /* on the charger */
    case 0x0c: return 4;   /* POWER_SUPPLY_STATUS_FULL */
    case 0x10: return 1;   /* POWER_SUPPLY_HEALTH_GOOD */
    case 0x14: return 1;   /* present */
    case 0x18: return 100; /* percent */
    }
    return 0;              /* no interrupt pending */
}

static void battery_write(void *opaque, hwaddr at, uint64_t v, unsigned size)
{
}

static const MemoryRegionOps battery_ops = {
    .read = battery_read,
    .write = battery_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void battery_realize(DeviceState *dev, Error **errp)
{
    GoldfishBattery *s = GOLDFISH_BATTERY(dev);

    memory_region_init_io(&s->io, OBJECT(dev), &battery_ops, s, "goldfish-battery", 0x1000);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->io);
    sysbus_init_irq(SYS_BUS_DEVICE(dev), &s->irq);
}

static void battery_class_init(ObjectClass *oc, const void *data)
{
    DEVICE_CLASS(oc)->realize = battery_realize;
    DEVICE_CLASS(oc)->user_creatable = false;
}

static const TypeInfo goldfish_types[] = {
    { .name = TYPE_GOLDFISH_FB, .parent = TYPE_SYS_BUS_DEVICE,
      .instance_size = sizeof(GoldfishFb), .class_init = fb_class_init },
    { .name = TYPE_GOLDFISH_EVENTS, .parent = TYPE_SYS_BUS_DEVICE,
      .instance_size = sizeof(GoldfishEvents), .class_init = events_class_init },
    { .name = TYPE_GOLDFISH_BATTERY, .parent = TYPE_SYS_BUS_DEVICE,
      .instance_size = sizeof(GoldfishBattery), .class_init = battery_class_init },
};
DEFINE_TYPES(goldfish_types)
