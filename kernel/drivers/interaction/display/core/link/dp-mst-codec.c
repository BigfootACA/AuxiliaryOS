// SPDX-License-Identifier: LGPL-3.0-or-later
/* DP 1.2 sideband framing follows Linux drm_dp_mst_topology.c. */
#include <kernel/interaction/display/display-dp-mst.h>
#include <errno.h>
#include <string.h>

static uint8_t mst_crc(const uint8_t *data, size_t bits, unsigned int width,
		       unsigned int polynomial)
{
	unsigned int remainder = 0;
	size_t bit;

	for (bit = 0; bit < bits + width; bit++) {
		remainder <<= 1;
		if (bit < bits)
			remainder |= (data[bit / 8] >> (7 - bit % 8)) & 1;
		if (remainder & (1U << width))
			remainder ^= polynomial;
	}
	return remainder;
}

int display_dp_mst_encode_chunk(const struct display_dp_mst_header *header,
				const uint8_t *body, size_t length,
				uint8_t *wire, size_t capacity, size_t *used)
{
	size_t size;

	if (!header || !body || !length || !wire || !used ||
	    !header->route.lct || header->route.lct > 15 ||
	    header->lcr > 15 || header->sequence > 1)
		return EINVAL;
	size = 3 + header->route.lct / 2;
	if (length > DISPLAY_DP_MST_CHUNK_SIZE - size - 1 ||
	    capacity < size + length + 1)
		return EMSGSIZE;
	wire[0] = header->route.lct << 4 | header->lcr;
	memcpy(wire + 1, header->route.rad, header->route.lct / 2);
	wire[size - 2] = (header->broadcast ? 0x80 : 0) |
			 (header->path ? 0x40 : 0) | (length + 1);
	wire[size - 1] = (header->first ? 0x80 : 0) |
			 (header->last ? 0x40 : 0) | header->sequence << 4;
	wire[size - 1] |= mst_crc(wire, size * 8 - 4, 4, 0x13);
	memcpy(wire + size, body, length);
	wire[size + length] = mst_crc(body, length * 8, 8, 0x1d5);
	*used = size + length + 1;
	return 0;
}

int display_dp_mst_decode_chunk(const uint8_t *wire, size_t length,
				struct display_dp_mst_header *header,
				size_t *header_size)
{
	struct display_dp_mst_header next = { 0 };
	size_t size;

	if (!wire || !header || !header_size || length < 3)
		return EINVAL;
	next.route.lct = wire[0] >> 4;
	if (!next.route.lct)
		return EPROTO;
	size = 3 + next.route.lct / 2;
	if (size > length)
		return EMSGSIZE;
	if (mst_crc(wire, size * 8 - 4, 4, 0x13) !=
	    (wire[size - 1] & 0xf))
		return EBADMSG;
	next.lcr = wire[0] & 0xf;
	memcpy(next.route.rad, wire + 1, next.route.lct / 2);
	next.length = wire[size - 2] & 0x3f;
	if (next.length < 2 || size + next.length > DISPLAY_DP_MST_CHUNK_SIZE)
		return EPROTO;
	next.broadcast = !!(wire[size - 2] & 0x80);
	next.path = !!(wire[size - 2] & 0x40);
	next.first = !!(wire[size - 1] & 0x80);
	next.last = !!(wire[size - 1] & 0x40);
	next.sequence = (wire[size - 1] >> 4) & 1;
	*header = next;
	*header_size = size;
	return 0;
}

int display_dp_mst_append_chunk(struct display_dp_mst_message *message,
				const uint8_t *wire, size_t length)
{
	struct display_dp_mst_header header;
	size_t size, payload;
	int error;

	if (!message || message->complete)
		return EINVAL;
	error = display_dp_mst_decode_chunk(wire, length, &header, &size);
	if (error)
		return error;
	if (length != size + header.length)
		return EMSGSIZE;
	payload = header.length - 1;
	if (mst_crc(wire + size, payload * 8, 8, 0x1d5) !=
	    wire[size + payload])
		return EBADMSG;
	if (header.first == message->started)
		return EPROTO;
	if (message->started &&
	    (header.sequence != message->header.sequence ||
	     header.route.lct != message->header.route.lct ||
	     memcmp(header.route.rad, message->header.route.rad,
		    header.route.lct / 2)))
		return EPROTO;
	if (payload > sizeof(message->data) - message->length)
		return EMSGSIZE;
	if (header.first)
		message->header = header;
	memcpy(message->data + message->length, wire + size, payload);
	message->length += payload;
	message->started = true;
	message->complete = header.last;
	return 0;
}

int display_dp_mst_parse_branch(const uint8_t *reply, size_t length,
				struct display_dp_mst_branch *branch)
{
	struct display_dp_mst_branch next = { 0 };
	unsigned int seen = 0, i;
	size_t offset = 18;

	if (!reply || !branch || length < offset ||
	    reply[0] != DISPLAY_DP_MST_LINK_ADDRESS)
		return EPROTO;
	next.route = branch->route;
	memcpy(next.guid, reply + 1, sizeof(next.guid));
	next.port_count = reply[17] & 0xf;
	for (i = 0; i < next.port_count; i++) {
		struct display_dp_mst_port *port = &next.ports[i];

		if (length - offset < 2)
			return EMSGSIZE;
		port->number = reply[offset] & 0xf;
		if (seen & (1U << port->number))
			return EPROTO;
		seen |= 1U << port->number;
		port->input = !!(reply[offset] & 0x80);
		port->peer_type = (reply[offset++] >> 4) & 7;
		port->message_capable = !!(reply[offset] & 0x80);
		port->plugged = !!(reply[offset] & 0x40);
		port->legacy_plugged = !!(reply[offset++] & 0x20);
		if (port->input)
			continue;
		if (length - offset < 18)
			return EMSGSIZE;
		port->dpcd_revision = reply[offset++];
		memcpy(port->guid, reply + offset, sizeof(port->guid));
		offset += sizeof(port->guid);
		port->streams = reply[offset] >> 4;
		port->sinks = reply[offset++] & 0xf;
	}
	if (offset != length)
		return EPROTO;
	*branch = next;
	return 0;
}

int display_dp_mst_bandwidth(uint32_t clock_khz, unsigned int bpp,
			     uint32_t link_khz, unsigned int lanes,
			     uint16_t *pbn, uint8_t *slots)
{
	uint64_t required, available, count;

	if (!clock_khz || !bpp || bpp > 48 || !link_khz ||
	    (lanes != 1 && lanes != 2 && lanes != 4) || !pbn || !slots)
		return EINVAL;
	/* PBN includes the DP reference clock's 0.6 percent tolerance. */
	required = (uint64_t)clock_khz * bpp * 64 * 1006;
	required = (required + 432000000 - 1) / 432000000;
	if (required > UINT16_MAX)
		return ERANGE;
	available = (uint64_t)link_khz * lanes;
	count = (required * 54000 + available - 1) / available;
	if (!count || count > 63)
		return ENOSPC;
	*pbn = required;
	*slots = count;
	return 0;
}
