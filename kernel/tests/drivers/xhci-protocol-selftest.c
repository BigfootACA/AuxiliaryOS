/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "xhci-protocol-test"
#include "../../drivers/usb/host/xhci.h"
#include <kernel/core/log.h>
#include <kernel/mm/mmio.h>
#include <kernel/tests/selftest.h>

static unsigned int passed, failed;

static bool check(bool success, const char *description)
{
	if (success)
		passed++;
	else
		failed++, log_error("FAIL: %s", description);
	return success;
}

static int selftest(void)
{
	xhci_controller *xhci = zalloc(sizeof(*xhci));
	xhci_port_protocol *protocol = zalloc(sizeof(*protocol));
	usb_device *devices = zalloc(3 * sizeof(*devices));
	uint8_t *registers = zalloc(PAGE_SIZE);
	usb_device *root, *child, *nested;

	passed = failed = 0;
	if (!check(xhci && protocol && devices && registers,
		   "allocate an isolated Supported Protocol fixture"))
		goto done;
	root = &devices[0];
	child = &devices[1];
	nested = &devices[2];
	root->port = child->port = nested->port = 1;
	root->speed = USB_SPEED_HIGH;
	child->parent = root;
	nested->parent = child;
	xhci->base = registers;
	xhci->op = registers + 0x20;
	xhci->length = PAGE_SIZE;
	xhci->max_ports = 1;
	xhci->port_protocols = protocol;
	xhci->hcc_params = (0x100U / 4U) << 16;
	/* An integrated HS hub can declare just the upstream HS speed. */
	mmio_write32(registers + 0x100, (2U << 24) | 2U);
	mmio_write32(registers + 0x108, BIT(28) | BIT(8) | 1U);
	mmio_write32(registers + 0x110, (480U << 16) | (2U << 4) | 3U);
	mmio_write32(xhci->op + 0x400, (3U << 10) | XHCI_PORT_CCS | XHCI_PORT_PED);
	if (!check(!xhci_parse_protocols(xhci), "parse an explicit HS-only PSI"))
		goto done;
	check(protocol->valid && protocol->major == 2 && protocol->psi_count == 1 &&
	      protocol->speed[1] == USB_SPEED_UNKNOWN &&
	      protocol->speed[2] == USB_SPEED_UNKNOWN &&
	      protocol->speed[3] == USB_SPEED_HIGH,
	      "explicit PSI does not imply extra root-port speed mappings");
	check(xhci_device_speed_id(xhci, root) == 3,
	      "the upstream hub retains its PORTSC speed ID");
	child->speed = USB_SPEED_LOW;
	check(xhci_device_speed_id(xhci, child) == 2,
	      "a downstream low-speed device uses the standard Slot speed");
	child->speed = USB_SPEED_FULL;
	check(xhci_device_speed_id(xhci, child) == 1,
	      "a downstream full-speed device uses the standard Slot speed");
	nested->speed = USB_SPEED_LOW;
	check(xhci_device_speed_id(xhci, nested) == 2,
	      "low-speed selection follows multiple hub levels");
	nested->speed = USB_SPEED_FULL;
	check(xhci_device_speed_id(xhci, nested) == 1,
	      "full-speed selection follows multiple hub levels");
	root->speed = USB_SPEED_LOW;
	check(!xhci_device_speed_id(xhci, root),
	      "downstream fallback does not invent low-speed root capability");
	root->speed = USB_SPEED_FULL;
	check(!xhci_device_speed_id(xhci, root),
	      "downstream fallback does not invent full-speed root capability");
	root->speed = USB_SPEED_HIGH;
	protocol->speed[7] = USB_SPEED_LOW;
	protocol->bitrate[7] = 1500000;
	protocol->speed[6] = USB_SPEED_FULL;
	protocol->bitrate[6] = 12000000;
	child->speed = USB_SPEED_LOW;
	check(xhci_device_speed_id(xhci, child) == 7,
	      "explicit low-speed mappings retain priority");
	child->speed = USB_SPEED_FULL;
	check(xhci_device_speed_id(xhci, child) == 6,
	      "explicit full-speed mappings retain priority");
	protocol->speed[6] = protocol->speed[7] = USB_SPEED_UNKNOWN;
	protocol->speed[2] = USB_SPEED_HIGH;
	child->speed = USB_SPEED_LOW;
	check(!xhci_device_speed_id(xhci, child),
	      "a conflicting standard low-speed ID is rejected");
	protocol->speed[1] = USB_SPEED_HIGH;
	child->speed = USB_SPEED_FULL;
	check(!xhci_device_speed_id(xhci, child),
	      "a conflicting standard full-speed ID is rejected");
	protocol->speed[1] = protocol->speed[2] = USB_SPEED_UNKNOWN;
	protocol->major = 3;
	child->speed = USB_SPEED_LOW;
	check(!xhci_device_speed_id(xhci, child),
	      "USB3 does not inherit a USB2 low-speed fallback");
	child->speed = USB_SPEED_FULL;
	check(!xhci_device_speed_id(xhci, child),
	      "USB3 does not inherit a USB2 full-speed fallback");
	protocol->speed[8] = USB_SPEED_SUPER_PLUS;
	protocol->bitrate[8] = UINT64_C(10000000000);
	root->speed = child->speed = USB_SPEED_SUPER_PLUS;
	check(xhci_device_speed_id(xhci, child) == 8,
	      "USB3 explicit custom speed IDs remain selectable");
	root->port = 0;
	check(!xhci_device_speed_id(xhci, child), "reject a missing root port");
	root->port = 2;
	check(!xhci_device_speed_id(xhci, child), "reject a root port outside the HCD");
	check(!xhci_device_speed_id(NULL, child) && !xhci_device_speed_id(xhci, NULL),
	      "reject absent controller and device arguments");
	root->port = 1;
	xhci->port_protocols = NULL;
	check(!xhci_device_speed_id(xhci, child), "reject absent protocol storage");
done:
	free(registers);
	free(devices);
	free(protocol);
	free(xhci);
	log_info("xHCI protocol speed self test done: %u passed, %u failed",
		 passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(xhci_protocol, "xhci-protocol",
			"xHCI protocol and downstream speed selection",
			selftest, SELFTEST_DEFAULT);
