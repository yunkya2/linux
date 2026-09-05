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
#include <linux/notifier.h>
#include <linux/panic_notifier.h>
#include <asm/traps.h>
#include <asm/io.h>
#include <asm/machdep.h>

/* assembler routines */
asmlinkage void system_call(void);
asmlinkage void buserr(void);

asmlinkage irqreturn_t bad_interrupt(int, void *);
asmlinkage irqreturn_t inthandler_x68k(void);
asmlinkage irqreturn_t inthandler_x68k_hook(void);
asmlinkage irqreturn_t inthandler_x68k_restore(void);

asmlinkage void process_int(unsigned int pc, struct pt_regs *fp);
asmlinkage void process_int_hook(unsigned int pc, struct pt_regs *fp);
asmlinkage void process_int_restore(unsigned int pc, struct pt_regs *fp);

static int oldvec[256];
static bool use_dos_irq_handlers;

void x68k_dos_vectors_enter(void)
{
	unsigned long flags;

	local_irq_save(flags);
	WRITE_ONCE(use_dos_irq_handlers, true);
	local_irq_restore(flags);
}

void x68k_dos_vectors_leave(void)
{
	unsigned long flags;

	local_irq_save(flags);
	WRITE_ONCE(use_dos_irq_handlers, false);
	local_irq_restore(flags);
}

asmlinkage void process_int(unsigned int pc, struct pt_regs *fp)
{
	int vec = (pc >> 24) & 0xff;

	if (READ_ONCE(use_dos_irq_handlers)) {
		__asm__ __volatile__ (
			"pea %%pc@(1f)\n\t"
			"movew %%sr,-(%%a7)\n\t"
			"jmp %0@\n\t"
			"1:\n\t"
		: : "a"(oldvec[vec]) : "memory");
		return;
	}

	do_IRQ(vec - 64, fp);
}

asmlinkage void process_int_hook(unsigned int pc, struct pt_regs *fp)
{
	int vec = (pc >> 24) & 0xff;

	__asm__ __volatile__ (
		"pea %%pc@(1f)\n\t"
		"movew %%sr,-(%%a7)\n\t"
		"jmp %0@\n\t"
		"1:\n\t"
	: : "a"(oldvec[vec]) : "memory");

	do_IRQ(vec - 64, fp);
}

asmlinkage void process_int_restore(unsigned int pc, struct pt_regs *fp)
{
	int vec = (pc >> 24) & 0xff;
	static int curvec[256];

	memcpy(curvec, _ramvec, sizeof(curvec));
	memcpy(_ramvec, oldvec, sizeof(oldvec));

	__asm__ __volatile__ (
		"pea %%pc@(1f)\n\t"
		"movew %%sr,-(%%a7)\n\t"
		"jmp %0@\n\t"
		"1:\n\t"
	: : "a"(oldvec[vec]) : "memory");

	memcpy(_ramvec, curvec, sizeof(curvec));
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

static inline void set_interrupt_vector(int vec, void *handler)
{
	_ramvec[vec] = (e_vector)((vec << 24) | (unsigned int)handler);
}

static unsigned int intc_mfp_irq_startup(struct irq_data *d)
{
	int v = d->irq + 64;
	void *handler = (d->irq == 5) ? inthandler_x68k_hook : inthandler_x68k;

	set_interrupt_vector(v, handler);
	return 0;
}

static struct irq_chip intc_mfp_irq = {
	.name		= "X68K-MFP-INTC",
	.irq_startup	= intc_mfp_irq_startup,
	.irq_mask	= intc_mfp_irq_mask,
	.irq_unmask	= intc_mfp_irq_unmask,
};

/*
 * This function should be called during kernel startup to initialize
 * the machine vector table.
 */
void __init trap_init(void)
{
	memcpy(oldvec, _ramvec, sizeof(oldvec));

	for (int i = 2; i < 8; i++)
		set_interrupt_vector(i, inthandler_x68k_restore);
	set_interrupt_vector(31, inthandler_x68k_restore);	// NMI

	_ramvec[32] = system_call;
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

static int x68k_panic_exit(struct notifier_block *nb, unsigned long event,
			   void *data)
{
	memcpy(_ramvec, oldvec, sizeof(oldvec));

	/* Human68k DOS _EXIT. */
	__asm__ __volatile__ (".word 0xff00" : : : "memory");

	return NOTIFY_DONE;
}

static struct notifier_block x68k_panic_notifier = {
	.notifier_call = x68k_panic_exit,
};

static int __init x68k_panic_init(void)
{
	return atomic_notifier_chain_register(&panic_notifier_list,
					      &x68k_panic_notifier);
}
arch_initcall(x68k_panic_init);
