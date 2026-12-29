/*
 * The board of Google's Android 4.x emulator ("ranchu"), as its Linux 3.10 kernel expects it:
 * one to four Cortex-A15 with a GICv2, a PL011, 32 virtio-mmio slots and the goldfish devices.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "hw/arm/boot.h"
#include "hw/core/boards.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "hw/char/pl011.h"
#include "hw/intc/arm_gic.h"
#include "net/net.h"
#include "system/address-spaces.h"
#include "system/device_tree.h"
#include "system/system.h"
#include "target/arm/cpu.h"
#include "target/arm/gtimer.h"
#include "target/arm/kvm-consts.h"
#include "frames.h"

#define RAM_BASE     0x40000000
#define GIC_DIST     0x08000000
#define GIC_CPU      0x08010000
#define UART         0x09000000
#define SCREEN       0x09010000
#define BATTERY      0x09020000
#define TOUCH        0x09040000
#define PIPE         0x0a010000
#define VIRTIO       0x0a000000
#define VIRTIO_STEP  0x200
#define VIRTIO_SLOTS 32
#define SPIS         96
#define MAX_CPUS     4 /* as the real phone, and the kernel's limit */

/* Interrupt cells of the device tree: SPI or PPI, number, trigger. */
#define SPI  0
#define PPI  1
#define EDGE 1
#define HIGH 4

#define TYPE_RANCHU MACHINE_TYPE_NAME("ranchu")
OBJECT_DECLARE_SIMPLE_TYPE(RanchuState, RANCHU)

struct RanchuState {
    MachineState parent;
    struct arm_boot_info boot;
    int fdt_size;
    char *frames; /* file to show the screen in, for the app */
    char *gl;     /* library that draws the guest's OpenGL ES */
};

static void add_node(void *fdt, const char *name, const char *compatible, int compat_len,
                     hwaddr base, hwaddr size, int spi, int trigger)
{
    qemu_fdt_add_subnode(fdt, name);
    qemu_fdt_setprop(fdt, name, "compatible", compatible, compat_len);
    qemu_fdt_setprop_sized_cells(fdt, name, "reg", 2, base, 2, size);
    qemu_fdt_setprop_cells(fdt, name, "interrupts", SPI, spi, trigger);
}

