/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_DESKTOP_TASK_STACK_H
#define AUXILIARYOS_DESKTOP_TASK_STACK_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define DESKTOP_TASK_COMPONENT_MAX 128U
#define DESKTOP_TASK_DEFAULT_MAX_TASKS 64U
#define DESKTOP_TASK_DEFAULT_MAX_ACTIVITIES 64U

typedef uint64_t desktop_task_id;
typedef uint64_t desktop_activity_id;
typedef uint64_t desktop_return_token;

typedef struct desktop_task desktop_task;
typedef struct desktop_task_manager desktop_task_manager;

enum desktop_task_launch_mode{
	DESKTOP_TASK_LAUNCH_STANDARD,
	DESKTOP_TASK_LAUNCH_SINGLE_TOP,
	DESKTOP_TASK_LAUNCH_SINGLE_TASK,
};

enum desktop_task_activity_state{
	DESKTOP_TASK_ACTIVITY_CREATED,
	DESKTOP_TASK_ACTIVITY_STARTED,
	DESKTOP_TASK_ACTIVITY_RESUMED,
	DESKTOP_TASK_ACTIVITY_PAUSED,
	DESKTOP_TASK_ACTIVITY_STOPPED,
	DESKTOP_TASK_ACTIVITY_SAVED,
	DESKTOP_TASK_ACTIVITY_DESTROYED,
};

enum desktop_task_start_action{
	DESKTOP_TASK_START_PUSHED,
	DESKTOP_TASK_START_DELIVERED_TOP,
	DESKTOP_TASK_START_REUSED_SINGLE_TASK,
};

enum desktop_task_back_action{
	DESKTOP_TASK_BACK_NOOP,
	DESKTOP_TASK_BACK_MODAL,
	DESKTOP_TASK_BACK_IME,
	DESKTOP_TASK_BACK_VIEW,
	DESKTOP_TASK_BACK_ACTIVITY,
	DESKTOP_TASK_BACK_TASK,
};

struct desktop_task_start_request{
	desktop_task_id task;
	desktop_task_id source_task;
	desktop_activity_id source_activity;
	const char*component;
	enum desktop_task_launch_mode mode;
	bool new_instance;
	bool supports_multiple;
};

struct desktop_task_start_result{
	desktop_task_id task;
	desktop_activity_id activity;
	desktop_return_token return_token;
	enum desktop_task_start_action action;
	bool task_created;
	size_t popped;
};

struct desktop_task_back_result{
	enum desktop_task_back_action action;
	desktop_task_id task;
	desktop_activity_id activity;
	desktop_activity_id revealed;
};

struct desktop_task_activity_info{
	desktop_activity_id id;
	enum desktop_task_activity_state state;
	desktop_return_token return_token;
	bool modal;
	bool ime;
	bool view_handler;
	char component[DESKTOP_TASK_COMPONENT_MAX];
};

struct desktop_task_summary{
	desktop_task_id id;
	size_t activity_count;
	desktop_activity_id top;
	bool focused;
	bool background;
};

struct desktop_task_manager{
	desktop_task*tasks;
	size_t task_count;
	size_t task_capacity;
	size_t max_tasks;
	size_t max_activities;
	desktop_task_id next_task;
	desktop_activity_id next_activity;
	desktop_return_token next_return;
};

int desktop_task_manager_init(
	desktop_task_manager*manager,size_t max_tasks,size_t max_activities
);
void desktop_task_manager_destroy(desktop_task_manager*manager);
int desktop_task_start(
	desktop_task_manager*manager,
	const struct desktop_task_start_request*request,
	struct desktop_task_start_result*result
);
int desktop_task_activate(desktop_task_manager*manager,desktop_task_id task);
int desktop_task_set_focused(
	desktop_task_manager*manager,desktop_task_id task,bool focused
);
int desktop_task_set_back_state(
	desktop_task_manager*manager,desktop_task_id task,
	desktop_activity_id activity,bool modal,bool ime,bool view_handler
);
int desktop_task_back(
	desktop_task_manager*manager,desktop_task_id task,
	struct desktop_task_back_result*result
);
int desktop_task_consume_return(
	desktop_task_manager*manager,desktop_task_id task,
	desktop_activity_id activity,desktop_return_token token
);
int desktop_task_cancel_return(
	desktop_task_manager*manager,desktop_task_id task,
	desktop_activity_id activity,desktop_return_token token
);
int desktop_task_summary(
	const desktop_task_manager*manager,desktop_task_id task,
	struct desktop_task_summary*summary
);
int desktop_task_activity(
	const desktop_task_manager*manager,desktop_task_id task,size_t index,
	struct desktop_task_activity_info*info
);

#endif
