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
extern const char *x68000_boot_command_line;

unsigned long __init x68000_memory_end(const char *command_line)
{
    const char *p = command_line;
    unsigned long memory_end = _ramend;

    while (*p) {
        const char *end;
        unsigned long value;

        while (*p == ' ')
            p++;
        if (!*p)
            break;

        end = p;
        while (*end && *end != ' ')
            end++;

        if (end - p > 7 && !strncmp(p, "ramend=", 7)) {
            char *value_end;

            value = memparse(p + 7, &value_end);
            if (value_end == end && value > _ramstart) {
                _ramend = value;
                memory_end = _ramend;
            }
            else
                pr_warn("Ignoring invalid X68000 RAM end address: %.*s\n",
                        (int)(end - p), p);
        }
        p = end;
    }

    return memory_end;
}

static int __init x68000_ramend_setup(char *arg)
{
    /* Parsed by x68000_memory_end() before memblock initialization. */
    return 1;
}
__setup("ramend=", x68000_ramend_setup);

/* early IOCS console */

#ifdef CONFIG_X68K_EARLY_CONSOLE
#define X68K_IOCS_ROM_TABLE	0x000400
#define X68K_IOCS_ROM_VECTOR(n)	(X68K_IOCS_ROM_TABLE + \
				 (n) * sizeof(unsigned long))
#define X68K_IOCS_B_PUTC	0x20

static void x68k_iocs_call(unsigned int call, unsigned long arg1,
			   unsigned long arg2)
{
	register unsigned long d0 __asm__("d0");
	register unsigned long d1 __asm__("d1") = arg1;
	register unsigned long d2 __asm__("d2") = arg2;
	register void *entry __asm__("a3");

	entry = *(void **)X68K_IOCS_ROM_VECTOR(call);
	__asm__ __volatile__(
		"jsr (%3)"
		: "=d" (d0), "+d" (d1), "+d" (d2), "+a" (entry)
		:
		: "d3", "d4", "a0", "a1", "a2", "cc", "memory");
}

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
        	x68k_iocs_call(X68K_IOCS_B_PUTC, '\r', 0);
        }

        while ((*(volatile unsigned short *)0xe98004 & 0x4) == 0)
        {
            barrier();
        }

        *(volatile unsigned short *)0xe98006 = str[i];
      	x68k_iocs_call(X68K_IOCS_B_PUTC, str[i], 0);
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
#endif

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
#ifdef CONFIG_X68K_EARLY_CONSOLE
    x68000_early_console_init();
#endif

#ifdef CONFIG_X68K_IOCS_CONSOLE
    conswitchp = &x68k_iocs_con;
#endif

    if (x68000_boot_command_line)
        strscpy(command_line, x68000_boot_command_line + 1, len);
    else
        command_line[0] = '\0';

    mach_sched_init = x68000_sched_init;
}
