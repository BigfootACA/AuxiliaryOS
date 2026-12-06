/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_NOTIFICATION_PROTOCOL_H
#define AUXILIARYOS_USER_NOTIFICATION_PROTOCOL_H

/*
 * The notification service, on IPCBUS at NOTIFICATION_BUS_PATH
 *
 *   Submit {title, body, app, icon, appIcon, category, hint, urgency,
 *          timeout, transient, replaceId, output, wait, portal,
 *          actions: [{name, label}, ...]}
 *                              {id}; with wait the caller hears Closed
 *   List {output}              [{id, created, title, body, app, icon,
 *                              appIcon, urgency, importance, headsUp,
 *                              output, actions}, ...],
 *                              newest first, transient ones left out
 *   Dismiss {output, id}       closes one shown on output
 *   Activate {output, id, action}
 *                              picks one of its actions, which closes it
 *   Policy (property)          {dnd, dndAllowCritical, channels:
 *                              [{app, category, importance, bypassDnd}]},
 *                              read only and changed as the policy changes
 *   SetDnd {enabled, allowCritical}
 *                              changes global do-not-disturb policy
 *   SetChannel {app, category, importance, bypassDnd}
 *                              changes one channel's policy
 *   RemoveChannel {app, category}
 *                              removes an app-owned channel policy
 *   Changed                    a channel: {} whenever what List says changes
 *   Closed                     a channel, to the submitter that waits only:
 *                              {id, reason: "closed" or "action", action}
 *
 * Every answer's status is 0 or a negative errno. Leaving out output means
 * the service's own display; leaving out anything else, its default.
 * With portal=true, activating an action asks for confirmation first.
 * A low-urgency notification stays in List without a card. A channel starts
 * no higher than the app asks; the user raises it, and a high one makes a
 * heads-up card. DND suppresses popup cards but keeps them in List, except
 * that a channel with bypassDnd may present, or critical urgency from the
 * system. Other callers asking for critical are served as normal.
 * List answers only the caller's own notifications unless it is the system.
 */

#include<ipcbus.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define NOTIFICATION_BUS_PATH "/desktop/notifications"
#define NOTIFICATION_TITLE_MAX 128U
#define NOTIFICATION_BODY_MAX 512U
#define NOTIFICATION_APP_MAX 64U
#define NOTIFICATION_ICON_MAX 96U
#define NOTIFICATION_CATEGORY_MAX 64U
#define NOTIFICATION_HINT_MAX 96U
#define NOTIFICATION_ACTION_MAX 4U
#define NOTIFICATION_ACTION_NAME_MAX 32U
#define NOTIFICATION_ACTION_LABEL_MAX 64U
#define NOTIFICATION_ACTION_DEFAULT "default"
#define NOTIFICATION_OUTPUT_DEFAULT UINT32_MAX
#define NOTIFICATION_TIMEOUT_DEFAULT (-1)
#define NOTIFICATION_TIMEOUT_MAX 86400000
#define NOTIFICATION_SNAPSHOT_MAX 16U
#define NOTIFICATION_CHANNEL_MAX 32U
#define NOTIFICATION_CHANNEL_PER_APP_MAX 8U
/* Present when policy entries carry their persisted privileged ownership. */
#define NOTIFICATION_CHANNEL_HAS_PRIVILEGED 1
#define NOTIFICATION_HEADS_UP_RATE_INTERVAL_MS 1000U

#define NOTIFICATION_FLAG_TRANSIENT UINT32_C(0x00000001)
#define NOTIFICATION_FLAG_WAIT UINT32_C(0x00000002)
#define NOTIFICATION_FLAG_PORTAL UINT32_C(0x00000004)
#define NOTIFICATION_FLAGS_STORED (NOTIFICATION_FLAG_TRANSIENT|NOTIFICATION_FLAG_PORTAL)
#define NOTIFICATION_FLAGS_VALID (NOTIFICATION_FLAGS_STORED|NOTIFICATION_FLAG_WAIT)
#define NOTIFICATION_ACTION_NONE UINT32_MAX

typedef enum notification_urgency notification_urgency;
typedef enum notification_importance notification_importance;
typedef enum notification_close_reason notification_close_reason;
typedef struct notification_action notification_action;
typedef struct notification_channel notification_channel;
typedef struct notification_policy notification_policy;
typedef struct notification_message notification_message;
typedef struct notification_summary notification_summary;

enum notification_urgency{
	NOTIFICATION_URGENCY_LOW,
	NOTIFICATION_URGENCY_NORMAL,
	NOTIFICATION_URGENCY_CRITICAL,
};

enum notification_importance{
	NOTIFICATION_IMPORTANCE_LOW,
	NOTIFICATION_IMPORTANCE_NORMAL,
	NOTIFICATION_IMPORTANCE_HIGH,
};

enum notification_close_reason{
	NOTIFICATION_CLOSE_CLOSED,
	NOTIFICATION_CLOSE_ACTION,
};

struct notification_action{
	char name[NOTIFICATION_ACTION_NAME_MAX+1];
	char label[NOTIFICATION_ACTION_LABEL_MAX+1];
};

