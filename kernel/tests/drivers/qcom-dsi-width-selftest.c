// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-dsi-width-test"
#include "../../drivers/interaction/display/qcom/qcom-dsi/qcom-dsi-host.h"
#include "../../drivers/interaction/display/core/display/frame-private.h"
#include <kernel/tests/selftest.h>
#include <kernel/task/task-api.h>
#include <stdio.h>

enum width_clock_id { WIDTH_BYTE, WIDTH_PIXEL, WIDTH_INTF, WIDTH_SRC, WIDTH_ESC, WIDTH_CLOCKS };

struct width_clock {
	clk_hw hw;
	uint64_t requested;
	unsigned int requests;
	bool registered;
	char name[32];
};

struct width_fixture {
	device dev;
	qcom_dsi host;
	display_dsc_config dsc;
	struct width_clock clocks[WIDTH_CLOCKS];
	uint32_t regs[0x300 / 4];
};

struct width_case {
	const char *name;
	uint32_t version;
	unsigned int bpc, active;
	bool is_6g, video, wide;
};

static struct width_fixture *retained;
static unsigned int passed, failed;

static void check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
}

static uint64_t width_recalc_rate(clk_hw *hw, uint64_t parent_rate)
{
	struct width_clock *clock = hw->private;

	(void)parent_rate;
	return clock->requested;
}

static int width_set_rate(clk_hw *hw, uint64_t rate, uint64_t parent_rate)
{
	struct width_clock *clock = hw->private;

	(void)parent_rate;
	clock->requested = rate;
	clock->requests++;
	return 0;
}

static const clk_ops width_clock_ops = {
	.recalc_rate = width_recalc_rate,
	.set_rate = width_set_rate,
};

static int width_clocks_init(struct width_fixture *f)
{
	static char *const names[] = { "byte", "pixel", "byte_intf", "src", "esc" };
	qcom_dsi *d = &f->host;
	int r;

	d->dev = &f->dev;
	strlcpy(f->dev.id, "dsi-width-test", sizeof(f->dev.id));
	for (unsigned int i = 0; i < WIDTH_CLOCKS; i++) {
		struct width_clock *clock = &f->clocks[i];

		snprintf(clock->name, sizeof(clock->name), "dsi-width-test-%s", names[i]);
		clock->hw = (clk_hw) {
			.name = clock->name,
			.ops = &width_clock_ops,
			.private = clock,
		};
		r = clk_hw_register(&clock->hw);
		if (r)
			return r;
		clock->registered = true;
		d->clocks[i] = clk_get_by_name(d->dev, clock->name);
		if (!d->clocks[i])
			return errno ?: EIO;
		d->clock_names[i] = names[i];
		d->clock_count++;
	}
	return 0;
}

static void width_configure(struct width_fixture *f, unsigned int bpc, bool video)
{
	qcom_dsi *d = &f->host;

	memset(f->regs, 0, sizeof(f->regs));
	d->base = (uint8_t *)f->regs;
	d->length = sizeof(f->regs);
	d->timing = (display_timing) {
		.clock_khz = 148500,
		.hdisplay = 1920, .hsync_start = 2008, .hsync_end = 2052, .htotal = 2200,
		.vdisplay = 1080, .vsync_start = 1084, .vsync_end = 1089, .vtotal = 1125,
	};
	f->dsc = (display_dsc_config) {
		.slice_width = 960, .slice_height = 12, .slice_count = 2,
		.slice_chunk_size = 960, .bits_per_component = bpc, .bits_per_pixel = 128,
	};
	d->dsc = &f->dsc;
	d->format = bpc == 10 ? MIPI_DSI_FMT_RGB101010 : MIPI_DSI_FMT_RGB888;
	d->mode_flags = video ? MIPI_DSI_MODE_VIDEO : 0;
	d->lanes = 4;
	d->is_6g = true;
	d->hw_version = DSI_6G_VERSION_2_5;
	d->downstream = d->bonded = d->cphy = false;
	d->downstream_transfer_time_us = d->downstream_refresh_rate = 0;
	d->downstream_slices_per_packet = 1;
	d->downstream_wr_mem_start = 0x2c;
	d->downstream_wr_mem_continue = 0x3c;
	d->downstream_insert_dcs_command = true;
	d->phy_timing.byte_intf_clk_div_2 = false;
}