static void *make_fdt(RanchuState *s)
{
    static const char uart_is[] = "arm,pl011\0arm,primecell";
    static const char uart_clocks[] = "uartclk\0apb_pclk";
    void *fdt = create_device_tree(&s->fdt_size);
    int cpus = MACHINE(s)->smp.cpus;
    int ppi = ((1 << cpus) - 1) << 8 | HIGH; /* the cores that a private interrupt goes to */
    uint32_t clk = qemu_fdt_alloc_phandle(fdt), gic = qemu_fdt_alloc_phandle(fdt);
    int i;

    qemu_fdt_setprop_string(fdt, "/", "compatible", "ranchu");
    qemu_fdt_setprop_cell(fdt, "/", "#address-cells", 2);
    qemu_fdt_setprop_cell(fdt, "/", "#size-cells", 2);
    qemu_fdt_setprop_cell(fdt, "/", "interrupt-parent", gic);
    qemu_fdt_add_subnode(fdt, "/chosen");
    qemu_fdt_add_subnode(fdt, "/firmware");
    qemu_fdt_add_subnode(fdt, "/firmware/android");
    qemu_fdt_setprop_string(fdt, "/firmware/android", "compatible", "android,firmware");
    qemu_fdt_setprop_string(fdt, "/firmware/android", "hardware", "ranchu");

    qemu_fdt_add_subnode(fdt, "/apb-pclk");
    qemu_fdt_setprop_string(fdt, "/apb-pclk", "compatible", "fixed-clock");
    qemu_fdt_setprop_cell(fdt, "/apb-pclk", "#clock-cells", 0);
    qemu_fdt_setprop_cell(fdt, "/apb-pclk", "clock-frequency", 24000000);
    qemu_fdt_setprop_string(fdt, "/apb-pclk", "clock-output-names", "clk24mhz");
    qemu_fdt_setprop_cell(fdt, "/apb-pclk", "phandle", clk);

    qemu_fdt_add_subnode(fdt, "/timer");
    qemu_fdt_setprop_string(fdt, "/timer", "compatible", "arm,armv7-timer");
    qemu_fdt_setprop_cells(fdt, "/timer", "interrupts",
                           PPI, 13, ppi, PPI, 14, ppi, PPI, 11, ppi, PPI, 10, ppi);

    qemu_fdt_add_subnode(fdt, "/cpus");
    qemu_fdt_setprop_cell(fdt, "/cpus", "#address-cells", 1);
    qemu_fdt_setprop_cell(fdt, "/cpus", "#size-cells", 0);
    for (i = cpus - 1; i >= 0; i--) { /* new nodes go in front; the first must be core 0 */
        g_autofree char *name = g_strdup_printf("/cpus/cpu@%d", i);
        qemu_fdt_add_subnode(fdt, name);
        qemu_fdt_setprop_string(fdt, name, "device_type", "cpu");
        qemu_fdt_setprop_string(fdt, name, "compatible", "arm,cortex-a15");
        qemu_fdt_setprop_string(fdt, name, "enable-method", "psci");
        qemu_fdt_setprop_cell(fdt, name, "reg", i);
    }

    qemu_fdt_add_subnode(fdt, "/intc");
    qemu_fdt_setprop_string(fdt, "/intc", "compatible", "arm,cortex-a15-gic");
    qemu_fdt_setprop_cell(fdt, "/intc", "#interrupt-cells", 3);
    qemu_fdt_setprop(fdt, "/intc", "interrupt-controller", NULL, 0);
    qemu_fdt_setprop_sized_cells(fdt, "/intc", "reg", 2, GIC_DIST, 2, 0x10000,
                                 2, GIC_CPU, 2, 0x10000);
    qemu_fdt_setprop_cell(fdt, "/intc", "phandle", gic);

    add_node(fdt, "/pl011@9000000", uart_is, sizeof(uart_is), UART, 0x1000, 1, HIGH);
    qemu_fdt_setprop_cells(fdt, "/pl011@9000000", "clocks", clk, clk);
    qemu_fdt_setprop(fdt, "/pl011@9000000", "clock-names", uart_clocks, sizeof(uart_clocks));

    add_node(fdt, "/goldfish_fb@9010000", "generic,goldfish-fb", sizeof("generic,goldfish-fb"),
             SCREEN, 0x100, 2, HIGH);
    add_node(fdt, "/goldfish_battery@9020000", "generic,goldfish-battery",
             sizeof("generic,goldfish-battery"), BATTERY, 0x1000, 3, HIGH);
    add_node(fdt, "/goldfish-events@9040000", "generic,goldfish-events-keypad",
             sizeof("generic,goldfish-events-keypad"), TOUCH, 0x1000, 5, HIGH);

    add_node(fdt, "/android_pipe@a010000", "generic,android-pipe", sizeof("generic,android-pipe"),
             PIPE, 0x2000, 6, HIGH);

    /*
     * Linux numbers its disks in the order of these nodes. QEMU fills the last slot first and
     * puts new nodes in front, so going up makes the first -device the first disk.
     */
    for (i = 0; i < VIRTIO_SLOTS; i++) {
        hwaddr base = VIRTIO + i * VIRTIO_STEP;
        g_autofree char *name = g_strdup_printf("/virtio_mmio@%" PRIx64, base);
        add_node(fdt, name, "virtio,mmio", sizeof("virtio,mmio"), base, VIRTIO_STEP, 16 + i, EDGE);
    }
    return fdt;
}

static void *get_fdt(const struct arm_boot_info *info, int *size)
{
    RanchuState *s = container_of(info, RanchuState, boot);

    *size = s->fdt_size;
    return MACHINE(s)->fdt;
}

