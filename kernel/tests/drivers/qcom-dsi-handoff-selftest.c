// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-dsi-handoff-test"
#include "../../drivers/interaction/display/qcom/qcom-dsi/qcom-dsi-host.h"
#include "../../drivers/interaction/display/qcom/dpu/internal.h"
#include "../../drivers/interaction/display/qcom/dpu/catalog/catalog.h"
#include "../../drivers/soc/phy/qcom/qcom-dsi-phy/qcom-dsi-phy.h"
#include <kernel/tests/selftest.h>
#include <stdlib.h>

struct handoff_fixture {
	qcom_dsi host;
	qcom_dsi_phy phy;
	qcom_dpu dpu;
	device dev;
	uint32_t controller[0x300 / 4], common[0x200 / 4], pll[0x300 / 4];
};

static unsigned int passed, failed;
static const display_timing mode = {
	.clock_khz = 10000,
	.hdisplay = 100, .hsync_start = 110, .hsync_end = 120, .htotal = 130,
	.vdisplay = 200, .vsync_start = 210, .vsync_end = 220, .vtotal = 230,
};

static void check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
}

static unsigned int firmware_warnings;
static bool firmware_reject_ctl;
static bool firmware_reject_picture;

static bool firmware_warning_capture(log_level level,const char *text,size_t length,void *data)
{
	static const char prefix[] = "firmware INTF_";

	(void)level;
	(void)data;
	if (!text || length < sizeof(prefix) - 1 || !strstr(text, prefix))
		return true;
	firmware_warnings++;
	if (text && strstr(text, "CTL mode"))
		firmware_reject_ctl = true;
	if (text && strstr(text, "DSC picture"))
		firmware_reject_picture = true;
	return true;
}

static void fallback_frame_submit(qcom_dpu *dpu, void *data)
{
	qcom_dpu_pipe *pipe = data;
	unsigned int ctl = dpu->variant->ctl[dpu_pipe_ctl_index(pipe)];

	dpu_write(dpu, ctl + CTL_FLUSH, 0);
	pipe->frame_events += pipe->frame_required;
}

static int fallback_tests(void)
{
	qcom_dpu *dpu = zalloc(sizeof(*dpu));
	qcom_dpu_pipe *pipe;
	int r;

	if (!dpu)
		return ENOMEM;
	dpu->variant = &dpu_v4_0_sdm845;
	dpu->base = zalloc(dpu->variant->maximum_offset + 4);
	if (!dpu->base) {
		free(dpu);
		return ENOMEM;
	}
	pipe = &dpu->pipes[0];
	spinlock_init(&dpu->irq_lock);
	dpu->test_irq_notify = fallback_frame_submit;
	dpu->test_irq_data = pipe;
	pipe->dpu = dpu;
	pipe->bound = pipe->mode_on = pipe->video_mode = true;
	pipe->intf_id = 1;
	pipe->commit_nonblocking = true;
	pipe->firmware_fallback = true;
	pipe->staged_valid = true;
	pipe->staged_slot = 1;
	pipe->staged_size = 4096;
	pipe->dma_routed = true;
	pipe->scanout[0].buffers[0].cpu = (void *)1;
	pipe->scanout[0].buffers[0].dma = 0x1000;
	dpu_write(dpu, dpu->variant->sspp[0] + SSPP_SRC0_ADDR, 0x1000);
	pipe->crtc.private = pipe;
	pipe->crtc.ops = &dpu_crtc_ops;
	completion_init(&pipe->frame_done, "dsi-fallback-frame");
	r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	check(!r && !pipe->firmware_fallback && !pipe->frame_pending,
	      "nonblocking cold fallback retires firmware after its first native frame");
	free(dpu->base);
	free(dpu);
	return r;
}

