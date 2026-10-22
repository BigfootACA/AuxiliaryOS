/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_SESSION_MENU_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_SESSION_MENU_H

#include<gui/accessibility.h>
#include<gui/lvgl-window.h>
#include<gui/shell-prefs.h>
#include<lvgl.h>
#include<stdbool.h>
#include<stdint.h>

typedef enum shell_session_action shell_session_action;
typedef struct shell_session_menu shell_session_menu;
typedef int(*shell_session_action_handler)(void*opaque,shell_session_action action);
typedef void(*shell_session_activity_handler)(
	void*opaque,const struct window_event*event
);

enum shell_session_action{
	SHELL_SESSION_ACTION_NONE,
	SHELL_SESSION_ACTION_LOCK,
	/* Like Lock it acts at once: the boot menu is where the choice is made. */
	SHELL_SESSION_ACTION_BOOT_MENU,
	SHELL_SESSION_ACTION_LOGOUT,
	SHELL_SESSION_ACTION_RESTART,
	SHELL_SESSION_ACTION_POWER_OFF,
	SHELL_SESSION_ACTION_COUNT,
};

struct shell_session_menu{
	aux_lv_window*window;
	lv_obj_t*root;
	lv_obj_t*panel;
	lv_obj_t*title;
	lv_obj_t*message;
	/* The actions as round tiles; hidden while one waits for confirmation. */
	lv_obj_t*options;
	lv_obj_t*option_buttons[SHELL_SESSION_ACTION_COUNT-1];
	lv_obj_t*confirm_button;
	lv_obj_t*cancel_button;
	gui_accessibility_node accessibility_nodes[12];
	gui_accessibility_tree accessibility;
	shell_session_action_handler handler;
	shell_session_activity_handler activity_handler;
	void*handler_opaque;
	uint64_t focused_id;
	uint64_t accessibility_generation;
	uint64_t cookie;
	shell_session_action pending;
	/* The saved theme the menu was last drawn in. */
	shell_prefs_theme theme;
	unsigned output;
	uint32_t dpi;
	bool active;
};

extern int shell_session_menu_open(
	shell_session_menu*menu,unsigned output,uint32_t dpi,
	shell_session_action_handler handler,
	shell_session_activity_handler activity_handler,void*opaque
);
extern void shell_session_menu_close(shell_session_menu*menu);
extern int shell_session_menu_show(shell_session_menu*menu);
extern void shell_session_menu_hide(shell_session_menu*menu);
extern int shell_session_menu_poll(shell_session_menu*menu,int timeout_ms);
extern int shell_session_menu_select(
	shell_session_menu*menu,shell_session_action action
);
extern int shell_session_menu_confirm(shell_session_menu*menu);
extern void shell_session_menu_cancel(shell_session_menu*menu);
extern void shell_session_menu_refresh_i18n(shell_session_menu*menu);

#endif
