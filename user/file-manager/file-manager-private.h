/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_FILE_MANAGER_PRIVATE_H
#define AUXILIARYOS_USER_FILE_MANAGER_PRIVATE_H

#include<gui/app-launcher.h>
#include<gui/accessibility.h>
#include<gui/file-manager.h>
#include<gui/style.h>
#include<gui/window-client.h>

/*
 * Chrome metrics come from the shared style so the window scales with the
 * display density and switches to touch sizes on a narrow screen.
 */
#define FILE_MANAGER_TOOLBAR_HEIGHT (gui_style_current()->bar)
#define FILE_MANAGER_PATH_HEIGHT    (gui_style_current()->bar)
#define FILE_MANAGER_STATUS_HEIGHT  (gui_style_current()->status)
#define FILE_MANAGER_HEADER_HEIGHT  (gui_style_current()->header)
#define FILE_MANAGER_ROW_HEIGHT     ((uint32_t)gui_style_current()->row)
#define FILE_MANAGER_TILE_WIDTH     ((uint32_t)gui_style_current()->row*4U)
#define FILE_MANAGER_TILE_HEIGHT    ((uint32_t)gui_style_current()->row*3U)
#define FILE_MANAGER_TOOLBAR_PADDING (gui_style_current()->pad)
#define FILE_MANAGER_TOOLBAR_SPACING (gui_style_current()->gap)
/* Lengths below are given at the base density and follow the style's. */
#define FILE_MANAGER_PAGE_BUTTON_WIDTH gui_style_px(28U)
#define FILE_MANAGER_PAGE_BUTTON_GAP gui_style_px(4U)
#define FILE_MANAGER_PAGE_BUTTON_PADDING gui_style_px(4U)
#define FILE_MANAGER_DOUBLE_CLICK_MS 500U
#define FILE_MANAGER_TOUCH_SCROLL_THRESHOLD gui_style_px(8U)
#define FILE_MANAGER_ACTION_MENU_COLUMNS 2U
#define FILE_MANAGER_ACTION_MENU_ITEM_HEIGHT gui_style_px(28U)
#define FILE_MANAGER_ACTION_MENU_WIDTH gui_style_px(280U)
#define FILE_MANAGER_DIALOG_MARGIN gui_style_px(12U)
#define FILE_MANAGER_DIALOG_BUTTON_HEIGHT gui_style_px(28U)
#define FILE_MANAGER_WINDOW_WIDTH gui_style_px(960U)
#define FILE_MANAGER_WINDOW_HEIGHT gui_style_px(640U)
#define FILE_MANAGER_SIZE_COLUMN_WIDTH gui_style_px(100U)
#define FILE_MANAGER_TYPE_COLUMN_WIDTH gui_style_px(80U)
#define FILE_MANAGER_MODIFIED_COLUMN_WIDTH gui_style_px(132U)
/* The glyph a row or tile draws for its file type. */
#define FILE_MANAGER_ICON_WIDTH gui_style_px(20U)
#define FILE_MANAGER_ICON_HEIGHT gui_style_px(18U)
#define FILE_MANAGER_SORT_FIELD_COUNT 4U

typedef struct file_manager_posix_context file_manager_posix_context;
typedef struct file_manager_accessibility file_manager_accessibility;
typedef enum file_manager_control_operation file_manager_control_operation;
typedef enum file_manager_pointer_target file_manager_pointer_target;
typedef struct file_manager_control file_manager_control;
typedef struct file_manager_layout file_manager_layout;