static void controller_tests(struct handoff_fixture *f)
{
	qcom_dsi *d = &f->host;
	display_dsc_config dsc = { .slice_chunk_size = 16, .slice_count = 2, .bits_per_component = 8 };
	uint32_t control = DSI_CTRL_ENABLE | DSI_CTRL_CLOCK_LANE | (0xfU << 4);

	d->base = (uint8_t *)f->controller;
	d->length = sizeof(f->controller);
	d->lanes = 4;
	d->format = MIPI_DSI_FMT_RGB888;
	dsi_write(d, DSI_RESET, 0xa5);
	dsi_write(d, DSI_PHY_RESET, 0x5a);
	dsi_write(d, DSI_CTRL, control | DSI_CTRL_COMMAND_MODE);
	dsi_write(d, DSI_CMD_CFG0, dsi_command_format(d->format));
	dsi_write(d, DSI_CMD_MDP_STREAM0_CTRL, (301U << 16) | MIPI_DSI_DCS_LONG_WRITE);
	dsi_write(d, DSI_CMD_MDP_STREAM0_TOTAL, (200U << 16) | 100U);
	check(dsi_firmware_mode_valid(d, &mode), "recognize an enabled command engine without video timing");
	dsi_write(d, DSI_COMMAND_COMPRESSION_CTRL, 0x39003900);
	check(dsi_firmware_mode_valid(d, &mode), "ignore datatype fields with both command compression streams disabled");
	dsi_write(d, DSI_COMMAND_COMPRESSION_CTRL, 0x39003900 | DSI_COMPRESSION_ENABLE);
	check(!dsi_firmware_mode_valid(d, &mode), "reject enabled stream zero compression for an uncompressed panel");
	dsi_write(d, DSI_COMMAND_COMPRESSION_CTRL, 0x39003900 | (DSI_COMPRESSION_ENABLE << 16));
	check(!dsi_firmware_mode_valid(d, &mode), "reject enabled stream one compression for an uncompressed panel");
	dsi_write(d, DSI_COMMAND_COMPRESSION_CTRL, 0x39003900);
	d->mode_flags = MIPI_DSI_MODE_VIDEO;
	check(!dsi_firmware_mode_valid(d, &mode), "a command engine cannot satisfy video adoption");
	dsi_write(d, DSI_CTRL, control | DSI_CTRL_VIDEO_MODE);
	dsi_write(d, DSI_ACTIVE_H, (120U << 16) | 20U);
	dsi_write(d, DSI_ACTIVE_V, (210U << 16) | 10U);
	check(dsi_firmware_mode_valid(d, &mode), "video adoption uses the active video window");
	dsi_write(d, DSI_VIDEO_COMPRESSION_CTRL, 0xb00);
	check(dsi_firmware_mode_valid(d, &mode), "ignore inactive video compression datatype");
	dsi_write(d, DSI_VIDEO_COMPRESSION_CTRL, 0xb00 | DSI_COMPRESSION_ENABLE);
	check(!dsi_firmware_mode_valid(d, &mode), "reject enabled video compression for an uncompressed panel");
	d->mode_flags = 0;
	check(!dsi_firmware_mode_valid(d, &mode), "a video engine cannot satisfy command adoption");
	dsi_write(d, DSI_CTRL, control | DSI_CTRL_COMMAND_MODE);
	dsi_write(d, DSI_CMD_MDP_STREAM0_TOTAL, (199U << 16) | 100U);
	check(!dsi_firmware_mode_valid(d, &mode), "reject a stale command frame size");
	dsi_write(d, DSI_CMD_MDP_STREAM0_TOTAL, (200U << 16) | 100U);
	dsi_write(d, DSI_CLK_STATUS, DSI_CLK_ERROR_MASK);
	check(!dsi_firmware_mode_valid(d, &mode), "reject a controller reporting PLL unlock");
	dsi_write(d, DSI_CLK_STATUS, 0);
	dsi_write(d, DSI_CTRL, control & ~DSI_CTRL_ENABLE);
	check(!dsi_firmware_mode_valid(d, &mode), "a disabled firmware link requires cold start");
	dsi_write(d, DSI_CTRL, (control | DSI_CTRL_COMMAND_MODE) & ~DSI_CTRL_LANE0);
	check(!dsi_firmware_mode_valid(d, &mode), "reject a different active lane count");
	dsi_write(d, DSI_CTRL, control | DSI_CTRL_COMMAND_MODE);
	d->dsc = &dsc;
	dsi_write(d, DSI_COMMAND_COMPRESSION_CTRL, DSI_COMPRESSION_ENABLE |
		  DSI_COMPRESSION_EOL(2) | DSI_COMPRESSION_PKTS(1) |
		  DSI_COMPRESSION_DATATYPE(MIPI_DSI_DCS_LONG_WRITE));
	dsi_write(d, DSI_COMMAND_COMPRESSION_CTRL2, 16);
	dsi_write(d, DSI_CMD_MDP_STREAM0_CTRL, (17U << 16) | MIPI_DSI_DCS_LONG_WRITE);
	dsi_write(d, DSI_CMD_MDP_STREAM0_TOTAL, (200U << 16) | 11U);
	check(dsi_firmware_mode_valid(d, &mode), "adopt active command DSC packet geometry");
	dsi_write(d, DSI_COMMAND_COMPRESSION_CTRL, dsi_read(d, DSI_COMMAND_COMPRESSION_CTRL) |
		  (DSI_COMPRESSION_ENABLE << 16));
	check(!dsi_firmware_mode_valid(d, &mode), "reject unexpected DSC on command stream one");
	dsi_write(d, DSI_COMMAND_COMPRESSION_CTRL, DSI_COMPRESSION_ENABLE |
		  DSI_COMPRESSION_EOL(2) | DSI_COMPRESSION_PKTS(1) |
		  DSI_COMPRESSION_DATATYPE(MIPI_DSI_DCS_LONG_WRITE));
	dsi_write(d, DSI_COMMAND_COMPRESSION_CTRL2, 17);
	check(!dsi_firmware_mode_valid(d, &mode), "reject an incompatible compression chunk");
	d->downstream_slices_per_packet = 2;
	dsi_write(d, DSI_COMMAND_COMPRESSION_CTRL, DSI_COMPRESSION_ENABLE |
		  DSI_COMPRESSION_EOL(2) |
		  DSI_COMPRESSION_DATATYPE(MIPI_DSI_DCS_LONG_WRITE));
	dsi_write(d, DSI_COMMAND_COMPRESSION_CTRL2, 0);
	dsi_write(d, DSI_CMD_MDP_STREAM0_CTRL, (33U << 16) | MIPI_DSI_DCS_LONG_WRITE);
	check(dsi_firmware_mode_valid(d, &mode),
	      "adopt single-packet command DSC when firmware leaves CTRL2 zero");
	d->downstream_slices_per_packet = 0;
	check(dsi_read(d, DSI_RESET) == 0xa5 && dsi_read(d, DSI_PHY_RESET) == 0x5a,
	      "adoption validation never resets the controller or PHY");
	d->dsc = NULL;
	const display_timing native = {
		.clock_khz = 167706,
		.hdisplay = 1080, .hsync_start = 1136, .hsync_end = 1154, .htotal = 1210,
		.vdisplay = 2248, .vsync_start = 2274, .vsync_end = 2286, .vtotal = 2310,
	};
	d->mode_flags = 0;
	dsi_write(d, DSI_CTRL, 0x1f5);
	dsi_write(d, DSI_CMD_CFG0, 0x100008);
	dsi_write(d, DSI_CMD_MDP_STREAM0_CTRL, 0xca90039);
	dsi_write(d, DSI_CMD_MDP_STREAM0_TOTAL, 0x8c80438);
	dsi_write(d, DSI_CLK_STATUS, 0x8037c3);
	dsi_write(d, DSI_COMMAND_COMPRESSION_CTRL, 0x39003900);
	check(dsi_firmware_mode_valid(d, &native), "adopt the running RGB888 command register snapshot");
	dsi_write(d, DSI_COMMAND_COMPRESSION_CTRL, 0x39003900 | DSI_COMPRESSION_ENABLE);
	check(!dsi_firmware_mode_valid(d, &native), "reject active compression in the uncompressed register snapshot");
}

