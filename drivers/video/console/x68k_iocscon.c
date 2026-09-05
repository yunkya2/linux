// SPDX-License-Identifier: GPL-2.0-only
/*
 * X68000 virtual console using the IOCS character display routines.
 */

#include <linux/console.h>
#include <linux/module.h>
#include <linux/vt_buffer.h>
#include <linux/vt_kern.h>

#define X68K_IOCS_ROM_TABLE	0x000400
#define X68K_IOCS_ROM_VECTOR(n)	(X68K_IOCS_ROM_TABLE + \
				 (n) * sizeof(unsigned long))
#define X68K_IOCS_B_CURON	0x1e
#define X68K_IOCS_B_CUROFF	0x1f
#define X68K_IOCS_B_PUTC	0x20
#define X68K_IOCS_B_COLOR	0x22
#define X68K_IOCS_B_LOCATE	0x23
#define X68K_IOCS_B_INS		0x2c
#define X68K_IOCS_B_DEL		0x2d

#define X68K_IOCS_COLOR_MASK	GENMASK(1, 0)
#define X68K_IOCS_COLOR_BOLD	BIT(2)
#define X68K_IOCS_COLOR_REVERSE	BIT(3)

#define X68K_IOCS_COLS		96
#define X68K_IOCS_ROWS		32

#define X68K_IOCS_WORK_COLS	0x000970
#define X68K_IOCS_WORK_ROWS	0x000972
#define X68K_IOCS_WORK_CURSOR_X	0x000974
#define X68K_IOCS_WORK_CURSOR_Y	0x000976
#define X68K_IOCS_MAX_COLS	128
#define X68K_IOCS_MAX_ROWS	64

static bool x68k_iocscon_boot_initialized;
static bool x68k_iocscon_preserve_boot_screen;
static unsigned int x68k_iocscon_boot_cursor_x;
static unsigned int x68k_iocscon_boot_cursor_y;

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

static void x68k_iocs_locate(unsigned int x, unsigned int y)
{
	x68k_iocs_call(X68K_IOCS_B_LOCATE, x, y);
}

static void x68k_iocs_put_at(u16 ca, unsigned int x, unsigned int y)
{
	x68k_iocs_locate(x, y);
	x68k_iocs_call(X68K_IOCS_B_COLOR, (ca >> 8) & 0x0f, 0);
	x68k_iocs_call(X68K_IOCS_B_PUTC, ca & 0xff, 0);
}

static const char *x68k_iocscon_startup(void)
{
	return "X68000 IOCS text console";
}

static u16 x68k_iocscon_read_work(unsigned long address)
{
	return READ_ONCE(*(u16 *)address);
}

static void x68k_iocscon_get_size(unsigned int *cols, unsigned int *rows)
{
	u16 work_cols = x68k_iocscon_read_work(X68K_IOCS_WORK_COLS);
	u16 work_rows = x68k_iocscon_read_work(X68K_IOCS_WORK_ROWS);

	*cols = work_cols < X68K_IOCS_MAX_COLS ? work_cols + 1 : X68K_IOCS_COLS;
	*rows = work_rows < X68K_IOCS_MAX_ROWS ? work_rows + 1 : X68K_IOCS_ROWS;
}

void x68k_iocscon_sync_cursor(void)
{
	struct vc_data *vc;
	unsigned int x, y;

	console_lock();
	if (!vc_cons_allocated(fg_console))
		goto out;

	vc = vc_cons[fg_console].d;
	if (vc->vc_sw != &x68k_iocs_con)
		goto out;

	x = min_t(unsigned int,
		x68k_iocscon_read_work(X68K_IOCS_WORK_CURSOR_X),
		vc->vc_cols - 1);
	y = min_t(unsigned int,
		x68k_iocscon_read_work(X68K_IOCS_WORK_CURSOR_Y),
		vc->vc_rows - 1);
	vc->state.x = x;
	vc->state.y = y;
	vc->vc_pos = vc->vc_origin + y * vc->vc_size_row + (x << 1);
	vc->vc_need_wrap = 0;
out:
	console_unlock();
}

static void x68k_iocscon_init(struct vc_data *vc, bool init)
{
	unsigned int cols, rows;

	x68k_iocscon_get_size(&cols, &rows);
	vc->vc_can_do_color = 1;
	if (init) {
		vc->vc_cols = cols;
		vc->vc_rows = rows;
		/* Only the first boot-console setup inherits the firmware state. */
		if (vc->vc_num == 0 && !x68k_iocscon_boot_initialized) {
			x68k_iocscon_boot_cursor_x = min_t(unsigned int,
				x68k_iocscon_read_work(X68K_IOCS_WORK_CURSOR_X),
				cols - 1);
			x68k_iocscon_boot_cursor_y = min_t(unsigned int,
				x68k_iocscon_read_work(X68K_IOCS_WORK_CURSOR_Y),
				rows - 1);
			vc->state.x = x68k_iocscon_boot_cursor_x;
			vc->state.y = x68k_iocscon_boot_cursor_y;
			x68k_iocscon_preserve_boot_screen = true;
			x68k_iocscon_boot_initialized = true;
		}
	} else if (vc->vc_cols != cols || vc->vc_rows != rows) {
		vc_resize(vc, cols, rows);
	}
}

