/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Qualcomm GLINK native protocol, derived from Linux qcom_glink_native.c.
 */

#ifndef _KERNEL_DRIVERS_REMOTEPROC_RPMSG_QCOM_GLINK_NATIVE_PROTOCOL_H
#define _KERNEL_DRIVERS_REMOTEPROC_RPMSG_QCOM_GLINK_NATIVE_PROTOCOL_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/wait-event.h>
#include<kernel/time/timer.h>
#include<kernel/remoteproc/rpmsg.h>
#include<kernel/soc/qcom/glink.h>
#include<platform.h>

#define GLINK_NAME_SIZE             32U
#define GLINK_VERSION_1             1U
#define GLINK_CID_MIN               1U
#define GLINK_CID_MAX               UINT16_MAX
#define GLINK_TX_WAIT_MS            10000U
#define GLINK_OPEN_TIMEOUT_MS       5000U
#define GLINK_MAX_MESSAGE_SIZE      (16U*1024U*1024U)
#define GLINK_MAX_CHUNK_SIZE        (8U*1024U)
#define GLINK_DEFAULT_INTENT_SIZE   1024U
#define GLINK_DEFAULT_INTENT_COUNT  5U

#define GLINK_CMD_VERSION           0U
#define GLINK_CMD_VERSION_ACK       1U
#define GLINK_CMD_OPEN              2U
#define GLINK_CMD_CLOSE             3U
#define GLINK_CMD_OPEN_ACK          4U
#define GLINK_CMD_INTENT            5U
#define GLINK_CMD_RX_DONE           6U
#define GLINK_CMD_RX_INTENT_REQ     7U
#define GLINK_CMD_RX_INTENT_REQ_ACK 8U
#define GLINK_CMD_TX_DATA           9U
#define GLINK_CMD_CLOSE_ACK         11U
#define GLINK_CMD_TX_DATA_CONT      12U
#define GLINK_CMD_READ_NOTIF        13U
#define GLINK_CMD_RX_DONE_W_REUSE   14U
#define GLINK_CMD_SIGNALS           15U
#define GLINK_CMD_INTERNAL_RX_DONE  0x100U

#define GLINK_NATIVE_DSR            BIT(31)
#define GLINK_NATIVE_CTS            BIT(30)

typedef struct glink_message{
	uint16_t command;
	uint16_t param1;
	uint32_t param2;
}cdecl_attr_packed glink_message;

typedef struct glink_data_header{
	glink_message message;
	uint32_t chunk_size;
	uint32_t left_size;
}cdecl_attr_packed glink_data_header;

typedef struct glink_intent glink_intent;
typedef struct glink_channel glink_channel;
typedef struct glink_deferred glink_deferred;

struct glink_intent{
	list node;
	list done_node;
	void*data;
	uint32_t id;
	size_t size;
	size_t offset;
	size_t remaining;
	bool reuse;
	bool in_use;
	bool queued_done;
};

struct glink_channel{
	list node;
	qcom_glink*glink;
	char name[GLINK_NAME_SIZE];
	unsigned lcid;
	unsigned rcid;
	uint32_t next_local_intent;
	list*local_intents;
	list*remote_intents;
	list*done_intents;
	glink_intent*buffer;
	spinlock receive_lock;
	wait_queue receive_drain;
	unsigned receive_users;
	spinlock intent_lock;
	mutex intent_request_lock;
	completion open_ack;
	completion open_request;
	completion intent_request_ack;
	completion intent_available;
	int intent_request_result;
	bool intent_request_pending;
	rpmsg_endpoint endpoint;
	rpmsg_device*rpdev;
	of_node channel_node;
	bool channel_node_valid;
	bool endpoint_active;
	bool endpoint_quiesced;
	bool remote_closing;
};

struct glink_deferred{
	list node;
	unsigned command;
	unsigned param1;
	uint32_t param2;
	glink_channel*channel;
	glink_intent*intent;
	size_t length;
	uint8_t data[];
};