static int phy_tests(struct handoff_fixture *f)
{
	static const qcom_dsi_phy_variant variant = {
		.name = "RAM 10nm", .generation = QCOM_DSI_PHY_10NM,
		.min_pll_rate = 1000000000, .max_pll_rate = 3500000000ULL,
	};
	qcom_dsi_phy_config config = {
		.bit_rate = 1200000000, .pixel_rate = 150000000, .esc_rate = 19200000,
		.lanes = 4, .continuous_clock = true, .adopt = true,
	};
	qcom_dsi_phy *p = &f->phy;
	uint32_t saved_common[ARRAY_SIZE(f->common)], saved_pll[ARRAY_SIZE(f->pll)];
	int r;

	p->dev = &f->dev;
	p->variant = &variant;
	p->base = (uint8_t *)f->common;
	p->base_length = sizeof(f->common);
	p->pll_base = (uint8_t *)f->pll;
	p->pll_length = sizeof(f->pll);
	p->lane = (phy) { .ops = &qcom_dsi_phy_ops, .private = p };
	p->initialized = true;
	spinlock_init(&p->lock);
	f->common[0x10 / 4] = 0x41;
	f->common[0x14 / 4] = 1;
	f->common[0x24 / 4] = 0x7f;
	f->common[0x3c / 4] = 1;
	f->common[0xec / 4] = 1;
	f->common[0x38 / 4] = 0xabcdef;
	f->pll[0xcc / 4] = 31;
	f->pll[0xd8 / 4] = 1;
	f->pll[0x1a0 / 4] = 1;
	memcpy(saved_common, f->common, sizeof(saved_common));
	memcpy(saved_pll, f->pll, sizeof(saved_pll));
	r = dsi_phy_check_adoption(p, &config);
	check(!r && !p->pll_on && !memcmp(saved_common, f->common, sizeof(saved_common)) &&
	      !memcmp(saved_pll, f->pll, sizeof(saved_pll)),
	      "preflight PLL adoption without changing the PHY register image");
	r = qcom_dsi_phy_ops.configure(&p->lane, &config);
	if (r)
		return r;
	r = qcom_dsi_phy_ops.power_on(&p->lane);
	check(!r && p->powered && p->pll_on && f->common[0x38 / 4] == 0xabcdef &&
	      f->common[0x24 / 4] == 0x7f && f->common[0x3c / 4] == 1,
	      "adopt a locked running PHY without reprogramming its lanes or PLL");
	if (r)
		return r;
	/* The fixture has no providers; retain its RAM image for rejection checks. */
	p->powered = p->hardware_on = p->pll_on = false;
	f->pll[0x1a0 / 4] = 0;
	r = qcom_dsi_phy_ops.power_on(&p->lane);
	check(r == ENXIO && !p->powered && !p->hardware_on && f->common[0x38 / 4] == 0xabcdef,
	      "an unlocked PLL rejects adoption without rewriting PHY state");
	f->pll[0x1a0 / 4] = 1;
	f->pll[0xd0 / 4] = 1;
	f->pll[0xd8 / 4] = 0;
	r = qcom_dsi_phy_ops.power_on(&p->lane);
	check(r == ENXIO && !p->powered, "reject a fractional PLL rate outside panel tolerance");
	f->pll[0xd0 / 4] = 0;
	f->pll[0xd8 / 4] = 1;
	f->common[0x38 / 4] &= ~1U;
	r = qcom_dsi_phy_ops.power_on(&p->lane);
	check(r == ENXIO && !p->powered, "a stale lock bit with a stopped PLL requires cold start");
	return 0;
}

