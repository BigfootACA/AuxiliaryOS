/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _KERNEL_GADGET_RNDIS_H
#define _KERNEL_GADGET_RNDIS_H

#include <kernel/usb/rndis.h>
#include <kernel/usb/usb-composite.h>
#include <kernel/net/netdevice.h>

#define RNDIS_RESPONSE_SIZE 256U
#define RNDIS_RESPONSE_DEPTH 8U
#define RNDIS_FRAME_SIZE 1514U
#define RNDIS_BUFFER_SIZE 16384U
#define RNDIS_TX_DEPTH 16U

struct rndis_response {
	size_t length;
	uint8_t data[RNDIS_RESPONSE_SIZE];
};

struct rndis_protocol {
	struct rndis_response responses[RNDIS_RESPONSE_DEPTH];
	unsigned int head;
	unsigned int count;
	uint32_t filter;
	uint32_t host_max;
	uint32_t speed;
	uint8_t host_mac[6];
	bool initialized;
};

struct rndis_state;
struct rndis_tx_slot {
	struct rndis_state *state;
	usb_request *request;
	uint8_t *buffer;
	bool busy;
};

struct rndis_state {
	usb_function *function;
	net_device *netdev;
	spinlock lock;
	mutex io_lock;
	struct rndis_protocol protocol;
	usb_request *notify_request;
	usb_request *out_request;
	struct rndis_tx_slot tx[RNDIS_TX_DEPTH];
	unsigned int tx_count;
	usb_endpoint_descriptor notify_desc;
	usb_endpoint_descriptor out_desc;
	usb_endpoint_descriptor in_desc;
	uint8_t *io_buffer;
	uint8_t *notification;
	uint8_t *command;
	uint8_t *response;
	uint8_t *out_buffer;
	unsigned int notifications;
	bool notify_busy;
	bool configured;
};

int rndis_command(struct rndis_protocol *protocol, const void *data,
		  size_t length);
int rndis_response_get(struct rndis_protocol *protocol, void *data,
		       size_t capacity, size_t *length);
void rndis_protocol_reset(struct rndis_protocol *protocol);
int rndis_packet_wrap(void *buffer, size_t capacity, const void *frame,
		      size_t length, size_t *used);
int rndis_packet_next(const void *buffer, size_t length, size_t *consumed,
		      const void **frame, size_t *frame_length);
int rndis_describe(usb_function *function, usb_speed speed, bool other_speed,
		   void *buffer, size_t capacity, size_t *length);
#endif
