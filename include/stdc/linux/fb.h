/*
 * Copyright (C) 2026 BigfootACA
 * SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note
 *
 * Linux-compatible framebuffer userspace ABI.
 */

#ifndef _UAPI_LINUX_FB_H
#define _UAPI_LINUX_FB_H

#include<linux/types.h>
#include<sys/ioctl.h>

#define FB_MAX 32

#define FBIOGET_VSCREENINFO 0x4600
#define FBIOPUT_VSCREENINFO 0x4601
#define FBIOGET_FSCREENINFO 0x4602
#define FBIOGETCMAP         0x4604
#define FBIOPUTCMAP         0x4605
#define FBIOPAN_DISPLAY     0x4606
#define FBIOBLANK           0x4611
#define FBIOGET_VBLANK      _IOR('F',0x12,struct fb_vblank)
#define FBIO_WAITFORVSYNC   _IOW('F',0x20,__u32)

#define FB_TYPE_PACKED_PIXELS 0

#define FB_VISUAL_MONO01    0
#define FB_VISUAL_MONO10    1
#define FB_VISUAL_TRUECOLOR 2

#define FB_ACCEL_NONE 0

struct fb_fix_screeninfo{
	char id[16];
	unsigned long smem_start;
	__u32 smem_len;
	__u32 type;
	__u32 type_aux;
	__u32 visual;
	__u16 xpanstep;
	__u16 ypanstep;
	__u16 ywrapstep;
	__u32 line_length;
	unsigned long mmio_start;
	__u32 mmio_len;
	__u32 accel;
	__u16 capabilities;
	__u16 reserved[2];
};

struct fb_bitfield{
	__u32 offset;
	__u32 length;
	__u32 msb_right;
};

#define FB_ACTIVATE_NOW  0
#define FB_ACTIVATE_TEST 2
#define FB_ACTIVATE_MASK 15

#define FB_VMODE_NONINTERLACED 0
#define FB_VMODE_YWRAP         256

struct fb_var_screeninfo{
	__u32 xres;
	__u32 yres;
	__u32 xres_virtual;
	__u32 yres_virtual;
	__u32 xoffset;
	__u32 yoffset;
	__u32 bits_per_pixel;
	__u32 grayscale;
	struct fb_bitfield red;
	struct fb_bitfield green;
	struct fb_bitfield blue;
	struct fb_bitfield transp;
	__u32 nonstd;
	__u32 activate;
	__u32 height;
	__u32 width;
	__u32 accel_flags;
	__u32 pixclock;
	__u32 left_margin;
	__u32 right_margin;
	__u32 upper_margin;
	__u32 lower_margin;
	__u32 hsync_len;
	__u32 vsync_len;
	__u32 sync;
	__u32 vmode;
	__u32 rotate;
	__u32 colorspace;
	__u32 reserved[4];
};

struct fb_cmap{
	__u32 start;
	__u32 len;
	__u16*red;
	__u16*green;
	__u16*blue;
	__u16*transp;
};

#define FB_BLANK_UNBLANK       0
#define FB_BLANK_NORMAL        1
#define FB_BLANK_VSYNC_SUSPEND 2
#define FB_BLANK_HSYNC_SUSPEND 3
#define FB_BLANK_POWERDOWN     4

#define FB_VBLANK_VBLANKING   0x001
#define FB_VBLANK_HBLANKING   0x002
#define FB_VBLANK_HAVE_VBLANK 0x004
#define FB_VBLANK_HAVE_HBLANK 0x008
#define FB_VBLANK_HAVE_COUNT  0x010
#define FB_VBLANK_HAVE_VCOUNT 0x020
#define FB_VBLANK_HAVE_HCOUNT 0x040
#define FB_VBLANK_VSYNCING    0x080
#define FB_VBLANK_HAVE_VSYNC  0x100

struct fb_vblank{
	__u32 flags;
	__u32 count;
	__u32 vcount;
	__u32 hcount;
	__u32 reserved[4];
};

#endif