static int route_tests(struct handoff_fixture *f)
{
	qcom_dpu *dpu = &f->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[0];
	qcom_dpu_pipe *peer = &dpu->pipes[1];
	uint32_t v12_control, v12_cfg;
	uint32_t primary_ctl, peer_ctl, primary_cfg, peer_cfg;
	uint32_t picture, picture_value;
	log_backend *capture;
	qcom_mdss *mdss;
	unsigned int first_count, second_count;
	bool captured, first_ctl, first_picture, second_picture;
	int result, r;

	dpu->dev = &f->dev;
	dpu->variant = &dpu_v4_0_sdm845;
	dpu->base = zalloc(dpu->variant->maximum_offset + 4);
	if (!dpu->base)
		return ENOMEM;
	pipe->dpu = dpu;
	pipe->bound = true;
	pipe->intf_id = 1;
	pipe->crtc.private = pipe;
	pipe->crtc.ops = &dpu_crtc_ops;
	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_TOP, dpu_ctl_top_config(1, false));
	check(dpu_firmware_route_valid(pipe), "command adoption validates its native CTL and pingpong route");
	dpu_block_write(dpu, dpu->variant->pingpong[0], PP_DSC_MODE, 1);
	check(!dpu_firmware_route_valid(pipe), "reject a firmware compression path absent from the native mode");
	dpu_block_write(dpu, dpu->variant->pingpong[0], PP_DSC_MODE, 0);
	dpu_block_write(dpu, dpu->variant->ctl[1], CTL_TOP, dpu_ctl_top_config(1, false));
	check(!dpu_firmware_route_valid(pipe), "reject a second firmware CTL targeting the same interface");
	dpu_block_write(dpu, dpu->variant->ctl[1], CTL_TOP, 0);
	pipe->video_mode = true;
	check(!dpu_firmware_route_valid(pipe), "DPU and DSI cannot adopt different link modes");
	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_TOP, dpu_ctl_top_config(1, true));
	check(dpu_firmware_route_valid(pipe), "video adoption checks the video CTL mode");
	pipe->firmware_adopted = true;
	r = qcom_dpu_prepare_firmware(&pipe->crtc, &mode, false);
	check(!r && !pipe->firmware_adopted, "cold fallback clears the shared DPU adoption decision");
	r = qcom_dpu_prepare_firmware(&pipe->crtc, &mode, true);
	check(r == ENXIO && !pipe->firmware_adopted, "a DT description alone never authorizes DPU adoption");
	free(dpu->base);
	dpu->variant = &dpu_v12_0_sm8750;
	dpu->base = zalloc(dpu->variant->maximum_offset + 4);
	if (!dpu->base)
		return ENOMEM;
	pipe->dsc = (display_dsc_config) {
		.dsc_version_major = 1, .dsc_version_minor = 2,
		.bits_per_component = 8, .line_buf_depth = 9, .bits_per_pixel = 128,
		.pic_width = 1920, .pic_height = 1080, .slice_width = 960,
		.slice_height = 12, .slice_count = 2, .slice_chunk_size = 960,
		.initial_xmit_delay = 512, .convert_rgb = true,
	};
	pipe->dsc_configured = pipe->dsc_video = true;
	v12_control = dpu->variant->dsc_base + DSC_CTL_BASE_EVEN;
	v12_cfg = v12_control + DSC_CFG;
	dpu_write(dpu, v12_control + DSC_4HS_MERGE_CFG, 0x55aaU);
	dpu_write(dpu, v12_control + DSC_4HS_MERGE_EN, 0x55aaU);
	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_INTF_ACTIVE, BIT(pipe->intf_id));
	dpu_dsc_enable(pipe);
	check(!dpu_read(dpu, v12_control + DSC_4HS_MERGE_CFG) &&
		!dpu_read(dpu, v12_control + DSC_4HS_MERGE_EN),
		"v10+ video DSC clears the 4HS merge registers");
	check(dpu_firmware_route_valid(pipe), "modern video adoption retains active DSC route geometry");
	pipe->dsc_video = false;
	check(!dpu_firmware_route_valid(pipe), "command DSC cannot satisfy an active video DSC route");
	pipe->dsc_video = true;
	pipe->dsc_configured = false;
	check(!dpu_firmware_route_valid(pipe), "reject active modern DSC for an uncompressed video route");
	pipe->dsc_configured = true;
	pipe->dsc_video = false;
	pipe->video_mode = false;
	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_TOP, dpu_ctl_top_config(pipe->intf_id, false));
	dpu_dsc_enable(pipe);
	check(!(dpu_read(dpu, v12_cfg) & BIT(17)) &&
		!dpu_read(dpu, v12_control + DSC_4HS_MERGE_CFG) &&
		!dpu_read(dpu, v12_control + DSC_4HS_MERGE_EN),
		"v10+ command DSC keeps DSC_CFG bit 17 clear");
	check(dpu_firmware_route_valid(pipe), "v10+ command DSC adopts clear bit 17");
	dpu_write(dpu, v12_cfg, dpu_read(dpu, v12_cfg) | BIT(17));
	check(dpu_firmware_route_valid(pipe), "v10+ command DSC adopts mainline bit 17 set");
	dpu_write(dpu, v12_cfg, dpu_read(dpu, v12_cfg) & ~BIT(17));
	free(dpu->base);
	dpu->variant = &dpu_v9_0_sm8550;
	dpu->base = zalloc(dpu->variant->maximum_offset + 4);
	if (!dpu->base)
		return ENOMEM;
	pipe->dsc = (display_dsc_config) {
		.dsc_version_major = 1, .dsc_version_minor = 1,
		.bits_per_component = 10, .line_buf_depth = 11,
		.bits_per_pixel = 160, .pic_width = 1116, .pic_height = 2480,
		.slice_width = 558, .slice_height = 20, .slice_count = 2,
		.slice_chunk_size = 698, .initial_xmit_delay = 410,
		.convert_rgb = true,
	};
	peer->dsc = pipe->dsc;
	peer->dpu = dpu;
	pipe->dsc_configured = peer->dsc_configured = true;
	pipe->dsc_video = peer->dsc_video = false;
	pipe->video_mode = peer->video_mode = false;
	pipe->split_peer = peer;
	peer->split_owner = pipe;
	pipe->single_intf_split = peer->single_intf_split = true;
	pipe->intf_id = peer->intf_id = 1;
	peer->bound = true;
	primary_ctl = dpu->variant->dsc_base + DSC_CTL_BASE_EVEN;
	peer_ctl = dpu->variant->dsc_base + DSC_CTL_BASE_ODD;
	primary_cfg = primary_ctl + DSC_CFG;
	peer_cfg = peer_ctl + DSC_CFG;
	dpu_write(dpu, primary_ctl + DSC_4HS_MERGE_CFG, 0x55aaU);
	dpu_write(dpu, primary_ctl + DSC_4HS_MERGE_EN, 0x55aaU);
	dpu_write(dpu, peer_ctl + DSC_4HS_MERGE_CFG, 0x55aaU);
	dpu_write(dpu, peer_ctl + DSC_4HS_MERGE_EN, 0x55aaU);
	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_TOP, dpu_ctl_top_config(1, false));
	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_INTF_ACTIVE, BIT(1));
	dpu_dsc_enable(pipe);
	dpu_dsc_enable(peer);
	check(dpu_read(dpu, primary_ctl + DSC_4HS_MERGE_CFG) == 0x55aaU &&
		dpu_read(dpu, primary_ctl + DSC_4HS_MERGE_EN) == 0x55aaU &&
		dpu_read(dpu, peer_ctl + DSC_4HS_MERGE_CFG) == 0x55aaU &&
		dpu_read(dpu, peer_ctl + DSC_4HS_MERGE_EN) == 0x55aaU,
		"SM8550 command DSC does not write the v10+ 4HS merge registers");
	dpu_write(dpu, primary_cfg, dpu_read(dpu, primary_cfg) | BIT(17));
	dpu_write(dpu, peer_cfg, dpu_read(dpu, peer_cfg) | BIT(17));
	check(dpu_firmware_route_valid(pipe),
		"SM8550 command DSC adopts firmware with DSC_CFG bit 17 set");
	dpu_write(dpu, primary_cfg, dpu_read(dpu, primary_cfg) & ~BIT(17));
	dpu_write(dpu, peer_cfg, dpu_read(dpu, peer_cfg) & ~BIT(17));
	check(dpu_firmware_route_valid(pipe),
		"SM8550 command DSC adopts firmware with DSC_CFG bit 17 clear");
	dpu_dsc_enable(pipe);
	dpu_dsc_enable(peer);
	check((dpu_read(dpu, primary_cfg) & BIT(17)) &&
		(dpu_read(dpu, peer_cfg) & BIT(17)),
		"SM8550 command DSC programs the DSC_CFG command bit");
	dpu_write(dpu, primary_cfg, dpu_read(dpu, primary_cfg) & ~BIT(12));
	dpu_write(dpu, peer_cfg, dpu_read(dpu, peer_cfg) & ~BIT(12));
	check(!dpu_firmware_route_valid(pipe),
		"SM8550 command DSC still rejects a split-panel mismatch");
	dpu_write(dpu, primary_cfg, dpu_read(dpu, primary_cfg) | BIT(12));
	dpu_write(dpu, peer_cfg, dpu_read(dpu, peer_cfg) | BIT(12));
	peer->dsc_video = true;
	check(!dpu_firmware_route_valid(pipe),
		"SM8550 command DSC rejects a video-mode encoder in command mode");
	peer->dsc_video = false;

	pipe->split_peer = NULL;
	peer->split_owner = NULL;
	pipe->single_intf_split = peer->single_intf_split = false;
	peer->dsc_configured = false;
	pipe->video_mode = pipe->dsc_video = false;
	pipe->dsc_configured = true;
	memset(dpu->base, 0, dpu->variant->maximum_offset + 4U);
	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_TOP, dpu_ctl_top_config(pipe->intf_id, false));
	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_INTF_ACTIVE, BIT(pipe->intf_id));
	dpu_dsc_enable(pipe);
	check(dpu_firmware_route_valid(pipe),
		"SM8550 single-pipe command route is valid");

	picture = dpu->variant->dsc_base + DSC_ENC_BASE_EVEN + DSC_PICTURE_SIZE;
	picture_value = ((uint32_t)pipe->dsc.pic_height << 16) | pipe->dsc.pic_width;
	capture = log_register_flush_cb_no_replay("qcom-dsi-warn-test",
		LOG_WARNING, firmware_warning_capture, NULL);
	captured = capture != NULL;
	pipe->firmware_reject_logged = false;
	firmware_warnings = 0;
	firmware_reject_ctl = firmware_reject_picture = false;
	log_warn("unrelated warning during firmware route capture");
	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_TOP, dpu_ctl_top_config(pipe->intf_id, true));
	dpu_write(dpu, picture, 0);
	dpu_firmware_route_valid(pipe);
	dpu_firmware_route_valid(pipe);
	first_count = firmware_warnings;
	first_ctl = firmware_reject_ctl;
	first_picture = firmware_reject_picture;
	pipe->firmware_reject_logged = false;
	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_TOP, dpu_ctl_top_config(pipe->intf_id, false));
	firmware_warnings = 0;
	firmware_reject_ctl = firmware_reject_picture = false;
	dpu_firmware_route_valid(pipe);
	second_count = firmware_warnings;
	second_picture = firmware_reject_picture;
	dpu_write(dpu, picture, picture_value);
	if (capture)
		(void)log_unregister_flush_cb(capture);
	check(captured, "capture firmware route warnings");
	check(first_count == 1 && first_ctl && !first_picture,
		"preflight warns once for the first rejected CTL field");
	check(second_count == 1 && second_picture,
		"preflight warns for the next rejected DSC field after reset");

	mdss = qcom_mdss_firmware_test_alloc(BIT(pipe->intf_id));
	if (!mdss) {
		free(dpu->base);
		dpu->base = NULL;
		return ENOMEM;
	}
	display_firmware_framebuffers_test_reset();
	dpu->mdss = mdss;
	pipe->mode_on = pipe->frame_pending = pipe->firmware_completed = false;
	dpu_write(dpu, picture, 0);
	capture = log_register_flush_cb_no_replay("qcom-dsi-preflight-warn-test",
		LOG_WARNING, firmware_warning_capture, NULL);
	captured = capture != NULL;
	firmware_warnings = 0;
	firmware_reject_ctl = firmware_reject_picture = false;
	result = qcom_dpu_prepare_firmware(&pipe->crtc, &mode, true);
	if (capture)
		(void)log_unregister_flush_cb(capture);
	dpu_write(dpu, picture, picture_value);
	dpu->mdss = NULL;
	free(mdss);
	check(captured, "capture preflight route warnings");
	check(result == ENXIO && firmware_warnings == 1 && firmware_reject_picture,
		"preflight warns once for the first rejected DSC field");
	free(dpu->base);
	dpu->base = NULL;
	return 0;
}

