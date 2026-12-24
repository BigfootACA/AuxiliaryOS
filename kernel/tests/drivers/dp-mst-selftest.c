// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "dp-mst-test"
#include <assert.h>
#include <kernel/core/driver.h>
#include <kernel/core/of.h>
#include <kernel/interaction/display/display.h>
#include <kernel/interaction/display/display-dp-mst.h>
#include <kernel/tests/selftest.h>
#include "../../drivers/interaction/display/qcom/dp/qcom-dp.h"
#include <errno.h>
#include <kernel/time/timer.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

struct mst_fixture {
	device dev;
	display_dp_aux aux;
	struct display_dp_mst mst;
	struct display_dp_mst_message request;
	uint8_t response[DISPLAY_DP_MST_MESSAGE_SIZE];
	uint8_t chunk[DISPLAY_DP_MST_CHUNK_SIZE];
	uint8_t up_request[DISPLAY_DP_MST_CHUNK_SIZE];
	uint8_t up_reply[DISPLAY_DP_MST_CHUNK_SIZE];
	size_t response_size;
	size_t response_offset;
	size_t chunk_size;
	size_t chunk_payload;
	size_t up_request_size, up_reply_size;
	unsigned int reads;
	unsigned int allocations;
	unsigned int removals;
	unsigned int table_writes;
	unsigned int service_timeouts,reply_timeouts,ack_timeouts;
	bool timeout_powerup_reply;
	bool powerup_reply_timeout_active;
	uint8_t sequence;
	uint8_t local_slots;
	uint8_t branch_slots;
	bool enabled;
	bool reject_allocation;
	bool reject_removal;
	bool fail_table_clear;
	bool fail_table_prepare;
	bool fail_disable;
	bool fail_act;
	bool fail_edid;
	bool corrupt_reply;
	bool invalid;
	bool valid_edid;
	bool unplug_first;
	bool no_mst_cap;
	uint8_t guid_seed;
	bool reject_mst_cap;
	bool up_request_ready;
	uint8_t mode_port;
	uint8_t edid_port;
	uint8_t powered_port;
	uint16_t powered_ports;
	unsigned int power_ups;
	unsigned int power_downs;
	unsigned int power_down_naks;
	unsigned int clear_requests;
};

static unsigned int passed, failed;

static bool check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
	return good;
}

static int fixture_chunk(struct mst_fixture *fixture)
{
	struct display_dp_mst_header header = {
		.route.lct = 1,
		.first = !fixture->response_offset,
		.sequence = fixture->sequence,
	};
	size_t length = fixture->response_size - fixture->response_offset;
	int error;

	if (length > 44)
		length = 44;
	header.last = length == fixture->response_size - fixture->response_offset;
	fixture->chunk_payload = length;
	error = display_dp_mst_encode_chunk(&header,
		fixture->response + fixture->response_offset, length,
		fixture->chunk, sizeof(fixture->chunk), &fixture->chunk_size);
	if (!error && fixture->corrupt_reply)
		fixture->chunk[fixture->chunk_size - 1] ^= 1;
	return error;
}

static int fixture_reply(struct mst_fixture *fixture)
{
	const uint8_t *request = fixture->request.data;
	uint8_t *reply = fixture->response;
	size_t length = fixture->request.length;
	unsigned int i;

	memzero(reply, sizeof(fixture->response));
	fixture->sequence = fixture->request.header.sequence;
	fixture->response_offset = 0;
	reply[0] = request[0];
	switch (request[0]) {
	case DISPLAY_DP_MST_CLEAR_PAYLOAD_TABLE:
		if (!fixture->request.header.broadcast || !fixture->request.header.path)
			fixture->invalid = true;
		fixture->clear_requests++;
		fixture->branch_slots = 0;
		fixture->response_size = 1;
		break;
	case DISPLAY_DP_MST_LINK_ADDRESS:
		memset(reply + 1, 0x42, 16);
		reply[17] = 3;
		reply[18] = 0x90;
		reply[19] = 0x80;
		for (i = 0; i < 2; i++) {
			uint8_t *port = reply + 20 + 20 * i;

			port[0] = 0x40 | (i + 1);
			port[1] = fixture->unplug_first && !i ? 0 : 0x60;
			port[2] = 0x12;
			port[3] = 0x11 + i + fixture->guid_seed;
			port[19] = 0x11 + i + fixture->guid_seed;
		}
		fixture->response_size = 60;
		break;
	case DISPLAY_DP_MST_ENUM_PATH_RESOURCES:
		if (length != 2)
			return EPROTO;
		reply[1] = request[1];
		reply[2] = reply[4] = 0x09;
		reply[3] = reply[5] = 0xd8;
		fixture->response_size = 6;
		break;
	case DISPLAY_DP_MST_POWER_UP_PHY:
	case DISPLAY_DP_MST_POWER_UP_PHY + 1:
		if (length != 2)
			return EPROTO;
		if (request[0] == DISPLAY_DP_MST_POWER_UP_PHY) {
			fixture->powered_port = request[1] >> 4;
			fixture->power_ups++;
			fixture->powered_ports |= BIT(request[1] >> 4);
			if (fixture->timeout_powerup_reply) {
				fixture->timeout_powerup_reply = false;
				fixture->powerup_reply_timeout_active = true;
				fixture->reply_timeouts = 10000;
			}
		} else {
			fixture->power_downs++;
			if (fixture->powerup_reply_timeout_active) {
				fixture->powerup_reply_timeout_active = false;
				fixture->reply_timeouts = 0;
			}
			if (fixture->power_down_naks) {
				fixture->power_down_naks--;
				reply[0] |= 0x80;
			} else
				fixture->powered_ports &= ~BIT(request[1] >> 4);
		}
		reply[1] = request[1];
		fixture->response_size = 2;
		break;
	case DISPLAY_DP_MST_REMOTE_I2C_READ:
		if (length != 8 || (request[1] != 0x11 && request[1] != 0x21) ||
		    request[2] != 0x50 || request[3] != 1 ||
		    request[4] || request[5] != 0x10 ||
		    request[6] != 0x50 || request[7] != 128)
			return EPROTO;
		fixture->edid_port = request[1] >> 4;
		if (fixture->fail_edid) {
			reply[0] |= 0x80;
			reply[17] = 4;
			fixture->response_size = 19;
			return fixture_chunk(fixture);
		}
		reply[1] = fixture->edid_port;
		reply[2] = 128;
		for (i = 0; i < 128; i++)
			reply[3 + i] = i ^ 0x5a;
		if (fixture->valid_edid &&
		    (!fixture->mode_port || fixture->mode_port == fixture->edid_port)) {
			unsigned int sum = 0;

			memzero(reply + 3, 128);
			memset(reply + 4, 0xff, 6);
			reply[3 + 18] = 1;
			reply[3 + 19] = 4;
			reply[3 + 54] = 0xd5;
			reply[3 + 55] = 0x09;
			reply[3 + 56] = 0x80;
			reply[3 + 57] = 0xa0;
			reply[3 + 58] = 0x20;
			reply[3 + 59] = 0xe0;
			reply[3 + 60] = 0x2d;
			reply[3 + 61] = 0x10;
			reply[3 + 62] = 0x10;
			reply[3 + 63] = 0x60;
			reply[3 + 64] = 0xa2;
			reply[3 + 65] = 0x00;
			reply[3 + 71] = 0x18;
			for (i = 0; i < 127; i++)
				sum += reply[3 + i];
			reply[3 + 127] = -sum;
		}
		fixture->reads++;
		fixture->response_size = 131;
		break;
	case DISPLAY_DP_MST_ALLOCATE_PAYLOAD:
		if (length != 6 || (request[1] != 0x11 && request[1] != 0x21) ||
		    !request[2] || request[2] > 63)
			return EPROTO;
		if (((request[3] || request[4]) && fixture->reject_allocation) ||
		    (!(request[3] || request[4]) && fixture->reject_removal)) {
			reply[0] |= 0x80;
			reply[17] = 4;
			fixture->response_size = 19;
			break;
		}
		reply[1] = request[1] & 0xf0;
		memcpy(reply + 2, request + 2, 3);
		if (request[3] || request[4])
			fixture->allocations++;
		else
			fixture->removals++;
		fixture->response_size = 5;
		break;
	default:
		return ENOTSUP;
	}
	return fixture_chunk(fixture);
}

static int fixture_transfer(display_dp_aux *aux, uint8_t request,
			    uint32_t address, void *buffer, size_t length)
{
	struct mst_fixture *fixture = aux->private;
	uint8_t *data = buffer;
	size_t offset;
	int error;

	if (request == DISPLAY_DP_AUX_NATIVE_READ) {
		if (address == 0x2003 && fixture->service_timeouts) {
			fixture->service_timeouts--;
			return -ETIMEDOUT;
		}
		if (address == 0x1400 && fixture->reply_timeouts) {
			fixture->reply_timeouts--;
			return -ETIMEDOUT;
		}
		if (address == 0x21 && length == 1) {
			if (fixture->reject_mst_cap)
				return -EIO;
			data[0] = !fixture->no_mst_cap;
		} else if (address == 0x2003 && length == 1)
			data[0] = (fixture->response_size ? 0x10 : 0) |
				(fixture->up_request_ready ? 0x20 : 0);
		else if (address == 0x1600 && length <= sizeof(fixture->up_request)) {
			memzero(data, length);
			memcpy(data, fixture->up_request, MIN(length, fixture->up_request_size));
		}
		else if (address == 0x2c0 && length == 1) {
			if (fixture->fail_act)
				return -ETIMEDOUT;
			data[0] = 3;
		} else if (address >= 0x1400 && address + length <= 0x1430) {
			offset = address - 0x1400;
			memzero(data, length);
			if (offset < fixture->chunk_size) {
				size_t copy = fixture->chunk_size - offset;

				memcpy(data, fixture->chunk + offset,
				       MIN(length, copy));
			}
		} else {
			fixture->invalid = true;
			return -EIO;
		}
		return length;
	}
	if (request != DISPLAY_DP_AUX_NATIVE_WRITE)
		return -EINVAL;
	if (address == 0x111 && length == 1) {
		if (data[0] == 0 && fixture->fail_disable)
			return -ETIMEDOUT;
		fixture->enabled = !!(data[0] & 1);
	}
	else if (address == 0x2c0 && length == 1) {
		if (data[0] != 1)
			return -EPROTO;
	} else if (address == 0x1c0 && length == 3) {
		if (data[0] && (data[2] ? fixture->fail_table_prepare : fixture->fail_table_clear))
			return -ETIMEDOUT;
		fixture->table_writes++;
		fixture->local_slots = data[0] ? data[2] : 0;
	} else if (address == 0x2003 && length == 1 && data[0] == 0x20) {
		fixture->up_request_ready = false;
	} else if (address == 0x1200 && length <= sizeof(fixture->up_reply)) {
		memcpy(fixture->up_reply, data, length);
		fixture->up_reply_size = length;
	} else if (address == 0x2003 && length == 1 && data[0] == 0x10) {
		if (fixture->ack_timeouts) {
			fixture->ack_timeouts--;
			return -ETIMEDOUT;
		}
		fixture->response_offset += fixture->chunk_payload;
		if (fixture->response_offset < fixture->response_size) {
			error = fixture_chunk(fixture);
			if (error)
				return -error;
		} else {
			fixture->response_size = 0;
			memzero(&fixture->request, sizeof(fixture->request));
		}
	} else if (address >= 0x1000 && address + length <= 0x1030) {
		if (!fixture->enabled)
			return -EPROTO;
		offset = address - 0x1000;
		if (!offset) {
			size_t header_size = 3 + (data[0] >> 4) / 2;

			if (length < header_size)
				return -EPROTO;
			fixture->chunk_size = 3 + (data[0] >> 4) / 2 +
					      (data[1 + (data[0] >> 4) / 2] & 0x3f);
		}
		memcpy(fixture->chunk + offset, data, length);
		if (offset + length == fixture->chunk_size) {
			error = display_dp_mst_append_chunk(&fixture->request,
						fixture->chunk, fixture->chunk_size);
			if (!error)
				error = fixture_reply(fixture);
			if (error) {
				fixture->invalid = true;
				return -error;
			}
		}
	} else {
		fixture->invalid = true;
		return -EIO;
	}
	return length;
}

static const display_dp_aux_ops fixture_ops = {
	.transfer = fixture_transfer,
};

