/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_DRIVERS_USB_GADGET_ADB_H
#define _KERNEL_DRIVERS_USB_GADGET_ADB_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/spinlock.h>
#include<kernel/usb/usb-composite.h>

#define ADB_MAX_PAYLOAD 4096U
#define ADB_TX_QUEUE_DEPTH 16U
#define ADB_MAX_SESSIONS 4U
#define ADB_COMMAND_BUFFER_SIZE 512U

#define ADB_COMMAND_SYNC 0x434e5953U
#define ADB_COMMAND_CNXN 0x4e584e43U
#define ADB_COMMAND_OPEN 0x4e45504fU
#define ADB_COMMAND_OKAY 0x59414b4fU
#define ADB_COMMAND_CLSE 0x45534c43U
#define ADB_COMMAND_WRTE 0x45545257U
#define ADB_COMMAND_AUTH 0x48545541U

#define ADB_PROTOCOL_VERSION 0x01000001U

typedef struct adb_message{
	uint32_t command;
	uint32_t arg0;
	uint32_t arg1;
	uint32_t data_length;
	uint32_t data_checksum;
	uint32_t magic;
}cdecl_attr_packed adb_message;

typedef struct adb_tx_frame{
	adb_message message;
	size_t payload_length;
	uint8_t payload[ADB_MAX_PAYLOAD];
}adb_tx_frame;

typedef struct adb_session{
	uint32_t local_id;
	uint32_t remote_id;
	bool active;
	bool interactive;
	bool waiting_ack;
	bool close_after_ack;
}adb_session;

typedef enum adb_tx_stage{
	ADB_TX_HEADER,
	ADB_TX_PAYLOAD,
}adb_tx_stage;

typedef struct adb_state{
	usb_function*function;
	usb_request*out_request;
	usb_request*in_request;
	usb_endpoint_descriptor out_descriptor;
	usb_endpoint_descriptor in_descriptor;
	spinlock tx_lock;
	adb_tx_frame tx_frames[ADB_TX_QUEUE_DEPTH];
	adb_session sessions[ADB_MAX_SESSIONS];
	adb_message rx_message;
	uint8_t rx_buffer[sizeof(adb_message)+ADB_MAX_PAYLOAD];
	uint8_t command_output[ADB_MAX_PAYLOAD];
	char command_buffer[ADB_COMMAND_BUFFER_SIZE];
	unsigned tx_head;
	unsigned tx_count;
	size_t rx_received;
	size_t rx_expected;
	uint32_t next_local_id;
	adb_tx_stage tx_stage;
	bool tx_active;
	bool configured;
}adb_state;

static_assert(sizeof(adb_message)==24,"ADB message size mismatch");

extern int adb_describe(
	usb_function*function,usb_speed speed,bool other_speed,
	void*buffer,size_t capacity,size_t*length
);
extern int adb_queue_message(
	adb_state*state,uint32_t command,uint32_t arg0,uint32_t arg1,
	const void*payload,size_t payload_length
);
extern int adb_protocol_receive(
	adb_state*state,const adb_message*message,
	const void*payload,size_t payload_length
);
extern void adb_protocol_reset(adb_state*state);

#endif