struct qcom_glink{
	device*dev;
	of_node*node;
	char label[GLINK_NAME_SIZE];
	qcom_glink_pipe*rx_pipe;
	qcom_glink_pipe*tx_pipe;
	mutex tx_lock;
	wait_queue tx_wait;
	spinlock channel_lock;
	list*channels;
	unsigned next_lcid;
	spinlock deferred_lock;
	list_queue deferred;
	completion deferred_event;
	task*worker;
	unsigned long features;
	unsigned int remote_version;
	uint32_t remote_features;
	bool intentless;
	bool sent_read_notify;
	bool abort_tx;
	bool stopping;
};

static inline uint16_t glink_bswap16(uint16_t value){
#if __BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap16(value);
#else
	return value;
#endif
}

static inline uint32_t glink_bswap32(uint32_t value){
#if __BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
#else
	return value;
#endif
}

#define glink_cpu_to_le16(_value) glink_bswap16((uint16_t)(_value))
#define glink_le16_to_cpu(_value) glink_bswap16((uint16_t)(_value))
#define glink_cpu_to_le32(_value) glink_bswap32((uint32_t)(_value))
#define glink_le32_to_cpu(_value) glink_bswap32((uint32_t)(_value))

extern size_t glink_aligned(size_t value);
extern size_t glink_rx_avail(qcom_glink*glink);
extern void glink_rx_peek(qcom_glink*glink,void*data,unsigned offset,size_t count);
extern void glink_rx_advance(qcom_glink*glink,size_t count);
extern void glink_tx_kick(qcom_glink*glink);
extern int glink_tx(qcom_glink*glink,const void*header,size_t header_length,const void*data,size_t data_length,bool wait);
extern glink_channel*glink_find_channel_name_locked(qcom_glink*glink,const char*name);
extern glink_channel*glink_find_channel_lcid_locked(qcom_glink*glink,unsigned lcid);
extern glink_channel*glink_find_channel_rcid_locked(qcom_glink*glink,unsigned rcid);
extern glink_channel*glink_find_channel_name(qcom_glink*glink,const char*name);
extern glink_channel*glink_find_channel_lcid(qcom_glink*glink,unsigned lcid);
extern glink_channel*glink_find_channel_rcid(qcom_glink*glink,unsigned rcid);
extern glink_channel*glink_get_or_add_channel(qcom_glink*glink,const char*name);
extern glink_intent*glink_find_intent(list*intents,uint32_t id);
extern glink_intent*glink_alloc_local_intent(glink_channel*channel,size_t size,bool reuse);
extern int glink_advertise_intent(qcom_glink*glink,glink_channel*channel,glink_intent*intent);
extern int glink_send_simple(qcom_glink*glink,unsigned command,unsigned param1,uint32_t param2,bool wait);
extern int glink_send_version(qcom_glink*glink);
extern int glink_send_version_ack(qcom_glink*glink);
extern int glink_send_open_ack(qcom_glink*glink,glink_channel*channel);
extern int glink_send_close(qcom_glink*glink,glink_channel*channel);
extern int glink_send_close_ack(qcom_glink*glink,glink_channel*channel);
extern int glink_send_open(qcom_glink*glink,glink_channel*channel);
extern int glink_request_remote_intent(glink_channel *channel, size_t length);
extern int glink_send_data(glink_channel *channel, const void *data,
			    size_t length, bool wait);
extern int glink_handle_intent_request(qcom_glink *glink, unsigned int rcid,
					size_t size);
extern int glink_queue(
	qcom_glink*glink,unsigned command,unsigned param1,uint32_t param2,
	const void*data,size_t length,glink_channel*channel,glink_intent*intent
);
extern glink_deferred*glink_dequeue(qcom_glink*glink);
extern int glink_register_channel_device(glink_channel*channel);
extern int glink_unregister_channel_device(glink_channel*channel);
extern void glink_match_channel_node(glink_channel*channel);
extern void glink_free_intent(glink_intent*intent);
extern void glink_clear_intents(glink_channel*channel);
extern int glink_receive_version(qcom_glink*glink,unsigned version,uint32_t features);
extern int glink_worker(void*argument);
extern rpmsg_endpoint*glink_create_endpoint(
	rpmsg_device*rpdev,rpmsg_rx_callback callback,void*private,
	const rpmsg_channel_info*info
);
extern int glink_announce_create(rpmsg_device*rpdev);
extern int glink_announce_destroy(rpmsg_device*rpdev);

#endif