static void x68k_iocscon_deinit(struct vc_data *vc)
{
}

static void x68k_iocscon_clear(struct vc_data *vc, unsigned int y,
			       unsigned int x, unsigned int count)
{
	u16 erase = vc->vc_video_erase_char;

	while (count--) {
		x68k_iocs_put_at(erase, x, y);
		if (++x == vc->vc_cols) {
			x = 0;
			y++;
		}
	}
}

static void x68k_iocscon_putc(struct vc_data *vc, u16 ca, unsigned int y,
			      unsigned int x)
{
	x68k_iocs_put_at(ca, x, y);
}

static void x68k_iocscon_putcs(struct vc_data *vc, const u16 *s,
			       unsigned int count, unsigned int y,
			       unsigned int x)
{
	/* Skip the VT core's initial clear from the inherited cursor onward. */
	if (x68k_iocscon_preserve_boot_screen && vc->vc_num == 0)
		return;

	while (count--) {
		x68k_iocs_put_at(scr_readw(s++), x, y);
		if (++x == vc->vc_cols) {
			x = 0;
			y++;
		}
	}
}

static void x68k_iocscon_cursor(struct vc_data *vc, bool enable)
{
	if (enable)
		x68k_iocs_locate(vc->state.x, vc->state.y);
	x68k_iocs_call(enable ? X68K_IOCS_B_CURON : X68K_IOCS_B_CUROFF, 0, 0);

	if (enable && vc->vc_num == 0)
		x68k_iocscon_preserve_boot_screen = false;
}

static bool x68k_iocscon_scroll(struct vc_data *vc, unsigned int top,
				unsigned int bottom, enum con_scroll dir,
				unsigned int lines)
{
	unsigned int y;

	x68k_iocs_locate(0, top);
	if (dir == SM_UP) {
		x68k_iocs_call(X68K_IOCS_B_DEL, lines, 0);
		for (y = bottom - lines; y < bottom; y++)
			x68k_iocscon_clear(vc, y, 0, vc->vc_cols);
	} else {
		x68k_iocs_call(X68K_IOCS_B_INS, lines, 0);
		for (y = top; y < top + lines; y++)
			x68k_iocscon_clear(vc, y, 0, vc->vc_cols);
	}

	/* _B_INS and _B_DEL always operate through the bottom of the screen. */
	for (y = bottom; y < vc->vc_rows; y++)
		x68k_iocscon_putcs(vc,
			(u16 *)(vc->vc_origin + y * vc->vc_size_row),
			vc->vc_cols, y, 0);

	/* Let the VT core update its screen buffer. */
	return false;
}

static bool x68k_iocscon_switch(struct vc_data *vc)
{
	return true;
}

static void x68k_iocscon_save_screen(struct vc_data *vc)
{
	/* reset_terminal() has reset these since con_init() saved them. */
	if (x68k_iocscon_preserve_boot_screen && vc->vc_num == 0) {
		vc->state.x = x68k_iocscon_boot_cursor_x;
		vc->state.y = x68k_iocscon_boot_cursor_y;
	}
}

static bool x68k_iocscon_blank(struct vc_data *vc,
			       enum vesa_blank_mode blank, bool mode_switch)
{
	if (blank != VESA_NO_BLANKING)
		x68k_iocscon_clear(vc, 0, 0, vc->vc_cols * vc->vc_rows);
	return blank == VESA_NO_BLANKING;
}

static u8 x68k_iocscon_build_attr(struct vc_data *vc, u8 color,
				  enum vc_intensity intensity, bool blink,
				  bool underline, bool reverse, bool italic)
{
	/* Map the Linux IBGR foreground to black, cyan, yellow or white. */
	static const u8 color_map[] = {
		0, 1, 2, 3, 2, 1, 2, 3,
	};
	u8 attr = color_map[color & 0x07] & X68K_IOCS_COLOR_MASK;

	if (intensity == VCI_BOLD)
		attr |= X68K_IOCS_COLOR_BOLD;
	if (reverse)
		attr |= X68K_IOCS_COLOR_REVERSE;

	return attr;
}

const struct consw x68k_iocs_con = {
	.owner		= THIS_MODULE,
	.con_startup	= x68k_iocscon_startup,
	.con_init	= x68k_iocscon_init,
	.con_deinit	= x68k_iocscon_deinit,
	.con_clear	= x68k_iocscon_clear,
	.con_putc	= x68k_iocscon_putc,
	.con_putcs	= x68k_iocscon_putcs,
	.con_cursor	= x68k_iocscon_cursor,
	.con_scroll	= x68k_iocscon_scroll,
	.con_switch	= x68k_iocscon_switch,
	.con_blank	= x68k_iocscon_blank,
	.con_save_screen	= x68k_iocscon_save_screen,
	.con_build_attr	= x68k_iocscon_build_attr,
};

MODULE_DESCRIPTION("X68000 IOCS text console driver");
MODULE_LICENSE("GPL");
