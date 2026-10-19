/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Reading shared icons. imaged decodes each icon once and a client attaches
 * the result read-only; without imaged the window manager's pool is mapped.
 */

#ifndef AUXILIARYOS_GUI_ICON_CLIENT_H
#define AUXILIARYOS_GUI_ICON_CLIENT_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct gui_icon_view gui_icon_view;

struct gui_icon_view{
	uint32_t width;
	uint32_t height;
	size_t stride;          /* bytes per row */
	const uint32_t*pixels;  /* ARGB8888, mapped read-only */
};

extern int gui_icon_client_get(
	const char*socket_path,const char*name,uint32_t size,gui_icon_view*view
);
extern void gui_icon_client_release(void);

#ifdef __cplusplus
}
#endif

#endif
