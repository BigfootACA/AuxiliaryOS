/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_ACCESSIBILITY_H
#define AUXILIARYOS_GUI_ACCESSIBILITY_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<gui/geometry.h>

#ifdef __cplusplus
extern "C"{
#endif

#define GUI_ACCESSIBILITY_ID_NONE UINT64_C(0)
#define GUI_ACCESSIBILITY_ACTION_BIT(action) (UINT32_C(1)<<(action))

typedef enum gui_accessibility_role gui_accessibility_role;
typedef enum gui_accessibility_state gui_accessibility_state;
typedef enum gui_accessibility_action gui_accessibility_action;
typedef enum gui_accessibility_direction gui_accessibility_direction;
typedef struct gui_accessibility_node gui_accessibility_node;
typedef struct gui_accessibility_tree gui_accessibility_tree;
typedef int(*gui_accessibility_action_fn)(
	void*opaque,const gui_accessibility_node*node,
	gui_accessibility_action action,int64_t value
);

enum gui_accessibility_role{
	GUI_ACCESSIBILITY_ROLE_APPLICATION,
	GUI_ACCESSIBILITY_ROLE_WINDOW,
	GUI_ACCESSIBILITY_ROLE_GROUP,
	GUI_ACCESSIBILITY_ROLE_LABEL,
	GUI_ACCESSIBILITY_ROLE_BUTTON,
	GUI_ACCESSIBILITY_ROLE_CHECKBOX,
	GUI_ACCESSIBILITY_ROLE_SLIDER,
	GUI_ACCESSIBILITY_ROLE_PROGRESS,
	GUI_ACCESSIBILITY_ROLE_TEXT_FIELD,
	GUI_ACCESSIBILITY_ROLE_LIST,
	GUI_ACCESSIBILITY_ROLE_LIST_ITEM,
	GUI_ACCESSIBILITY_ROLE_MENU,
	GUI_ACCESSIBILITY_ROLE_MENU_ITEM,
	GUI_ACCESSIBILITY_ROLE_DIALOG,
	GUI_ACCESSIBILITY_ROLE_TERMINAL,
	GUI_ACCESSIBILITY_ROLE_IMAGE,
	GUI_ACCESSIBILITY_ROLE_COUNT,
};

enum gui_accessibility_state{
	GUI_ACCESSIBILITY_STATE_DISABLED=1U<<0,
	GUI_ACCESSIBILITY_STATE_FOCUSED=1U<<1,
	GUI_ACCESSIBILITY_STATE_SELECTED=1U<<2,
	GUI_ACCESSIBILITY_STATE_CHECKED=1U<<3,
	GUI_ACCESSIBILITY_STATE_EXPANDED=1U<<4,
	GUI_ACCESSIBILITY_STATE_BUSY=1U<<5,
	GUI_ACCESSIBILITY_STATE_READ_ONLY=1U<<6,
	GUI_ACCESSIBILITY_STATE_MULTILINE=1U<<7,
	GUI_ACCESSIBILITY_STATE_HIDDEN=1U<<8,
	GUI_ACCESSIBILITY_STATE_PROTECTED=1U<<9,
};

enum gui_accessibility_action{
	GUI_ACCESSIBILITY_ACTION_FOCUS,
	GUI_ACCESSIBILITY_ACTION_ACTIVATE,
	GUI_ACCESSIBILITY_ACTION_TOGGLE,
	GUI_ACCESSIBILITY_ACTION_INCREMENT,
	GUI_ACCESSIBILITY_ACTION_DECREMENT,
	GUI_ACCESSIBILITY_ACTION_SET_VALUE,
	GUI_ACCESSIBILITY_ACTION_COUNT,
};

enum gui_accessibility_direction{
	GUI_ACCESSIBILITY_DIRECTION_LEFT,
	GUI_ACCESSIBILITY_DIRECTION_RIGHT,
	GUI_ACCESSIBILITY_DIRECTION_UP,
	GUI_ACCESSIBILITY_DIRECTION_DOWN,
	GUI_ACCESSIBILITY_DIRECTION_COUNT,
};

struct gui_accessibility_node{
	uint64_t id;
	uint64_t parent_id;
	gui_accessibility_role role;
	uint32_t state;
	uint32_t actions;
	gui_rect frame;
	const char*name;
	size_t name_length;
	const char*value;
	size_t value_length;
	const char*description;
	size_t description_length;
	int64_t value_now;
	int64_t value_minimum;
	int64_t value_maximum;
	int64_t value_step;
	bool numeric;
	uint64_t next_id;
	uint64_t previous_id;
	uint64_t directional[GUI_ACCESSIBILITY_DIRECTION_COUNT];
};

struct gui_accessibility_tree{
	gui_accessibility_node*nodes;
	size_t capacity;
	size_t count;
	uint64_t generation;
	uint64_t focused_id;
	uint64_t restore_id;
	bool rtl;
};

extern int gui_accessibility_tree_init(
	gui_accessibility_tree*tree,gui_accessibility_node*nodes,size_t capacity
);
extern const gui_accessibility_node*gui_accessibility_find(
	const gui_accessibility_tree*tree,uint64_t id
);
extern int gui_accessibility_upsert(
	gui_accessibility_tree*tree,const gui_accessibility_node*node
);
extern int gui_accessibility_remove(gui_accessibility_tree*tree,uint64_t id);
extern size_t gui_accessibility_child_count(
	const gui_accessibility_tree*tree,uint64_t parent_id
);
extern int gui_accessibility_child_at(
	const gui_accessibility_tree*tree,uint64_t parent_id,size_t index,
	const gui_accessibility_node**node
);
extern int gui_accessibility_hit_test(
	const gui_accessibility_tree*tree,gui_point point,
	const gui_accessibility_node**node
);
extern int gui_accessibility_move_focus(
	gui_accessibility_tree*tree,int direction,bool wrap,uint64_t*focused_id
);
extern int gui_accessibility_move_focus_directional(
	gui_accessibility_tree*tree,gui_accessibility_direction direction,bool wrap,
	uint64_t*focused_id
);
extern int gui_accessibility_focus_save(gui_accessibility_tree*tree);
extern int gui_accessibility_focus_restore(
	gui_accessibility_tree*tree,uint64_t*focused_id
);
extern int gui_accessibility_perform(
	gui_accessibility_tree*tree,uint64_t id,gui_accessibility_action action,
	int64_t value,gui_accessibility_action_fn handler,void*opaque
);

#ifdef __cplusplus
}
#endif

#endif
