/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_VIDEO_CONSOLE_SCROLLBACK_H
#define KERNEL_VIDEO_CONSOLE_SCROLLBACK_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/spinlock.h>
#include<kernel/video/console.h>

#define VCONSOLE_SCROLLBACK_ROWS 32768U

typedef struct vconsole_scrollback_row vconsole_scrollback_row;

struct vconsole_scrollback_row{
	uint32_t start;
	uint16_t length;
};

typedef struct vconsole_scrollback{
	spinlock lock;
	char*data;
	vconsole_scrollback_row*rows;
	size_t capacity;
	size_t row_capacity;
	size_t head;
	size_t used;
	size_t row_head;
	size_t row_count;
	size_t width;
}vconsole_scrollback;

int vconsole_scrollback_init(
	vconsole_scrollback*sb,size_t width,size_t capacity,size_t rows
);
void vconsole_scrollback_free(vconsole_scrollback*sb);
void vconsole_scrollback_resize(vconsole_scrollback*sb,size_t width);
void vconsole_scrollback_putc(vconsole_scrollback*sb,uint8_t ch);
size_t vconsole_scrollback_rows(vconsole_scrollback*sb);
size_t vconsole_scrollback_back_limit(vconsole_scrollback*sb,size_t viewport);
size_t vconsole_scrollback_snapshot(
	vconsole_scrollback*sb,size_t start,size_t count,
	char*data,size_t stride,size_t*lengths
);
size_t vconsole_scrollback_snapshot_tail(
	vconsole_scrollback*sb,size_t back,size_t viewport,
	char*data,size_t stride,size_t*lengths,size_t*actual_back
);

int vconsole_scrollback_draw(
	vconsole*con,vconsole_scrollback*sb,size_t back,bool marker
);
int vconsole_scrollback_draw_live(vconsole*con,vconsole_scrollback*sb);

#endif