static bool same_registers(const struct handoff_fixture *a, const struct handoff_fixture *b)
{
	return !memcmp(a->controller, b->controller, sizeof(a->controller)) &&
	       !memcmp(a->common, b->common, sizeof(a->common)) &&
	       !memcmp(a->pll, b->pll, sizeof(a->pll));
}

static int preflight_tests(struct handoff_fixture *f)
{
	struct handoff_fixture *peer = zalloc(sizeof(*peer)), *saved = zalloc(sizeof(*saved));
	qcom_dsi *d = &f->host;
	display_timing native = mode;
	device_mem resources[2] = {{.real = 0x1000}, {.real = 0x2000}};
	int r;

	if (!peer || !saved) {
		free(peer);
		free(saved);
		return ENOMEM;
	}
	native.clock_khz = 200000;
	d->dsc = NULL;
	d->dev = &f->dev;
	d->dsi_phy = &f->phy.lane;
	d->dev->res = &resources[0];
	f->common[0x10 / 4] = 0x31;
	f->common[0x38 / 4] = 1;
	dsi_write(d, DSI_CTRL, 0x1f5);
	dsi_write(d, DSI_CMD_CFG0, dsi_command_format(d->format));
	dsi_write(d, DSI_CMD_MDP_STREAM0_CTRL, (301U << 16) | MIPI_DSI_DCS_LONG_WRITE);
	dsi_write(d, DSI_CMD_MDP_STREAM0_TOTAL, (200U << 16) | 100U);
	dsi_write(d, DSI_COMMAND_COMPRESSION_CTRL, 0x39003900);
	*saved = *f;
	r = dsi_preflight_adoption(d, NULL, &native);
	check(!r && same_registers(f, saved) && !f->phy.pll_on,
	      "single-link preflight accepts matching DSI and PHY without hardware writes");
	d->dpu_bound = true;
	r = dsi_preflight_adoption(d, NULL, &native);
	check(r == EINVAL && same_registers(f, saved) && !d->adopted,
	      "single-link DPU rejection leaves DSI trigger and PHY untouched");
	f->pll[0x1a0 / 4] = 0;
	*saved = *f;
	r = dsi_preflight_adoption(d, NULL, &native);
	check(r == ENXIO && same_registers(f, saved),
	      "a failed PHY preflight stops before the shared DPU decision");
	f->pll[0x1a0 / 4] = 1;
	d->bonded = true;
	native.clock_khz *= 2;
	dsi_write(d, DSI_CMD_MDP_STREAM0_CTRL, (151U << 16) | MIPI_DSI_DCS_LONG_WRITE);
	dsi_write(d, DSI_CMD_MDP_STREAM0_TOTAL, (200U << 16) | 50U);
	*peer = *f;
	peer->host.dev = &peer->dev;
	peer->dev.res = &resources[1];
	peer->host.base = (uint8_t *)peer->controller;
	peer->host.dsi_phy = &peer->phy.lane;
	peer->phy.base = (uint8_t *)peer->common;
	peer->phy.pll_base = (uint8_t *)peer->pll;
	peer->phy.lane.private = &peer->phy;
	peer->phy.id = 1;
	peer->common[0x14 / 4] |= BIT(2);
	peer->common[0xec / 4] = 0;
	*saved = *f;
	r = dsi_preflight_adoption(d, &peer->host, &native);
	check(r == ENXIO && same_registers(f, saved) && !d->adopted,
	      "bonded sink rejection leaves the valid source PHY and trigger untouched");
	peer->common[0xec / 4] = 1;
	r = dsi_preflight_adoption(d, &peer->host, &native);
	check(r == EINVAL && same_registers(f, saved) && !peer->phy.pll_on,
	      "bonded DPU rejection follows both read-only PHY checks");
	*saved = *peer;
	r = dsi_preflight_adoption(&peer->host, d, &native);
	check(r == EINVAL && same_registers(peer, saved) && !peer->host.adopted,
	      "reverse bonded owner keeps the peer register image on DPU rejection");
	d->dev->res = NULL;
	free(peer);
	free(saved);
	return 0;
}

