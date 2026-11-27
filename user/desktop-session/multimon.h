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
#define DESKTOP_MULTIMON_DISPLAY_KEY_MAX 192U
#define DESKTOP_MULTIMON_MOVE_TTL_MS 5000U
#define DESKTOP_MULTIMON_SCALE_ONE 1000U
#define DESKTOP_MULTIMON_SEAT_MAX 32U

typedef struct desktop_multimon_rect desktop_multimon_rect;
typedef struct desktop_multimon_output desktop_multimon_output;
typedef struct desktop_multimon_migration_ops desktop_multimon_migration_ops;
typedef struct desktop_multimon_display desktop_multimon_display;
typedef struct desktop_multimon_window desktop_multimon_window;
typedef struct desktop_multimon_move desktop_multimon_move;
typedef struct desktop_multimon desktop_multimon;

struct desktop_multimon_rect{
	int64_t x;
	int64_t y;
	uint32_t width;
	uint32_t height;
};

/* transport_index is only the current kernel address; key is the saved
 * connector/EDID identity. */
struct desktop_multimon_output{
	char key[DESKTOP_MULTIMON_DISPLAY_KEY_MAX];
	uint32_t transport_index;
	uint64_t generation;
	desktop_multimon_rect geometry;
	desktop_multimon_rect workarea;
	uint32_t logical_dpi;
	uint32_t physical_dpi;
	uint32_t ui_scale_milli;
	uint32_t font_scale_milli;
	uint32_t workspace_count;
	bool present;
};

typedef enum desktop_multimon_migration_state{
	DESKTOP_MULTIMON_MIGRATION_STABLE,
	DESKTOP_MULTIMON_MIGRATION_FROZEN,
	DESKTOP_MULTIMON_MIGRATION_MOVING,
	DESKTOP_MULTIMON_MIGRATION_PARKED,
	DESKTOP_MULTIMON_MIGRATION_FAILED,
}desktop_multimon_migration_state;

typedef enum desktop_multimon_operation_status{
	DESKTOP_MULTIMON_OPERATION_PENDING,
	DESKTOP_MULTIMON_OPERATION_COMMITTED,
	DESKTOP_MULTIMON_OPERATION_ABORTED,
	DESKTOP_MULTIMON_OPERATION_FAILED,
	DESKTOP_MULTIMON_OPERATION_EXPIRED,
}desktop_multimon_operation_status;

/* The session supplies the real window/seat bridge.  A NULL hook is a
 * deliberate no-op for model-only users; the same state machine is used. */
struct desktop_multimon_migration_ops{
	int(*freeze_input)(void*opaque,const desktop_multimon_window*window);
	int(*cancel_input)(void*opaque,const desktop_multimon_window*window);
	int(*move_window)(void*opaque,const desktop_multimon_window*window,
		uint32_t target_display,uint32_t target_workspace,
		const desktop_multimon_rect*rect);
	int(*create_destination)(void*opaque,const desktop_multimon_window*window,
		uint32_t target_display,uint32_t target_workspace,
		const desktop_multimon_rect*rect,uint32_t*replacement);
	int(*retire_window)(void*opaque,const desktop_multimon_window*window);
	int(*restore_focus)(void*opaque,uint32_t seat,uint32_t window_id);
	int(*route_input)(void*opaque,uint32_t seat,uint32_t window_id,
		uint64_t generation);
	int(*show_placeholder)(void*opaque,const desktop_multimon_window*window,
		bool visible);
	void*opaque;
};

struct desktop_multimon_display{
	uint32_t id;
	char key[DESKTOP_MULTIMON_DISPLAY_KEY_MAX];
	uint32_t transport_index;
	uint64_t generation;
	uint32_t workspace_count;
	uint32_t active_workspace;
	desktop_multimon_rect geometry;
	desktop_multimon_rect workarea;
	uint32_t logical_dpi;
	uint32_t physical_dpi;
	uint32_t ui_scale_milli;
	uint32_t font_scale_milli;
	bool present;
};

struct desktop_multimon_window{
	uint32_t id;
	uint32_t handle;
	uint32_t display;
	uint32_t workspace;
	uint32_t parked_display;
	uint32_t parked_workspace;
	uint64_t generation;
	uint64_t parked_generation;
	pid_t owner_tgid;
	uint64_t owner_bus;
	uint64_t capability;
	desktop_multimon_rect logical_rect;
	desktop_multimon_rect pixel_rect;
	uint32_t focused_seats;
	uint32_t input_seats;
	desktop_multimon_migration_state migration;
	int32_t migration_error;
	bool parked;
	bool input_frozen;
	bool placeholder;
};

struct desktop_multimon_move{
	uint64_t token;
	uint64_t revision;
	uint64_t owner_bus;
	uint64_t owner_capability;
	uint64_t expires_at;
	uint32_t window_id;
	uint32_t source_display;
	uint32_t source_workspace;
	uint32_t target_display;
	uint32_t target_workspace;
	pid_t owner_tgid;
	desktop_multimon_rect source_rect;
	desktop_multimon_rect target_rect;
	desktop_multimon_migration_state status;
	int32_t error;
	desktop_multimon_operation_status operation;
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
	uint64_t next_capability;
	const desktop_multimon_migration_ops*migration;
	void*migration_opaque;
};

