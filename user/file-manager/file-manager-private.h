/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_FILE_MANAGER_PRIVATE_H
#define AUXILIARYOS_USER_FILE_MANAGER_PRIVATE_H

#include<gui/app-launcher.h>
#include<gui/accessibility.h>
#include<gui/file-manager.h>
#include<gui/window-client.h>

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
typedef struct file_manager_accessibility file_manager_accessibility;

#define FILE_MANAGER_ACCESSIBILITY_NODE_CAPACITY 300U
#define FILE_MANAGER_ACCESSIBILITY_ROOT_ID UINT64_C(1)
#define FILE_MANAGER_ACCESSIBILITY_WINDOW_ID UINT64_C(2)
#define FILE_MANAGER_ACCESSIBILITY_TOOLBAR_ID UINT64_C(3)
#define FILE_MANAGER_ACCESSIBILITY_PATH_ID UINT64_C(4)
#define FILE_MANAGER_ACCESSIBILITY_CONTENT_ID UINT64_C(5)
#define FILE_MANAGER_ACCESSIBILITY_STATUS_ID UINT64_C(6)
#define FILE_MANAGER_ACCESSIBILITY_TOOLBAR_BASE UINT64_C(100)
#define FILE_MANAGER_ACCESSIBILITY_PATH_CONTROL_ID UINT64_C(200)
#define FILE_MANAGER_ACCESSIBILITY_ENTRY_BASE UINT64_C(1000)

struct file_manager_accessibility{
	gui_accessibility_node*nodes;
	gui_accessibility_tree tree;
	uint64_t focused_id;
};

struct file_manager_posix_context{
	gui_app_launcher_options launcher;
};

extern int gui_file_manager_close_directory(gui_file_manager*manager);
extern int gui_file_manager_set_error(
	gui_file_manager*manager,const char*operation,const char*path,int code
);
extern int gui_file_manager_reload_after_operation(gui_file_manager*manager);
extern int file_manager_prompt_init(gui_file_manager*manager);
extern int file_manager_prompt_key(gui_file_manager*manager,uint16_t code,int32_t value);
extern bool gui_file_manager_confirmation_contains(
	const gui_file_manager_confirmation*confirmation,size_t index
);
extern void file_manager_posix_context_init(
	file_manager_posix_context*context,unsigned output
);
extern int file_manager_accessibility_init(file_manager_accessibility*accessibility);
extern void file_manager_accessibility_destroy(file_manager_accessibility*accessibility);
extern int file_manager_accessibility_publish(
	file_manager_accessibility*accessibility,gui_file_manager*manager,
	gui_window_client*client,const gui_canvas*canvas
);
extern int file_manager_accessibility_build(
	file_manager_accessibility*accessibility,gui_file_manager*manager,
	const gui_canvas*canvas
);
extern int file_manager_accessibility_handle_event(
	file_manager_accessibility*accessibility,gui_file_manager*manager,
	const struct window_event*event
);

#endif