static void codec_checks(void)
{
	static const uint8_t link_address[] = { 0x10, 0x02, 0xcb, 0x01, 0xd5 };
	struct display_dp_mst_message message = { 0 };
	struct display_dp_mst_header header = {
		.route.lct = 1,
		.first = true,
		.last = true,
	};
	uint8_t command = DISPLAY_DP_MST_LINK_ADDRESS;
	struct display_dp_mst_branch branch = { .route.lct = 1 };
	uint8_t ports[22] = {
		[0] = DISPLAY_DP_MST_LINK_ADDRESS, [17] = 2,
		[18] = 0x90, [19] = 0x80, [20] = 0x91, [21] = 0x80,
	};
	uint8_t wire[48], damaged[48];
	uint16_t pbn;
	uint8_t slots;
	size_t used = 0;

	check(!display_dp_mst_encode_chunk(&header, &command, 1,
					  wire, sizeof(wire), &used) && used == 5,
	      "encode a primary branch LINK_ADDRESS request");
	check(!memcmp(wire, link_address, sizeof(link_address)),
	      "match an independent polynomial division wire vector");
	memcpy(damaged, wire, used);
	damaged[2] ^= 1;
	check(display_dp_mst_append_chunk(&message, damaged, used) == EBADMSG &&
	      !message.started, "reject a damaged header before publishing receive state");
	check(display_dp_mst_append_chunk(&message, wire, used - 1) == EMSGSIZE,
	      "reject a truncated sideband CRC");
	memcpy(damaged, wire, used);
	damaged[used - 1] ^= 1;
	check(display_dp_mst_append_chunk(&message, damaged, used) == EBADMSG,
	      "reject corrupted sideband payload");
	check(!display_dp_mst_append_chunk(&message, wire, used) &&
	      message.complete && message.length == 1 && message.data[0] == command,
	      "reassemble the validated sideband message");
	check(!display_dp_mst_bandwidth(148500, 24, 540000, 4, &pbn, &slots) &&
	      pbn == 532 && slots == 14,
	      "reserve rounded RGB bandwidth and exclude the MTP header slot");
	check(display_dp_mst_bandwidth(594000, 24, 162000, 1, &pbn, &slots) == ENOSPC,
	      "reject a stream whose payload cannot fit the link");
	check(display_dp_mst_parse_branch(ports, sizeof(ports) - 1, &branch) == EMSGSIZE &&
	      !branch.port_count, "reject truncated port descriptors without publishing topology");
	ports[20] = ports[18];
	check(display_dp_mst_parse_branch(ports, sizeof(ports), &branch) == EPROTO,
	      "reject duplicate branch port identifiers");
	memzero(&message, sizeof(message));
	header.last = false;
	check(!display_dp_mst_encode_chunk(&header, &command, 1, wire,
					  sizeof(wire), &used) &&
	      !display_dp_mst_append_chunk(&message, wire, used),
	      "retain a partial reply until its final chunk arrives");
	header.first = false;
	header.last = true;
	header.sequence = 1;
	check(!display_dp_mst_encode_chunk(&header, &command, 1, wire,
					  sizeof(wire), &used) &&
	      display_dp_mst_append_chunk(&message, wire, used) == EPROTO &&
	      message.length == 1 && !message.complete,
	      "reject a different transaction sequence inside a fragmented reply");
}

static void source_checks(void)
{
	static const display_timing high_bandwidth = {
		.clock_khz = 594000,
		.hdisplay = 3840, .hsync_start = 4016, .hsync_end = 4104, .htotal = 4400,
		.vdisplay = 2160, .vsync_start = 2168, .vsync_end = 2178, .vtotal = 2250,
	};
	qcom_dp *dp = zalloc(sizeof(*dp));
	uint32_t *registers = zalloc(0x600);
	uint32_t p0[DP_P0_MIN_SIZE / 4] = { 0 };
	const qcom_dp_variant variant = { .wide_bus = true };
	uint32_t low, high, governor;
	display_timing mode = {
		.clock_khz = 148500,
		.hdisplay = 1920, .hsync_start = 2008, .hsync_end = 2052, .htotal = 2200,
		.vdisplay = 1080, .vsync_start = 1084, .vsync_end = 1089, .vtotal = 1125,
	};

	check(!qcom_dp_mst_values(148500, 540000, 4, 532, 1, 14,
				  &low, &high, &governor) &&
	      low == 0x3fff && !high && governor == 0x350000,
	      "derive SAT and rate governor values from actual stream bandwidth");
	check(!qcom_dp_mst_values(148500, 540000, 4, 532, 30, 7,
				  &low, &high, &governor) &&
	      low == 0xe0000000 && high == 0xf,
	      "map payload timeslots across both source allocation registers");
	check(qcom_dp_mst_values(148500, 540000, 4, 532, 63, 2,
				 &low, &high, &governor) == EINVAL,
	      "reject source allocations beyond the 63 payload slots");
	check(dp && registers, "allocate isolated source stream registers");
	if (dp && registers) {
		dp->variant = &variant;
		dp->clock_phases = BIT(QCOM_DP_CLOCK_CORE) | BIT(QCOM_DP_CLOCK_LINK) |
				   BIT(QCOM_DP_CLOCK_STREAM0);
		spinlock_init(&dp->event_lock);
		dp->virtual_hpd = true;
		dp->physical_lanes = 4;
		dp->source_max_rate_khz = 540000;
		dp->event_state = (display_dp_event_snapshot) {
			.available = true, .active = true, .hpd = true,
			.lanes = 2, .link_generation = 1,
		};
		check(qcom_dp_events_connected(dp) && dp->source_lanes == 2 &&
		      qcom_dp_mode_valid(dp, &high_bandwidth) == ERANGE,
		      "apply a two-lane Type-C lease to actual DP mode candidates");
		dp->event_state.lanes = 4;
		check(qcom_dp_events_connected(dp) && dp->source_lanes == 4 &&
		      !qcom_dp_mode_valid(dp, &high_bandwidth),
		      "restore the DT lane ceiling when the Type-C lease returns four lanes");
		dp->connected = true;
		dp->event_state.available = false;
		check(!qcom_dp_events_connected(dp),
		      "withdraw virtual HPD even when the hardware HPD level remains high");
		dp->mst_only = true;
		dp->selected_rate_khz = 540000;
		dp->selected_lanes = 4;
		dp->payload = (struct display_dp_mst_payload) {
			.pbn = 532, .start_slot = 1, .slots = 14, .local = true,
		};
		dp->link_regs = (qcom_dp_region) {
			.base = (uint8_t *)registers, .length = 0x600,
		};
		dp->p0 = (qcom_dp_region) {
			.base = (uint8_t *)p0, .length = sizeof(p0),
		};
		p0[MMSS_DP_TIMING_ENGINE_EN / 4] = BIT(0);
		p0[MMSS_DP_ASYNC_FIFO_CONFIG / 4] = 0xa5;
		check(!qcom_dp_program_stream(dp, &mode) && !qcom_dp_program_stream(dp, &mode),
		      "configure the MST pixel context when programming the video stream");
		check(p0[MMSS_DP_TIMING_ENGINE_EN / 4] == (BIT(0) | DP_TIMING_ENGINE_MST) &&
		      p0[MMSS_DP_ASYNC_FIFO_CONFIG / 4] == 1 && dp->mst_stream_configured,
		      "enable the selected MST stream timing and asynchronous FIFO");
		qcom_dp_mainlink_disable(dp);
		check(p0[MMSS_DP_TIMING_ENGINE_EN / 4] == BIT(0) &&
		      p0[MMSS_DP_ASYNC_FIFO_CONFIG / 4] == 0xa5 && !dp->mst_stream_configured,
		      "restore prior stream registers after stop or training rollback");
		dp->mst_only = false;
		dp->clock_phases |= BIT(QCOM_DP_CLOCK_LINK) | BIT(QCOM_DP_CLOCK_STREAM0);
		qcom_dp_source_link_config(dp);
		check(p0[MMSS_DP_TIMING_ENGINE_EN / 4] == BIT(0) &&
		      p0[MMSS_DP_ASYNC_FIFO_CONFIG / 4] == 0xa5 && !dp->mst_stream_configured,
		      "leave SST timing and asynchronous FIFO registers unchanged");
		dp->mst_only = true;
		check(!qcom_dp_mst_source(dp, &mode) && dp->mst_source_programmed &&
		      registers[REG_DP_MST_SLOTS_LOW / 4] == 0x3fff &&
		      !registers[REG_DP_MST_SLOTS_HIGH / 4] &&
		      !registers[REG_DP_MST_STREAM1_SLOTS_LOW / 4] &&
		      registers[REG_DP_MST_RATE_GOVERNOR / 4] == 0x350000,
		      "program the selected source stream without activating stream one");
		qcom_dp_stream_timing(dp, 1, &mode);
		check(registers[REG_DP1_TOTAL_HOR_VER / 4] == 0x04650898 &&
		      registers[REG_DP1_START_HOR_VER_FROM_SYNC / 4] == 0x002900c0 &&
		      registers[REG_DP1_HSYNC_VSYNC_WIDTH_POLARITY / 4] == 0x0005002c &&
		      registers[REG_DP1_ACTIVE_HOR_VER / 4] == 0x04380780 &&
		      registers[REG_DP1_MISC1_MISC0 / 4] == 0x21 &&
		      registers[REG_DP_TOTAL_HOR_VER / 4] == 0x04650898,
		      "program stream one timing into its own link registers");
		registers[REG_DP_MST_STREAM1_SLOTS_LOW / 4] = 0x0fffc000;
		dp->streams[0].source_programmed = true;
		dp->payload.local = true;
		check(!qcom_dp_mst_source(dp, &mode) &&
		      registers[REG_DP_MST_STREAM1_SLOTS_LOW / 4] == 0x0fffc000,
		      "keep stream one slots while reprogramming stream zero");
		dp->streams[0].source_programmed = false;
	}
	{
		const struct qcom_dp_stream_layout *layout = qcom_dp_stream_layout(1);

		check(layout && layout->slots_low == 0x40c && layout->slots_high == 0x410 &&
		      layout->rate_governor == 0x4fc && layout->configuration == 0x400 &&
		      layout->vcpf_push == BIT(14) && layout->vcpf_sent == BIT(3) &&
		      layout->clock_phase == QCOM_DP_CLOCK_STREAM1 &&
		      !qcom_dp_stream_layout(QCOM_DP_MAX_STREAMS),
		      "describe stream one link registers and VCPF bits");
		check(!qcom_dp_mst_values(148500, 540000, 4, 532, 15, 14,
					  &low, &high, &governor) &&
		      low == 0x0fffc000 && !high && governor == 0x350000,
		      "place stream one after stream zero in the source timeslots");
	}
	free(registers);
	free(dp);
}

static void mainlink_checks(void)
{
	static const struct {
		unsigned int lanes;
		uint32_t levels;
	} cases[] = { { 1, 0xa0e }, { 2, 0xa08 }, { 4, 0xa05 } };
	qcom_dp *dp = zalloc(sizeof(*dp));
	uint32_t registers[0x504 / 4] = { 0 };

	check(dp != NULL, "allocate isolated mainlink initialization state");
	if (!dp)
		return;
	dp->clock_phases = BIT(QCOM_DP_CLOCK_LINK);
	dp->link_regs = (qcom_dp_region) {
		.base = (uint8_t *)registers, .length = sizeof(registers),
	};
	for (unsigned int mst = 0; mst < 2; mst++) {
		dp->mst_only = mst;
		for (unsigned int i = 0; i < ARRAY_SIZE(cases); i++) {
			uint32_t expected = DP_MAINLINK_ENABLE | DP_MAINLINK_FB_BOUNDARY |
					    (mst ? DP_MAINLINK_MST : 0);

			dp->selected_lanes = cases[i].lanes;
			registers[REG_DP_MAINLINK_LEVELS / 4] = 0xa14;
			registers[REG_DP_MAINLINK_CTRL / 4] = DP_MAINLINK_RESET | DP_MAINLINK_MST;
			registers[REG_DP_STATE_CTRL / 4] = 0x12345678;
			registers[REG_DP_MST_ACT / 4] = 0xa5a5;
			qcom_dp_mainlink_enable(dp);
			check(registers[REG_DP_MAINLINK_LEVELS / 4] == cases[i].levels,
			      "real mainlink enable replaces the lane threshold and preserves levels");
			check(registers[REG_DP_MAINLINK_CTRL / 4] == expected,
			      "mainlink reset and enable retain the selected SST or MST mode");
			check(registers[REG_DP_STATE_CTRL / 4] == 0x12345678 &&
			      registers[REG_DP_MST_ACT / 4] == 0xa5a5,
			      "mainlink initialization does not start video, training patterns or ACT");
		}
	}
	free(dp);
}