static int video_compat_tests(void)
{
	static const qcom_dsi_phy_variant variant = {
		.generation = QCOM_DSI_PHY_7NM, .supports_cphy = true,
		.min_pll_rate = 600000000, .max_pll_rate = 5000000000ULL,
	};
	static const display_timing timing = {
		.clock_khz = 915552,
		.hdisplay = 1904, .hsync_start = 2180, .hsync_end = 2212, .htotal = 2244,
		.vdisplay = 3040, .vsync_start = 3066, .vsync_end = 3070, .vtotal = 3400,
	};
	display_dsc_config dsc = {
		.dsc_version_major = 1, .dsc_version_minor = 2,
		.bits_per_component = 10, .slice_width = 476, .slice_height = 20,
		.slice_count = 2, .slice_chunk_size = 476,
	};
	struct handoff_fixture *f = zalloc(2 * sizeof(*f));
	struct handoff_fixture *saved = zalloc(2 * sizeof(*saved));
	device_mem resources[2] = {{.real = 0xae94000}, {.real = 0xae96000}};
	int r;

	if (!f || !saved) {
		free(f);
		free(saved);
		return ENOMEM;
	}
	for (unsigned int i = 0; i < 2; i++) {
		qcom_dsi *d = &f[i].host;
		qcom_dsi_phy *p = &f[i].phy;

		d->dev = &f[i].dev;
		d->dev->res = &resources[i];
		d->base = (uint8_t *)f[i].controller;
		d->length = sizeof(f[i].controller);
		d->mode_flags = MIPI_DSI_MODE_VIDEO;
		d->format = MIPI_DSI_FMT_RGB101010;
		d->hw_version = 0x20090000;
		d->is_6g = d->bonded = d->cphy = true;
		d->lanes = 3;
		d->dsc = &dsc;
		d->downstream_slices_per_packet = 2;
		d->dsi_phy = &p->lane;
		p->variant = &variant;
		p->dev = d->dev;
		p->id = i;
		p->base = (uint8_t *)f[i].common;
		p->base_length = sizeof(f[i].common);
		p->pll_base = (uint8_t *)f[i].pll;
		p->pll_length = sizeof(f[i].pll);
		p->lane = (phy) { .ops = &qcom_dsi_phy_ops, .private = p };
		dsi_write(d, DSI_CTRL, 0x77);
		dsi_write(d, DSI_VID_CFG0, 0x22009240);
		dsi_write(d, DSI_CMD_CFG0, 0x6100009);
		dsi_write(d, DSI_CMD_CFG1, 0x13c2c);
		dsi_write(d, DSI_CMD_MODE_MDP_CTRL2, 0x110006);
		dsi_write(d, DSI_ACTIVE_H, 0x11e0020);
		dsi_write(d, DSI_ACTIVE_V, 0xd2e014e);
		dsi_write(d, DSI_TOTAL, 0xd4701a7);
		dsi_write(d, DSI_ACTIVE_HSYNC, 0x100000);
		dsi_write(d, DSI_VIDEO_COMPRESSION_CTRL, 0x3b80b11);
		dsi_write(d, DSI_COMMAND_COMPRESSION_CTRL, 0x39003900);
		dsi_write(d, DSI_CLK_STATUS, 0x8067c3);
		dsi_write(d, DSI_RESET, 0xa5);
		dsi_write(d, DSI_PHY_RESET, 0x5a);
		phy_write(p, 0x10, 0x21);
		phy_write(p, 0x14, i ? 0x34 : 0x30);
		phy_write(p, 0x24, 0x7f);
		phy_write(p, 0x3c, 1);
		phy_write(p, 0x140, 0x1f);
		pll_write(p, 0xe0, 0x13);
		pll_write(p, 0xe4, 0x0f);
		pll_write(p, 0xe8, 0xd7);
		pll_write(p, 0xec, 2);
		pll_write(p, 0x1b0, 0x51);
		check(dsi_firmware_mode_valid(d, &timing), "captured bonded video DSC register image matches timing");
	}
	f[0].dpu.dev = &f[0].dev;
	f[0].dpu.variant = &dpu_v12_0_sm8750;
	qcom_dpu_pipe *pipe = &f[0].dpu.pipes[0];
	pipe->dpu = &f[0].dpu;
	pipe->bound = pipe->video_mode = true;
	pipe->intf_id = 1;
	pipe->crtc.private = pipe;
	pipe->crtc.ops = &dpu_crtc_ops;
	pipe->split_peer = &f[0].dpu.pipes[1];
	pipe->split_peer->dpu = &f[0].dpu;
	pipe->split_peer->bound = pipe->split_peer->video_mode = true;
	pipe->split_peer->intf_id = 2;
	pipe->split_peer->split_owner = pipe;
	f[0].host.crtc = &pipe->crtc;
	f[0].host.dpu_bound = true;
	memcpy(saved, f, 2 * sizeof(*f));
	r = dsi_preflight_adoption(&f[0].host, &f[1].host, &timing);
	check(!r && pipe->firmware_adopted && pipe->firmware_video_compat &&
	      same_registers(&f[0], &saved[0]) && same_registers(&f[1], &saved[1]),
	      "captured 7nm bonded video selects adoption without any cold reset despite a stricter DPU audit");
	phy_write(&f[1].phy, 0x140, 0);
	memcpy(saved, f, 2 * sizeof(*f));
	r = dsi_preflight_adoption(&f[0].host, &f[1].host, &timing);
	check(!r && pipe->firmware_video_compat && same_registers(&f[0], &saved[0]) &&
	      same_registers(&f[1], &saved[1]),
	      "read-only slave readiness audit cannot destructively restart established video");
	f[0].host.mode_flags = 0;
	pipe->firmware_adopted = pipe->firmware_video_compat = false;
	r = dsi_preflight_adoption(&f[0].host, &f[1].host, &timing);
	check(r == ENXIO && !pipe->firmware_adopted,
	      "command mode keeps the strict shared adoption decision");
	free(saved);
	free(f);
	return 0;
}