static bool width_request_rates(struct width_fixture *f, uint64_t pixel, uint64_t byte,
				uint64_t bit, uint64_t src, uint64_t intf)
{
	const uint64_t expected[] = {
		[WIDTH_BYTE] = byte, [WIDTH_PIXEL] = pixel, [WIDTH_INTF] = intf,
		[WIDTH_SRC] = src, [WIDTH_ESC] = 19200000,
	};
	qcom_dsi *d = &f->host;
	int r;

	for (unsigned int i = 0; i < WIDTH_CLOCKS; i++)
		f->clocks[i].requested = f->clocks[i].requests = 0;
	r = dsi_calculate_rates(d, &d->timing);
	if (r)
		return false;
	r = dsi_set_clock_rates(d);
	if (r || d->pixel_rate != pixel || d->byte_rate != byte || d->bit_rate != bit)
		return false;
	for (unsigned int i = 0; i < WIDTH_CLOCKS; i++)
		if (f->clocks[i].requests != 1 || f->clocks[i].requested != expected[i])
			return false;
	return true;
}

static void width_check_video_handoff(struct width_fixture *f)
{
	qcom_dsi *d = &f->host;
	uint32_t lanes = (DSI_CTRL_LANE0 << d->lanes) - DSI_CTRL_LANE0;
	uint32_t compression;

	dsi_write(d, DSI_CTRL, DSI_CTRL_ENABLE | DSI_CTRL_VIDEO_MODE | lanes);
	check(dsi_firmware_mode_valid(d, &d->timing), d->dsc ?
	      "adopt active video DSC from the programmed timing fixture" :
	      "adopt uncompressed video from the programmed timing fixture");
	if (!d->dsc)
		return;
	compression = dsi_read(d, DSI_VIDEO_COMPRESSION_CTRL);
	dsi_write(d, DSI_VIDEO_COMPRESSION_CTRL, compression & ~DSI_COMPRESSION_ENABLE);
	check(!dsi_firmware_mode_valid(d, &d->timing),
	      "reject active video DSC when the programmed compression is disabled");
	dsi_write(d, DSI_VIDEO_COMPRESSION_CTRL, compression);
}

