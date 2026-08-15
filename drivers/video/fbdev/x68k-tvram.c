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

static inline void __iomem *x68k_tvram_word(unsigned int plane,
					    unsigned int x, unsigned int y)
{
	return (void __iomem *)(X68K_TVRAM_BASE +
		plane * X68K_TVRAM_PLANE_SIZE + y * X68K_TVRAM_STRIDE +
		(x >> 4) * sizeof(u16));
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

static void x68k_tvram_fillrect(struct fb_info *info,
				const struct fb_fillrect *rect)
{
	unsigned int x, y;
	unsigned int x2 = min(rect->dx + rect->width, info->var.xres);
	unsigned int y2 = min(rect->dy + rect->height, info->var.yres);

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

		for (y = 0; y < height; y++)
			for (x = 0; x < width; x++) {
				const u8 *src = image->data + y * pitch;
				unsigned int color;

				color = src[x >> 3] & (0x80 >> (x & 7)) ?
					image->fg_color : image->bg_color;
				x68k_tvram_put_pixel(image->dx + x,
						     image->dy + y, color);
			}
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
	info->var.activate = FB_ACTIVATE_NOW;
	info->var.height = -1;
	info->var.width = -1;
	info->fbops = &x68k_tvram_ops;
	info->flags = FBINFO_HWACCEL_COPYAREA | FBINFO_HWACCEL_FILLRECT |
		      FBINFO_HWACCEL_IMAGEBLIT | FBINFO_READS_FAST;

	ret = fb_alloc_cmap(&info->cmap, 16, 0);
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
