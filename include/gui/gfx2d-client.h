/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _GUI_GFX2D_CLIENT_H
#define _GUI_GFX2D_CLIENT_H

#include<sys/gfx2d.h>
#include<gui/window-client.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct gui_gfx_bo{
	uint32_t id,width,height,stride,format;
	ipcbus_shm_ref shm;
	void*cpu;
}gui_gfx_bo;

typedef struct gui_gfx2d_list{
	struct gfx2d_cmd*ops;
	size_t count,capacity;
}gui_gfx2d_list;

/* An open window client owns one queue and its BO handles; no surface is needed.
 * Wait for the release point before CPU access. Release BOs before closing it. */
extern int gui_gfx2d_bo_create(gui_window_client*client,uint32_t w,uint32_t h,
	uint32_t stride,uint32_t format,gui_gfx_bo*out);
extern int gui_gfx2d_bo_import(gui_window_client*client,const ipcbus_shm_ref*shm,
	uint32_t w,uint32_t h,uint32_t stride,uint32_t format,gui_gfx_bo*out);
extern int gui_gfx2d_bo_release(gui_window_client*client,gui_gfx_bo*bo);
/* Start with a zeroed list. Recording copies the command; submit retains the list. */
extern int gui_gfx2d_record(gui_gfx2d_list*list,const struct gfx2d_cmd*op);
extern void gui_gfx2d_reset(gui_gfx2d_list*list);
extern void gui_gfx2d_fini(gui_gfx2d_list*list);
extern int gui_gfx2d_available(gui_window_client*client,bool*available);
extern int gui_gfx2d_check(gui_window_client*client,const gui_gfx2d_list*list);
extern int gui_gfx2d_submit(gui_window_client*client,const gui_gfx2d_list*list,
	gui_window_client*acquire,uint64_t point,uint64_t*release);
extern int gui_gfx2d_submit_checked(gui_window_client *client,
	const gui_gfx2d_list *list, gui_window_client *acquire,
	uint64_t point, uint64_t *release);
extern int gui_gfx2d_wait(gui_window_client*client,uint64_t seq,int timeout);
extern int gui_gfx2d_wait_stats(gui_window_client*client,uint64_t seq,int timeout,
	uint64_t*hardware,uint64_t*software);

#ifdef __cplusplus
}
#endif
#endif