static void width_matrix(struct width_fixture *f)
{
	static const struct width_case cases[] = {
		{ "legacy command", DSI_6G_VERSION_2_8, 8, 640, false, false, false },
		{ "6G 1.2 command", DSI_6G_VERSION_1_2, 8, 640, true, false, false },
		{ "6G 2.2 command", DSI_6G_VERSION_2_2_1, 8, 640, true, false, false },
		{ "6G 2.5 command", DSI_6G_VERSION_2_5, 8, 320, true, false, true },
		{ "6G 2.8 10bpc command", DSI_6G_VERSION_2_8, 10, 320, true, false, true },
		{ "6G 2.2 10bpc video", DSI_6G_VERSION_2_2_1, 10, 640, true, true, false },
		{ "6G 2.5 10bpc video", DSI_6G_VERSION_2_5, 10, 512, true, true, true },
		{ "6G 2.5 8bpc video", DSI_6G_VERSION_2_5, 8, 640, true, true, true },
		{ "6G 2.11 command", 0x200b0000, 8, 320, true, false, true },
	};
	qcom_dsi *d = &f->host;
	char message[128];

	for (unsigned int i = 0; i < ARRAY_SIZE(cases); i++) {
		const struct width_case *c = &cases[i];

		for (unsigned int binding = 0; binding < 2; binding++) {
			uint32_t ctrl2 = BIT(7);
			bool has_ctrl2 = c->is_6g && c->version >= DSI_6G_VERSION_1_3;
			bool timing, enable, rates;

			width_configure(f, c->bpc, c->video);
			d->is_6g = c->is_6g;
			d->hw_version = c->version;
			d->downstream = binding;
			f->regs[DSI_CMD_MODE_MDP_CTRL2 / 4] = ctrl2 |
				(has_ctrl2 ? DSI_CMD_MDP_DATABUS_WIDEN : 0);
			f->regs[DSI_VID_CFG0 / 4] = DSI_VID_DATABUS_WIDEN;
			dsi_reprogram_controller(d);
			if (c->video) {
				uint32_t active = dsi_read(d, DSI_ACTIVE_H);
				uint32_t total = dsi_read(d, DSI_TOTAL);

				timing = (active & 0xffff) == 192 &&
					(active >> 16) == 192 + c->active &&
					(total & 0xffff) == 279 + c->active &&
					(total >> 16) == 1124 &&
					dsi_read(d, DSI_ACTIVE_HSYNC) == (44U << 16);
				enable = !!(dsi_read(d, DSI_VID_CFG0) &
					    DSI_VID_DATABUS_WIDEN) == c->wide;
			} else {
				uint32_t total = (1080U << 16) | c->active;

				timing = dsi_read(d, DSI_CMD_MDP_STREAM0_TOTAL) == total &&
					dsi_read(d, DSI_CMD_MDP_STREAM1_TOTAL) == total &&
					dsi_read(d, DSI_CMD_MDP_STREAM0_CTRL) ==
						((961U << 16) | 0x39U);
				if (has_ctrl2)
					ctrl2 |= DSI_CMD_MDP_BURST_MODE;
				if (c->wide)
					ctrl2 |= DSI_CMD_MDP_DATABUS_WIDEN;
				enable = dsi_read(d, DSI_CMD_MODE_MDP_CTRL2) == ctrl2;
			}
			if (c->bpc == 10 && c->video)
				rates = width_request_rates(f, 53460000, 40095000, 320760000,
							    160380000, 40095000);
			else if (c->bpc == 10)
				rates = width_request_rates(f, 53460000, 50118750, 400950000,
							    200475000, 50118750);
			else
				rates = width_request_rates(f, 62100000, 46575000, 372600000,
							    186300000, 46575000);
			snprintf(message, sizeof(message), "%s binding %u timing and packet size",
				 c->name, binding);
			check(timing, message);
			snprintf(message, sizeof(message), "%s binding %u controller width bits",
				 c->name, binding);
			check(enable, message);
			snprintf(message, sizeof(message), "%s binding %u uses byte-packed compressed output",
				 c->name, binding);
			check(c->video ? ((dsi_read(d, DSI_VID_CFG0) >> 4) & 7U) == 3U :
			      (dsi_read(d, DSI_CMD_CFG0) & 0xfU) == 8U, message);
			if (!c->video) {
				check(dsi_firmware_mode_valid(d, &d->timing),
				      "adopt the byte-packed compressed command format");
				dsi_write(d, DSI_CMD_CFG0, 9);
				check(!dsi_firmware_mode_valid(d, &d->timing),
				      "reject source-depth packing for a compressed command stream");
				dsi_write(d, DSI_CMD_CFG0, 8);
			}
			if (c->video)
				width_check_video_handoff(f);
			snprintf(message, sizeof(message), "%s binding %u native clock requests",
				 c->name, binding);
			check(rates, message);
		}
	}
}