struct notification_channel{
	char app[NOTIFICATION_APP_MAX+1];
	char category[NOTIFICATION_CATEGORY_MAX+1];
	notification_importance importance;
	bool bypass_dnd;
	/* Persisted policy written by root/settings; app declarations are false. */
	bool privileged;
};

struct notification_policy{
	notification_channel channels[NOTIFICATION_CHANNEL_MAX];
	size_t count;
	bool dnd;
	bool dnd_allow_critical;
};

struct notification_message{
	uint32_t flags;
	notification_urgency urgency;
	int32_t timeout_ms;
	uint32_t output;
	uint32_t replace_id;
	uint32_t action_count;
	char title[NOTIFICATION_TITLE_MAX+1];
	char body[NOTIFICATION_BODY_MAX+1];
	char app[NOTIFICATION_APP_MAX+1];
	char icon[NOTIFICATION_ICON_MAX+1];
	char app_icon[NOTIFICATION_ICON_MAX+1];
	char category[NOTIFICATION_CATEGORY_MAX+1];
	char hint[NOTIFICATION_HINT_MAX+1];
	notification_action actions[NOTIFICATION_ACTION_MAX];
};

struct notification_summary{
	uint64_t created_ms;
	uint32_t id;
	uint32_t flags;
	uint32_t urgency;
	uint32_t importance;
	uint32_t output;
	uint32_t action_count;
	bool heads_up;
	char title[NOTIFICATION_TITLE_MAX+1];
	char body[NOTIFICATION_BODY_MAX+1];
	char app[NOTIFICATION_APP_MAX+1];
	char icon[NOTIFICATION_ICON_MAX+1];
	char app_icon[NOTIFICATION_ICON_MAX+1];
	notification_action actions[NOTIFICATION_ACTION_MAX];
};

extern void notification_message_init(notification_message*message);
extern int notification_message_validate(const notification_message*message);
extern void notification_channel_init(notification_channel*channel);
extern void notification_policy_init(notification_policy*policy);
extern int notification_policy_set_channel(
	notification_policy*policy,const notification_channel*channel
);
extern int notification_policy_remove_channel(
	notification_policy*policy,const char*app,const char*category
);
extern const notification_channel*notification_policy_find_channel(
	const notification_policy*policy,const char*app,const char*category
);
extern uint32_t notification_default_action(
	const notification_action*actions,uint32_t count
);

/* What Submit takes and List answers, as values: a writer's error is sticky, a read is 0 or -1 and errno. */
extern void notification_message_write(ipcbus_writer*writer,const notification_message*message);
extern int notification_message_read(ipcbus_view value,notification_message*message);
extern void notification_summary_write(ipcbus_writer*writer,const notification_summary*summary);
extern int notification_summary_read(ipcbus_view value,notification_summary*summary);
extern void notification_channel_write(ipcbus_writer*writer,const notification_channel*channel);
extern int notification_channel_read(ipcbus_view value,notification_channel*channel);
extern void notification_policy_write(ipcbus_writer*writer,const notification_policy*policy);
extern int notification_policy_read(ipcbus_view value,notification_policy*policy);
/* The output a request names, NOTIFICATION_OUTPUT_DEFAULT when it names none: -1 and errno for a bad one. */
extern int notification_output_read(ipcbus_view request,uint32_t*output);

/*
 * The service's methods, called on bus at path (NOTIFICATION_BUS_PATH but
 * for tests): 0, else -1 and errno, ENOENT when nobody serves them.
 */
extern int notification_client_submit(
	int bus,const char*path,const notification_message*message,uint32_t*id
);
/*
 * Submits, then waits until the notification closes: action_index is the
 * action picked, NOTIFICATION_ACTION_NONE for one closed otherwise. EPIPE
 * when the service goes away first.
 */
extern int notification_client_submit_wait(
	int bus,const char*path,const notification_message*message,
	uint32_t*id,uint32_t*action_index
);
extern int notification_client_list(
	int bus,const char*path,uint32_t output,notification_summary*items,
	size_t capacity,size_t*count
);
extern int notification_client_dismiss(
	int bus,const char*path,uint32_t output,uint32_t id
);
extern int notification_client_activate(
	int bus,const char*path,uint32_t output,uint32_t id,uint32_t action_index
);
extern int notification_client_read_policy(
	int bus,const char*path,notification_policy*policy
);
/* Hears Policy change events and the service coming and going. */
extern int notification_client_watch_policy(
	int bus,const char*path,ipcbus_event_cb callback,void*userdata
);
/* The policy is persisted by the service before it becomes live. */
extern int notification_client_set_dnd(
	int bus,const char*path,bool enabled,bool allow_critical
);
extern int notification_client_set_channel(
	int bus,const char*path,const notification_channel*channel
);
extern int notification_client_remove_channel(
	int bus,const char*path,const char*app,const char*category
);
/*
 * Hears Changed, and the service coming and going, which changes the list
 * as much: the subscription's handle, or -1 and errno.
 */
extern int notification_client_watch(
	int bus,const char*path,ipcbus_event_cb callback,void*userdata
);

#endif
