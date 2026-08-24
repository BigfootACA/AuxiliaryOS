/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_FILE_MANAGER_PRIVATE_H
#define AUXILIARYOS_USER_FILE_MANAGER_PRIVATE_H

#include<gui/app-launcher.h>
#include<gui/file-manager.h>

#define FILE_MANAGER_TOOLBAR_HEIGHT 36U
#define FILE_MANAGER_PATH_HEIGHT    30U
#define FILE_MANAGER_STATUS_HEIGHT  24U
#define FILE_MANAGER_HEADER_HEIGHT  24U
#define FILE_MANAGER_ROW_HEIGHT     28U
#define FILE_MANAGER_TILE_WIDTH     120U
#define FILE_MANAGER_TILE_HEIGHT    82U
#define FILE_MANAGER_TOOLBAR_PADDING 8U
#define FILE_MANAGER_TOOLBAR_SPACING 6U
#define FILE_MANAGER_DOUBLE_CLICK_MS 500U

typedef struct file_manager_posix_context file_manager_posix_context;

struct file_manager_posix_context{
	gui_app_launcher_options launcher;
};

extern int gui_file_manager_close_directory(gui_file_manager*manager);
extern int gui_file_manager_set_error(
	gui_file_manager*manager,const char*operation,const char*path,int code
);
extern int gui_file_manager_reload_after_operation(gui_file_manager*manager);
extern bool gui_file_manager_confirmation_contains(
	const gui_file_manager_confirmation*confirmation,size_t index
);
extern void file_manager_posix_context_init(
	file_manager_posix_context*context,unsigned output
);

#endif