static void width_command_transfer(struct width_fixture *f)
{
	qcom_dsi *d = &f->host;
	display_dsc_config malformed;

	width_configure(f, 10, false);
	d->downstream = true;
	d->downstream_transfer_time_us = 6235;
	d->downstream_refresh_rate = 90;
	d->timing = (display_timing) {
		.clock_khz = 392284,
		.hdisplay = 1116, .hsync_start = 1416, .hsync_end = 1420, .htotal = 1708,
		.vdisplay = 2480, .vsync_start = 2520, .vsync_end = 2524, .vtotal = 2552,
	};
	f->dsc = (display_dsc_config) {
		.slice_width = 558, .slice_height = 20, .slice_count = 2,
		.slice_chunk_size = 698, .bits_per_component = 10, .bits_per_pixel = 160,
	};
	check(width_request_rates(f, 186810214, 140107662, 1120861296,
				  560430642, 140107662),
	      "command transfer budget uses the vendor 24bpp destination clock ratio");
	d->timing.htotal += 100;
	d->timing.vtotal += 100;
	d->timing.clock_khz += 10000;
	check(width_request_rates(f, 186810214, 140107662, 1120861296,
				  560430642, 140107662),
	      "command transfer clocks exclude video blanking");
	d->encoder.private = d;
	d->src_rate = 123;
	check(!qcom_dsi_encoder_ops.mode_valid(&d->encoder, &d->timing) && d->src_rate == 123,
	      "mode validation preserves the programmed source rate");
	d->downstream_transfer_time_us = 12000;
	check(dsi_calculate_rates(d, &d->timing) == ERANGE,
	      "reject a command transfer budget longer than the frame period");
	d->downstream_transfer_time_us = 6235;
	d->timing.vdisplay = 10000;
	check(width_request_rates(f, 753266992, 564950246, 4519601968,
				  2259800976, 564950246),
	      "accept a large valid command mode below the lane rate ceiling");
	d->timing.vdisplay = 2480;
	malformed = f->dsc;
	malformed.slice_width = UINT16_MAX;
	malformed.bits_per_pixel = UINT16_MAX;
	malformed.slice_count = UINT8_MAX;
	f->dsc = malformed;
	d->timing.vdisplay = UINT32_MAX;
	check(dsi_calculate_rates(d, &d->timing) == EOVERFLOW,
	      "reject a compressed line total that overflows the vertical product");
	malformed.slice_count = 1;
	f->dsc = malformed;
	check(dsi_calculate_rates(d, &d->timing) == EOVERFLOW,
	      "reject a compressed line total that overflows the refresh product");
	malformed.bits_per_pixel = 10;
	f->dsc = malformed;
	check(dsi_calculate_rates(d, &d->timing) == EOVERFLOW,
	      "reject a compressed line total that overflows the frame product");
	d->timing.vdisplay = 200000;
	d->downstream_transfer_time_us = 1;
	malformed.bits_per_pixel = UINT16_MAX;
	f->dsc = malformed;
	check(dsi_calculate_rates(d, &d->timing) == EOVERFLOW,
	      "reject a lane rate whose transfer margin multiplication overflows");
	d->downstream_transfer_time_us = 6235;
	d->timing.vdisplay = 2480;
	f->dsc = (display_dsc_config) {
		.slice_width = 558, .slice_height = 20, .slice_count = 2,
		.slice_chunk_size = 698, .bits_per_component = 10, .bits_per_pixel = 160,
	};
}

static void width_clock_lane(struct width_fixture *f)
{
	qcom_dsi *host = &f->host;

	width_configure(f, 10, false);
	host->mode_flags |= MIPI_DSI_CLOCK_NON_CONTINUOUS;
	dsi_write(host, DSI_LANE_CTRL, DSI_LANE_FORCE_HS);
	dsi_reprogram_controller(host);
	check(!(dsi_read(host, DSI_LANE_CTRL) & DSI_LANE_FORCE_HS),
	      "burst clocking clears inherited controller forced-HS state");
	host->mode_flags &= ~MIPI_DSI_CLOCK_NON_CONTINUOUS;
	dsi_reprogram_controller(host);
	check(dsi_read(host, DSI_LANE_CTRL) & DSI_LANE_FORCE_HS,
	      "continuous clocking forces the controller clock lane into HS");
}

