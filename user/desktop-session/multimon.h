/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_MULTIMON_H
#define AUXILIARYOS_USER_DESKTOP_MULTIMON_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/types.h>

#define DESKTOP_MULTIMON_MAX_DISPLAYS 64U
#define DESKTOP_MULTIMON_MAX_WORKSPACES 16U
#define DESKTOP_MULTIMON_MAX_WINDOWS 128U
#define DESKTOP_MULTIMON_DISPLAY_NONE UINT32_MAX

typedef struct desktop_multimon_display desktop_multimon_display;
typedef struct desktop_multimon_window desktop_multimon_window;
typedef struct desktop_multimon_move desktop_multimon_move;
typedef struct desktop_multimon desktop_multimon;

struct desktop_multimon_display{
	uint32_t id;
	uint32_t generation;
	uint32_t workspace_count;
	uint32_t active_workspace;
	bool present;
};

struct desktop_multimon_window{
	uint32_t id;
	uint32_t display;
	uint32_t workspace;
	uint32_t parked_display;
	uint32_t parked_workspace;
	uint32_t generation;
	pid_t owner_tgid;
	bool parked;
};

struct desktop_multimon_move{
	uint64_t token;
	uint64_t revision;
	uint32_t window_id;
	uint32_t source_display;
	uint32_t source_workspace;
	uint32_t target_display;
	uint32_t target_workspace;
	pid_t owner_tgid;
	bool active;
};

struct desktop_multimon{
	desktop_multimon_display displays[DESKTOP_MULTIMON_MAX_DISPLAYS];
	desktop_multimon_window windows[DESKTOP_MULTIMON_MAX_WINDOWS];
	desktop_multimon_move moves[DESKTOP_MULTIMON_MAX_WINDOWS];
	size_t display_count;
	size_t window_count;
	uint64_t revision;
	uint64_t next_token;
};

extern void desktop_multimon_init(desktop_multimon*model);
extern int desktop_multimon_add_display(
	desktop_multimon*model,uint32_t id,uint32_t workspace_count,uint32_t generation
);
extern int desktop_multimon_remove_display(
	desktop_multimon*model,uint32_t id,uint32_t fallback_display
);
extern int desktop_multimon_sync(
	desktop_multimon*model,const uint32_t*ids,const bool*present,
	size_t count,uint32_t workspace_count
);
extern int desktop_multimon_set_workspace(
	desktop_multimon*model,uint32_t display,uint32_t workspace,
	uint64_t expected_revision,uint64_t*revision
);
extern uint32_t desktop_multimon_display_workspace(
	const desktop_multimon*model,uint32_t display
);
extern int desktop_multimon_register_window(
	desktop_multimon*model,uint32_t id,uint32_t display,uint32_t workspace
);
extern int desktop_multimon_register_window_owned(
	desktop_multimon*model,uint32_t id,uint32_t display,uint32_t workspace,
	pid_t owner_tgid
);
extern int desktop_multimon_unregister_window(desktop_multimon*model,uint32_t id);
extern int desktop_multimon_unregister_window_owned(
	desktop_multimon*model,uint32_t id,pid_t owner_tgid
);
extern int desktop_multimon_get_window(
	const desktop_multimon*model,uint32_t id,desktop_multimon_window*window
);
extern int desktop_multimon_prepare_move(
	desktop_multimon*model,uint32_t id,uint32_t target_display,
	uint32_t target_workspace,uint64_t expected_revision,desktop_multimon_move*move
);
extern int desktop_multimon_prepare_move_owned(
	desktop_multimon*model,uint32_t id,uint32_t target_display,
	uint32_t target_workspace,uint64_t expected_revision,pid_t owner_tgid,
	desktop_multimon_move*move
);
extern int desktop_multimon_commit_move(
	desktop_multimon*model,desktop_multimon_move*move
);
extern int desktop_multimon_commit_move_owned(
	desktop_multimon*model,desktop_multimon_move*move,pid_t owner_tgid
);
extern int desktop_multimon_abort_move(
	desktop_multimon*model,desktop_multimon_move*move
);
extern int desktop_multimon_abort_move_owned(
	desktop_multimon*model,desktop_multimon_move*move,pid_t owner_tgid
);

#endif
