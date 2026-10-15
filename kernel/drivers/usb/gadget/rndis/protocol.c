// SPDX-License-Identifier: GPL-2.0-or-later
/* RNDIS control semantics follow Linux gadget/function/rndis.c. */
#include <errno.h>
#include <string.h>
#include "rndis.h"

static const uint32_t supported_oids[] = {
	RNDIS_OID_GEN_SUPPORTED_LIST,
	RNDIS_OID_GEN_HARDWARE_STATUS,
	RNDIS_OID_GEN_MEDIA_SUPPORTED,
	RNDIS_OID_GEN_MEDIA_IN_USE,
	RNDIS_OID_GEN_MAXIMUM_FRAME_SIZE,
	RNDIS_OID_GEN_LINK_SPEED,
	RNDIS_OID_GEN_TRANSMIT_BLOCK_SIZE,
	RNDIS_OID_GEN_RECEIVE_BLOCK_SIZE,
	RNDIS_OID_GEN_VENDOR_ID,
	RNDIS_OID_GEN_VENDOR_DESCRIPTION,
	RNDIS_OID_GEN_VENDOR_DRIVER_VERSION,
	RNDIS_OID_GEN_CURRENT_PACKET_FILTER,
	RNDIS_OID_GEN_MAXIMUM_TOTAL_SIZE,
	RNDIS_OID_GEN_MEDIA_CONNECT_STATUS,
	RNDIS_OID_GEN_PHYSICAL_MEDIUM,
	RNDIS_OID_802_3_PERMANENT_ADDRESS,
	RNDIS_OID_802_3_CURRENT_ADDRESS,
	RNDIS_OID_802_3_MULTICAST_LIST,
	RNDIS_OID_802_3_MAC_OPTIONS,
	RNDIS_OID_802_3_MAXIMUM_LIST_SIZE,
};

static void put32(void *buffer, size_t offset, uint32_t value)
{
	value = usb_cpu_to_le32(value);
	memcpy((uint8_t *)buffer + offset, &value, sizeof(value));
}

void rndis_protocol_reset(struct rndis_protocol *protocol)
{
	protocol->head = 0;
	protocol->count = 0;
	protocol->filter = 0;
	protocol->host_max = 0;
	protocol->initialized = false;
}

static uint32_t rndis_query(struct rndis_protocol *p, uint32_t oid,
			    uint8_t *data, size_t *length)
{
	uint32_t value = 0;

	*length = 4;
	switch (oid) {
	case RNDIS_OID_GEN_SUPPORTED_LIST:
		*length = sizeof(supported_oids);
		for (unsigned int i = 0; i < ARRAY_SIZE(supported_oids); i++)
			put32(data, i * 4, supported_oids[i]);
		return RNDIS_STATUS_SUCCESS;
	case RNDIS_OID_GEN_HARDWARE_STATUS:
	case RNDIS_OID_GEN_MEDIA_SUPPORTED:
	case RNDIS_OID_GEN_MEDIA_IN_USE:
	case RNDIS_OID_GEN_PHYSICAL_MEDIUM:
	case RNDIS_OID_GEN_MEDIA_CONNECT_STATUS:
	case RNDIS_OID_802_3_MAC_OPTIONS:
		break;
	case RNDIS_OID_GEN_MAXIMUM_FRAME_SIZE:
		value = 1500;
		break;
	case RNDIS_OID_GEN_TRANSMIT_BLOCK_SIZE:
	case RNDIS_OID_GEN_RECEIVE_BLOCK_SIZE:
	case RNDIS_OID_GEN_MAXIMUM_TOTAL_SIZE:
		value = RNDIS_FRAME_SIZE;
		break;
	case RNDIS_OID_GEN_LINK_SPEED:
		value = p->speed / 100;
		break;
	case RNDIS_OID_GEN_VENDOR_ID:
		value = 0xffffff;
		break;
	case RNDIS_OID_GEN_VENDOR_DRIVER_VERSION:
		value = 1;
		break;
	case RNDIS_OID_GEN_VENDOR_DESCRIPTION:
		*length = sizeof("AuxiliaryOS");
		memcpy(data, "AuxiliaryOS", *length);
		return RNDIS_STATUS_SUCCESS;
	case RNDIS_OID_GEN_CURRENT_PACKET_FILTER:
		value = p->filter;
		break;
	case RNDIS_OID_802_3_PERMANENT_ADDRESS:
	case RNDIS_OID_802_3_CURRENT_ADDRESS:
		*length = sizeof(p->host_mac);
		memcpy(data, p->host_mac, *length);
		return RNDIS_STATUS_SUCCESS;
	case RNDIS_OID_802_3_MULTICAST_LIST:
		*length = 0;
		return RNDIS_STATUS_SUCCESS;
	case RNDIS_OID_802_3_MAXIMUM_LIST_SIZE:
		value = 1;
		break;
	default:
		*length = 0;
		return RNDIS_STATUS_NOT_SUPPORTED;
	}
	put32(data, 0, value);
	return RNDIS_STATUS_SUCCESS;
}