static void width_transitions(struct width_fixture *f)
{
	qcom_dsi *d = &f->host;

	width_configure(f, 8, false);
	f->regs[DSI_CMD_MODE_MDP_CTRL2 / 4] = BIT(7);
	dsi_reprogram_controller(d);
	d->dsc = NULL;
	dsi_reprogram_controller(d);
	check(dsi_read(d, DSI_CMD_MODE_MDP_CTRL2) == (BIT(7) | DSI_CMD_MDP_BURST_MODE) &&
		!dsi_read(d, DSI_COMMAND_COMPRESSION_CTRL) &&
		dsi_read(d, DSI_CMD_MDP_STREAM0_TOTAL) == ((1080U << 16) | 1920U) &&
		dsi_read(d, DSI_CMD_MDP_STREAM0_CTRL) == ((5761U << 16) | 0x39U),
	      "DSC removal restores command width and clears stale hardware widening");
	check(width_request_rates(f, 148500000, 111375000, 891000000, 445500000, 111375000),
	      "DSC removal restores the uncompressed native clock requests");
	width_configure(f, 10, true);
	dsi_reprogram_controller(d);
	d->dsc = NULL;
	dsi_reprogram_controller(d);
	width_check_video_handoff(f);
	check(((dsi_read(d, DSI_VID_CFG0) >> 4) & 7U) == 4U,
	      "uncompressed 10bpc video retains RGB101010 packing");
	check(!(dsi_read(d, DSI_VID_CFG0) & DSI_VID_DATABUS_WIDEN) &&
		!dsi_read(d, DSI_VIDEO_COMPRESSION_CTRL) &&
		dsi_read(d, DSI_ACTIVE_H) == ((2112U << 16) | 192U) &&
		(dsi_read(d, DSI_TOTAL) & 0xffff) == 2199,
	      "DSC removal restores video timing and clears its stale widen bit");
	width_configure(f, 8, false);
	d->downstream = true;
	d->downstream_slices_per_packet = 2;
	dsi_reprogram_controller(d);
	check(dsi_read(d, DSI_CMD_MDP_STREAM0_TOTAL) == ((1080U << 16) | 320U) &&
		dsi_read(d, DSI_CMD_MDP_STREAM0_CTRL) == ((1921U << 16) | 0x39U),
	      "downstream packet grouping changes word count without changing bus width");
	width_configure(f, 10, false);
	d->phy_timing.byte_intf_clk_div_2 = true;
	check(width_request_rates(f, 53460000, 50118750, 400950000, 200475000, 25059375),
	      "the PHY byte interface divider does not halve the byte or pixel requests");
}

static void width_clock_mode(struct width_fixture *fixture)
{
	qcom_dsi *host = &fixture->host;

	for (unsigned int binding = 0; binding < 2; binding++) {
		width_configure(fixture, 10, false);
		host->downstream = binding != 0;
		dsi_write(host, DSI_LANE_CTRL, DSI_LANE_HS_REQ_SEL_PHY);
		dsi_reprogram_controller(host);
		check(dsi_read(host, DSI_LANE_CTRL) == DSI_LANE_FORCE_HS,
		      "continuous command clocks force HS and select the PHY request for both bindings");
		host->mode_flags |= MIPI_DSI_CLOCK_NON_CONTINUOUS;
		dsi_reprogram_controller(host);
		check(!dsi_read(host, DSI_LANE_CTRL),
		      "noncontinuous command clocks clear a previous forced HS request");
		host->mode_flags &= ~MIPI_DSI_CLOCK_NON_CONTINUOUS;
		dsi_reprogram_controller(host);
		check(dsi_read(host, DSI_LANE_CTRL) == DSI_LANE_FORCE_HS,
		      "restoring continuous command clocks reinstates the forced HS request");
	}
}

/*
 * A downstream DSC command panel with a declared link rate and no transfer
 * time. Android programs it from the panel: the 10-bpc panel's bpp on the
 * wire (CMD_CFG0 DST_FORMAT 9), pixel clock lane rate * lanes / 30, and the
 * PHY driving the clock lane HS request (LANE_CTRL 0x01000000).
 */
