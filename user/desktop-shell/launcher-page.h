/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_LAUNCHER_PAGE_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_LAUNCHER_PAGE_H

#include<stdbool.h>
#include<stdint.h>

typedef struct desktop_shell_launcher_page desktop_shell_launcher_page;

struct desktop_shell_launcher_page{
	size_t capacity;
	size_t page;
	size_t page_count;
	size_t first;
	size_t shown;
	bool paged;
};

extern desktop_shell_launcher_page desktop_shell_launcher_page_make(
	size_t count,size_t capacity,size_t requested_page
);

#endif