extern qcom_dsi_error_snapshot dsi_test_cleared;

/* DSI 6G registers by their raw offsets, as downstream dsi_ctrl_reg.h numbers them. */
#define RAW_STATUS0         0x008U
#define RAW_FIFO_STATUS     0x00cU
#define RAW_ACK_ERR_STATUS  0x068U
#define RAW_DLN0_PHY_ERR    0x0b4U
#define RAW_TIMEOUT_STATUS  0x0c0U
#define RAW_ERR_INT_MASK0   0x10cU
#define RAW_INT_CTRL        0x110U
#define RAW_CLK_STATUS      0x120U

static uint32_t raw_read(struct handoff_fixture *f, uint32_t offset)
{
	return f->controller[offset / 4];
}

static void raw_write(struct handoff_fixture *f, uint32_t offset, uint32_t value)
{
	f->controller[offset / 4] = value;
}

/*
 * Interrupt state firmware or this kernel left behind for the next owner, as
 * read on a 6G controller whose next driver storms on DSI_IRQ_ERROR: the
 * error mask this driver programs, every HS lane FIFO underflow latched.
 */
static void irq_quiesce_tests(struct handoff_fixture *f)
{
	qcom_dsi *d = &f->host;
	/* Downstream DSI_INT_CTRL: status at the even bits, each enable above it. */
	static const unsigned int status_bits[] = { 0, 8, 10, 12, 14, 16, 20, 24, 28, 30 };
	uint32_t masks = 0, latched = 0;

	for (unsigned int i = 0; i < ARRAY_SIZE(status_bits); i++) {
		latched |= BIT(status_bits[i]);
		masks |= BIT(status_bits[i] + 1);
	}
	d->dev = &f->dev;
	d->is_6g = true;
	d->raw_base = (uint8_t *)f->controller;
	d->raw_length = sizeof(f->controller);
	d->base = d->raw_base + DSI_6G_REG_SHIFT;
	d->length = d->raw_length - DSI_6G_REG_SHIFT;
	raw_write(f, RAW_INT_CTRL, masks | latched);
	raw_write(f, RAW_ERR_INT_MASK0, 0x13ff3fe0U);
	/* Bits downstream clears that the command-error masks leave out. */
	raw_write(f, RAW_ACK_ERR_STATUS, 0x10000010U);
	raw_write(f, RAW_TIMEOUT_STATUS, 0x1U);
	raw_write(f, RAW_DLN0_PHY_ERR, 0x1000U);
	raw_write(f, RAW_FIFO_STATUS, 0x99991090U);
	raw_write(f, RAW_CLK_STATUS, 0x10001U);
	raw_write(f, RAW_STATUS0, 0x80000001U);
	dsi_test_cleared = (qcom_dsi_error_snapshot){0};
	dsi_handoff_quiesce_irqs(d);
	/* 1 = masked; lanes 0-3 HS FIFO underflow at bits 26, 27, 29, 30 */
	check((raw_read(f, RAW_ERR_INT_MASK0) & 0x6c000000U) == 0x6c000000U,
	      "DSI handoff masks the four lane HS FIFO underflow error sources");
	check((raw_read(f, RAW_ERR_INT_MASK0) & ~0x6c000000U) == (0x13ff3fe0U & ~0x6c000000U),
	      "DSI handoff leaves every other error mask bit as it was");
	check(!(raw_read(f, RAW_INT_CTRL) & masks),
	      "DSI handoff masks every interrupt enable");
	check(raw_read(f, RAW_INT_CTRL) == latched,
	      "DSI handoff acknowledges every latched interrupt status, ERROR included");
	check(dsi_test_cleared.fifo == 0x99991090U,
	      "DSI handoff writes the latched FIFO status back whole");
	check(dsi_test_cleared.ack == 0x10000010U && dsi_test_cleared.timeout == 0x1U &&
	      dsi_test_cleared.phy == 0x1000U && dsi_test_cleared.clock == 0x10001U &&
	      dsi_test_cleared.status == 0x80000001U && !raw_read(f, RAW_ACK_ERR_STATUS),
	      "DSI handoff writes every other latched error register back whole");
	memset(f->controller, 0, sizeof(f->controller));
	d->raw_base = d->base = NULL;
	d->raw_length = d->length = 0;
	d->is_6g = false;
	d->dev = NULL;
}

