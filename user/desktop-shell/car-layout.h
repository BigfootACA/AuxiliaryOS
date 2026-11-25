/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_CAR_LAYOUT_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_CAR_LAYOUT_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>

typedef struct desktop_shell_car_layout desktop_shell_car_layout;

struct desktop_shell_car_layout{
	uint32_t cell_width;
	uint32_t cell_height;
	uint32_t gap_x;
	uint32_t gap_y;
	uint32_t columns;
	uint32_t rows;
	size_t capacity;
	size_t page;
	size_t page_count;
	size_t first;
	size_t shown;
};

extern desktop_shell_car_layout desktop_shell_car_layout_make(
	uint32_t width,uint32_t height,size_t count,uint32_t dpi,size_t requested_page
);

extern size_t desktop_shell_car_page_selection(
	size_t page,size_t capacity,size_t count
);
extern bool desktop_shell_car_home_active(bool car_mode,bool mobile_home);

#endif
