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
 *                              appIcon, urgency, output, actions}, ...],
 *                              newest first, transient ones left out
 *   Dismiss {output, id}       closes one shown on output
 *   Activate {output, id, action}
 *                              picks one of its actions, which closes it
 *   Changed                    a channel: {} whenever what List says changes
 *   Closed                     a channel, to the submitter that waits only:
 *                              {id, reason: "closed" or "action", action}
 *
 * Every answer's status is 0 or a negative errno. Leaving out output means
 * the service's own display; leaving out anything else, its default.
 * With portal=true, activating an action asks for confirmation first.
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

#define NOTIFICATION_FLAG_TRANSIENT UINT32_C(0x00000001)
#define NOTIFICATION_FLAG_WAIT UINT32_C(0x00000002)
#define NOTIFICATION_FLAG_PORTAL UINT32_C(0x00000004)
#define NOTIFICATION_FLAGS_STORED (NOTIFICATION_FLAG_TRANSIENT|NOTIFICATION_FLAG_PORTAL)
#define NOTIFICATION_FLAGS_VALID (NOTIFICATION_FLAGS_STORED|NOTIFICATION_FLAG_WAIT)
#define NOTIFICATION_ACTION_NONE UINT32_MAX

typedef enum notification_urgency notification_urgency;
typedef enum notification_close_reason notification_close_reason;
typedef struct notification_action notification_action;
typedef struct notification_message notification_message;
typedef struct notification_summary notification_summary;

enum notification_urgency{
	NOTIFICATION_URGENCY_LOW,
	NOTIFICATION_URGENCY_NORMAL,
	NOTIFICATION_URGENCY_CRITICAL,
};

enum notification_close_reason{
	NOTIFICATION_CLOSE_CLOSED,
	NOTIFICATION_CLOSE_ACTION,
};

struct notification_action{
	char name[NOTIFICATION_ACTION_NAME_MAX+1];
	char label[NOTIFICATION_ACTION_LABEL_MAX+1];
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
	uint32_t output;
	uint32_t action_count;
	char title[NOTIFICATION_TITLE_MAX+1];
	char body[NOTIFICATION_BODY_MAX+1];
	char app[NOTIFICATION_APP_MAX+1];
	char icon[NOTIFICATION_ICON_MAX+1];
	char app_icon[NOTIFICATION_ICON_MAX+1];
	notification_action actions[NOTIFICATION_ACTION_MAX];
};

extern void notification_message_init(notification_message*message);
extern int notification_message_validate(const notification_message*message);
extern uint32_t notification_default_action(
	const notification_action*actions,uint32_t count
);

/* What Submit takes and List answers, as values: a writer's error is sticky, a read is 0 or -1 and errno. */
extern void notification_message_write(ipcbus_writer*writer,const notification_message*message);
extern int notification_message_read(ipcbus_view value,notification_message*message);
extern void notification_summary_write(ipcbus_writer*writer,const notification_summary*summary);
extern int notification_summary_read(ipcbus_view value,notification_summary*summary);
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
/*
 * Hears Changed, and the service coming and going, which changes the list
 * as much: the subscription's handle, or -1 and errno.
 */
extern int notification_client_watch(
	int bus,const char*path,ipcbus_event_cb callback,void*userdata
);

#endif
