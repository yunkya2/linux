/*
 * x68k_ints.c - X68000 interrupt controller support
 *
 * This file is subject to the terms and conditions of the GNU General Public
 * License.  See the file COPYING in the main directory of this archive
 * for more details.
 *
 * Copyright 2026 Yuichi Nakamura (@yunkya2)
 */

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/cpu.h>
#include <asm/traps.h>
#include <asm/io.h>
#include <asm/machdep.h>

/* assembler routines */
asmlinkage void system_call(void);
asmlinkage void buserr(void);

asmlinkage irqreturn_t bad_interrupt(int, void *);
asmlinkage irqreturn_t inthandler_x68k(void);
asmlinkage void process_int(unsigned int pc, struct pt_regs *fp);

asmlinkage void process_int(unsigned int pc, struct pt_regs *fp)
{
	int vec = (pc >> 24) & 0xff;
	int irq = vec - 64;
	do_IRQ(irq, fp);
}

static void intc_mfp_irq_unmask(struct irq_data *d)
{
	int irq = d->irq;
	if (irq < 8) {
		*(volatile unsigned char *)0xe88009 |= (1 << (irq & 7));
		*(volatile unsigned char *)0xe88015 |= (1 << (irq & 7));
	} else {
		*(volatile unsigned char *)0xe88007 |= (1 << (irq & 7));
		*(volatile unsigned char *)0xe88013 |= (1 << (irq & 7));
	}
}

static void intc_mfp_irq_mask(struct irq_data *d)
{
	int irq = d->irq;
	if (irq < 8) {
		*(volatile unsigned char *)0xe88009 |= (1 << (irq & 7));
		*(volatile unsigned char *)0xe88015 &= ~(1 << (irq & 7));
	} else {
		*(volatile unsigned char *)0xe88007 |= (1 << (irq & 7));
		*(volatile unsigned char *)0xe88013 &= ~(1 << (irq & 7));
	}
}

static struct irq_chip intc_mfp_irq = {
	.name		= "X68K-MFP-INTC",
	.irq_mask	= intc_mfp_irq_mask,
	.irq_unmask	= intc_mfp_irq_unmask,
};

/*
 * This function should be called during kernel startup to initialize
 * the machine vector table.
 */
void __init trap_init(void)
{
	int i;

	/* set up the vectors */
	for (i = 0; i < 64; ++i)
		_ramvec[i] = (e_vector)((i << 24) | (unsigned int)bad_interrupt);

	_ramvec[32] = system_call;

	for (i = 64; i < 128; ++i)
		_ramvec[i] = (e_vector)((i << 24) | (unsigned int)inthandler_x68k);
}

void __init init_IRQ(void)
{
	int i;

	/* MFP interrupt (IRQ 0-15 / vector $40-$4f) */
	for (i = 0; i < 16; i++) {
		irq_set_chip(i, &intc_mfp_irq);
		irq_set_handler(i, handle_level_irq);
	}

	/* SCC interrupt (IRQ 16-31 / vector $50-$5f) */

	/* IOC interrupt (IRQ 32-35 / vector $60-$63) */

	/* DMAC interrupt (IRQ 36-43 / vector $64-$6b) */

	/* SPC interrupt (IRQ 44 / vector $6c) */
}