#define FILE_MANAGER_ACCESSIBILITY_NODE_CAPACITY 300U
#define FILE_MANAGER_ACCESSIBILITY_ROOT_ID UINT64_C(1)
#define FILE_MANAGER_ACCESSIBILITY_WINDOW_ID UINT64_C(2)
#define FILE_MANAGER_ACCESSIBILITY_TOOLBAR_ID UINT64_C(3)
#define FILE_MANAGER_ACCESSIBILITY_PATH_ID UINT64_C(4)
#define FILE_MANAGER_ACCESSIBILITY_CONTENT_ID UINT64_C(5)
#define FILE_MANAGER_ACCESSIBILITY_STATUS_ID UINT64_C(6)
#define FILE_MANAGER_ACCESSIBILITY_HEADER_ID UINT64_C(7)
#define FILE_MANAGER_ACCESSIBILITY_TOOLBAR_BASE UINT64_C(100)
#define FILE_MANAGER_ACCESSIBILITY_PATH_CONTROL_ID UINT64_C(200)
#define FILE_MANAGER_ACCESSIBILITY_ACTION_MENU_ID UINT64_C(300)
#define FILE_MANAGER_ACCESSIBILITY_ACTION_MENU_BASE UINT64_C(320)
#define FILE_MANAGER_ACCESSIBILITY_DIALOG_ID UINT64_C(400)
#define FILE_MANAGER_ACCESSIBILITY_DIALOG_FIELD_ID UINT64_C(401)
#define FILE_MANAGER_ACCESSIBILITY_DIALOG_CANCEL_ID UINT64_C(402)
#define FILE_MANAGER_ACCESSIBILITY_DIALOG_ACCEPT_ID UINT64_C(403)
#define FILE_MANAGER_ACCESSIBILITY_HEADER_BASE UINT64_C(500)
#define FILE_MANAGER_ACCESSIBILITY_PAGE_BASE UINT64_C(600)
#define FILE_MANAGER_ACCESSIBILITY_ENTRY_BASE UINT64_C(1000)

enum file_manager_control_operation{
	FILE_MANAGER_CONTROL_DISPATCH,
	FILE_MANAGER_CONTROL_PROMPT,
	FILE_MANAGER_CONTROL_TOGGLE_MENU,
};

enum file_manager_pointer_target{
	FILE_MANAGER_POINTER_NONE,
	FILE_MANAGER_POINTER_TOOLBAR,
	FILE_MANAGER_POINTER_ACTION_MENU,
	FILE_MANAGER_POINTER_PATH,
	FILE_MANAGER_POINTER_HEADER,
	FILE_MANAGER_POINTER_PAGE,
	FILE_MANAGER_POINTER_CONTENT,
	FILE_MANAGER_POINTER_DIALOG_CANCEL,
	FILE_MANAGER_POINTER_DIALOG_ACCEPT,
};

struct file_manager_control{
	const char*label;
	uint32_t width;
	file_manager_control_operation operation;
	gui_file_manager_action action;
	gui_file_manager_prompt_action prompt_action;
};

struct file_manager_layout{
	/* Touch layout: the toolbar moves under the list and rows grow. */
	bool compact;
	uint32_t row_height;
	gui_rect frame;
	gui_rect toolbar;
	gui_rect path;
	gui_rect content;
	gui_rect status;
	gui_rect page_controls[2];
	size_t page_control_count;
	gui_rect toolbar_controls[5];
	size_t toolbar_count;
	gui_rect action_menu;
	gui_rect action_menu_controls[8];
	size_t action_menu_count;
	gui_rect list_header_controls[FILE_MANAGER_SORT_FIELD_COUNT];
	size_t list_header_count;
	gui_rect dialog;
	gui_rect dialog_field;
	gui_rect dialog_cancel;
	gui_rect dialog_accept;
};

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
extern size_t file_manager_toolbar_control_count(void);
extern const file_manager_control*file_manager_toolbar_control(size_t index);
extern size_t file_manager_action_menu_control_count(void);
extern const file_manager_control*file_manager_action_menu_control(size_t index);
extern size_t file_manager_page_control_count(void);
extern const file_manager_control*file_manager_page_control(size_t index);
extern void file_manager_action_menu_close(gui_file_manager*manager);
extern void file_manager_action_menu_open(
	gui_file_manager*manager,bool contextual,int32_t x,int32_t y,size_t focus
);
extern bool file_manager_control_selected(
	const gui_file_manager*manager,const file_manager_control*control
);
extern int file_manager_control_activate(
	gui_file_manager*manager,const file_manager_control*control
);
extern int file_manager_dialog_activate(gui_file_manager*manager,bool accept);
extern const char*file_manager_sort_label(gui_file_manager_sort_field field);
extern int file_manager_sort_activate(
	gui_file_manager*manager,gui_file_manager_sort_field field
);
extern int file_manager_layout_build(
	const gui_file_manager*manager,const gui_rect*frame,file_manager_layout*layout
);
extern gui_rect file_manager_layout_entry_frame(
	const gui_file_manager*manager,const file_manager_layout*layout,size_t index
);
extern size_t file_manager_layout_entry_index(
	const gui_file_manager*manager,const file_manager_layout*layout,
	int32_t x,int32_t y
);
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
