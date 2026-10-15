// SPDX-License-Identifier: GPL-2.0-or-later
/* Descriptor layout follows Linux gadget/function/f_rndis.c. */
#include <errno.h>
#include <string.h>
#include "rndis.h"

int rndis_describe(usb_function *function, usb_speed speed, bool other_speed,
		   void *buffer, size_t capacity, size_t *length)
{
	uint8_t control = usb_function_interface(function, 0);
	uint8_t data = usb_function_interface(function, 1);
	uint16_t packet;
	uint8_t descriptors[] = {
		8, 0x0b, control, 2, USB_CLASS_COMM, 2, 0xff, 0,
		9, USB_DT_INTERFACE, control, 0, 1, USB_CLASS_COMM, 2, 0xff, 0,
		5, 0x24, 0, 0x10, 0x01,
		5, 0x24, 1, 0, data,
		4, 0x24, 2, 0,
		5, 0x24, 6, control, data,
		7, USB_DT_ENDPOINT, 0, USB_ENDPOINT_XFER_INT, 8, 0, 9,
		9, USB_DT_INTERFACE, data, 0, 2, USB_CLASS_CDC_DATA, 0, 0, 0,
		7, USB_DT_ENDPOINT, 0, USB_ENDPOINT_XFER_BULK, 0, 0, 0,
		7, USB_DT_ENDPOINT, 0, USB_ENDPOINT_XFER_BULK, 0, 0, 0,
	};

	if (!function || function->endpoint_count != 3 || !buffer || !length)
		return EINVAL;
	if (capacity < sizeof(descriptors))
		return ENOSPC;
	if (other_speed)
		speed = speed == USB_SPEED_HIGH ? USB_SPEED_FULL : USB_SPEED_HIGH;
	packet = speed >= USB_SPEED_SUPER ? 1024 : speed == USB_SPEED_HIGH ? 512 : 64;
	descriptors[38] = function->endpoints[0]->address;
	descriptors[42] = speed >= USB_SPEED_HIGH ? 9 : 32;
	descriptors[54] = function->endpoints[1]->address;
	descriptors[56] = packet & 0xff;
	descriptors[57] = packet >> 8;
	descriptors[61] = function->endpoints[2]->address;
	descriptors[63] = packet & 0xff;
	descriptors[64] = packet >> 8;
	memcpy(buffer, descriptors, sizeof(descriptors));
	*length = sizeof(descriptors);
	return 0;
}
