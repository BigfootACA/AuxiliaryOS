// SPDX-License-Identifier: GPL-2.0-or-later
#include <errno.h>
#include <string.h>
#include "rndis.h"

int rndis_packet_wrap(void *buffer, size_t capacity, const void *frame,
		      size_t length, size_t *used)
{
	rndis_data_header header = {
		.msg_type = usb_cpu_to_le32(RNDIS_MSG_PACKET),
		.data_offset = usb_cpu_to_le32(sizeof(header) - 8),
	};

	if (!buffer || !frame || !used || length < 14 || length > RNDIS_FRAME_SIZE)
		return EINVAL;
	if (capacity < sizeof(header) + length)
		return ENOSPC;
	header.msg_len = usb_cpu_to_le32(sizeof(header) + length);
	header.data_len = usb_cpu_to_le32(length);
	memcpy(buffer, &header, sizeof(header));
	memcpy((uint8_t *)buffer + sizeof(header), frame, length);
	*used = sizeof(header) + length;
	return 0;
}

int rndis_packet_next(const void *buffer, size_t length, size_t *consumed,
		      const void **frame, size_t *frame_length)
{
	const uint8_t *data = buffer;
	uint32_t size, offset, payload;

	if (!data || !consumed || !frame || !frame_length)
		return EINVAL;
	if (length < sizeof(rndis_data_header) || usb_get_le32(data) != RNDIS_MSG_PACKET)
		return EPROTO;
	size = usb_get_le32(data + 4);
	offset = usb_get_le32(data + 8);
	payload = usb_get_le32(data + 12);
	if (size < sizeof(rndis_data_header) || size > length ||
	    offset < sizeof(rndis_data_header) - 8 || offset > size - 8 ||
	    payload < 14 || payload > RNDIS_FRAME_SIZE || payload > size - 8 - offset)
		return EPROTO;
	/* Out-of-band and per-packet metadata are not negotiated. */
	for (unsigned int i = 16; i < sizeof(rndis_data_header); i += 4)
		if (usb_get_le32(data + i))
			return ENOTSUP;
	*frame = data + 8 + offset;
	*frame_length = payload;
	*consumed = size;
	return 0;
}