static void stream_tu_checks(void)
{
	static const struct {
		uint32_t rate;
		unsigned int lanes, slots;
		uint32_t seed[3];
	} cases[] = {
		{ 540000, 4, 14, { 0xdeadbeef, 0xa5a5a5a5, 0x5a5a5a5a } },
		{ 270000, 2, 54, { 0x20, 0, 0xa5a5a5a5 } },
	};
	static const uint32_t offsets[] = {
		REG_DP_TU, REG_DP_VALID_BOUNDARY, REG_DP_VALID_BOUNDARY_2,
	};
	static const display_timing mode = {
		.clock_khz = 148500,
		.hdisplay = 1920, .hsync_start = 2008, .hsync_end = 2052, .htotal = 2200,
		.vdisplay = 1080, .vsync_start = 1084, .vsync_end = 1089, .vtotal = 1125,
	};
	const qcom_dp_variant variant = { .wide_bus = true };
	qcom_dp *dp = zalloc(sizeof(*dp));
	uint32_t *registers = zalloc(0x600);
	uint32_t p0[DP_P0_MIN_SIZE / 4] = { 0 };
	uint32_t sst[ARRAY_SIZE(offsets)];

	check(dp && registers, "allocate isolated TU stream programming registers");
	if (!dp || !registers)
		goto out;
	dp->variant = &variant;
	dp->clock_phases = BIT(QCOM_DP_CLOCK_CORE) | BIT(QCOM_DP_CLOCK_LINK) |
			   BIT(QCOM_DP_CLOCK_STREAM0);
	dp->link_regs = (qcom_dp_region) {
		.base = (uint8_t *)registers, .length = 0x600,
	};
	dp->p0 = (qcom_dp_region) { .base = (uint8_t *)p0, .length = sizeof(p0) };
	for (unsigned int c = 0; c < ARRAY_SIZE(cases); c++) {
		dp->selected_rate_khz = cases[c].rate;
		dp->selected_lanes = cases[c].lanes;
		dp->payload = (struct display_dp_mst_payload) {
			.pbn = 532, .start_slot = 1, .slots = cases[c].slots, .local = true,
		};
		dp->mst_only = false;
		p0[MMSS_DP_DSC_DTO_COUNT / 4] = 0x1234;
		p0[MMSS_DP_DSC_DTO / 4] = BIT(1);
		registers[REG_DP_COMPRESSION_MODE_CTRL / 4] = 0x1808001;
		for (unsigned int i = 0; i < ARRAY_SIZE(offsets); i++)
			registers[offsets[i] / 4] = cases[c].seed[i];
		check(!qcom_dp_program_stream(dp, &mode), "program the real SST video path");
		check(!p0[MMSS_DP_DSC_DTO_COUNT / 4] && !p0[MMSS_DP_DSC_DTO / 4] &&
		      !registers[REG_DP_COMPRESSION_MODE_CTRL / 4],
		      "uncompressed SST clears inherited DSC state and DTO ACK override");
		for (unsigned int i = 0; i < ARRAY_SIZE(offsets); i++) {
			sst[i] = registers[offsets[i] / 4];
			check(sst[i] != cases[c].seed[i], "SST replaces each seeded TU register");
		}
		dp->mst_only = true;
		p0[MMSS_DP_DSC_DTO_COUNT / 4] = 0x5678;
		p0[MMSS_DP_DSC_DTO / 4] = 0x8030b;
		registers[REG_DP_COMPRESSION_MODE_CTRL / 4] = 0x1808001;
		for (unsigned int i = 0; i < ARRAY_SIZE(offsets); i++)
			registers[offsets[i] / 4] = cases[c].seed[i];
		check(!qcom_dp_program_stream(dp, &mode), "program the real MST0 video path");
		check(!p0[MMSS_DP_DSC_DTO_COUNT / 4] && !p0[MMSS_DP_DSC_DTO / 4] &&
		      !registers[REG_DP_COMPRESSION_MODE_CTRL / 4],
		      "uncompressed MST0 clears inherited DSC ratio, enable and packetization");
		for (unsigned int i = 0; i < ARRAY_SIZE(offsets); i++)
			check(registers[offsets[i] / 4] != cases[c].seed[i] &&
			      registers[offsets[i] / 4] == sst[i],
			      "MST0 replaces each seeded TU register with the same RGB stream value");
		qcom_dp_mst_stream_config(dp, false);
	}
out:
	free(registers);
	free(dp);
}

static void gated_access_checks(void)
{
	struct gated_fixture {
		qcom_dp dp;
		uint32_t ahb[0x40 / 4];
		uint32_t aux[DP_AUX_MIN_SIZE / 4];
		uint32_t link[DP_LINK_MIN_SIZE / 4];
		uint32_t p0[DP_P0_MIN_SIZE / 4];
	} *fixture = zalloc(sizeof(*fixture));
	const qcom_dp_variant variant = { 0 };
	qcom_dp *dp;
	uint32_t control = DP_MAINLINK_ENABLE | DP_MAINLINK_FB_BOUNDARY;

	check(fixture != NULL, "allocate isolated gated DP register banks");
	if (!fixture)
		return;
	dp = &fixture->dp;
	dp->clock_phases = BIT(QCOM_DP_CLOCK_CORE);
	dp->trained = true;
	dp->sink.configured = true;
	qcom_dp_mainlink_disable(dp);
	check(dp->clock_phases == BIT(QCOM_DP_CLOCK_CORE) &&
	      !dp->trained && !dp->sink.configured,
	      "stop a cold link with unavailable LINK and pixel register banks");
	dp->link_regs = (qcom_dp_region) {
		.base = (uint8_t *)fixture->link, .length = sizeof(fixture->link),
	};
	dp->p0 = (qcom_dp_region) {
		.base = (uint8_t *)fixture->p0, .length = sizeof(fixture->p0),
	};
	dp->clock_phases |= BIT(QCOM_DP_CLOCK_LINK) | BIT(QCOM_DP_CLOCK_STREAM0);
	dp->mst_only = true;
	fixture->link[REG_DP_MAINLINK_CTRL / 4] = control;
	fixture->p0[MMSS_DP_TIMING_ENGINE_EN / 4] = BIT(0);
	fixture->p0[MMSS_DP_ASYNC_FIFO_CONFIG / 4] = 0xa5;
	qcom_dp_mst_stream_config(dp, true);
	qcom_dp_mainlink_disable(dp);
	check(fixture->link[REG_DP_MAINLINK_CTRL / 4] ==
	      (control & ~DP_MAINLINK_ENABLE) &&
	      fixture->p0[MMSS_DP_TIMING_ENGINE_EN / 4] == BIT(0) &&
	      fixture->p0[MMSS_DP_ASYNC_FIFO_CONFIG / 4] == 0xa5 &&
	      !dp->mst_stream_configured &&
	      dp->clock_phases == BIT(QCOM_DP_CLOCK_CORE),
	      "restore live MST pixel state before retiring LINK clock ownership");
	dp->link_regs.base = NULL;
	dp->p0.base = NULL;
	qcom_dp_mainlink_disable(dp);
	check(dp->clock_phases == BIT(QCOM_DP_CLOCK_CORE),
	      "repeat link stop after LINK and pixel register banks become unavailable");
	dp->variant = &variant;
	dp->ahb = (qcom_dp_region) {
		.base = (uint8_t *)fixture->ahb, .length = sizeof(fixture->ahb),
	};
	dp->aux_regs = (qcom_dp_region) {
		.base = (uint8_t *)fixture->aux, .length = sizeof(fixture->aux),
	};
	spinlock_init(&dp->event_lock);
	completion_init(&dp->event_ready, "dp-gated-events");
	dp->events_initialized = true;
	fixture->aux[REG_DP_HPD_INT_STATUS / 4] = DP_HPD_PLUG | DP_HPD_STATE_CONNECTED;
	check(qcom_dp_irq(0, dp) &&
	      fixture->aux[REG_DP_HPD_INT_ACK / 4] == DP_HPD_PLUG &&
	      dp->event_physical == DP_HPD_PLUG && dp->connected &&
	      dp->clock_phases == BIT(QCOM_DP_CLOCK_CORE),
	      "acknowledge and queue physical HPD with only CORE register access");
	fixture->ahb[REG_DP_INTR_STATUS2 / 4] = DP_INTR_READY_FOR_VIDEO |
		DP_INTR_IDLE_PATTERN_SENT | (DP_STREAM_IRQS << DP_INTR_MASK_SHIFT);
	fixture->ahb[REG_DP_INTR_STATUS5 / 4] = DP_MST_VCPF_IRQS |
		(DP_MST_VCPF_IRQS << DP_INTR_MASK_SHIFT);
	dp->ahb.length = DP_AHB_MIN_SIZE;
	qcom_dp_hardware_init(dp);
	check(fixture->ahb[REG_DP_INTR_STATUS5 / 4] ==
		(DP_MST_VCPF_IRQS | (DP_MST_VCPF_IRQS << DP_INTR_MASK_SHIFT)),
	      "a legacy AHB bank never accesses the absent VCPF register");
	dp->ahb.length = sizeof(fixture->ahb);
	qcom_dp_hardware_init(dp);
	check(!(fixture->ahb[REG_DP_INTR_STATUS2 / 4] &
		(DP_STREAM_IRQS << DP_INTR_MASK_SHIFT)),
	      "CORE initialization masks inherited stream IRQs before LINK clocks exist");
	check(fixture->ahb[REG_DP_INTR_STATUS5 / 4] ==
		(DP_MST_VCPF_IRQS << DP_INTR_ACK_SHIFT),
	      "CORE initialization masks and acknowledges inherited polled MST VCPF sources");
	check((fixture->ahb[REG_DP_INTR_STATUS / 4] &
		(DP_AUX_IRQS << DP_INTR_MASK_SHIFT)) == (DP_AUX_IRQS << DP_INTR_MASK_SHIFT),
	      "CORE initialization explicitly enables AUX completion interrupts");
	fixture->aux[REG_DP_HPD_INT_STATUS / 4] = DP_HPD_STATE_CONNECTED;
	fixture->ahb[REG_DP_INTR_STATUS2 / 4] = DP_INTR_READY_FOR_VIDEO |
		DP_INTR_IDLE_PATTERN_SENT;
	fixture->ahb[REG_DP_INTR_STATUS5 / 4] = DP_MST_VCPF_IRQS;
	fixture->ahb[REG_DP_INTR_STATUS / 4] = DP_INTR_AUX_XFER_DONE |
		(DP_AUX_IRQS << DP_INTR_MASK_SHIFT);
	dp->aux_busy = true;
	check(qcom_dp_irq(0, dp) && dp->aux_status == DP_INTR_AUX_XFER_DONE,
	      "AUX completion is delivered alongside masked stream readiness");
	check(fixture->ahb[REG_DP_INTR_STATUS2 / 4] ==
		(DP_INTR_READY_FOR_VIDEO | DP_INTR_IDLE_PATTERN_SENT),
	      "the AUX ISR leaves polled stream completion status untouched");
	check(fixture->ahb[REG_DP_INTR_STATUS5 / 4] == DP_MST_VCPF_IRQS,
	      "the AUX ISR leaves polled VCPF completion status untouched");
	fixture->ahb[REG_DP_INTR_STATUS / 4] = DP_AUX_IRQS << DP_INTR_MASK_SHIFT;
	check(!qcom_dp_irq(0, dp) && fixture->ahb[REG_DP_INTR_STATUS2 / 4] ==
		(DP_INTR_READY_FOR_VIDEO | DP_INTR_IDLE_PATTERN_SENT),
	      "masked readiness alone neither claims an interrupt nor consumes IDLE");
	qcom_dp_ack_ahb(dp, REG_DP_INTR_STATUS2, DP_STREAM_IRQS,
			DP_INTR_IDLE_PATTERN_SENT);
	check(fixture->ahb[REG_DP_INTR_STATUS2 / 4] ==
		(DP_INTR_IDLE_PATTERN_SENT << DP_INTR_ACK_SHIFT),
	      "the stream poller acknowledges IDLE without enabling a source IRQ");
	fixture->ahb[REG_DP_INTR_STATUS2 / 4] = DP_INTR_READY_FOR_VIDEO |
		(DP_INTR_READY_FOR_VIDEO << DP_INTR_MASK_SHIFT);
	check(qcom_dp_irq(0, dp) && fixture->ahb[REG_DP_INTR_STATUS2 / 4] ==
		((DP_INTR_READY_FOR_VIDEO << DP_INTR_ACK_SHIFT) |
		 (DP_INTR_READY_FOR_VIDEO << DP_INTR_MASK_SHIFT)),
	      "an enabled stream IRQ preserves the other stream masks while acknowledging");
	dp->aux_busy = false;
	dp->link_probed = false;
	check(qcom_dp_events_physical_change(dp, DP_HPD_PLUG),
	      "a PLUG before sink discovery starts link setup");
	dp->link_probed = true;
	check(!qcom_dp_events_physical_change(dp, DP_HPD_PLUG) &&
	      !qcom_dp_events_physical_change(dp, DP_HPD_PLUG | DP_HPD_IRQ),
	      "a duplicate PLUG for a probed connection keeps the active link");
	check(qcom_dp_events_physical_change(dp, DP_HPD_PLUG | DP_HPD_REPLUG) &&
	      qcom_dp_events_physical_change(dp, DP_HPD_UNPLUG),
	      "REPLUG and UNPLUG still rebuild the link");
	dp->link_probed = false;
	free(fixture);
}

struct phase_fixture;

struct phase_clock {
	clk_hw hw;
	clk lease;
	struct phase_fixture *fixture;
	uint64_t rate;
	unsigned int index;
	unsigned int attempts;
	bool fail;
	bool on;
};

struct phase_fixture {
	qcom_dp dp;
	device dev;
	struct phase_clock clocks[6];
	uint32_t link[4];
	unsigned int disable_order[16];
	unsigned int disabled;
	bool source_live;
};

static int phase_enable(clk_hw *hw)
{
	struct phase_clock *clock = hw->private;
	struct phase_fixture *fixture = clock->fixture;

	clock->attempts++;
	if (clock->index >= 2 && !fixture->source_live)
		return EBUSY;
	if (clock->index == 4 && !clock->rate)
		return EINVAL;
	if (clock->fail)
		return EIO;
	clock->on = true;
	return 0;
}

static void phase_disable(clk_hw *hw)
{
	struct phase_clock *clock = hw->private;
	struct phase_fixture *fixture = clock->fixture;

	clock->on = false;
	if (fixture->disabled < ARRAY_SIZE(fixture->disable_order))
		fixture->disable_order[fixture->disabled++] = clock->index;
}

static int phase_set_rate(clk_hw *hw, uint64_t rate, uint64_t parent_rate)
{
	struct phase_clock *clock = hw->private;

	(void)parent_rate;
	if (!clock->fixture->source_live)
		return EBUSY;
	clock->rate = rate;
	return 0;
}

static const clk_ops phase_ops = {
	.enable = phase_enable,
	.disable = phase_disable,
	.set_rate = phase_set_rate,
};

