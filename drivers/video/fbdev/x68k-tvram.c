// SPDX-License-Identifier: GPL-2.0-only
/*
 * Framebuffer console support for the Sharp X68000 text VRAM.
 *
 * Text VRAM is a 1024x1024, four-plane bitmap.  Each plane occupies
 * 128 KiB and the planes start at 0xe00000, 0xe20000, 0xe40000 and
 * 0xe60000.  fbcon normally expects packed pixels, so all drawing
 * operations are implemented here and translated to the four planes.
 */

#include <linux/console.h>
#include <linux/errno.h>
#include <linux/fb.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kernel.h>

#define X68K_TVRAM_BASE		0x00e00000
#define X68K_TVRAM_PLANE_SIZE	0x00020000
#define X68K_TVRAM_PLANES	4
#define X68K_TVRAM_STRIDE	128
#define X68K_TVRAM_WIDTH	768
#define X68K_TVRAM_HEIGHT	512

#define X68K_TPALET_BASE	0x00e82200
#define X68K_TPALET_COLORS	16

#define X68K_CRTC_R21		0x00e8002a
#define X68K_CRTC_R22		0x00e8002c
#define X68K_CRTC_ACTION	0x00e80481
#define X68K_MFP_GPIP		0x00e88001

#define X68K_R21_COPY_PLANES	0x000f
#define X68K_ACTION_RASTER_COPY	BIT(3)
#define X68K_GPIP_HSYNC		BIT(7)
#define X68K_RASTER_BLOCK_LINES	4

static inline void __iomem *x68k_tvram_word(unsigned int plane,
					    unsigned int x, unsigned int y)
{
	return (void __iomem *)(X68K_TVRAM_BASE +
		plane * X68K_TVRAM_PLANE_SIZE + y * X68K_TVRAM_STRIDE +
		(x >> 4) * sizeof(u16));
}

static inline void __iomem *x68k_tvram_byte(unsigned int plane,
					    unsigned int x, unsigned int y)
{
	return (void __iomem *)(X68K_TVRAM_BASE +
		plane * X68K_TVRAM_PLANE_SIZE + y * X68K_TVRAM_STRIDE +
		(x >> 3));
}

static inline unsigned int x68k_tvram_get_pixel(unsigned int x,
						 unsigned int y)
{
	u16 mask = 0x8000 >> (x & 15);
	unsigned int color = 0;
	unsigned int plane;

	for (plane = 0; plane < X68K_TVRAM_PLANES; plane++)
		if (__raw_readw(x68k_tvram_word(plane, x, y)) & mask)
			color |= BIT(plane);

	return color;
}

static inline void x68k_tvram_put_pixel(unsigned int x, unsigned int y,
					 unsigned int color)
{
	u16 mask = 0x8000 >> (x & 15);
	unsigned int plane;

	for (plane = 0; plane < X68K_TVRAM_PLANES; plane++) {
		void __iomem *p = x68k_tvram_word(plane, x, y);
		u16 value = __raw_readw(p);

		if (color & BIT(plane))
			value |= mask;
		else
			value &= ~mask;
		__raw_writew(value, p);
	}
}

static int x68k_tvram_setcolreg(unsigned int regno, unsigned int red,
				unsigned int green, unsigned int blue,
				unsigned int transp, struct fb_info *info)
{
	u16 color;

	if (regno >= X68K_TPALET_COLORS)
		return -EINVAL;

	/*
	 * The text palette contains 16-bit GGGGGRRRRRBBBBBI entries.  fbdev
	 * supplies 16-bit color components, so retain the most significant
	 * five bits of each component.  The shared I bit is the next color
	 * component bit; this exactly represents fbdev's standard VGA16
	 * component values (0x0000, 0x5555, 0xaaaa and 0xffff).
	 */
	color = (green & 0xf800) |
		((red & 0xf800) >> 5) |
		((blue & 0xf800) >> 10) |
		(((red | green | blue) & 0x0400) >> 10);
	__raw_writew(color,
		     (void __iomem *)(X68K_TPALET_BASE + regno * sizeof(u16)));

	return 0;
}

static void x68k_tvram_wait_hsync(void)
{
	void __iomem *gpip = (void __iomem *)X68K_MFP_GPIP;

	/* A raster copy is performed in the horizontal front porch. */
	while (__raw_readb(gpip) & X68K_GPIP_HSYNC)
		cpu_relax();
	while (!(__raw_readb(gpip) & X68K_GPIP_HSYNC))
		cpu_relax();
}

