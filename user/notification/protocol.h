/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_NOTIFICATION_PROTOCOL_H
#define AUXILIARYOS_USER_NOTIFICATION_PROTOCOL_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

#define NOTIFICATION_PROTOCOL_MAGIC UINT32_C(0x4e544659)
#define NOTIFICATION_PROTOCOL_VERSION 3U
#define NOTIFICATION_PROTOCOL_SUBMIT 1U
#define NOTIFICATION_PROTOCOL_REPLY 2U
#define NOTIFICATION_PROTOCOL_LIST 3U
#define NOTIFICATION_PROTOCOL_DISMISS 4U
#define NOTIFICATION_PROTOCOL_SNAPSHOT 5U
#define NOTIFICATION_PROTOCOL_CLOSE 6U
#define NOTIFICATION_PROTOCOL_ACTIVATE 7U

#define NOTIFICATION_SOCKET_DEFAULT "/tmp/notificationd.sock"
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
#define NOTIFICATION_FLAGS_STORED NOTIFICATION_FLAG_TRANSIENT
#define NOTIFICATION_FLAGS_VALID (NOTIFICATION_FLAG_TRANSIENT|NOTIFICATION_FLAG_WAIT)
#define NOTIFICATION_ACTION_NONE UINT32_MAX

typedef enum notification_urgency notification_urgency;
typedef enum notification_close_reason notification_close_reason;
typedef struct notification_action notification_action;
typedef struct notification_message notification_message;
typedef struct notification_wire_action notification_wire_action;
typedef struct notification_wire_header notification_wire_header;
typedef struct notification_wire_reply notification_wire_reply;
typedef struct notification_wire_close notification_wire_close;
typedef struct notification_summary notification_summary;
typedef struct notification_wire_snapshot_header notification_wire_snapshot_header;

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

struct notification_wire_action{
	uint16_t name_length;
	uint16_t label_length;
};

struct notification_wire_header{
	uint32_t magic;
	uint16_t version;
	uint16_t type;
	uint32_t size;
	uint32_t flags;
	uint32_t urgency;
	int32_t timeout_ms;
	uint32_t output;
	uint32_t replace_id;
	uint16_t title_length;
	uint16_t body_length;
	uint16_t app_length;
	uint16_t icon_length;
	uint16_t app_icon_length;
	uint16_t category_length;
	uint16_t hint_length;
	uint16_t action_count;
	uint32_t action_length;
	uint32_t reserved[3];
};

struct notification_wire_reply{
	uint32_t magic;
	uint16_t version;
	uint16_t type;
	uint32_t size;
	int32_t status;
	uint32_t id;
	uint32_t reserved[3];
};

struct notification_wire_close{
	uint32_t magic;
	uint16_t version;
	uint16_t type;
	uint32_t size;
	uint32_t id;
	uint32_t reason;
	uint32_t action_index;
	uint32_t reserved[2];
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
	uint8_t reserved[7];
};

struct notification_wire_snapshot_header{
	uint32_t magic;
	uint16_t version;
	uint16_t type;
	uint32_t size;
	uint32_t output;
	uint32_t count;
	uint32_t reserved[3];
};

#define NOTIFICATION_FRAME_MAX \
	(sizeof(notification_wire_header)+NOTIFICATION_TITLE_MAX+NOTIFICATION_BODY_MAX+\
	 NOTIFICATION_APP_MAX+NOTIFICATION_ICON_MAX*2U+NOTIFICATION_CATEGORY_MAX+NOTIFICATION_HINT_MAX+\
	 NOTIFICATION_ACTION_MAX*(sizeof(notification_wire_action)+\
	 NOTIFICATION_ACTION_NAME_MAX+NOTIFICATION_ACTION_LABEL_MAX))
#define NOTIFICATION_RESPONSE_MAX \
	(sizeof(notification_wire_snapshot_header)+NOTIFICATION_SNAPSHOT_MAX*sizeof(notification_summary))

_Static_assert(sizeof(notification_wire_header)==64,"notification header ABI size mismatch");
_Static_assert(sizeof(notification_wire_reply)==32,"notification reply ABI size mismatch");
_Static_assert(sizeof(notification_wire_close)==32,"notification close ABI size mismatch");
_Static_assert(sizeof(notification_summary)==1328,"notification summary ABI size mismatch");
_Static_assert(sizeof(notification_wire_snapshot_header)==32,"notification snapshot header ABI size mismatch");

extern void notification_message_init(notification_message*message);
extern int notification_message_validate(const notification_message*message);
extern uint32_t notification_default_action(
	const notification_action*actions,uint32_t count
);
extern int notification_protocol_frame_length(
	const void*frame,size_t available,size_t*length
);
extern int notification_protocol_encode(
	const notification_message*message,void*frame,size_t capacity,size_t*length
);
extern int notification_protocol_decode(
	const void*frame,size_t length,notification_message*message
);
extern int notification_protocol_request_encode(
	uint16_t type,uint32_t output,uint32_t id,notification_wire_header*request
);
extern int notification_protocol_request_decode(
	const void*frame,size_t length,uint16_t*type,uint32_t*output,
	uint32_t*id,uint32_t*action_index
);
extern int notification_protocol_activate_encode(
	uint32_t output,uint32_t id,uint32_t action_index,
	notification_wire_header*request
);
extern int notification_protocol_snapshot_encode(
	uint32_t output,const notification_summary*items,size_t count,
	void*frame,size_t capacity,size_t*length
);
extern int notification_protocol_snapshot_decode(
	const void*frame,size_t length,uint32_t*output,
	notification_summary*items,size_t capacity,size_t*count
);
extern int notification_protocol_reply_encode(
	int status,uint32_t id,notification_wire_reply*reply
);
extern int notification_protocol_reply_decode(
	const notification_wire_reply*reply,int*status,uint32_t*id
);
extern int notification_protocol_close_encode(
	uint32_t id,notification_close_reason reason,uint32_t action_index,
	notification_wire_close*event
);
extern int notification_protocol_close_decode(
	const notification_wire_close*event,uint32_t*id,
	notification_close_reason*reason,uint32_t*action_index
);
extern int notification_client_list(
	const char*path,uint32_t output,notification_summary*items,
	size_t capacity,size_t*count
);
extern int notification_client_dismiss(
	const char*path,uint32_t output,uint32_t id
);
extern int notification_client_activate(
	const char*path,uint32_t output,uint32_t id,uint32_t action_index
);

#endif