static void ranchu_init(MachineState *ms)
{
    RanchuState *s = RANCHU(ms);
    static const int timer_ppi[] = {
        [GTIMER_PHYS] = 14, [GTIMER_VIRT] = 11, [GTIMER_HYP] = 10, [GTIMER_SEC] = 13,
    };
    DeviceState *cpu[MAX_CPUS], *gic, *screen;
    uint32_t width, height;
    int i, j, cpus = ms->smp.cpus;

    if (ms->ram_size > 2 * GiB) {
        error_report("ranchu: at most 2 GiB of memory");
        exit(1);
    }
    memory_region_add_subregion(get_system_memory(), RAM_BASE, ms->ram);

    for (i = 0; i < cpus; i++) {
        cpu[i] = DEVICE(object_new(ms->cpu_type));
        object_property_set_bool(OBJECT(cpu[i]), "has_el3", false, &error_fatal);
        object_property_set_bool(OBJECT(cpu[i]), "has_el2", false, NULL);
        object_property_set_bool(OBJECT(cpu[i]), "pmu", false, NULL); /* takes time at each interrupt */
        qdev_realize_and_unref(cpu[i], NULL, &error_fatal);
    }

    gic = qdev_new(gic_class_name());
    qdev_prop_set_uint32(gic, "revision", 2);
    qdev_prop_set_uint32(gic, "num-cpu", cpus);
    qdev_prop_set_uint32(gic, "num-irq", SPIS + GIC_INTERNAL);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(gic), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(gic), 0, GIC_DIST);
    sysbus_mmio_map(SYS_BUS_DEVICE(gic), 1, GIC_CPU);
    for (i = 0; i < cpus; i++) {
        sysbus_connect_irq(SYS_BUS_DEVICE(gic), i, qdev_get_gpio_in(cpu[i], ARM_CPU_IRQ));
        sysbus_connect_irq(SYS_BUS_DEVICE(gic), cpus + i, qdev_get_gpio_in(cpu[i], ARM_CPU_FIQ));
        for (j = 0; j < ARRAY_SIZE(timer_ppi); j++) {
            /* A GIC's inputs are its SPIs, then 32 per CPU, of which PPIs are the last 16. */
            qdev_connect_gpio_out(cpu[i], j, qdev_get_gpio_in(gic, SPIS + i * 32 + 16 + timer_ppi[j]));
        }
    }

    pl011_create(UART, qdev_get_gpio_in(gic, 1), serial_hd(0));
    screen = sysbus_create_simple("goldfish-fb", SCREEN, qdev_get_gpio_in(gic, 2));
    sysbus_create_simple("goldfish-battery", BATTERY, qdev_get_gpio_in(gic, 3));
    sysbus_create_simple("goldfish-events", TOUCH, qdev_get_gpio_in(gic, 5));
    sysbus_create_simple("goldfish-pipe", PIPE, qdev_get_gpio_in(gic, 6));
    for (i = 0; i < VIRTIO_SLOTS; i++) {
        sysbus_create_simple("virtio-mmio", VIRTIO + i * VIRTIO_STEP, qdev_get_gpio_in(gic, 16 + i));
    }

    width = object_property_get_uint(OBJECT(screen), "width", &error_abort);
    height = object_property_get_uint(OBJECT(screen), "height", &error_abort);
    if (s->frames) {
        frames_show(screen, s->frames, width, height, &error_fatal);
    }
    if (s->gl) {
        pipe_start_gl(s->gl, width, height, &error_fatal);
    }

    ms->fdt = make_fdt(s);
    s->boot.ram_size = ms->ram_size;
    s->boot.loader_start = RAM_BASE;
    s->boot.board_id = -1;
    s->boot.get_dtb = get_fdt;
    s->boot.psci_conduit = QEMU_PSCI_CONDUIT_HVC; /* starts the other cores */
    arm_load_kernel(ARM_CPU(cpu[0]), ms, &s->boot);
}

static char *get_frames(Object *obj, Error **errp)
{
    return g_strdup(RANCHU(obj)->frames);
}

static void set_frames(Object *obj, const char *path, Error **errp)
{
    g_free(RANCHU(obj)->frames);
    RANCHU(obj)->frames = g_strdup(path);
}

static char *get_gl(Object *obj, Error **errp)
{
    return g_strdup(RANCHU(obj)->gl);
}

static void set_gl(Object *obj, const char *path, Error **errp)
{
    g_free(RANCHU(obj)->gl);
    RANCHU(obj)->gl = g_strdup(path);
}

static void ranchu_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "Android 4.x emulator board";
    mc->init = ranchu_init;
    mc->max_cpus = MAX_CPUS;
    mc->default_cpu_type = ARM_CPU_TYPE_NAME("cortex-a15");
    /* Without this QEMU works with pages of 1 KiB, which old ARMs had, and takes every
     * page of 4 KiB for a large one: any change to one then empties the whole TLB. */
    mc->minimum_page_bits = 12;
    mc->default_ram_size = 1 * GiB;
    mc->default_ram_id = "ranchu.ram";
    mc->block_default_type = IF_NONE;
    mc->no_floppy = 1;
    mc->no_cdrom = 1;
    mc->no_parallel = 1;
    object_class_property_add_str(oc, "frames", get_frames, set_frames);
    object_class_property_set_description(oc, "frames", "Show the screen in this file");
    object_class_property_add_str(oc, "gl", get_gl, set_gl);
    object_class_property_set_description(oc, "gl", "Draw OpenGL ES with this library");
}

static const TypeInfo ranchu_type = {
    .name = TYPE_RANCHU,
    .parent = TYPE_MACHINE,
    .instance_size = sizeof(RanchuState),
    .class_init = ranchu_class_init,
};

static void ranchu_register(void)
{
    type_register_static(&ranchu_type);
}
type_init(ranchu_register)
