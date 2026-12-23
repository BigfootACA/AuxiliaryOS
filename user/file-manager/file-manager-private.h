/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_FILE_MANAGER_PRIVATE_H
#define AUXILIARYOS_USER_FILE_MANAGER_PRIVATE_H

#include<gui/app-launcher.h>
#include<gui/file-manager.h>
#include<gui/lvgl-app-host.h>
#include<lvgl.h>
#include"surface.h"

#define FILE_MANAGER_DOUBLE_CLICK_MS 500U

typedef struct file_manager_posix_context file_manager_posix_context;
typedef int file_manager_posix_rename_fn(const char*source,const char*destination);

struct file_manager_posix_context{
	gui_app_launcher_options launcher;
};

extern int gui_file_manager_close_directory(gui_file_manager*manager);
extern int gui_file_manager_set_error(
	gui_file_manager*manager,const char*operation,const char*path,int code
);
extern int gui_file_manager_reload_after_operation(gui_file_manager*manager);
extern int file_manager_prompt_init(gui_file_manager*manager);
extern int file_manager_sort_activate(
	gui_file_manager*manager,gui_file_manager_sort_field field
);
extern bool gui_file_manager_confirmation_contains(
	const gui_file_manager_confirmation*confirmation,size_t index
);
extern void file_manager_posix_context_init(
	file_manager_posix_context*context,unsigned output
);
extern int file_manager_posix_launch_open(
	const file_manager_posix_context*context,const char*path,bool choose
);
/* Renames through a name beside source; rename_new is the step, for the selftest to fail. */
extern int file_manager_posix_rename_aside(
	const char*source,const char*destination,char*left,size_t size,
	file_manager_posix_rename_fn*rename_new
);

/* The window over one file manager, for main and the selftest. */
extern gui_file_manager*files_model(void);
/* Readies the manager with backend on output and opens path: 0, or -1 and errno. */
extern int files_ui_init(
	const gui_file_manager_backend_ops*backend,void*opaque,unsigned output,const char*path
);
/* The context the POSIX backend runs launches with. */
extern file_manager_posix_context*files_posix_context(void);
/* Hides an input method still shown and releases the manager. */
extern void files_ui_destroy(void);
/* An aux_lv_app_build_fn and aux_lv_app_event_fn for the window. */
extern void files_build(lv_obj_t*screen,void*opaque);
extern int files_event(const struct window_event*event,void*opaque);
/* An aux_lv_app_back_fn: a dialog closes, or the folder before this one opens. */
extern enum aux_lv_app_back_result files_back_step(void*opaque);
/* Draws what the model holds now, rather than once LVGL runs its timers. */
extern void files_sync_now(void);

#endif