static void clock_phase_tests(void)
{
	static const char * const names[] = {
		"core_iface", "core_aux", "ctrl_link", "ctrl_link_iface",
		"stream_pixel", "stream_1_pixel",
	};
	struct phase_fixture *fixture = zalloc(sizeof(*fixture));
	qcom_dp *dp;
	clk borrowed;
	unsigned int attempts;

	check(fixture != NULL, "allocate the DP source clock lifecycle fixture");
	if (!fixture)
		return;
	dp = &fixture->dp;
	strlcpy(fixture->dev.id, "dp-phase-fixture", sizeof(fixture->dev.id));
	dp->dev = &fixture->dev;
	dp->link_regs = (qcom_dp_region) {
		.base = (uint8_t *)fixture->link, .length = sizeof(fixture->link),
	};
	dp->clock_count = ARRAY_SIZE(names);
	for (unsigned int i = 0; i < ARRAY_SIZE(names); i++) {
		struct phase_clock *clock = &fixture->clocks[i];

		clock->fixture = fixture;
		clock->index = i;
		clock->hw = (clk_hw) { .name = names[i], .ops = &phase_ops,
			.private = clock };
		clock->lease = (clk) { .hw = &clock->hw };
		dp->clocks[i] = &clock->lease;
		dp->clock_phase[i] = qcom_dp_clock_phase_for_name(names[i]);
	}
	borrowed = (clk) { .hw = &fixture->clocks[0].hw };
	check(!clk_prepare_enable(&borrowed) &&
	      !qcom_dp_enable_clocks(dp, QCOM_DP_CLOCK_CORE) &&
	      dp->clock_enabled == 3 && !fixture->clocks[2].attempts &&
	      !fixture->clocks[4].attempts && !fixture->clocks[5].attempts,
	      "power AUX core access while PHY-derived and unused stream clocks stay off");
	check(qcom_dp_enable_clocks(dp, QCOM_DP_CLOCK_LINK) == EAGAIN &&
	      !fixture->clocks[2].attempts,
	      "reject link gates before their PHY clock source is powered");
	fixture->source_live = true;
	dp->phy_powered = true;
	fixture->clocks[3].fail = true;
	check(qcom_dp_enable_clocks(dp, QCOM_DP_CLOCK_LINK) == EIO &&
	      dp->clock_enabled == 3 && !fixture->clocks[2].on &&
	      !fixture->clocks[2].lease.enable_count &&
	      !fixture->clocks[2].lease.prepare_count && fixture->clocks[0].on,
	      "unwind a partial link enable without consuming core ownership");
	fixture->clocks[3].fail = false;
	check(!qcom_dp_enable_clocks(dp, QCOM_DP_CLOCK_LINK),
	      "retry link gates after restoring the PHY source");
	attempts = fixture->clocks[2].attempts;
	check(!qcom_dp_enable_clocks(dp, QCOM_DP_CLOCK_LINK) &&
	      fixture->clocks[2].attempts == attempts &&
	      qcom_dp_enable_clocks(dp, QCOM_DP_CLOCK_STREAM0) == EAGAIN,
	      "keep phase enable idempotent and wait for training before pixel admission");
	dp->trained = true;
	check(!clk_set_rate(dp->clocks[4], 74250000) &&
	      !qcom_dp_enable_clocks(dp, QCOM_DP_CLOCK_STREAM0) &&
	      fixture->clocks[4].on && !fixture->clocks[5].attempts,
	      "enable only the active pixel stream after its mode rate is set");
	fixture->disabled = 0;
	qcom_dp_mainlink_disable(dp);
	check(fixture->disabled == 3 && fixture->disable_order[0] == 4 &&
	      fixture->disable_order[1] == 3 && fixture->disable_order[2] == 2 &&
	      dp->clock_enabled == 3 && !dp->trained,
	      "stop pixel and link gates before PHY teardown while AUX remains powered");
	qcom_dp_disable_clocks(dp, QCOM_DP_CLOCK_CORE);
	fixture->clocks[1].fail = true;
	check(qcom_dp_enable_clocks(dp, QCOM_DP_CLOCK_CORE) == EIO &&
	      !dp->clock_enabled && fixture->clocks[0].hw.enable_count == 1 &&
	      borrowed.enable_count == 1,
	      "preserve another consumer clock lease across partial core rollback");
	fixture->clocks[1].fail = false;
	qcom_dp_disable_clocks(dp, QCOM_DP_CLOCK_CORE);
	clk_disable_unprepare(&borrowed);
	check(!fixture->clocks[0].on && !fixture->clocks[0].hw.enable_count &&
	      qcom_dp_clock_phase_for_name("link_clk_src") == QCOM_DP_CLOCK_LINK &&
	      qcom_dp_clock_phase_for_name("strm0_pixel_clk") == QCOM_DP_CLOCK_STREAM0 &&
	      qcom_dp_clock_phase_for_name("strm1_pixel_clk") == QCOM_DP_CLOCK_STREAM1,
	      "retire exact clock leases and accept downstream clock group names");
	free(fixture);
}

static int graph_endpoint(fdt tree, const char *path, unsigned int id,
			  uint32_t phandle, uint32_t remote)
{
	char name[16];
	int node = of_path_offset(tree, path), ports, port, endpoint;

	if (node < 0)
		return EINVAL;
	ports = of_subnode_offset(tree, node, "ports");
	if (ports < 0)
		ports = fdt_add_subnode(tree, node, "ports");
	if (ports < 0 || fdt_setprop_u32(tree, ports, "#address-cells", 1) ||
	    fdt_setprop_u32(tree, ports, "#size-cells", 0))
		return EINVAL;
	snprintf(name, sizeof(name), "port@%u", id);
	port = fdt_add_subnode(tree, ports, name);
	if (port < 0 || fdt_setprop_u32(tree, port, "reg", id))
		return EINVAL;
	endpoint = fdt_add_subnode(tree, port, "endpoint");
	if (endpoint < 0 || fdt_setprop_u32(tree, endpoint, "phandle", phandle) ||
	    fdt_setprop_u32(tree, endpoint, "remote-endpoint", remote))
		return EINVAL;
	return 0;
}

static int graph_fixture(fdt tree)
{
	static const struct {
		const char *name;
		const char *compatible;
	} nodes[] = {
		{ "displayport", "qcom,sm8750-dp" },
		{ "phy", "qcom,sm8750-qmp-usb3-dp-phy" },
		{ "usb", "snps,dwc3" },
		{ "bridge", "lontium,lt8712sx" },
		{ "usb-connector", "usb-c-connector" },
		{ "display-connector", "usb-c-connector" },
	};

	if (fdt_create_empty_tree(tree, 8192))
		return EINVAL;
	for (unsigned int i = 0; i < ARRAY_SIZE(nodes); i++) {
		int node = fdt_add_subnode(tree, 0, nodes[i].name);

		if (node < 0 || fdt_setprop_string(tree, node, "compatible",
						  nodes[i].compatible))
			return EINVAL;
	}
	CHKRET(graph_endpoint(tree, "/displayport", 1, 1, 2));
	CHKRET(graph_endpoint(tree, "/phy", 2, 2, 1));
	CHKRET(graph_endpoint(tree, "/phy", 0, 3, 4));
	CHKRET(graph_endpoint(tree, "/bridge", 0, 4, 3));
	CHKRET(graph_endpoint(tree, "/phy", 1, 5, 6));
	CHKRET(graph_endpoint(tree, "/usb", 1, 6, 5));
	CHKRET(graph_endpoint(tree, "/usb", 0, 7, 8));
	CHKRET(graph_endpoint(tree, "/usb-connector", 0, 8, 7));
	return graph_endpoint(tree, "/display-connector", 1, 9, 3);
}

static void graph_tests(void)
{
	fdt tree = malloc(8192);
	const qcom_dp_variant variant = { 0 };
	device dev = { .id = "dp-event-graph" };
	qcom_dp *dp = zalloc(sizeof(*dp));
	of_node connector = { .fdt = &tree };
	display_dp_event_source *source = NULL;
	display_dp_event event = {
		.orientation = DISPLAY_DP_ORIENTATION_NORMAL,
		.lanes = 2, .active = true, .hpd = true,
	};
	int endpoint, error = tree && dp ? graph_fixture(tree) : ENOMEM;

	check(!error, "construct directional combo PHY graph");
	if (error)
		goto out;
	dev.of = (of_node) { .fdt = &tree,
		.node = of_path_offset(tree, "/displayport") };
	dp->dev = &dev;
	dp->variant = &variant;
	dp->source_lanes = 4;
	connector.node = of_path_offset(tree, "/usb-connector");
	source = display_dp_event_source_register(&connector);
	check(source && !qcom_dp_events_init(dp) && !dp->virtual_hpd && !dp->events,
	      "stop at a fixed DP bridge without selecting a USB controller connector");
	if (dp->events_initialized)
		check(!qcom_dp_events_stop(dp), "release the fixed-output graph fixture");
	if (source)
		display_dp_event_source_unregister(source);
	source = NULL;
	endpoint = of_node_offset_by_phandle(tree, 3);
	check(!fdt_setprop_inplace_u32(tree, endpoint, "remote-endpoint", 9) &&
	      qcom_dp_events_init(dp) == EPROBE_DEFER,
	      "follow DP input two to physical output zero and defer for its provider");
	connector.node = of_path_offset(tree, "/display-connector");
	source = display_dp_event_source_register(&connector);
	check(source && !qcom_dp_events_init(dp) && dp->virtual_hpd && dp->events &&
	      !display_dp_event_publish(source, &event) && qcom_dp_events_connected(dp) &&
	      dp->source_lanes == 2,
	      "subscribe to the forward USB-C connector and preserve its HPD lane lease");
	if (dp->events_initialized)
		check(!qcom_dp_events_stop(dp), "drain the virtual HPD graph subscription");
	if (source)
		display_dp_event_source_unregister(source);
	source = NULL;
	check(!fdt_setprop_inplace_u32(tree, endpoint, "remote-endpoint", 1) &&
	      qcom_dp_events_init(dp) == ELOOP,
	      "reject a malformed forward cycle back to the DP controller");
	endpoint = of_node_offset_by_phandle(tree, 1);
	check(!fdt_setprop_inplace_u32(tree, endpoint, "remote-endpoint", 5) &&
	      qcom_dp_events_init(dp) == EPROTO && !dp->events,
	      "reject DP entering the combo PHY through its USB input");
out:
	if (dp && dp->events_initialized)
		(void)qcom_dp_events_stop(dp);
	if (source)
		display_dp_event_source_unregister(source);
	free(dp);
	free(tree);
}