static uint32_t rndis_set(struct rndis_protocol *p, uint32_t oid,
			  const uint8_t *data, size_t length)
{
	uint32_t filter;

	switch (oid) {
	case RNDIS_OID_GEN_CURRENT_PACKET_FILTER:
		if (length != 4)
			return RNDIS_STATUS_INVALID_LENGTH;
		filter = usb_get_le32(data);
		if (filter & ~(RNDIS_DEFAULT_FILTER | RNDIS_PACKET_TYPE_MULTICAST))
			return RNDIS_STATUS_INVALID_DATA;
		p->filter = filter;
		return RNDIS_STATUS_SUCCESS;
	case RNDIS_OID_802_3_MULTICAST_LIST:
		return length % 6 || length > 6 ? RNDIS_STATUS_INVALID_LENGTH :
			RNDIS_STATUS_SUCCESS;
	default:
		return RNDIS_STATUS_NOT_SUPPORTED;
	}
}

int rndis_command(struct rndis_protocol *p, const void *buffer, size_t length)
{
	const uint8_t *data = buffer;
	struct rndis_response *response;
	uint32_t type, id = 0, status = RNDIS_STATUS_SUCCESS;
	uint32_t offset = 0, size = 0;
	size_t reply = 16, payload = 0;

	if (!p || !data || length < 8 || usb_get_le32(data + 4) != length)
		return EPROTO;
	type = usb_get_le32(data);
	switch (type) {
	case RNDIS_MSG_INIT:
		if (length < sizeof(rndis_init_message))
			return EPROTO;
		break;
	case RNDIS_MSG_QUERY:
	case RNDIS_MSG_SET:
		if (length < sizeof(rndis_query_message))
			return EPROTO;
		size = usb_get_le32(data + 16);
		offset = usb_get_le32(data + 20);
		if (size && (offset < 20 || offset > length - 8 ||
			     size > length - 8 - offset))
			return EPROTO;
		break;
	case RNDIS_MSG_HALT:
	case RNDIS_MSG_KEEPALIVE:
		if (length < 12)
			return EPROTO;
		break;
	case RNDIS_MSG_RESET:
		if (length < 8)
			return EPROTO;
		break;
	default:
		return ENOTSUP;
	}
	if (type == RNDIS_MSG_HALT) {
		rndis_protocol_reset(p);
		return 0;
	}
	/* Reserve a response before changing protocol state. */
	if (p->count == RNDIS_RESPONSE_DEPTH)
		return ENOSPC;
	response = &p->responses[(p->head + p->count) % RNDIS_RESPONSE_DEPTH];
	memzero(response, sizeof(*response));
	if (type != RNDIS_MSG_RESET)
		id = usb_get_le32(data + 8);
	put32(response->data, 0, type | RNDIS_MSG_COMPLETION);
	put32(response->data, 8, id);
	if (type != RNDIS_MSG_INIT && !p->initialized)
		status = RNDIS_STATUS_ADAPTER_NOT_READY;
	switch (type) {
	case RNDIS_MSG_INIT:
		reply = sizeof(rndis_init_complete);
		if (usb_get_le32(data + 12) != RNDIS_MAJOR_VERSION)
			status = RNDIS_STATUS_BAD_VERSION;
		else if (usb_get_le32(data + 20) < sizeof(rndis_data_header) + RNDIS_FRAME_SIZE)
			status = RNDIS_STATUS_INVALID_DATA;
		else {
			p->initialized = true;
			p->filter = 0;
			p->host_max = usb_get_le32(data + 20);
		}
		put32(response->data, 16, RNDIS_MAJOR_VERSION);
		put32(response->data, 20, RNDIS_MINOR_VERSION);
		put32(response->data, 24, 1);
		put32(response->data, 32, 1);
		put32(response->data, 36, RNDIS_BUFFER_SIZE);
		break;
	case RNDIS_MSG_QUERY:
		reply = sizeof(rndis_query_complete);
		if (status == RNDIS_STATUS_SUCCESS)
			status = rndis_query(p, usb_get_le32(data + 12),
					     response->data + reply, &payload);
		put32(response->data, 16, payload);
		put32(response->data, 20, payload ? reply - 8 : 0);
		reply += payload;
		break;
	case RNDIS_MSG_SET:
		if (status == RNDIS_STATUS_SUCCESS)
			status = rndis_set(p, usb_get_le32(data + 12),
					   data + 8 + (size ? offset : 0), size);
		break;
	case RNDIS_MSG_RESET:
		p->filter = 0;
		put32(response->data, 8, status);
		put32(response->data, 12, 1);
		break;
	default:
		break;
	}
	if (type != RNDIS_MSG_RESET)
		put32(response->data, 12, status);
	put32(response->data, 4, reply);
	response->length = reply;
	p->count++;
	return 0;
}

int rndis_response_get(struct rndis_protocol *p, void *data,
		       size_t capacity, size_t *length)
{
	struct rndis_response *response;

	if (!p || !data || !length)
		return EINVAL;
	if (!p->count) {
		if (!capacity)
			return ENOSPC;
		*(uint8_t *)data = 0;
		*length = 1;
		return 0;
	}
	response = &p->responses[p->head];
	if (response->length > capacity)
		return ENOSPC;
	memcpy(data, response->data, response->length);
	*length = response->length;
	p->head = (p->head + 1) % RNDIS_RESPONSE_DEPTH;
	p->count--;
	return 0;
}