static void width_panel_rate(struct width_fixture *f)
{
	qcom_dsi *d = &f->host;

	width_configure(f, 10, false);
	d->downstream = true;
	d->downstream_clockrate = 1384000000;
	dsi_reprogram_controller(d);
	check((dsi_read(d, DSI_CMD_CFG0) & 0xfU) == dsi_command_format(MIPI_DSI_FMT_RGB101010),
	      "a panel-rate command link keeps the panel's bpp on the wire");
	check(dsi_firmware_mode_valid(d, &d->timing),
	      "adopt a panel-rate command link at the panel's bpp");
	check(width_request_rates(f, 184533333, 173000000, 1384000000, 691999998, 173000000),
	      "a panel-rate command link clocks its pixels at the panel's bpp");
	d->mode_flags |= MIPI_DSI_CLOCK_NON_CONTINUOUS;
	dsi_reprogram_controller(d);
	check(dsi_read(d, DSI_LANE_CTRL) == DSI_LANE_HS_REQ_SEL_PHY,
	      "a panel-rate noncontinuous clock leaves the HS request to the PHY");
	d->mode_flags &= ~MIPI_DSI_CLOCK_NON_CONTINUOUS;
	d->downstream = false;
	d->downstream_clockrate = 0;
}

static void width_bonded(struct width_fixture *f)
{
	qcom_dsi *d = &f->host;
	bool rates;

	width_configure(f, 10, false);
	d->bonded = true;
	d->timing.clock_khz = 148635;
	d->timing.hdisplay = 1922;
	d->timing.hsync_start = 2010;
	d->timing.hsync_end = 2054;
	d->timing.htotal = 2202;
	f->dsc.slice_width = f->dsc.slice_chunk_size = 961;
	f->dsc.slice_count = 1;
	dsi_reprogram_controller(d);
	rates = width_request_rates(f, 26797500, 25122657, 200981256, 100490625, 25122657);
	check(rates && dsi_read(d, DSI_CMD_MDP_STREAM0_TOTAL) == ((1080U << 16) | 161U),
	      "bonded command rounds each compressed half before requesting link clocks");
	d->hw_version = DSI_6G_VERSION_2_2_1;
	dsi_reprogram_controller(d);
	rates = width_request_rates(f, 26797500, 25122657, 200981256, 100490625, 25122657);
	check(rates && dsi_read(d, DSI_CMD_MDP_STREAM0_TOTAL) == ((1080U << 16) | 321U),
	      "bonded narrow command retains the same clocks with a wider horizontal count");
	d->hw_version = DSI_6G_VERSION_2_5;
	d->mode_flags = MIPI_DSI_MODE_VIDEO;
	dsi_reprogram_controller(d);
	rates = width_request_rates(f, 26797500, 20098125, 160785000, 80392500, 20098125);
	check(rates && dsi_read(d, DSI_ACTIVE_H) == ((353U << 16) | 96U) &&
		(dsi_read(d, DSI_TOTAL) & 0xffff) == 396,
	      "bonded video rounds RGB depth per link and preserves the split porches");
	width_check_video_handoff(f);
	d->cphy = true;
	d->lanes = 3;
	check(width_request_rates(f, 26797500, 13398750, 93791250, 80392500, 13398750),
	      "bonded CPHY requests use 16-bit byte units and seven symbols per byte");
	bool downstream = d->downstream;

	d->downstream = true;
	d->downstream_clockrate = 100000000;
	check(width_request_rates(f, 26797500, 16748438, 117239066, 100490625, 16748438),
	      "a panel link rate below what the timing needs is not used");
	d->downstream_clockrate = 234478132;
	check(width_request_rates(f, 53595000, 33496876, 234478132, 200981250, 33496876),
	      "video runs the link at the panel's rate and scales pixel and source clocks with it");
	/* the cases after this one run a native link again */
	d->downstream = downstream;
	d->downstream_clockrate = 0;
}

/*
 * Xiaomi Pad 8 Pro: NT36532 3200x2136 at 120 Hz over two bonded 4-lane DSI 2.9
 * links, RGB101010 video, DSC 1.1 10 bpc/8 bpp with two 800x24 slices per link.
 * The link has a 427 cycle compressed active width and its DSC video engine
 * sends RGB888, so each lane runs at 0.958 Gbps; floor rounding gives
 * 159667101/119750325 Hz, one and two Hz below the rounded-up requests here.
 */