static int mst_selftest(void)
{
	struct mst_fixture *fixture = zalloc(sizeof(*fixture));
	struct display_dp_mst_payload payload = {
		.pbn = 532, .vcpi = 1, .start_slot = 1, .slots = 14, .port = 1,
	};
	uint8_t edid[128];
	uint8_t command = DISPLAY_DP_MST_LINK_ADDRESS;
	uint8_t wrong_enable = 0x02, wire[DISPLAY_DP_MST_CHUNK_SIZE];
	uint8_t truncated = 0x10;
	struct display_dp_mst_header header = {
		.route.lct = 1, .first = true, .last = true,
	};
	size_t used;
	bool content = true;
	unsigned int i;
	int error;

	passed = failed = 0;
	graph_tests();
	clock_phase_tests();
	gated_access_checks();
	codec_checks();
	source_checks();
	mainlink_checks();
	stream_tu_checks();
	if (!fixture)
		return ENOMEM;
	fixture->aux = (display_dp_aux) {
		.dev = &fixture->dev, .name = "mst-fixture",
		.ops = &fixture_ops, .private = fixture,
	};
	error = display_dp_aux_register(&fixture->aux);
	check(!error, "register an isolated AUX branch transport");
	if (error)
		goto out;
	display_dp_mst_init(&fixture->mst, &fixture->aux);
	check(display_dp_aux_transfer(&fixture->aux, DISPLAY_DP_AUX_NATIVE_WRITE,
			0x111, &wrong_enable, 1) == 1 &&
		display_dp_mst_encode_chunk(&header, &command, 1, wire,
			sizeof(wire), &used) == 0 &&
		display_dp_aux_transfer(&fixture->aux, DISPLAY_DP_AUX_NATIVE_WRITE,
			0x1000, wire, used) < 0,
		"reject sideband traffic when MST_EN is not set");
	fixture->enabled = true;
	check(display_dp_aux_transfer(&fixture->aux, DISPLAY_DP_AUX_NATIVE_WRITE,
			0x1000, &truncated, 1) == -EPROTO,
		"reject a truncated initial sideband header");
	fixture->enabled = false;
	fixture->no_mst_cap = true;
	check(display_dp_mst_enable(&fixture->mst, false) == ENOTSUP &&
	      !fixture->mst.enabled && !fixture->enabled && !fixture->table_writes,
	      "leave an unadvertised optional topology available for SST");
	fixture->reject_mst_cap = true;
	check(!display_dp_mst_enable(&fixture->mst, true) && fixture->enabled &&
	      !display_dp_mst_discover(&fixture->mst),
	      "enable and discover a required topology without MSTM_CAP access");
	fixture->reject_mst_cap = false;
	check(!display_dp_mst_disable(&fixture->mst) && !fixture->enabled,
	      "retire the required topology without MSTM_CAP");
	fixture->no_mst_cap = false;
	fixture->reply_timeouts = 32;
	fixture->fail_disable = true;
	check(display_dp_mst_enable(&fixture->mst, false) == ETIMEDOUT &&
	      !fixture->mst.enabled && fixture->enabled,
	      "do not retain enabled state after an unrolled initialization failure");
	fixture->reply_timeouts = 0;
	fixture->fail_disable = false;
	check(!display_dp_mst_enable(&fixture->mst, false) && fixture->mst.enabled,
	      "retry MST initialization after the branch becomes reachable");
	check(!display_dp_mst_disable(&fixture->mst) && !fixture->enabled,
	      "retire the retried MST initialization");
	fixture->local_slots = 31;
	fixture->branch_slots = 31;
	fixture->clear_requests = 0;
	check(!display_dp_mst_enable(&fixture->mst, false) && fixture->enabled,
	      "enable MST and clear the real branch payload table");
	{
		uint8_t up_body = 0x02, up_wire[DISPLAY_DP_MST_CHUNK_SIZE];
		struct display_dp_mst_header up_header = {
			.route.lct = 1, .first = true, .last = true,
		};
		struct display_dp_mst_header ack_header;
		size_t up_used, ack_header_size;
		bool changed;

		check(!display_dp_mst_encode_chunk(&up_header, &up_body, 1,
				up_wire, sizeof(up_wire), &up_used),
			"encode an upstream connection status request");
		memcpy(fixture->up_request, up_wire, up_used);
		fixture->up_request_size = up_used;
		fixture->up_reply_size = 0;
		fixture->up_request_ready = true;
		check(!display_dp_mst_poll(&fixture->mst, &changed) && changed &&
			fixture->up_reply_size &&
			!display_dp_mst_decode_chunk(fixture->up_reply,
				fixture->up_reply_size, &ack_header, &ack_header_size) &&
			ack_header.broadcast && !ack_header.path && ack_header.route.lct == 1 &&
			ack_header.lcr == 6,
			"ACK upstream status from the local primary branch route");
		up_header.route.lct = 3;
		up_header.route.rad[0] = 0xa5;
		check(!display_dp_mst_encode_chunk(&up_header, &up_body, 1,
				up_wire, sizeof(up_wire), &up_used),
			"encode an upstream request with an untrusted route");
		memcpy(fixture->up_request, up_wire, up_used);
		fixture->up_request_size = up_used;
		fixture->up_reply_size = 0;
		fixture->up_request_ready = true;
		check(display_dp_mst_poll(&fixture->mst, &changed) == EPROTO &&
			!fixture->up_reply_size,
			"reject an upstream request whose route is not the primary branch");
	}
	check(!fixture->local_slots && !fixture->branch_slots && fixture->clear_requests,
	      "clear stale local and branch payload state during enable");
	check(!display_dp_mst_discover(&fixture->mst) &&
	      fixture->mst.root.port_count == 3 &&
	      fixture->mst.root.ports[0].input &&
	      fixture->mst.root.ports[1].number == 1 &&
	      fixture->mst.root.ports[1].available_pbn == 2520,
	      "discover multiple branch ports through fragmented LINK_ADDRESS replies");
	check(memcmp(fixture->mst.root.ports[1].guid,
		      fixture->mst.root.ports[2].guid, sizeof(fixture->mst.root.ports[1].guid)) != 0,
	      "discover two independent terminal ports with distinct GUIDs");
	fixture->unplug_first = true;
	check(!display_dp_mst_discover(&fixture->mst) &&
		      !fixture->mst.root.ports[1].plugged,
	      "retain a boot-disconnected terminal as unavailable");
	fixture->unplug_first = false;
	check(!display_dp_mst_discover(&fixture->mst) &&
		      fixture->mst.root.ports[1].plugged,
	      "rediscover a terminal after it is replugged");
	check(!display_dp_mst_port_power(&fixture->mst, 1, true),
	      "power the selected downstream PHY through its branch request");
	error = display_dp_mst_read_edid(&fixture->mst, 1, 0, edid);
	check(!error && fixture->reads == 1,
	      "read remote EDID through a fragmented I2C sideband reply");
	if (!error) {
		for (i = 0; i < sizeof(edid); i++)
			content &= edid[i] == (i ^ 0x5a);
		check(content, "preserve every byte across remote EDID reply chunks");
	}
	fixture->fail_edid = true;
	memset(edid, 0xa5, sizeof(edid));
	check(display_dp_mst_read_edid(&fixture->mst, 1, 0, edid) == EREMOTEIO,
	      "report a failed EDID transfer without inspecting its output buffer");
	fixture->fail_edid = false;
	check(!display_dp_mst_payload_prepare(&fixture->mst, &payload) &&
	      payload.local && !payload.remote && fixture->local_slots == 14,
	      "stage local timeslots before ACT and remote allocation");
	fixture->service_timeouts = 1;
	fixture->reply_timeouts = 1;
	fixture->ack_timeouts = 1;
	check(!display_dp_mst_payload_complete(&fixture->mst, &payload) &&
	      payload.remote && fixture->allocations == 1,
	      "finish payload allocation only after ACT handled and branch ACK");
	check(!fixture->service_timeouts && !fixture->reply_timeouts &&
	      !fixture->ack_timeouts && !fixture->removals && payload.local && payload.remote,
	      "native AUX recovery keeps one MST allocation without rollback or resending sideband");
	check(!display_dp_mst_payload_release(&fixture->mst, &payload) &&
	      !payload.local && !payload.remote && !fixture->local_slots &&
	      !fixture->mst.slots_used && !fixture->mst.vcpi_used,
	      "release remote allocation and local slot ownership");
	fixture->reject_allocation = true;
	check(!display_dp_mst_payload_prepare(&fixture->mst, &payload) &&
	      display_dp_mst_payload_complete(&fixture->mst, &payload) == EREMOTEIO,
	      "propagate an explicit remote payload NAK");
	check(!display_dp_mst_payload_release(&fixture->mst, &payload) &&
	      fixture->removals == 2 && !fixture->mst.slots_used,
	      "undo an ambiguous remote allocation after failure");
	check(!fixture->invalid && !display_dp_mst_disable(&fixture->mst) &&
	      !fixture->enabled, "disable MST without leaving a fabricated active stream");
	check(!display_dp_aux_unregister(&fixture->aux), "retire the isolated AUX fixture");
out:
	free(fixture);
	log_info("DP MST protocol self test done: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(dp_mst, "dp-mst", "DisplayPort MST sideband and payloads",
			 mst_selftest, SELFTEST_DEFAULT);

static int mst_port_selftest(void)
{
	static const qcom_dp_variant variant = { .mst = true };
	static const struct {
		uint8_t requested, selected;
		bool unplugged, valid_edid, no_mst_cap, mode_on_second;
		bool reject_powerdown, retry_shutdown, ambiguous_powerup;
	} cases[] = {
		{ .selected = 1, .valid_edid = true },
		{ .selected = 1, .valid_edid = true, .no_mst_cap = true },
		{ .requested = 2, .selected = 2, .valid_edid = true },
		{ .selected = 2, .valid_edid = true, .mode_on_second = true },
		{ .selected = 2, .valid_edid = true, .mode_on_second = true,
		  .reject_powerdown = true },
		{ .selected = 1, .valid_edid = true, .reject_powerdown = true,
		  .retry_shutdown = true },
		{ .requested = 1, .valid_edid = true, .ambiguous_powerup = true },
		{ .requested = 3, .valid_edid = true },
		{ .requested = 1, .unplugged = true, .valid_edid = true },
		{ .requested = 2 },
	};
	struct mst_fixture *fixture = zalloc(sizeof(*fixture));
	qcom_dp *dp = zalloc(sizeof(*dp));
	int error = 0;

	passed = failed = 0;
	if (!fixture || !dp) {
		error = ENOMEM;
		goto out;
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(cases); i++) {
		bool read_edid = (cases[i].selected || !cases[i].valid_edid) &&
			!cases[i].ambiguous_powerup;
		unsigned int attempts = read_edid;

		if (cases[i].mode_on_second ||
		    (cases[i].reject_powerdown && !cases[i].retry_shutdown))
			attempts = 2;
		unsigned int expected_port = 0;
		bool selected;

		if (read_edid)
			expected_port = cases[i].requested ?: cases[i].selected;

		memzero(fixture, sizeof(*fixture));
		memzero(dp, sizeof(*dp));
		fixture->valid_edid = cases[i].valid_edid;
		fixture->no_mst_cap = cases[i].no_mst_cap;
		fixture->mode_port = cases[i].mode_on_second ? 2 : 0;
		fixture->timeout_powerup_reply = cases[i].ambiguous_powerup;
		fixture->power_down_naks = cases[i].reject_powerdown +
			(cases[i].ambiguous_powerup ? 2 : 0);
		fixture->unplug_first = cases[i].unplugged;
		fixture->aux = (display_dp_aux) {
			.dev = &fixture->dev, .name = "mst-port-fixture",
			.ops = &fixture_ops, .private = fixture,
		};
		error = display_dp_aux_register(&fixture->aux);
		check(!error, "register terminal selection AUX transport");
		if (error)
			goto out;
		dp->variant = &variant;
		dp->dev = &fixture->dev;
		dp->ahb.length = REG_DP_INTR_STATUS5 + sizeof(uint32_t);
		dp->link_regs.length = REG_DP_MST_ACT + sizeof(uint32_t);
		display_dp_mst_init(&dp->mst, &fixture->aux);
		dp->aux_registered = true;
		check(!qcom_dp_mst_probe(dp) && !fixture->enabled && !fixture->table_writes,
		      "keep SST outputs outside MST topology probing");
		dp->mst_only = true;
		dp->mst_preferred_port = cases[i].requested;
		error = qcom_dp_mst_probe(dp);
		selected = error == ENODEV && !dp->mst_port_powered;
		if (cases[i].selected)
			selected = !error && dp->mst_port == cases[i].selected;
		check(selected,
		      "probe the requested terminal without selecting another port");
		if (cases[i].ambiguous_powerup) {
			check(error == ENODEV && fixture->reads == 0 && fixture->power_ups == 1 &&
			      fixture->power_downs == 1 && fixture->powered_ports &&
			      dp->mst_powered_ports,
			      "retain cleanup after an ambiguous power-up failure");
		} else {
			check(fixture->reads == attempts && fixture->edid_port == expected_port,
			      "read EDID only from the admitted terminal");
			check(fixture->power_ups == attempts &&
			      fixture->powered_port == expected_port &&
			      fixture->power_downs == attempts - !!cases[i].selected,
			      "retain selected PHY power or roll back invalid EDID");
		}
		error = qcom_dp_mst_shutdown(dp);
		if (cases[i].ambiguous_powerup) {
			check(error == EREMOTEIO && fixture->powered_ports &&
			      dp->mst_powered_ports,
			      "retain ambiguous cleanup after a power-down NAK");
			error = qcom_dp_mst_shutdown(dp);
			check(!error && !fixture->powered_ports &&
			      !dp->mst_powered_ports,
			      "finish ambiguous cleanup on the second shutdown");
		} else if (cases[i].retry_shutdown) {
			check(error == EREMOTEIO && fixture->powered_ports &&
			      dp->mst_powered_ports,
			      "retain a selected port after a power-down NAK");
			error = qcom_dp_mst_shutdown(dp);
		}
		check(!error && !dp->mst_port_powered && !fixture->enabled &&
		      !fixture->powered_ports &&
		      fixture->power_downs >= fixture->power_ups,
		      "shutdown releases all terminal PHY power and branch state");
		if (error)
			goto out;
		error = display_dp_aux_unregister(&fixture->aux);
		check(!error && !fixture->invalid, "retire a valid terminal selection exchange");
		if (error)
			goto out;
		dp->aux_registered = false;
	}
	memzero(fixture, sizeof(*fixture));
	memzero(dp, sizeof(*dp));
	fixture->aux = (display_dp_aux) {
		.dev = &fixture->dev, .name = "mst-link-loss-fixture",
		.ops = &fixture_ops, .private = fixture,
	};
	error = display_dp_aux_register(&fixture->aux);
	if (error)
		goto out;
	dp->variant = &variant;
	dp->dev = &fixture->dev;
	dp->aux_registered = true;
	dp->mst_only = true;
	dp->ahb.length = REG_DP_INTR_STATUS5 + sizeof(uint32_t);
	dp->link_regs.length = REG_DP_MST_ACT + sizeof(uint32_t);
	display_dp_mst_init(&dp->mst, &fixture->aux);
	error = display_dp_mst_enable(&dp->mst, true);
	if (!error)
		error = qcom_dp_mst_port_power(dp, 1, true);
	if (!error)
		error = qcom_dp_mst_port_power(dp, 2, true);
	if (error)
		goto out;
	dp->mst_port = 1;
	dp->mst_port_powered = true;
	dp->streams[0] = (qcom_dp_stream) {
		.mst_port = 2, .port_powered = true, .streaming = true,
		.payload = { .port = 2, .local = true, .remote = true },
	};
	/* The third bit models an ambiguous power-up that also awaits checked cleanup. */
	dp->mst_powered_ports |= BIT(3);
	fixture->powered_ports |= BIT(3);
	qcom_dp_mst_link_lost(dp);
	check(dp->mst_powered_ports == (BIT(1) | BIT(2) | BIT(3)) && !dp->mst_port_powered &&
	      !dp->streams[0].port_powered && !dp->streams[0].streaming &&
	      !dp->streams[0].payload.local && !dp->streams[0].payload.remote,
	      "link loss clears remote stream state but keeps powered-port cleanup obligations");
	error = qcom_dp_mst_shutdown(dp);
	check(error == ENODEV && dp->mst_powered_ports == (BIT(1) | BIT(2) | BIT(3)) &&
	      fixture->powered_ports == (BIT(1) | BIT(2) | BIT(3)),
	      "a failed post-link-loss power-down keeps ordinary and ambiguous obligations");
	error = display_dp_mst_enable(&dp->mst, true);
	if (!error)
		error = qcom_dp_mst_shutdown(dp);
	check(!error && !dp->mst_powered_ports && !fixture->powered_ports && !fixture->enabled,
	      "shutdown after link recovery completes checked powered-port cleanup");
	if (error)
		goto out;
	error = display_dp_aux_unregister(&fixture->aux);
	if (error)
		goto out;
	dp->aux_registered = false;
	{
		qcom_dp_stream *stream = &dp->streams[0];

		dp->mst_only = true;
		dp->mst_port_powered = true;
		dp->mst_port = 1;
		dp->mst.root.port_count = 3;
		dp->mst.root.ports[0] = (struct display_dp_mst_port) { .input = true };
		dp->mst.root.ports[1] = (struct display_dp_mst_port) {
			.number = 1, .peer_type = 4, .plugged = true,
		};
		dp->mst.root.ports[2] = (struct display_dp_mst_port) {
			.number = 2, .peer_type = 4, .plugged = true,
		};
		stream->dev = &fixture->dev;
		stream->mst_port = 1;
		stream->requested_port = 0;
		stream->identity_dirty = false;
		check(!qcom_dp_mst_probe(dp) && stream->mst_port == 2 &&
			      stream->identity_dirty,
		      "reassign a stream to the other terminal after port topology changes");
	}
	{
		char first[DISPLAY_RECORD_CONNECTOR_KEY_MAX];
		char second[DISPLAY_RECORD_CONNECTOR_KEY_MAX];
		struct display_dp_mst_port *port = &dp->mst.root.ports[0];

		dp->mst.root.port_count = 1;
		*port = (struct display_dp_mst_port) { .number = 1, .peer_type = 4 };
		memset(port->guid, 0x11, sizeof(port->guid));
		check(!qcom_dp_mst_connector_key(dp, 1, first, sizeof(first)),
		      "publish an MST connector key only after selecting its terminal port");
		memset(port->guid, 0x22, sizeof(port->guid));
		check(!qcom_dp_mst_connector_key(dp, 1, second, sizeof(second)) &&
		      strcmp(first, second),
		      "replace an MST connector identity when the same port gets a new terminal GUID");
	}
	dp->mst_preferred_port = 16;
	fixture->reads = fixture->power_ups = 0;
	check(qcom_dp_mst_probe(dp) == EINVAL, "reject ports outside the sideband nibble");
	check(!fixture->reads && !fixture->power_ups,
	      "reject invalid terminal selection before touching AUX");
out:
	log_info("DP MST terminal self test: %u passed, %u failed", passed, failed);
	if (dp && dp->aux_registered)
		return error ?: EIO;
	free(dp);
	free(fixture);
	return error ?: (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(dp_mst_port, "dp-mst-port", "DisplayPort MST terminal selection",
			 mst_port_selftest, SELFTEST_DEFAULT);

static int link_plan_selftest(void)
{
	qcom_dp *dp = zalloc(sizeof(*dp));
	struct qcom_dp_link_candidate candidates[DP_MAX_LINK_CANDIDATES] = { 0 };
	display_timing mode = { .clock_khz = 148500 };
	display_timing low = { .clock_khz = 65000 };
	display_timing high = { .clock_khz = 600000 };
	bool valid = true, unique = true;
	size_t count;

	passed = failed = 0;
	if (!dp)
		return ENOMEM;
	dp->source_lanes = 2;
	dp->source_max_rate_khz = 540000;
	dp->sink.max_lanes = 4;
	dp->sink.max_rate_khz = 540000;
	count = qcom_dp_build_link_candidates(dp, &mode, candidates);
	check(count == 3, "retain every legal 1080p training fallback");
	check(count && candidates[0].lanes == 2 && candidates[0].rate == 540000,
	      "start with the full two-lane contract and highest shared rate");
	check(count > 1 && candidates[1].lanes == 2 && candidates[1].rate == 270000,
	      "reduce rate before reducing the available lane count");
	check(count > 2 && candidates[2].lanes == 1 && candidates[2].rate == 540000,
	      "retain a reduced-lane fallback with sufficient bandwidth");
	for (size_t i = 0; i < count; i++) {
		valid &= candidates[i].lanes <= dp->source_lanes &&
			 candidates[i].rate <= dp->source_max_rate_khz &&
			 qcom_dp_mode_fits(mode.clock_khz, candidates[i].rate, candidates[i].lanes);
		for (size_t j = 0; j < i; j++)
			unique &= candidates[i].lanes != candidates[j].lanes ||
				  candidates[i].rate != candidates[j].rate;
	}
	check(valid, "do not invent bandwidth or exceed the Type-C contract");
	check(unique, "retain each link tuple only once");
	count = qcom_dp_build_link_candidates(dp, &low, candidates);
	check(count == 5 && candidates[0].lanes == 2 && candidates[0].rate == 540000,
	      "keep the negotiated training ceiling for a lower pixel rate");
	dp->source_lanes = 1;
	count = qcom_dp_build_link_candidates(dp, &mode, candidates);
	check(count == 1 && candidates[0].lanes == 1 && candidates[0].rate == 540000,
	      "honor a one-lane source ceiling");
	dp->source_lanes = 4;
	dp->sink.max_lanes = 1;
	count = qcom_dp_build_link_candidates(dp, &mode, candidates);
	check(count == 1 && candidates[0].lanes == 1 && candidates[0].rate == 540000,
	      "honor the sink lane ceiling independently of the source");
	dp->sink.max_lanes = 4;
	dp->source_lanes = 2;
	dp->source_max_rate_khz = 270000;
	count = qcom_dp_build_link_candidates(dp, &mode, candidates);
	check(count == 1 && candidates[0].lanes == 2 && candidates[0].rate == 270000,
	      "honor the source rate ceiling");
	dp->source_lanes = 4;
	dp->source_max_rate_khz = 540000;
	dp->sink.max_rate_khz = 270000;
	count = qcom_dp_build_link_candidates(dp, &mode, candidates);
	check(count == 3 && candidates[0].lanes == 4 && candidates[0].rate == 270000 &&
	      candidates[1].lanes == 4 && candidates[1].rate == 162000 &&
	      candidates[2].lanes == 2 && candidates[2].rate == 270000,
	      "preserve descending-rate fallbacks under a lower sink ceiling");
	dp->source_lanes = 2;
	dp->sink.max_rate_khz = 540000;
	check(!qcom_dp_build_link_candidates(dp, &high, candidates),
	      "reject a mode exceeding every available link tuple");
	dp->source_max_rate_khz = 432000;
	dp->sink.use_rate_table = true;
	dp->sink.supported_rate_count = 4;
	dp->sink.supported_rates_khz[0] = 216000;
	dp->sink.supported_rates_khz[1] = 432000;
	dp->sink.supported_rates_khz[2] = 432000;
	dp->sink.supported_rates_khz[3] = 162000;
	count = qcom_dp_build_link_candidates(dp, &mode, candidates);
	check(count == 1 && candidates[0].lanes == 2 && candidates[0].rate == 432000,
	      "use unsorted explicit rates without duplicating their tuples");
	dp->sink.supported_rate_count = 1;
	check(!qcom_dp_build_link_candidates(dp, &mode, candidates),
	      "do not substitute standard rates for an explicit unsupported rate table");
	dp->source_lanes = 0;
	check(!qcom_dp_build_link_candidates(dp, &mode, candidates),
	      "do not train without an available source lane");
	check(!qcom_dp_build_link_candidates(NULL, &mode, candidates) &&
	      !qcom_dp_build_link_candidates(dp, NULL, candidates) &&
	      !qcom_dp_build_link_candidates(dp, &mode, NULL),
	      "reject missing link planning inputs");
	free(dp);
	log_info("DP link plan self test: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(dp_link_plan, "dp-link-plan", "DisplayPort link training order",
			 link_plan_selftest, SELFTEST_DEFAULT);

static int pixel_gating_selftest(void)
{
	struct pixel_fixture {
		qcom_dp dp;
		uint32_t link[0x600 / 4], saved_link[0x600 / 4];
		uint32_t p0[DP_P0_MIN_SIZE / 4], saved_p0[DP_P0_MIN_SIZE / 4];
	} *f = zalloc(sizeof(*f));
	const qcom_dp_variant variant = { .wide_bus = true };
	const display_timing mode = {
		.clock_khz = 148500,
		.hdisplay = 1920, .hsync_start = 2008, .hsync_end = 2052, .htotal = 2200,
		.vdisplay = 1080, .vsync_start = 1084, .vsync_end = 1089, .vtotal = 1125,
	};
	const uint32_t phases = BIT(QCOM_DP_CLOCK_CORE) | BIT(QCOM_DP_CLOCK_LINK) |
				BIT(QCOM_DP_CLOCK_STREAM0);
	qcom_dp *dp;

	passed = failed = 0;
	check(f != NULL, "allocate isolated link and pixel clock domains");
	if (!f)
		return ENOMEM;
	dp = &f->dp;
	dp->variant = &variant;
	dp->selected_rate_khz = 540000;
	dp->selected_lanes = 4;
	dp->clock_phases = phases & ~BIT(QCOM_DP_CLOCK_STREAM0);
	dp->link_regs = (qcom_dp_region) {
		.base = (uint8_t *)f->link, .length = sizeof(f->link),
	};
	dp->p0 = (qcom_dp_region) { .base = (uint8_t *)f->p0, .length = sizeof(f->p0) };
	for (unsigned int i = 0; i < ARRAY_SIZE(f->p0); i++)
		f->p0[i] = 0xa5000000 | i;
	memcpy(f->saved_p0, f->p0, sizeof(f->p0));
	for (unsigned int mst = 0; mst < 2; mst++) {
		for (unsigned int width = 1; width <= 2; width++) {
			dp->pixels_per_clock = width;
			dp->mst_only = mst;
			f->link[REG_DP_CONFIGURATION_CTRL / 4] = 0;
			qcom_dp_source_link_config(dp);
			check(f->link[REG_DP_CONFIGURATION_CTRL / 4] &&
			      !memcmp(f->saved_p0, f->p0, sizeof(f->p0)),
			      "SST and MST training configure LINK without touching gated P0");
		}
	}
	dp->p0.base = NULL;
	qcom_dp_source_link_config(dp);
	check(f->link[REG_DP_CONFIGURATION_CTRL / 4] != 0,
	      "link training remains possible with an unavailable pixel register bank");
	dp->p0.base = (uint8_t *)f->p0;
	memcpy(f->saved_link, f->link, sizeof(f->link));
	for (unsigned int phase = 0; phase < 3; phase++) {
		dp->clock_phases = phases & ~BIT(phase);
		check(qcom_dp_program_stream(dp, &mode) == EAGAIN &&
		      !memcmp(f->saved_p0, f->p0, sizeof(f->p0)) &&
		      !memcmp(f->saved_link, f->link, sizeof(f->link)),
		      "stream programming requires every owning clock phase before any MMIO");
	}
	dp->clock_phases = phases;
	dp->mst_only = false;
	for (unsigned int width = 1; width <= 2; width++) {
		dp->pixels_per_clock = width;
		f->p0[MMSS_DP_INTF_CONFIG / 4] = BIT(10) |
			(width == 1 ? DP_INTF_CONFIG_DATABUS_WIDEN : 0);
		check(!qcom_dp_program_stream(dp, &mode) &&
		      f->p0[MMSS_DP_INTF_CONFIG / 4] ==
			(BIT(10) | (width == 2 ? DP_INTF_CONFIG_DATABUS_WIDEN : 0)),
		      "powered stream programming applies its width while preserving unrelated P0 bits");
	}
	dp->selected_rate_khz = 0;
	memcpy(f->saved_p0, f->p0, sizeof(f->p0));
	memcpy(f->saved_link, f->link, sizeof(f->link));
	check(qcom_dp_program_stream(dp, &mode) == EINVAL &&
	      !memcmp(f->saved_p0, f->p0, sizeof(f->p0)) &&
	      !memcmp(f->saved_link, f->link, sizeof(f->link)),
	      "reject an unselected link before division or MMIO");
	check(qcom_dp_program_stream(NULL, &mode) == EINVAL &&
	      qcom_dp_program_stream(dp, NULL) == EINVAL,
	      "reject absent stream programming inputs");
	free(f);
	log_info("DP pixel gating self test: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(dp_pixel_gating, "dp-pixel-gating", "DisplayPort pixel clock ownership",
			 pixel_gating_selftest, SELFTEST_DEFAULT);

static struct mst_fixture *payload_retained;

static int payload_selftest(void)
{
	struct mst_fixture *fixture = zalloc(sizeof(*fixture));
	struct display_dp_mst_payload payload[4] = { 0 }, collision = { 0 };
	struct display_dp_mst *mst;
	uint64_t slots, identifiers;
	unsigned int writes, removals;
	bool registered = false, initialized = false;
	int result = EIO, cleanup = 0, error;

#define require(condition, message) do { \
	if (!check(condition, message)) \
		goto out; \
} while (0)
	if (payload_retained) {
		free(fixture);
		return EBUSY;
	}
	if (!fixture)
		return ENOMEM;
	passed = failed = 0;
	mst = &fixture->mst;
	fixture->aux = (display_dp_aux) {
		.dev = &fixture->dev, .name = "mst-payload-fixture",
		.ops = &fixture_ops, .private = fixture,
	};
	require(!display_dp_aux_register(&fixture->aux), "register the payload AUX fixture");
	registered = true;
	display_dp_mst_init(mst, &fixture->aux);
	initialized = true;
	require(!display_dp_mst_enable(mst, false) && !display_dp_mst_discover(mst),
		"discover two terminal ports through the actual sideband protocol");
	payload[0] = (struct display_dp_mst_payload) { .port = 1, .pbn = 100, .slots = 8 };
	payload[1] = (struct display_dp_mst_payload) { .port = 2, .pbn = 100, .slots = 8 };
	require(!display_dp_mst_payload_prepare(mst, &payload[0]) &&
		!display_dp_mst_payload_complete(mst, &payload[0]) &&
		payload[0].vcpi == 1 && payload[0].start_slot == 1,
		"automatically admit the first payload without using header slot zero");
	require(!display_dp_mst_payload_prepare(mst, &payload[1]) &&
		!display_dp_mst_payload_complete(mst, &payload[1]) &&
		payload[1].vcpi == 2 && payload[1].start_slot == 9,
		"admit a peer with a unique VCPI and disjoint contiguous timeslots");
	slots = mst->slots_used;
	identifiers = mst->vcpi_used;
	writes = fixture->table_writes;
	collision = (struct display_dp_mst_payload) {
		.port = 2, .pbn = 100, .slots = 4, .vcpi = 1, .start_slot = 17,
	};
	require(display_dp_mst_payload_prepare(mst, &collision) == EBUSY &&
		!collision.local && fixture->table_writes == writes,
		"reject a duplicate VCPI before changing any branch state");
	collision.vcpi = 3;
	collision.start_slot = 1;
	require(display_dp_mst_payload_prepare(mst, &collision) == EBUSY &&
		mst->slots_used == slots && mst->vcpi_used == identifiers,
		"reject colliding slots without changing either live reservation");
	require(display_dp_mst_disable(mst) == EBUSY && fixture->enabled,
		"refuse manager disable while payload reservations remain");
	fixture->reject_removal = true;
	require(display_dp_mst_payload_release_begin(mst, &payload[0]) == EREMOTEIO &&
		payload[0].retiring && payload[0].remote && payload[0].local &&
		mst->slots_used == slots && mst->vcpi_used == identifiers,
		"retain remote and local ownership when branch removal is rejected");
	require(display_dp_mst_payload_complete(mst, &payload[0]) == EBUSY &&
		display_dp_mst_payload_release_complete(mst, &payload[0], 0) == EBUSY,
		"reject activation and premature completion of an unfinished retirement");
	fixture->reject_removal = false;
	fixture->fail_table_clear = true;
	require(display_dp_mst_payload_release_begin(mst, &payload[0]) == ETIMEDOUT &&
		!payload[0].remote && payload[0].local && !payload[0].sink_removed &&
		mst->slots_used == slots && mst->vcpi_used == identifiers,
		"retain the reservation after remote ACK but ambiguous sink-table removal");
	fixture->fail_table_clear = false;
	require(!display_dp_mst_payload_release_begin(mst, &payload[0]) &&
		payload[0].local && payload[0].retiring && payload[0].sink_removed &&
		mst->slots_used == slots && mst->vcpi_used == identifiers,
		"staging sink removal does not release source timeslots or VCPI");
	writes = fixture->table_writes;
	removals = fixture->removals;
	require(display_dp_mst_payload_release_complete(mst, &payload[0], ETIMEDOUT) ==
		ETIMEDOUT && payload[0].local && mst->slots_used == slots &&
		mst->vcpi_used == identifiers,
		"retain reservations when source ACT or stream drain is not confirmed");
	fixture->fail_act = true;
	error = display_dp_mst_wait_act(mst);
	require(error == ETIMEDOUT &&
		display_dp_mst_payload_release_complete(mst, &payload[0], error) == error &&
		mst->slots_used == slots && mst->vcpi_used == identifiers,
		"retain source ownership when AUX cannot confirm branch ACT completion");
	fixture->fail_act = false;
	require(!display_dp_mst_payload_release_begin(mst, &payload[0]) &&
		fixture->table_writes == writes && fixture->removals == removals,
		"retry confirmed sink-removal stages without repeating branch changes");
	payload[2] = (struct display_dp_mst_payload) { .port = 1, .pbn = 100, .slots = 8 };
	require(!display_dp_mst_payload_prepare(mst, &payload[2]) &&
		payload[2].vcpi == 3 && payload[2].start_slot == 17,
		"a new payload cannot reuse an ambiguously retired source allocation");
	require(!display_dp_mst_payload_release_complete(mst, &payload[0], 0) &&
		!payload[0].local && !payload[0].retiring &&
		(mst->vcpi_used & (UINT64_C(1) << payload[1].vcpi)) &&
		(mst->vcpi_used & (UINT64_C(1) << payload[2].vcpi)),
		"checked source confirmation releases only the retiring allocation");
	payload[3] = (struct display_dp_mst_payload) { .port = 1, .pbn = 100, .slots = 8 };
	require(!display_dp_mst_payload_prepare(mst, &payload[3]) &&
		payload[3].vcpi == 1 && payload[3].start_slot == 1,
		"reuse retired identifiers and slots only after checked completion");
	for (unsigned int i = 1; i < ARRAY_SIZE(payload); i++)
		require(!display_dp_mst_payload_release(mst, &payload[i]),
			"roll back fixture payloads that were never programmed into a source");
	for (unsigned int i = 0; i < 3; i++)
		payload[i] = (struct display_dp_mst_payload) {
			.port = i == 1 ? 2 : 1, .pbn = 100, .slots = 20,
		};
	require(!display_dp_mst_payload_prepare(mst, &payload[0]) &&
		!display_dp_mst_payload_prepare(mst, &payload[1]) &&
		!display_dp_mst_payload_prepare(mst, &payload[2]) &&
		payload[0].start_slot == 1 && payload[1].start_slot == 21 &&
		payload[2].start_slot == 41,
		"fill the link with three independent contiguous reservations");
	require(!display_dp_mst_payload_release(mst, &payload[1]),
		"retire the middle unprogrammed reservation without moving its peers");
	slots = mst->slots_used;
	writes = fixture->table_writes;
	payload[3] = (struct display_dp_mst_payload) { .port = 2, .pbn = 100, .slots = 21 };
	require(display_dp_mst_payload_prepare(mst, &payload[3]) == ENOSPC &&
		!payload[3].vcpi && !payload[3].start_slot && !payload[3].local &&
		mst->slots_used == slots && fixture->table_writes == writes,
		"reject a fragmented link with enough total slots but no contiguous run");
	payload[3].slots = 20;
	require(!display_dp_mst_payload_prepare(mst, &payload[3]) &&
		payload[3].vcpi == 2 && payload[3].start_slot == 21 &&
		payload[0].start_slot == 1 && payload[2].start_slot == 41,
		"fill the middle hole while preserving both peer start slots");
	require(!display_dp_mst_payload_release(mst, &payload[0]) &&
		!display_dp_mst_payload_release(mst, &payload[2]) &&
		!display_dp_mst_payload_release(mst, &payload[3]),
		"return every contiguous allocation after source-free rollback");
	payload[0] = (struct display_dp_mst_payload) { .port = 1, .pbn = 100, .slots = 8 };
	fixture->fail_table_prepare = true;
	require(display_dp_mst_payload_prepare(mst, &payload[0]) == ETIMEDOUT &&
		payload[0].local && mst->slots_used && mst->vcpi_used &&
		display_dp_mst_disable(mst) == EBUSY,
		"retain an allocation whose initial sink-table write timed out");
	fixture->fail_table_prepare = false;
	require(!display_dp_mst_payload_release(mst, &payload[0]) &&
		!mst->slots_used && !mst->vcpi_used,
		"explicit unprogrammed rollback releases an ambiguous prepare");
	payload[0] = (struct display_dp_mst_payload) { .port = 1, .pbn = 100, .slots = 8 };
	require(!display_dp_mst_payload_prepare(mst, &payload[0]),
		"reserve a payload before a confirmed physical link loss");
	/* This fixture never programmed source hardware, so link loss is drained. */
	display_dp_mst_link_lost(mst);
	payload[1] = (struct display_dp_mst_payload) { .port = 2, .pbn = 100, .slots = 8 };
	require(!display_dp_mst_enable(mst, false) && !display_dp_mst_discover(mst) &&
		!display_dp_mst_payload_prepare(mst, &payload[1]) &&
		payload[1].vcpi == payload[0].vcpi &&
		payload[1].start_slot == payload[0].start_slot,
		"a new drained link can reuse the old numerical allocation");
	slots = mst->slots_used;
	identifiers = mst->vcpi_used;
	require(display_dp_mst_payload_release_begin(mst, &payload[0]) == ESTALE &&
		display_dp_mst_payload_release_complete(mst, &payload[0], 0) == ESTALE &&
		display_dp_mst_payload_complete(mst, &payload[0]) == ESTALE &&
		mst->slots_used == slots && mst->vcpi_used == identifiers,
		"stale payload operations cannot release a new link's reservations");
	memzero(&payload[0], sizeof(payload[0]));
	require(!display_dp_mst_payload_release(mst, &payload[1]) &&
		!display_dp_mst_disable(mst) && !fixture->invalid,
		"finish the second link without reservations or transport errors");
	result = 0;
out:
	fixture->reject_removal = false;
	fixture->fail_table_clear = false;
	fixture->fail_table_prepare = false;
	fixture->fail_act = false;
	for (unsigned int i = 0; initialized && i < ARRAY_SIZE(payload); i++)
		if (payload[i].generation == mst->generation) {
			error = display_dp_mst_payload_release(mst, &payload[i]);
			if (error && !cleanup)
				cleanup = error;
		}
	if (registered && !cleanup)
		cleanup = display_dp_mst_disable(mst);
	if (registered && !cleanup)
		cleanup = display_dp_aux_unregister(&fixture->aux);
	check(!cleanup, "retire the payload fixture without remaining ownership");
	if (cleanup)
		payload_retained = fixture;
	else
		free(fixture);
	log_info("DP MST payload self test done: %u passed, %u failed", passed, failed);
	return cleanup ?: result ?: (failed ? EIO : 0);
#undef require
}

REGISTER_DRIVER_SELFTEST(dp_mst_payload, "dp-mst-payload", "Checked MST payload reservations",
			 payload_selftest, SELFTEST_DEFAULT);

struct retire_fixture {
	struct mst_fixture branch;
	qcom_dp dp;
	uint32_t ahb[0x40 / 4], link[0x600 / 4], p0[DP_P0_MIN_SIZE / 4];
	device phy_dev;
	phy lane, *lanes[1];
	phy_provider provider;
	task *worker;
	bool stop, allow_drain, allow_act, drain_idle;
	unsigned int drain_signals;
	unsigned int power_offs, exits;
	int phy_error, exit_error;
};

static struct retire_fixture *retire_retained;

static int retire_power_off(phy *lane)
{
	struct retire_fixture *fixture = lane->private;

	fixture->power_offs++;
	return fixture->phy_error;
}

static int retire_phy_exit(phy *lane)
{
	struct retire_fixture *fixture = lane->private;

	fixture->exits++;
	return fixture->exit_error;
}

static const phy_ops retire_phy_ops = {
	.power_off_checked = retire_power_off, .exit_checked = retire_phy_exit,
};

static int retire_worker(void *private)
{
	struct retire_fixture *fixture = private;
	bool drained = false, drain_ready = false;

	while (!__atomic_load_n(&fixture->stop, __ATOMIC_ACQUIRE)) {
		uint32_t state = __atomic_load_n(&fixture->link[REG_DP_STATE_CTRL / 4],
						__ATOMIC_RELAXED);

		if (state != DP_STATE_MST0_PUSH_VCPF) {
			drained = false;
			drain_ready = true;
			__atomic_store_n(&fixture->drain_idle, true, __ATOMIC_RELEASE);
		} else if (!__atomic_load_n(&fixture->allow_drain, __ATOMIC_ACQUIRE)) {
			/* A request observed while disarmed is stale; wait for its 0 edge. */
			drain_ready = false;
		}
		if (!drained && drain_ready && state == DP_STATE_MST0_PUSH_VCPF &&
		    __atomic_load_n(&fixture->allow_drain, __ATOMIC_ACQUIRE)) {
			fixture->drain_signals++;
			__atomic_or_fetch(&fixture->ahb[REG_DP_INTR_STATUS5 / 4],
					  DP_INTR_MST0_VCPF_SENT, __ATOMIC_RELEASE);
			drained = true;
			drain_ready = false;
		}
		if (__atomic_load_n(&fixture->allow_act, __ATOMIC_ACQUIRE) &&
		    __atomic_load_n(&fixture->link[REG_DP_MST_ACT / 4], __ATOMIC_RELAXED))
			__atomic_store_n(&fixture->link[REG_DP_MST_ACT / 4], 0, __ATOMIC_RELEASE);
		task_msleep(1);
	}
	return 0;
}

static bool retire_wait_idle(struct retire_fixture *fixture)
{
	uint64_t deadline = timer_read_milliseconds() + 1000;

	while (!__atomic_load_n(&fixture->drain_idle, __ATOMIC_ACQUIRE)) {
		if (timer_read_milliseconds() >= deadline)
			return false;
		task_msleep(1);
	}
	return true;
}

static int retire_selftest(void)
{
	static const qcom_dp_variant variant = { .mst = true };

	static const display_timing mode = {
		.clock_khz = 148500,
		.hdisplay = 1920, .hsync_start = 2008, .hsync_end = 2052, .htotal = 2200,
		.vdisplay = 1080, .vsync_start = 1084, .vsync_end = 1089, .vtotal = 1125,
	};
	struct retire_fixture *fixture = zalloc(sizeof(*fixture));
	qcom_dp *dp;
	uint64_t slots, identifiers;
	uint32_t phases;
	bool aux_registered = false, mst_initialized = false, phy_registered = false;
	int result = EIO, cleanup = 0, error, worker_result;

#define require(condition, message) do { \
	if (!check(condition, message)) \
		goto out; \
} while (0)
	if (retire_retained) {
		free(fixture);
		return EBUSY;
	}
	if (!fixture)
		return ENOMEM;
	passed = failed = 0;
	dp = &fixture->dp;
	memcpy(fixture->branch.dev.id, "mst-retire-fixture", sizeof("mst-retire-fixture"));
	fixture->branch.aux = (display_dp_aux) {
		.dev = &fixture->branch.dev, .name = "mst-retire-fixture",
		.ops = &fixture_ops, .private = &fixture->branch,
	};
	require(!display_dp_aux_register(&fixture->branch.aux),
		"register the retirement AUX fixture");
	aux_registered = true;
	display_dp_mst_init(&dp->mst, &fixture->branch.aux);
	mst_initialized = true;
	dp->aux_registered = true;
	dp->dev = &fixture->branch.dev;
	dp->variant = &variant;
	dp->mst_only = true;
	dp->mst_port = 1;
	dp->selected_rate_khz = 540000;
	dp->selected_lanes = 4;
	dp->connected = dp->trained = true;
	dp->clock_phases = BIT(QCOM_DP_CLOCK_CORE) | BIT(QCOM_DP_CLOCK_LINK);
	dp->bridge.private = dp;
	dp->ahb = (qcom_dp_region) {
		.base = (uint8_t *)fixture->ahb, .length = sizeof(fixture->ahb),
	};
	dp->link_regs = (qcom_dp_region) {
		.base = (uint8_t *)fixture->link, .length = sizeof(fixture->link),
	};
	dp->p0 = (qcom_dp_region) {
		.base = (uint8_t *)fixture->p0, .length = sizeof(fixture->p0),
	};
	fixture->phy_dev.status = DEVICE_STARTED;
	fixture->lane = (phy) {
		.dev = &fixture->phy_dev, .ops = &retire_phy_ops, .private = fixture,
	};
	fixture->lanes[0] = &fixture->lane;
	fixture->provider = (phy_provider) {
		.dev = &fixture->phy_dev, .phys = fixture->lanes, .count = 1,
	};
	require(!phy_provider_register(&fixture->provider), "register a checked RAM PHY provider");
	phy_registered = true;
	dp->dp_phy = &fixture->lane;
	require(!phy_init(dp->dp_phy), "initialize the actual PHY lease");
	dp->phy_initialized = true;
	require(!phy_power_on(dp->dp_phy), "power the actual PHY lease");
	dp->phy_powered = true;
	completion_init(&dp->event_ready, "mst-retire-events");
	spinlock_init(&dp->event_lock);
	dp->events_initialized = true;
	require(!display_dp_mst_enable(&dp->mst, false) && !display_dp_mst_discover(&dp->mst) &&
		!display_dp_mst_port_power(&dp->mst, 1, true),
		"discover and power the terminal branch port");
	dp->mst_port_powered = true;
	require(!qcom_dp_mst_prepare(dp, &mode), "prepare a real generic payload for the source");
	fixture->worker = task_create_kernel_ex("mst-ram-retire", retire_worker, fixture,
						TASK_PRIORITY_DEFAULT, false);
	error = fixture->worker ? task_start(fixture->worker) : ENOMEM;
	if (error && fixture->worker) {
		task_free(fixture->worker);
		fixture->worker = NULL;
	}
	require(!error, "start RAM VCPF and source ACT emulation");
	fixture->ahb[REG_DP_INTR_STATUS5 / 4] = DP_MST_VCPF_IRQS << DP_INTR_MASK_SHIFT;
	require(qcom_dp_bridge_ops.atomic_enable(&dp->bridge, &mode) == ETIMEDOUT &&
		dp->mst_drain_pending && dp->mst_source_programmed && dp->payload.local &&
		dp->mst_retire_error == ETIMEDOUT && !dp->streaming,
		"activation failure retains a sent-video drain obligation before streaming was ready");
	slots = dp->mst.slots_used;
	identifiers = dp->mst.vcpi_used;
	phases = dp->clock_phases;
	require(qcom_dp_bridge_ops.atomic_pre_enable(&dp->bridge, &mode) == EBUSY &&
		qcom_dp_try_link(dp, 540000, 4) == EBUSY && dp->clock_phases == phases,
		"retained activation state blocks bridge retry and direct link retraining");
	dp->clock_phases = BIT(QCOM_DP_CLOCK_CORE);
	require(qcom_dp_mst_release_payload(dp) == EAGAIN && dp->payload.local &&
		dp->mst.slots_used == slots,
		"gated LINK state keeps the payload without MMIO retirement");
	dp->clock_phases = phases;
	dp->ahb.length = REG_DP_INTR_STATUS5;
	require(qcom_dp_mst_release_payload(dp) == ERANGE && dp->mst_drain_pending,
		"reject a short AHB resource before accessing the VCPF completion register");
	dp->ahb.length = sizeof(fixture->ahb);
	qcom_dp_bridge_disable(&dp->bridge);
	qcom_dp_bridge_post_disable(&dp->bridge);
	require(dp->mst_drain_pending && dp->payload.local && dp->mst_source_programmed &&
		dp->mst.slots_used == slots && dp->mst.vcpi_used == identifiers &&
		dp->clock_phases == phases && dp->phy_powered && !fixture->power_offs,
		"both void bridge callbacks retain clocks PHY and slots after an unconfirmed drain");
	require(qcom_dp_events_stop(dp) == ETIMEDOUT && dp->events_initialized &&
		!dp->events_quiescing && dp->clock_phases == phases && !fixture->power_offs,
		"event teardown cannot bypass a failed stream drain after void callbacks");
	__atomic_store_n(&fixture->drain_idle, false, __ATOMIC_RELEASE);
	__atomic_store_n(&fixture->link[REG_DP_STATE_CTRL / 4], 0, __ATOMIC_RELEASE);
	require(retire_wait_idle(fixture),
		"the worker observes an idle state before a fresh VCPF request");
	unsigned int drain_before = fixture->drain_signals;
	__atomic_store_n(&fixture->allow_drain, true, __ATOMIC_RELEASE);
	require(qcom_dp_mst_release_payload(dp) == ETIMEDOUT && !dp->mst_drain_pending &&
		dp->payload.local && dp->payload.retiring && dp->payload.sink_removed &&
		dp->mst_source_programmed && dp->mst.slots_used == slots,
		"confirmed VCPF still retains slots when the source ACT times out");
	require(fixture->drain_signals > drain_before,
		"the worker confirms each fresh VCPF request before completing it");
	qcom_dp_bridge_post_disable(&dp->bridge);
	require(dp->clock_phases == phases && dp->phy_powered && !fixture->power_offs &&
		dp->payload.local,
		"post-disable preserves hardware ownership after source ACT failure");
	__atomic_store_n(&fixture->allow_act, true, __ATOMIC_RELEASE);
	fixture->branch.fail_act = true;
	require(qcom_dp_mst_release_payload(dp) == ETIMEDOUT && dp->payload.local &&
		dp->mst_source_programmed && dp->mst.slots_used == slots,
		"branch ACT confirmation failure retains the same source reservation");
	fixture->branch.fail_act = false;
	require(!qcom_dp_mst_release_payload(dp) && !dp->payload.local &&
		!dp->mst.slots_used && !dp->mst.vcpi_used && !dp->mst_source_programmed &&
		!dp->mst_retire_error && !dp->mst_drain_pending && dp->clock_phases == phases,
		"successful source and branch ACT retry commits the retained retirement");
	require(!(fixture->ahb[REG_DP_INTR_STATUS5 / 4] &
		  (DP_INTR_MST0_VCPF_SENT << DP_INTR_MASK_SHIFT)) &&
		(fixture->ahb[REG_DP_INTR_STATUS5 / 4] & (BIT(3) << DP_INTR_MASK_SHIFT)),
		"poll only stream zero completion while preserving the other interrupt mask");
	qcom_dp_bridge_post_disable(&dp->bridge);
	require(dp->clock_phases == BIT(QCOM_DP_CLOCK_CORE) && dp->phy_powered &&
		!fixture->power_offs,
		"release stream gates after retirement while MST AUX ownership remains");
	require(!qcom_dp_mst_shutdown(dp), "shutdown the branch after checked payload retirement");
	qcom_dp_bridge_post_disable(&dp->bridge);
	require(!dp->phy_powered && fixture->power_offs == 1 && !fixture->lane.power_count,
		"power off PHY only after the retained branch lifecycle is released");
	require(!display_dp_mst_enable(&dp->mst, false) && !display_dp_mst_discover(&dp->mst) &&
		!display_dp_mst_port_power(&dp->mst, 1, true) && !phy_power_on(dp->dp_phy),
		"restart the source for a checked full-link recovery failure");
	dp->mst_port_powered = true;
	dp->phy_powered = dp->trained = dp->connected = true;
	dp->clock_phases = phases;
	fixture->link[REG_DP_MAINLINK_READY / 4] = DP_MAINLINK_READY_VIDEO;
	require(!qcom_dp_mst_prepare(dp, &mode) &&
		!qcom_dp_bridge_ops.atomic_enable(&dp->bridge, &mode),
		"activate a stream through the actual source and branch ACT path");
	fixture->branch.fail_act = true;
	require(qcom_dp_mst_release_payload(dp) == ETIMEDOUT &&
		!dp->mst_drain_pending && dp->payload.local,
		"retain sink ambiguity after the active stream has drained");
	slots = dp->mst.slots_used;
	fixture->phy_error = EIO;
	require(qcom_dp_events_stop(dp) == EIO && dp->phy_powered &&
		fixture->lane.power_count == 1 && dp->payload.local &&
		dp->mst.slots_used == slots && dp->events_initialized && !fixture->exits,
		"failed checked PHY power-off cannot discard a drained but retained payload");
	fixture->phy_error = 0;
	fixture->branch.fail_act = false;
	fixture->exit_error = EIO;
	require(qcom_dp_events_stop(dp) == EIO && !dp->phy_powered &&
		dp->phy_initialized && dp->payload.local && dp->mst.slots_used == slots &&
		fixture->lane.init_count == 1 && fixture->exits == 1,
		"failed checked PHY exit still retains the old source reservation");
	fixture->exit_error = 0;
	require(!qcom_dp_events_stop(dp) && !dp->phy_powered && !dp->phy_initialized &&
		!dp->payload.local && !dp->mst.slots_used && !dp->mst.vcpi_used &&
		fixture->power_offs == 3 && fixture->exits == 2,
		"only successful checked full-link recovery forgets the old payload epoch");
	require(!display_dp_mst_enable(&dp->mst, false) && !display_dp_mst_discover(&dp->mst) &&
		!display_dp_mst_port_power(&dp->mst, 1, true),
		"start a new branch epoch for an unprogrammed rollback");
	dp->mst_port_powered = true;
	require(!qcom_dp_mst_prepare(dp, &mode),
		"reserve a payload without programming LINK hardware");
	dp->link_regs.base = dp->p0.base = dp->ahb.base = NULL;
	require(!qcom_dp_mst_release_payload(dp) && !dp->payload.local && !dp->mst.slots_used,
		"unprogrammed rollback needs no gated LINK pixel or AHB access");
	dp->link_regs.base = (uint8_t *)fixture->link;
	dp->p0.base = (uint8_t *)fixture->p0;
	dp->ahb.base = (uint8_t *)fixture->ahb;
	require(!qcom_dp_mst_shutdown(dp) && !qcom_dp_events_stop(dp) && fixture->exits == 2,
		"final checked event teardown exits the PHY after source ownership is gone");
	result = 0;
out:
	fixture->branch.fail_act = false;
	fixture->phy_error = 0;
	fixture->exit_error = 0;
	__atomic_store_n(&fixture->allow_drain, true, __ATOMIC_RELEASE);
	__atomic_store_n(&fixture->allow_act, true, __ATOMIC_RELEASE);
	dp->link_regs.base = (uint8_t *)fixture->link;
	dp->p0.base = (uint8_t *)fixture->p0;
	dp->ahb.base = (uint8_t *)fixture->ahb;
	dp->ahb.length = sizeof(fixture->ahb);
	if (mst_initialized)
		cleanup = qcom_dp_mst_shutdown(dp);
	if (!cleanup && dp->phy_powered) {
		qcom_dp_bridge_post_disable(&dp->bridge);
		if (dp->phy_powered)
			cleanup = EBUSY;
	}
	if (!cleanup && dp->phy_initialized) {
		cleanup = phy_exit_checked(dp->dp_phy);
		if (!cleanup)
			dp->phy_initialized = false;
	}
	if (fixture->worker) {
		__atomic_store_n(&fixture->stop, true, __ATOMIC_RELEASE);
		error = task_join(fixture->worker, &worker_result);
		if (!error)
			fixture->worker = NULL;
		if (!cleanup)
			cleanup = error ?: worker_result;
	}
	if (!cleanup && phy_registered)
		cleanup = phy_provider_unregister(&fixture->provider);
	if (!cleanup && aux_registered)
		cleanup = display_dp_aux_unregister(&fixture->branch.aux);
	check(!cleanup, "retire worker AUX and PHY without losing checked resource ownership");
	if (cleanup)
		retire_retained = fixture;
	else
		free(fixture);
	log_info("DP MST source retirement self test done: %u passed, %u failed", passed, failed);
	return cleanup ?: result ?: (failed ? EIO : 0);
#undef require
}

REGISTER_DRIVER_SELFTEST(dp_mst_retire, "dp-mst-retire", "Checked QCOM MST stream retirement",
			 retire_selftest, SELFTEST_DEFAULT);