static int handoff_selftest(void)
{
	struct handoff_fixture *f = zalloc(sizeof(*f));
	int r;

	if (!f)
		return ENOMEM;
	passed = failed = 0;
	irq_quiesce_tests(f);
	controller_tests(f);
	r = phy_tests(f);
	if (!r)
		r = route_tests(f);
	if (!r)
		r = preflight_tests(f);
	if (!r)
		r = video_compat_tests();
	if (!r)
		r = fallback_tests();

	int retire = qcom_mdss_firmware_fallback_enable_selftest();
	check(!retire, "remove simplefb after a cold-fallback DPU enable failure");
	retire = qcom_mdss_firmware_fallback_flush_selftest();
	check(!retire, "remove simplefb after the first cold-fallback flush fails");
	retire = qcom_mdss_firmware_fallback_unbind_selftest();
	check(!retire, "remove simplefb when a cold-fallback DPU is unbound");
	retire = qcom_mdss_firmware_fallback_mdss_unbind_selftest();
	check(!retire, "remove simplefb when MDSS is unbound during cold fallback");
	retire = qcom_mdss_firmware_clock_handoff_selftest();
	check(!retire,
		"release the boot display clock handoff before cold fallback");
	retire = qcom_dsi_firmware_fallback_failure_selftest();
	check(!retire, "DSI power-on failure retires cold fallback before retry");
	retire = qcom_mdss_firmware_retire_selftest();
	check(!retire && display_firmware_framebuffers_retired(),
	      "release the firmware framebuffer when a cold reset fails");
	retire = qcom_mdss_firmware_retire_teardown_selftest();
	check(!retire, "stop retirement retries before teardown and resume after busy removal");
	free(f);
	log_info("Qualcomm DSI handoff self test: %u passed, %u failed", passed, failed);
	return r ? r : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(qcom_dsi_handoff, "qcom-dsi-handoff", "Qualcomm mode-consistent firmware handoff",
			 handoff_selftest, SELFTEST_DEFAULT);