static void width_piano(struct width_fixture *f)
{
	qcom_dsi *d = &f->host;
	bool rates;

	width_configure(f, 10, true);
	d->bonded = true;
	d->hw_version = 0x20090000U;
	d->phy_timing.byte_intf_clk_div_2 = true;
	d->timing = (display_timing) {
		.clock_khz = 969645,
		.hdisplay = 3200, .hsync_start = 3434, .hsync_end = 3466, .htotal = 3498,
		.vdisplay = 2136, .vsync_start = 2204, .vsync_end = 2206, .vtotal = 2310,
	};
	f->dsc = (display_dsc_config) {
		.slice_width = 800, .slice_height = 24, .slice_count = 2,
		.slice_chunk_size = 800, .bits_per_component = 10, .bits_per_pixel = 128,
		.pic_width = 3200, .pic_height = 2136,
	};
	dsi_reprogram_controller(d);
	check(dsi_read(d, DSI_ACTIVE_H) == ((459U << 16) | 32U) &&
		dsi_read(d, DSI_ACTIVE_V) == ((2242U << 16) | 106U) &&
		dsi_read(d, DSI_TOTAL) == ((2309U << 16) | 575U) &&
		dsi_read(d, DSI_ACTIVE_HSYNC) == (16U << 16) &&
		dsi_read(d, DSI_ACTIVE_VSYNC_VPOS) == (2U << 16),
	      "piano link timing uses 427 compressed active cycles of a 576 cycle line");
	check(dsi_read(d, DSI_VIDEO_COMPRESSION_CTRL) == 0x03200b51U &&
		(dsi_read(d, DSI_VID_CFG0) & DSI_VID_DATABUS_WIDEN),
	      "piano link sends two 800 byte packets per line on a widened bus");
	width_check_video_handoff(f);
	rates = width_request_rates(f, 159667102, 119750327, 958002616, 479001306, 59875163);
	check(rates, "piano link clocks follow the depth its DSC video engine sends");
}

struct rollback_fixture {
	qcom_dsi *dsi;
	completion sent;
	uint32_t total;
	unsigned int status_reads;
};

static int rollback_modes(device *dev, display_refresh_modes *modes)
{
	static const uint8_t commands[][8] = {
		{ 0x05, 0, 0, 0, 0, 0, 1, 0x60 },
		{ 0x05, 0, 0, 0, 0, 0, 1, 0x61 },
	};
	qcom_dsi *d = container_of(dev->data, qcom_dsi, output);

	memset(modes, 0, sizeof(*modes));
	modes->count = modes->rate_count = 2;
	modes->rates[0] = 60000;
	/* Both rates accept the test TE cadence, isolating the totals check. */
	modes->rates[1] = 61000;
	for (unsigned int i = 0; i < 2; i++) {
		modes->modes[i].timing = d->timing;
		modes->modes[i].timing.htotal += i * 40U;
		modes->modes[i].timing.vtotal += i * 30U;
		modes->modes[i].refresh_millihz = modes->rates[i];
		modes->modes[i].command.data = commands[i];
		modes->modes[i].command.length = sizeof(commands[i]);
	}
	return 0;
}

static int rollback_transfer(display_mipi_dsi_host *host, uint8_t channel,
	uint8_t type, const void *tx, size_t tx_len, void *rx, size_t rx_len, uint32_t flags)
{
	struct rollback_fixture *f = host->private;
	const uint8_t *cmd = tx;

	(void)channel;
	(void)flags;
	if (tx_len != 1)
		return -EINVAL;
	if (type == MIPI_DSI_DCS_READ && *cmd == 0x0a && rx_len == 1) {
		*(uint8_t *)rx = BIT(2);
		f->status_reads++;
		return 1;
	}
	if (type != 0x05 || *cmd != 0x60 || rx_len)
		return -EINVAL;
	dsi_write(f->dsi, DSI_TOTAL, f->total);
	f->dsi->transfer_sequence++;
	complete(&f->sent);
	return 1;
}

static int rollback_te(void *arg)
{
	struct rollback_fixture *f = arg;
	int r = wait_for_completion_timeout(&f->sent, 500);
	uint64_t timestamp = display_frame_now_ns();

	if (r)
		return r;
	for (unsigned int i = 0; i < 6; i++) {
		task_msleep(20);
		timestamp += 16666666;
		display_frame_tick(f->dsi->dev, DISPLAY_FRAME_TE, timestamp);
	}
	return 0;
}