static void x68k_tvram_copy_raster_block(unsigned int src,
					 unsigned int dst, u8 action)
{
	void __iomem *action_reg = (void __iomem *)X68K_CRTC_ACTION;

	__raw_writew((src << 8) | dst, (void __iomem *)X68K_CRTC_R22);
	__raw_writeb(action | X68K_ACTION_RASTER_COPY, action_reg);
	x68k_tvram_wait_hsync();
	__raw_writeb(action & ~X68K_ACTION_RASTER_COPY, action_reg);
}

static bool x68k_tvram_hw_copyarea(struct fb_info *info,
				   const struct fb_copyarea *area,
				   unsigned int width, unsigned int height)
{
	void __iomem *r21_reg = (void __iomem *)X68K_CRTC_R21;
	void __iomem *action_reg = (void __iomem *)X68K_CRTC_ACTION;
	unsigned int src, dst, blocks, i;
	u16 r21;
	u8 action;

	/*
	 * The CRTC copies one 512-byte raster block (four 1024-pixel
	 * scanlines) at a time.  fbcon's SCROLL_MOVE compares the backing
	 * text rows and submits only the changed horizontal runs, even though
	 * the logical operation is a full-row vertical move.  Expanding those
	 * runs to a full raster block is safe: skipped runs are precisely the
	 * ones whose source and destination character cells are identical.
	 * Horizontal moves still use the software path.
	 */
	if (area->sy == area->dy ||
	    !((area->sx == 0 && area->dx == 0 && width == info->var.xres) ||
	      (area->sx == area->dx && height == 16)) ||
	    ((area->sy | area->dy | height) &
	     (X68K_RASTER_BLOCK_LINES - 1)))
		return false;

	src = area->sy / X68K_RASTER_BLOCK_LINES;
	dst = area->dy / X68K_RASTER_BLOCK_LINES;
	blocks = height / X68K_RASTER_BLOCK_LINES;
	if (!blocks)
		return false;

	r21 = __raw_readw(r21_reg);
	action = __raw_readb(action_reg) & ~X68K_ACTION_RASTER_COPY;
	__raw_writew(r21 | X68K_R21_COPY_PLANES, r21_reg);
	__raw_writeb(action, action_reg);

	if (dst > src) {
		for (i = blocks; i-- > 0;)
			x68k_tvram_copy_raster_block(src + i, dst + i,
						 action);
	} else {
		for (i = 0; i < blocks; i++)
			x68k_tvram_copy_raster_block(src + i, dst + i,
						 action);
	}

	__raw_writew(r21, r21_reg);
	return true;
}

static void x68k_tvram_fillrect(struct fb_info *info,
				const struct fb_fillrect *rect)
{
	unsigned int x, y;
	unsigned int x2, y2, width;

	if (rect->dx >= info->var.xres || rect->dy >= info->var.yres)
		return;

	x2 = rect->dx + min(rect->width, info->var.xres - rect->dx);
	y2 = rect->dy + min(rect->height, info->var.yres - rect->dy);
	width = x2 - rect->dx;

	/* Console clears are normally aligned to the 8-pixel font width. */
	if (!((rect->dx | width) & 7)) {
		unsigned int bytes = width >> 3;
		unsigned int plane;

		for (y = rect->dy; y < y2; y++)
			for (plane = 0; plane < X68K_TVRAM_PLANES; plane++) {
				void __iomem *dst;
				u8 value = rect->color & BIT(plane) ? 0xff : 0;

				dst = x68k_tvram_byte(plane, rect->dx, y);
				if (rect->rop == ROP_XOR) {
					if (!value)
						continue;
					for (x = 0; x < bytes; x++)
						__raw_writeb(~__raw_readb(dst + x),
							     dst + x);
				} else {
					for (x = 0; x < bytes; x++)
						__raw_writeb(value, dst + x);
				}
			}
		return;
	}

	for (y = rect->dy; y < y2; y++)
		for (x = rect->dx; x < x2; x++) {
			unsigned int color = rect->color;

			if (rect->rop == ROP_XOR)
				color ^= x68k_tvram_get_pixel(x, y);
			x68k_tvram_put_pixel(x, y, color);
		}
}

