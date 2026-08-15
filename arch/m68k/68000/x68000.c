/*
 * x68000.c - X68000 platform specific drivers
 *
 * This file is subject to the terms and conditions of the GNU General Public
 * License.  See the file COPYING in the main directory of this archive
 * for more details.
 *
 * Copyright 2026 Yuichi Nakamura (@yunkya2)
 */

#include <asm/atomic.h>
#include <asm/machdep.h>
#include <asm/page.h>
#include <asm/setup.h>
#include <linux/console.h>
#include <linux/init.h>

#include <linux/interrupt.h>
#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/memblock.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/types.h>

#include <linux/platform_device.h>
#include <linux/platform_data/simplefb.h>

void __init x68000_sched_init(void);

/* early serial console */

static void x68000_cons_write(struct console *co, const char *str, unsigned int count)
{
    unsigned int i;
    for (i = 0; i < count; i++)
    {
        if (str[i] == '\n')
        {
            while ((*(volatile unsigned short *)0xe98004 & 0x4) == 0)
            {
                barrier();
            }

            *(volatile unsigned short *)0xe98006 = '\r';
        }

        while ((*(volatile unsigned short *)0xe98004 & 0x4) == 0)
        {
            barrier();
        }

        *(volatile unsigned short *)0xe98006 = str[i];
    }
}

static struct console x68000_early_console = {
    .name = "early_x68k",
    .write = x68000_cons_write,
    .flags = CON_PRINTBUFFER | CON_BOOT,
    .index = -1,
};

static void __init x68000_early_console_init(void)
{
    register_console(&x68000_early_console);
}

/* scheduler */

static irqreturn_t x68000_timer_interrupt(int irq, void *dev_id)
{
    static int count = 0;

    if (++count < CONFIG_X68K_LEGACY_TICK_DIVISOR) {
        return IRQ_HANDLED;
    }
    count = 0;

    legacy_timer_tick(CONFIG_X68K_LEGACY_TICK_DIVISOR);
    return IRQ_HANDLED;
}

void __init x68000_sched_init(void)
{
    if (request_irq(5, x68000_timer_interrupt, IRQF_TIMER, "timer", NULL))
    {
        pr_err("Couldn't register timer interrupt\n");
    }
}

/* simplefb */

#if IS_ENABLED(CONFIG_FB_SIMPLE) && !IS_ENABLED(CONFIG_FB_X68K_TVRAM)
static int __init x68k_simplefb_init(void)
{
    static const struct simplefb_platform_data mode = {
        .width  = 512,
        .height = 512,
        .stride = 1024,
        .format = "r5g5b5a1",
    };

    static struct resource res = {
        .start = 0x00c00000,
        .end   = 0x00c7ffff,
        .flags = IORESOURCE_MEM,
    };

    struct platform_device *pdev;
    pdev = platform_device_register_resndata(NULL,
                                             "simple-framebuffer",
                                             PLATFORM_DEVID_NONE,
                                             &res, 1,
                                             &mode, sizeof(mode));

    return PTR_ERR_OR_ZERO(pdev);
}

arch_initcall(x68k_simplefb_init);
#endif

/* platform specific initialization */

void __init config_BSP(char *command_line, int len)
{
    x68000_early_console_init();

    strscpy(command_line, "init=/bin/sh keep_bootcon", len);

    mach_sched_init = x68000_sched_init;
}