static void width_rate_rollback(struct width_fixture *f)
{
	static const display_ops display_ops = { .get_refresh_modes = rollback_modes };
	static display_driver driver = {
		.driver = { .type = DRIVER_DISPLAY },
		.ops = &display_ops,
	};
	static const display_mipi_dsi_host_ops host_ops = { .transfer_flags = rollback_transfer };
	display_mode mode = { .refresh_millihz = 60000 };
	qcom_dsi *d = &f->host;
	struct rollback_fixture rollback = { .dsi = d };
	display_rate_transaction t = {
		.previous_rate_millihz = 60000, .target_rate_millihz = 61000,
	};
	const display_rate_ops *ops = NULL;
	int r;

	width_configure(f, 8, true);
	d->dsc = NULL;
	d->bonded = true;
	d->downstream_te_external = true;
	d->host.ops = &host_ops;
	d->host.private = &rollback;
	d->output_initialized = true;
	d->output.registered = true;
	d->output.display = (display_device){ .registered = true, .dev = &f->dev,
		.modes = &mode, .mode_count = 1 };
	f->dev.data = &d->output;
	f->dev.driver = &driver.driver;
	spinlock_init(&d->irq_lock);
	mutex_init(&d->output.commit_lock, "dsi-rollback");
	atomic_set(&d->output.references, 1);
	completion_init(&rollback.sent, "dsi-rollback-sent");
	r = display_frame_init(&d->output.display);
	if (!r)
		r = qcom_dsi_refresh_init(d);
	if (!r) {
		ops = d->output.rate_ops;
		r = ops->prepare(&d->output, &t);
	}
	check(!r, "DSI rollback prepares distinct video modes");
	if (!r) {
		int result, joined, te_result = EIO;
		task *te;

		rollback.total = (1124U << 16) | 1099U;
		te = task_create_kernel_ex("dsi-rollback-te", rollback_te, &rollback,
			TASK_PRIORITY_DEFAULT, false);
		result = te ? task_start(te) : ENOMEM;
		if (!result)
			result = ops->rollback(&d->output, &t, display_frame_now_ns() + 1000000000);
		joined = te ? task_join(te, &te_result) : ENOMEM;
		log_debug("DSI rollback result=%d status reads=%u", result, rollback.status_reads);
		check(!result && !joined && !te_result && rollback.status_reads == 1 &&
			t.target_rate_millihz == 61000, "DSI rollback verifies the restored video totals");
		ops->release(&d->output, &t);
	}
	display_frame_destroy(&d->output.display);
	free(d->output.rate_modes);
	f->dev.data = NULL;
	f->dev.driver = NULL;
	d->host = (display_mipi_dsi_host){0};
}

static int qcom_dsi_width_selftest(void)
{
	struct width_fixture *f;
	int r, cleanup;

	if (retained)
		return EBUSY;
	f = zalloc(sizeof(*f));
	if (!f)
		return ENOMEM;
	passed = failed = 0;
	r = width_clocks_init(f);
	if (!r) {
		width_rate_rollback(f);
		width_matrix(f);
		width_command_transfer(f);
		width_clock_lane(f);
		width_transitions(f);
		width_clock_mode(f);
		width_panel_rate(f);
		width_bonded(f);
		width_piano(f);
	}
	for (unsigned int i = 0; i < f->host.clock_count; i++)
		clk_put(f->host.clocks[i]);
	for (unsigned int i = WIDTH_CLOCKS; i; i--)
		if (f->clocks[i - 1].registered) {
			cleanup = clk_hw_unregister(&f->clocks[i - 1].hw);
			if (cleanup) {
				retained = f;
				return cleanup;
			}
		}
	free(f);
	log_info("Qualcomm DSI width self test done: %u passed, %u failed", passed, failed);
	return r ? r : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(qcom_dsi_width, "qcom-dsi-width", "Qualcomm DSI bus width and link clocks",
			 qcom_dsi_width_selftest, SELFTEST_DEFAULT);