static void x68k_tvram_copyarea(struct fb_info *info,
				const struct fb_copyarea *area)
{
	int x, y, xend, yend, xstep, ystep;
	unsigned int width, height;
	unsigned int plane;

	if (area->sx >= info->var.xres || area->sy >= info->var.yres ||
	    area->dx >= info->var.xres || area->dy >= info->var.yres)
		return;

	width = min_t(unsigned int, area->width,
		      min(info->var.xres - area->sx, info->var.xres - area->dx));
	height = min_t(unsigned int, area->height,
		       min(info->var.yres - area->sy, info->var.yres - area->dy));
	if (!width || !height)
		return;
	if (x68k_tvram_hw_copyarea(info, area, width, height))
		return;

	/* fbcon scrolling normally arrives here as a word-aligned copy. */
	if (!((area->sx | area->dx | width) & 15)) {
		unsigned int words = width >> 4;

		if (area->dy > area->sy) {
			y = height - 1;
			yend = -1;
			ystep = -1;
		} else {
			y = 0;
			yend = height;
			ystep = 1;
		}
		for (; y != yend; y += ystep)
			for (plane = 0; plane < X68K_TVRAM_PLANES; plane++) {
				void __iomem *src = x68k_tvram_word(plane,
							       area->sx,
							       area->sy + y);
				void __iomem *dst = x68k_tvram_word(plane,
							       area->dx,
							       area->dy + y);

				if (area->dx > area->sx)
					for (x = words - 1; x >= 0; x--)
						__raw_writew(__raw_readw(src + x * 2),
							     dst + x * 2);
				else
					for (x = 0; x < words; x++)
						__raw_writew(__raw_readw(src + x * 2),
							     dst + x * 2);
			}
		return;
	}

	if (area->dy > area->sy) {
		y = height - 1;
		yend = -1;
		ystep = -1;
	} else {
		y = 0;
		yend = height;
		ystep = 1;
	}
	if (area->dy == area->sy && area->dx > area->sx) {
		x = width - 1;
		xend = -1;
		xstep = -1;
	} else {
		x = 0;
		xend = width;
		xstep = 1;
	}

	for (; y != yend; y += ystep)
		for (x = xstep < 0 ? width - 1 : 0; x != xend; x += xstep)
			x68k_tvram_put_pixel(
				area->dx + x, area->dy + y,
				x68k_tvram_get_pixel(area->sx + x,
						     area->sy + y));
}

static void x68k_tvram_imageblit(struct fb_info *info,
				 const struct fb_image *image)
{
	unsigned int x, y;
	unsigned int width, height;

	if (image->dx >= info->var.xres || image->dy >= info->var.yres)
		return;

	width = min(image->width, info->var.xres - image->dx);
	height = min(image->height, info->var.yres - image->dy);

	if (image->depth == 1) {
		unsigned int pitch = DIV_ROUND_UP(image->width, 8);
		unsigned int full_bytes = width >> 3;
		unsigned int tail = width & 7;

		/*
		 * fbcon normally supplies 8-pixel-aligned glyph runs.  Convert
		 * each source bitmap byte to one byte in each TVRAM plane instead
		 * of updating all four planes one pixel at a time.
		 */
		if (!(image->dx & 7)) {
			unsigned int plane;

			for (y = 0; y < height; y++) {
				const u8 *src = image->data + y * pitch;

				for (plane = 0; plane < X68K_TVRAM_PLANES;
				     plane++) {
					void __iomem *dst;
					bool fg = image->fg_color & BIT(plane);
					bool bg = image->bg_color & BIT(plane);

					dst = x68k_tvram_byte(plane, image->dx,
							       image->dy + y);
					for (x = 0; x < full_bytes; x++) {
						u8 bits = src[x];
						u8 value = (fg ? bits : 0) |
							   (bg ? ~bits : 0);

						__raw_writeb(value, dst + x);
					}
					if (tail) {
						u8 bits = src[full_bytes];
						u8 value = (fg ? bits : 0) |
							   (bg ? ~bits : 0);
						u8 mask = 0xff << (8 - tail);
						u8 old = __raw_readb(dst + full_bytes);

						value = (old & ~mask) | (value & mask);
						__raw_writeb(value, dst + full_bytes);
					}
				}
			}
			return;
		}

		for (y = 0; y < height; y++)
			for (x = 0; x < width; x++) {
				const u8 *src = image->data + y * pitch;
				unsigned int color;

				color = src[x >> 3] & (0x80 >> (x & 7)) ?
					image->fg_color : image->bg_color;
				x68k_tvram_put_pixel(image->dx + x,
						     image->dy + y, color);
			}
	} else if (image->depth == 8) {
		/* fb_logo expands VGA16 pixels to one color index per byte. */
		if (!(image->dx & 7)) {
			unsigned int full_bytes = width >> 3;
			unsigned int tail = width & 7;
			unsigned int plane, byte, bit;

			for (y = 0; y < height; y++) {
				const u8 *src = image->data + y * image->width;

				for (plane = 0; plane < X68K_TVRAM_PLANES;
				     plane++) {
					void __iomem *dst;

					dst = x68k_tvram_byte(plane, image->dx,
							       image->dy + y);
					for (byte = 0; byte < full_bytes; byte++) {
						u8 value = 0;

						for (bit = 0; bit < 8; bit++)
							if (src[byte * 8 + bit] &
							    BIT(plane))
								value |= BIT(7 - bit);
						__raw_writeb(value, dst + byte);
					}
					if (tail) {
						u8 value = 0;
						u8 mask = 0xff << (8 - tail);
						u8 old;

						for (bit = 0; bit < tail; bit++)
							if (src[full_bytes * 8 + bit] &
							    BIT(plane))
								value |= BIT(7 - bit);
						old = __raw_readb(dst + full_bytes);
						__raw_writeb((old & ~mask) |
							     (value & mask),
							     dst + full_bytes);
					}
				}
			}
			return;
		}

		for (y = 0; y < height; y++)
			for (x = 0; x < width; x++)
				x68k_tvram_put_pixel(image->dx + x,
						     image->dy + y,
						     image->data[y * image->width + x]);
	} else if (image->depth == 4) {
		unsigned int pitch = DIV_ROUND_UP(image->width, 2);

		for (y = 0; y < height; y++)
			for (x = 0; x < width; x++) {
				const u8 *src = image->data + y * pitch;
				u8 value = src[x >> 1];

				x68k_tvram_put_pixel(image->dx + x,
						     image->dy + y,
						     x & 1 ? value & 0xf : value >> 4);
			}
	}
}

