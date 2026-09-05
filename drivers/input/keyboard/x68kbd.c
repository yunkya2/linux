// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Sharp X68000 keyboard driver
 *
 * Copyright 2026 Yuichi Nakamura (@yunkya2)
 */

#include <linux/init.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/module.h>

#include <asm/io.h>
#include <asm/machdep.h>

#define X68K_KBD_IRQ		12
#define X68K_KBD_STATUS		0xe8802b
#define X68K_KBD_DATA_PORT	0xe8802f

MODULE_AUTHOR("Yuichi Nakamura");
MODULE_DESCRIPTION("Sharp X68000 keyboard driver");
MODULE_LICENSE("GPL");

static unsigned short x68kbd_keycode[0x80] = {
	0, 		KEY_ESC,	KEY_1,		KEY_2,		/* 0x00 */
	KEY_3,		KEY_4,		KEY_5,		KEY_6,
	KEY_7,		KEY_8,		KEY_9,		KEY_0,
	KEY_MINUS,	KEY_EQUAL,	KEY_YEN,	KEY_BACKSPACE,

	KEY_TAB,	KEY_Q,		KEY_W,		KEY_E,		/* 0x10 */
	KEY_R,		KEY_T,		KEY_Y,		KEY_U,
	KEY_I,		KEY_O,		KEY_P,		KEY_LEFTBRACE,
	KEY_RIGHTBRACE,	KEY_ENTER,	KEY_A,		KEY_S,

	KEY_D,		KEY_F,		KEY_G,		KEY_H,		/* 0x20 */
	KEY_J,		KEY_K,		KEY_L,		KEY_SEMICOLON,
	KEY_APOSTROPHE,	KEY_BACKSLASH,	KEY_Z,		KEY_X,
	KEY_C,		KEY_V,		KEY_B,		KEY_N,

	KEY_M,		KEY_COMMA,	KEY_DOT,	KEY_SLASH,	/* 0x30*/
	KEY_RO,		KEY_SPACE,	KEY_HOME,	KEY_DELETE,
	KEY_PAGEDOWN,	KEY_PAGEUP,	KEY_UNDO,	KEY_LEFT,
	KEY_UP,		KEY_RIGHT,	KEY_DOWN,	KEY_END,

	KEY_KPSLASH,	KEY_KPASTERISK,	KEY_KPMINUS,	KEY_KP7,	/* 0x40 */
	KEY_KP8,	KEY_KP9,	KEY_KPPLUS,	KEY_KP4,
	KEY_KP5,	KEY_KP6,	KEY_KPEQUAL,	KEY_KP1,
	KEY_KP2,	KEY_KP3,	KEY_KPENTER,	KEY_KP0,

	KEY_KPJPCOMMA,	KEY_KPDOT,	0,		0,		/* 0x50 */
	KEY_HELP,	KEY_LEFTALT,	KEY_MUHENKAN,	KEY_HENKAN,
	KEY_KATAKANAHIRAGANA,0,		0,		0,
	0,		KEY_CAPSLOCK,	KEY_INSERT,	KEY_HIRAGANA,

	KEY_ZENKAKUHANKAKU,KEY_PAUSE,	KEY_COPY,	KEY_F1,		/* 0x60 */
	KEY_F2,		KEY_F3,		KEY_F4,		KEY_F5,
	KEY_F6,		KEY_F7,		KEY_F8,		KEY_F9,
	KEY_F10,	0,		0,		0,

	KEY_LEFTSHIFT,	KEY_LEFTCTRL,	KEY_F11,	KEY_F12,	/* 0x70 */
	KEY_NUMLOCK,
};

static struct input_dev *x68kbd_dev;

void x68kbd_release_keys(void)
{
	if (x68kbd_dev)
		input_reset_device(x68kbd_dev);
}
EXPORT_SYMBOL_GPL(x68kbd_release_keys);

static irqreturn_t x68kbd_interrupt(int irq, void *dev_id)
{
	struct input_dev *dev = dev_id;
	u8 raw, scancode;
	unsigned short keycode;

	do {
		raw = readb((void __iomem *)X68K_KBD_DATA_PORT);
		if (raw == 0) {
			break;	/* Workaround for px68k */
		}
		scancode = raw & 0x7f;
		keycode = x68kbd_keycode[scancode];

		if (keycode) {
			input_event(dev, EV_MSC, MSC_SCAN, scancode);
			input_report_key(dev, keycode, !(raw & 0x80));
			input_sync(dev);
		}
	} while (readb((void __iomem *)X68K_KBD_STATUS) & 0x80);

	return IRQ_HANDLED;
}

static int __init x68kbd_init(void)
{
	struct input_dev *dev;
	int i, err;

	dev = input_allocate_device();
	if (!dev)
		return -ENOMEM;

	dev->name = "Sharp X68000 Keyboard";
	dev->phys = "x68kbd/input0";
	dev->id.bustype = BUS_HOST;
	dev->id.vendor = 0x0001;
	dev->id.product = 0x6800;
	dev->id.version = 0x0100;

	dev->evbit[0] = BIT_MASK(EV_KEY) | BIT_MASK(EV_REP) | BIT_MASK(EV_MSC);
	__set_bit(MSC_SCAN, dev->mscbit);

	dev->keycode = x68kbd_keycode;
	dev->keycodesize = sizeof(x68kbd_keycode[0]);
	dev->keycodemax = ARRAY_SIZE(x68kbd_keycode);

	for (i = 0; i < ARRAY_SIZE(x68kbd_keycode); i++) {
		if (x68kbd_keycode[i])
			__set_bit(x68kbd_keycode[i], dev->keybit);
	}

	err = request_irq(X68K_KBD_IRQ, x68kbd_interrupt, 0, "x68kbd", dev);
	if (err)
		goto err_free_dev;

	err = input_register_device(dev);
	if (err)
		goto err_free_irq;

	x68kbd_dev = dev;
	return 0;

err_free_irq:
	free_irq(X68K_KBD_IRQ, dev);
err_free_dev:
	input_free_device(dev);
	return err;
}

static void __exit x68kbd_exit(void)
{
	free_irq(X68K_KBD_IRQ, x68kbd_dev);
	input_unregister_device(x68kbd_dev);
}

module_init(x68kbd_init);
module_exit(x68kbd_exit);