extern void desktop_multimon_init(desktop_multimon*model);
extern int desktop_multimon_add_display(
	desktop_multimon*model,uint32_t id,uint32_t workspace_count,uint32_t generation
);
extern int desktop_multimon_add_output(
	desktop_multimon*model,const desktop_multimon_output*output
);
extern int desktop_multimon_remove_display(
	desktop_multimon*model,uint32_t id,uint32_t fallback_display
);
extern int desktop_multimon_remove_output(
	desktop_multimon*model,const char*key,const char*fallback_key
);
extern int desktop_multimon_sync(
	desktop_multimon*model,const uint32_t*ids,const bool*present,
	size_t count,uint32_t workspace_count
);
extern int desktop_multimon_sync_outputs(
	desktop_multimon*model,const desktop_multimon_output*outputs,size_t count
);
extern int desktop_multimon_display_id(
	const desktop_multimon*model,const char*key,uint32_t*id
);
extern int desktop_multimon_display_rect(
	const desktop_multimon*model,uint32_t display,desktop_multimon_rect*rect
);
extern int desktop_multimon_transform_rect(
	const desktop_multimon*model,uint32_t source,uint32_t target,
	const desktop_multimon_rect*rect,desktop_multimon_rect*result
);
extern int desktop_multimon_pixels_to_logical(
	const desktop_multimon*model,uint32_t display,int64_t x,int64_t y,
	int64_t*logical_x,int64_t*logical_y
);
extern int desktop_multimon_logical_to_pixels(
	const desktop_multimon*model,uint32_t display,int64_t x,int64_t y,
	int64_t*pixel_x,int64_t*pixel_y
);
extern void desktop_multimon_set_migration_ops(
	desktop_multimon*model,const desktop_multimon_migration_ops*ops,void*opaque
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
extern int desktop_multimon_register_window_connection(
	desktop_multimon*model,uint32_t id,uint32_t handle,uint32_t display,
	uint32_t workspace,pid_t owner_tgid,uint64_t owner_bus,
	uint64_t capability
);
extern int desktop_multimon_register_window_connection_rect(
	desktop_multimon*model,uint32_t id,uint32_t handle,uint32_t display,
	uint32_t workspace,pid_t owner_tgid,uint64_t owner_bus,
	uint64_t capability,const desktop_multimon_rect*pixel_rect,
	const desktop_multimon_rect*logical_rect
);
extern int desktop_multimon_set_window_rect(
	desktop_multimon*model,uint32_t id,const desktop_multimon_rect*pixel_rect
);
extern int desktop_multimon_window_capability(
	const desktop_multimon*model,uint32_t id,uint64_t owner_bus,
	uint64_t*capability
);
extern int desktop_multimon_unregister_window(desktop_multimon*model,uint32_t id);
extern int desktop_multimon_unregister_window_owned(
	desktop_multimon*model,uint32_t id,pid_t owner_tgid
);
extern int desktop_multimon_unregister_window_connection(
	desktop_multimon*model,uint32_t id,uint64_t owner_bus,uint64_t capability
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
extern int desktop_multimon_prepare_move_connection(
	desktop_multimon*model,uint32_t id,uint32_t target_display,
	uint32_t target_workspace,const desktop_multimon_rect*target_rect,
	uint64_t expected_revision,pid_t owner_tgid,uint64_t owner_bus,
	uint64_t capability,uint64_t now_ms,desktop_multimon_move*move
);
extern int desktop_multimon_commit_move(
	desktop_multimon*model,desktop_multimon_move*move
);
extern int desktop_multimon_commit_move_owned(
	desktop_multimon*model,desktop_multimon_move*move,pid_t owner_tgid
);
extern int desktop_multimon_commit_move_connection(
	desktop_multimon*model,desktop_multimon_move*move,uint64_t owner_bus,
	uint64_t capability
);
extern int desktop_multimon_abort_move(
	desktop_multimon*model,desktop_multimon_move*move
);
extern int desktop_multimon_abort_move_owned(
	desktop_multimon*model,desktop_multimon_move*move,pid_t owner_tgid
);
extern int desktop_multimon_abort_move_connection(
	desktop_multimon*model,desktop_multimon_move*move,uint64_t owner_bus,
	uint64_t capability
);
extern int desktop_multimon_get_move_connection(
	const desktop_multimon*model,uint64_t token,uint64_t owner_bus,
	uint64_t capability,desktop_multimon_move*move
);
extern size_t desktop_multimon_release_owner(
	desktop_multimon*model,uint64_t owner_bus
);
extern size_t desktop_multimon_release_dead_owners(desktop_multimon*model);
extern size_t desktop_multimon_expire_moves(
	desktop_multimon*model,uint64_t now_ms
);

#endif