static ssize_t x68k_tvram_read(struct fb_info *info, char __user *buf,
			       size_t count, loff_t *ppos)
{
	return -EOPNOTSUPP;
}

static ssize_t x68k_tvram_write(struct fb_info *info, const char __user *buf,
				size_t count, loff_t *ppos)
{
	return -EOPNOTSUPP;
}

static const struct fb_ops x68k_tvram_ops = {
	.owner		= THIS_MODULE,
	.fb_read	= x68k_tvram_read,
	.fb_write	= x68k_tvram_write,
	.fb_setcolreg	= x68k_tvram_setcolreg,
	.fb_fillrect	= x68k_tvram_fillrect,
	.fb_copyarea	= x68k_tvram_copyarea,
	.fb_imageblit	= x68k_tvram_imageblit,
};

static int __init x68k_tvram_init(void)
{
	struct fb_info *info;
	int ret;

	info = framebuffer_alloc(0, NULL);
	if (!info)
		return -ENOMEM;

	strscpy(info->fix.id, "X68K text VRAM", sizeof(info->fix.id));
	info->fix.smem_start = X68K_TVRAM_BASE;
	info->fix.smem_len = X68K_TVRAM_PLANE_SIZE * X68K_TVRAM_PLANES;
	info->fix.type = FB_TYPE_PLANES;
	info->fix.type_aux = 0;
	info->fix.visual = FB_VISUAL_PSEUDOCOLOR;
	info->fix.line_length = X68K_TVRAM_STRIDE;
	info->fix.accel = FB_ACCEL_NONE;
	info->screen_base = (char __iomem *)X68K_TVRAM_BASE;
	info->screen_size = X68K_TVRAM_PLANE_SIZE * X68K_TVRAM_PLANES;
	info->var.xres = X68K_TVRAM_WIDTH;
	info->var.yres = X68K_TVRAM_HEIGHT;
	info->var.xres_virtual = X68K_TVRAM_WIDTH;
	info->var.yres_virtual = X68K_TVRAM_HEIGHT;
	info->var.bits_per_pixel = 4;
	/* fb_get_color_depth() uses these fields, also for logo selection. */
	info->var.red.length = 4;
	info->var.green.length = 4;
	info->var.blue.length = 4;
	info->var.activate = FB_ACTIVATE_NOW;
	info->var.height = -1;
	info->var.width = -1;
	info->fbops = &x68k_tvram_ops;
	info->flags = FBINFO_HWACCEL_COPYAREA | FBINFO_HWACCEL_FILLRECT |
		      FBINFO_HWACCEL_IMAGEBLIT | FBINFO_READS_FAST;

	ret = fb_alloc_cmap(&info->cmap, X68K_TPALET_COLORS, 0);
	if (ret)
		goto err_release;

	ret = register_framebuffer(info);
	if (ret)
		goto err_cmap;

	fb_info(info, "768x512x4 planar text VRAM framebuffer\n");
	return 0;

err_cmap:
	fb_dealloc_cmap(&info->cmap);
err_release:
	framebuffer_release(info);
	return ret;
}
device_initcall(x68k_tvram_init);
