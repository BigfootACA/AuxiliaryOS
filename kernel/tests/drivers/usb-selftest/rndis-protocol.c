// SPDX-License-Identifier: GPL-2.0-or-later
#include <stdlib.h>
#include <string.h>
#include "../../../drivers/usb/gadget/rndis/rndis.h"
#include "usb-selftest-private.h"

static void rndis_test_word(void *data, unsigned int word, uint32_t value)
{
	value = usb_cpu_to_le32(value);
	memcpy((uint8_t *)data + word * 4, &value, 4);
}

void test_usb_rndis_protocol(void)
{
	struct rndis_protocol *p = zalloc(sizeof(*p));
	uint32_t command[8] = { 0 };
	uint8_t response[RNDIS_RESPONSE_SIZE], packet[1600], frame[1514];
	const void *decoded = NULL;
	size_t used = 0, length = 0, consumed = 0;
	uint32_t filter = RNDIS_DEFAULT_FILTER;

	if (!p) {
		check(false, "allocate RNDIS test protocol");
		return;
	}
	rndis_test_word(command, 0, RNDIS_MSG_INIT);
	rndis_test_word(command, 1, 24);
	rndis_test_word(command, 2, 17);
	rndis_test_word(command, 3, 1);
	rndis_test_word(command, 5, RNDIS_BUFFER_SIZE);
	check(!rndis_command(p, command, 24) && p->initialized && !p->filter,
	      "initialize RNDIS without enabling Ethernet before the packet filter");
	check(!rndis_response_get(p, response, sizeof(response), &used) && used == 52 &&
	      usb_get_le32(response) == RNDIS_MSG_INIT_C &&
	      usb_get_le32(response + 8) == 17 && !usb_get_le32(response + 12),
	      "encode an RNDIS initialize completion with the original request ID");
	rndis_test_word(command, 0, RNDIS_MSG_SET);
	rndis_test_word(command, 1, 32);
	rndis_test_word(command, 3, RNDIS_OID_GEN_CURRENT_PACKET_FILTER);
	rndis_test_word(command, 4, 4);
	rndis_test_word(command, 5, 20);
	rndis_test_word(command, 7, filter);
	check(!rndis_command(p, command, sizeof(command)) && p->filter == filter,
	      "enable RNDIS Ethernet with a validated packet filter");
	check(!rndis_response_get(p, response, sizeof(response), &used) && used == 16 &&
	      usb_get_le32(response) == RNDIS_MSG_SET_C && !usb_get_le32(response + 12),
	      "acknowledge an RNDIS packet filter update");
	rndis_test_word(command, 5, UINT32_MAX);
	check(rndis_command(p, command, sizeof(command)) == EPROTO &&
	      p->filter == filter && !p->count, "reject overflowing RNDIS information offsets");
	rndis_test_word(command, 5, 0);
	check(rndis_command(p, command, sizeof(command)) == EPROTO && p->filter == filter,
	      "reject RNDIS information overlapping the command header");
	rndis_test_word(command, 5, 20);
	rndis_test_word(command, 7, UINT32_MAX);
	check(!rndis_command(p, command, sizeof(command)) && p->filter == filter &&
	      !rndis_response_get(p, response, sizeof(response), &used) &&
	      usb_get_le32(response + 12) == RNDIS_STATUS_INVALID_DATA,
	      "reject unsupported filter bits without changing the active filter");
	rndis_test_word(command, 0, RNDIS_MSG_QUERY);
	rndis_test_word(command, 1, 28);
	rndis_test_word(command, 3, RNDIS_OID_GEN_SUPPORTED_LIST);
	rndis_test_word(command, 4, 0);
	check(!rndis_command(p, command, 28) &&
	      rndis_response_get(p, response, 16, &used) == ENOSPC && p->count == 1,
	      "retain a queued RNDIS response when the host buffer is too small");
	check(!rndis_response_get(p, response, sizeof(response), &used) && used > 24 &&
	      usb_get_le32(response + 16) == used - 24 && usb_get_le32(response + 20) == 16,
	      "return the supported OID list using RNDIS relative offsets");
	rndis_test_word(command, 3, 0xdeadbeef);
	check(!rndis_command(p, command, 28) &&
	      !rndis_response_get(p, response, sizeof(response), &used) && used == 24 &&
	      usb_get_le32(response + 12) == RNDIS_STATUS_NOT_SUPPORTED,
	      "complete an unsupported OID with a protocol status");
	for (unsigned int i = 0; i < RNDIS_RESPONSE_DEPTH; i++)
		(void)rndis_command(p, command, 28);
	rndis_test_word(command, 0, RNDIS_MSG_RESET);
	rndis_test_word(command, 1, 8);
	check(rndis_command(p, command, 8) == ENOSPC && p->filter == filter,
	      "refuse response queue exhaustion before mutating RNDIS state");
	(void)rndis_response_get(p, response, sizeof(response), &used);
	check(!rndis_command(p, command, 8) && !p->filter,
	      "reset RNDIS addressing and require a fresh packet filter");
	rndis_test_word(command, 0, RNDIS_MSG_HALT);
	rndis_test_word(command, 1, 12);
	check(!rndis_command(p, command, 12) && !p->initialized && !p->count,
	      "halt RNDIS and discard stale control responses");
	check(!rndis_response_get(p, response, sizeof(response), &used) && used == 1 && !response[0],
	      "return the required zero byte when no response is pending");
	for (unsigned int i = 0; i < sizeof(frame); i++)
		frame[i] = i ^ 0xa5;
	check(!rndis_packet_wrap(packet, sizeof(packet), frame, sizeof(frame), &used) &&
	      !rndis_packet_next(packet, used, &consumed, &decoded, &length) &&
	      used == consumed && length == sizeof(frame) && !memcmp(decoded, frame, length),
	      "round trip an MTU-sized Ethernet packet through RNDIS framing");
	check(rndis_packet_next(packet, used - 1, &consumed, &decoded, &length) == EPROTO,
	      "reject a truncated RNDIS message before Ethernet delivery");
	rndis_test_word(packet, 2, UINT32_MAX);
	check(rndis_packet_next(packet, used, &consumed, &decoded, &length) == EPROTO,
	      "reject an overflowing RNDIS packet offset");
	rndis_test_word(packet, 2, 36);
	rndis_test_word(packet, 4, 1);
	check(rndis_packet_next(packet, used, &consumed, &decoded, &length) == ENOTSUP,
	      "reject unnegotiated RNDIS out-of-band metadata");
	check(rndis_packet_wrap(packet, 44, frame, 14, &used) == ENOSPC &&
	      rndis_packet_wrap(packet, sizeof(packet), frame, 13, &used) == EINVAL,
	      "bound RNDIS output buffers and minimum Ethernet frame length");
	free(p);
}
