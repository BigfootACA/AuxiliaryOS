/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_DESKTOP_SHELL_NOTIFICATION_STORE_H
#define AUXILIARYOS_USER_DESKTOP_SHELL_NOTIFICATION_STORE_H

#include"../notification/protocol.h"
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define DESKTOP_SHELL_NOTIFICATION_CAPACITY NOTIFICATION_SNAPSHOT_MAX

typedef struct desktop_shell_notification desktop_shell_notification;
typedef struct desktop_shell_notification_store desktop_shell_notification_store;

struct desktop_shell_notification{
	uint64_t created_ms;
	uint32_t id;
	uint32_t flags;
	uint32_t urgency;
	uint32_t importance;
	uint32_t action_count;
	bool heads_up;
	char title[NOTIFICATION_TITLE_MAX+1];
	char body[NOTIFICATION_BODY_MAX+1];
	char app[NOTIFICATION_APP_MAX+1];
	char icon[NOTIFICATION_ICON_MAX+1];
	char app_icon[NOTIFICATION_ICON_MAX+1];
	notification_action actions[NOTIFICATION_ACTION_MAX];
};

struct desktop_shell_notification_store{
	desktop_shell_notification items[DESKTOP_SHELL_NOTIFICATION_CAPACITY];
	desktop_shell_notification scratch[DESKTOP_SHELL_NOTIFICATION_CAPACITY];
	size_t count;
};

extern void desktop_shell_notification_store_init(
	desktop_shell_notification_store*store
);
extern int desktop_shell_notification_store_merge(
	desktop_shell_notification_store*store,
	const notification_summary*items,size_t count,bool*changed
);
extern int desktop_shell_notification_store_dismiss(
	desktop_shell_notification_store*store,uint32_t id
);
extern void desktop_shell_notification_store_clear(
	desktop_shell_notification_store*store
);

#endif
