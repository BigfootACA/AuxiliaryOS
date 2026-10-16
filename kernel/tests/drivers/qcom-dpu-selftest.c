/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/interaction/display/qcom/dpu/internal.h"
#include "../../drivers/interaction/display/qcom/dpu/catalog/catalog.h"
#include<kernel/tests/selftest.h>
#include<stdlib.h>

#define DPU_TEST_REG_SIZE 0x81000U

static const qcom_dpu_variant dpu_command_test_variant={
	.name="SDM845 command test",
	.core_major=4,
	.core_minor=0,
	.pipe_count=2,
	.intf_count=3,
	.ctl={0x1000,0x1200},
	.sspp={0x24000,0x26000},
	.lm={0x44000,0x45000},
	.lm_id={0,1},
	.sspp_id={DPU_SSPP_DMA0,DPU_SSPP_DMA1},
	.pingpong={0x70000,0x70800},
	.irq_banks = dpu_irq_banks_legacy,
	.pingpong_done = dpu_pp_done_legacy,
	.pingpong_rdptr = dpu_pp_rdptr_legacy,
	.te_location = DPU_TE_PINGPONG,
	.te_sources = BIT(0),
	.dsc_base=0x80000,
	.dsc_stride=0x400,
	.dsc_count=4,
	.intf={[2]=0x6b000},
	.intf_type={[2]=DPU_INTF_DSI},
	.maximum_offset=0x80d40,
};

static const display_dsc_config dpu_command_test_dsc={
	.dsc_version_major=1,
	.dsc_version_minor=1,
	.bits_per_component=8,
	.line_buf_depth=9,
	.bits_per_pixel=128,
	.pic_width=1440,
	.pic_height=2560,
	.slice_width=720,
	.slice_height=16,
	.slice_count=2,
	.slice_chunk_size=720,
	.initial_xmit_delay=512,
	.convert_rgb=true,
};

static void dpu_selftest_check(bool condition,const char*message,int*passed,int*failed){
	if(condition){
		(*passed)++;
		log_debug("pass: %s",message);
	}else{
		(*failed)++;
		log_error("FAIL: %s",message);
	}
}

static void dpu_graph_selftest(int *passed, int *failed)
{
	static const struct {
		const qcom_dpu_variant *variant;
		qcom_dpu_intf_type type;
		unsigned int port;
		unsigned int stream;
		uint32_t intf_id;
	} routes[] = {
		{&dpu_v12_0_sm8750, QCOM_DPU_INTF_DP, 2, 0, 0},
		{&dpu_v12_0_sm8750, QCOM_DPU_INTF_DP, 2, 1, 3},
		{&dpu_v12_0_sm8750, QCOM_DPU_INTF_DSI, 0, 0, 1},
		{&dpu_v12_0_sm8750, QCOM_DPU_INTF_DSI, 1, 0, 2},
		{&dpu_v9_0_sm8550, QCOM_DPU_INTF_DP, 2, 0, 0},
		{&dpu_v10_0_sm8650, QCOM_DPU_INTF_DSI, 1, 0, 2},
		{&dpu_v6_2_sc7180, QCOM_DPU_INTF_DP, 2, 0, 0},
		{&dpu_v7_2_sc7280, QCOM_DPU_INTF_DP, 3, 0, 5},
		{&dpu_v9_2_x1e80100, QCOM_DPU_INTF_DP, 5, 0, 5},
		{&dpu_v9_2_x1e80100, QCOM_DPU_INTF_DP, 4, 0, 6},
		{&dpu_v4_0_sdm845, QCOM_DPU_INTF_DSI, 2, 0, 2},
	};
	uint32_t intf_id;
	int r;

	for (unsigned int i = 0; i < ARRAY_SIZE(routes); i++) {
		intf_id = UINT32_MAX;
		r = dpu_intf_for_graph_port(routes[i].variant, routes[i].type,
					    routes[i].port, routes[i].stream, &intf_id);
		dpu_selftest_check(!r && intf_id == routes[i].intf_id,
				   "route graph port to catalog hardware interface",
				   passed, failed);
	}
	r = dpu_intf_for_graph_port(&dpu_v12_0_sm8750,
				    QCOM_DPU_INTF_DP, 0, 0, &intf_id);
	dpu_selftest_check(r == ENODEV, "reject mismatched graph interface type",
			   passed, failed);
	r = dpu_intf_for_graph_port(&dpu_v7_2_sc7280,
				    QCOM_DPU_INTF_DSI, 1, 0, &intf_id);
	dpu_selftest_check(r == ENODEV, "reject absent graph interface",
			   passed, failed);
	r = dpu_intf_for_graph_port(&dpu_v12_0_sm8750,
				    QCOM_DPU_INTF_DP, 2, 2, &intf_id);
	dpu_selftest_check(r == ENODEV, "reject absent MST stream interface",
			   passed, failed);
}

static void dpu_modern_dsc_selftest(uint8_t *registers, int *passed, int *failed)
{
	qcom_dpu *dpu = zalloc(sizeof(*dpu));
	qcom_dpu_pipe *pipe, *peer;
	uint32_t config;

	if (!dpu) {
		dpu_selftest_check(false, "allocate modern DSC fixture", passed, failed);
		return;
	}
	memzero(registers, DPU_TEST_REG_SIZE);
	dpu->base = registers;
	dpu->variant = &dpu_v12_0_sm8750;
	pipe = &dpu->pipes[0];
	peer = &dpu->pipes[1];
	pipe->dpu = dpu;
	peer->dpu = dpu;
	pipe->dsc = dpu_command_test_dsc;
	pipe->dsc.dsc_version_minor = 2;
	pipe->dsc_video = true;
	dpu_dsc_enable(pipe);
	dpu_selftest_check(dpu_read(dpu, 0x80000) == (2U << 7),
			   "modern DSC has two active slices without merge", passed, failed);
	dpu_selftest_check(dpu_read(dpu, 0x80100) >> 18 == 599,
			   "modern DSC output buffer is partitioned per slice", passed, failed);
	dpu_selftest_check((dpu_read(dpu, 0x80130) >> 10 & 0x3ff) == 128,
			   "modern RGB DSC uses effective bits per pixel", passed, failed);
	dpu_dsc_disable(pipe);
	dpu_selftest_check(!dpu_read(dpu, 0x80f04) && !dpu_read(dpu, 0x80130),
			   "modern DSC disable clears encoder and control", passed, failed);
	pipe->split_peer = peer;
	peer->split_owner = pipe;
	pipe->single_intf_split = true;
	peer->single_intf_split = true;
	peer->dsc = pipe->dsc;
	peer->dsc_video = true;
	dpu_dsc_enable(pipe);
	dpu_dsc_enable(peer);
	dpu_selftest_check(dpu_read(dpu, 0x80000) == (BIT(0) | BIT(1) | BIT(7)),
			   "modern DSC merge halves active slices per encoder", passed, failed);
	dpu_selftest_check(dpu_read(dpu, 0x80100) >> 18 == 1199 &&
			   dpu_read(dpu, 0x80200) >> 18 == 1199,
			   "modern merged encoders each own one slice buffer", passed, failed);
	dpu_selftest_check(dpu_read(dpu, 0x80f04) && dpu_read(dpu, 0x80f84),
			   "modern DSC enables even and odd encoder controls", passed, failed);
	pipe->dsc.native_420 = true;
	pipe->dsc.convert_rgb = false;
	dpu_dsc_enable(pipe);
	config = dpu_read(dpu, 0x80130);
	dpu_selftest_check((config & BIT(21)) && (config >> 10 & 0x3ff) == 256,
			   "modern native 420 doubles hardware bits per pixel", passed, failed);
	pipe->dsc.native_420 = false;
	pipe->dsc.native_422 = true;
	dpu_dsc_enable(pipe);
	config = dpu_read(dpu, 0x80130);
	dpu_selftest_check((config & BIT(22)) && (config >> 10 & 0x3ff) == 256,
			   "modern native 422 doubles hardware bits per pixel", passed, failed);
	dpu_dsc_disable(peer);
	dpu_dsc_disable(pipe);
	free(dpu);
}

static int qcom_dpu_command_selftest(void)
{
	static const display_timing mode = {
		.clock_khz = 245822,
		.hdisplay = 1440,
		.hsync_start = 1540,
		.hsync_end = 1556,
		.htotal = 1588,
		.vdisplay = 2560,
		.vsync_start = 2570,
		.vsync_end = 2572,
		.vtotal = 2580,
		.flags = DISPLAY_TIMING_NHSYNC | DISPLAY_TIMING_NVSYNC,
	};
	qcom_dpu *dpu = zalloc(sizeof(*dpu));
	qcom_dpu_pipe *pipe, *peer;
	uint8_t *registers = zalloc(DPU_TEST_REG_SIZE);
	int passed = 0;
	int failed = 0;
	int r;
	if (!dpu || !registers) {
		free(dpu);
		free(registers);
		return ENOMEM;
	}
	pipe = &dpu->pipes[0];
	peer = &dpu->pipes[1];
	dpu_graph_selftest(&passed, &failed);
	dpu->base = registers;
	dpu->variant = &dpu_command_test_variant;
	dpu->vsync_rate = 19200000U;
	pipe->dpu = dpu;
	peer->dpu = dpu;
	pipe->bound = true;
	pipe->intf_id = 2;
	pipe->intf_type = QCOM_DPU_INTF_DSI;
	pipe->crtc.private = pipe;
	pipe->video_mode = false;
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	dpu_selftest_check(r == 0, "enable SDM845 command-mode CRTC", &passed,
			   &failed);
	dpu_selftest_check(dpu_read(dpu, 0x1000 + CTL_TOP) == 0x20030U,
			   "select command mode on DSI interface 2", &passed,
			   &failed);
	dpu_selftest_check(dpu_read(dpu, 0x6b000 + INTF_TIMING_ENGINE_EN) == 0,
			   "leave video timing engine disabled", &passed,
			   &failed);
	dpu_selftest_check(dpu_read(dpu, 0x70000 + PP_TEAR_CHECK_EN) == 1,
			   "enable pingpong tear check", &passed, &failed);
	dpu_selftest_check(
		dpu_read(dpu, 0x70000 + PP_SYNC_CONFIG_VSYNC) ==
			(PP_VSYNC_COUNTER_EN | PP_VSYNC_EXTERNAL_TE | 124U),
		"program 19.2-MHz external-TE counter", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, 0x70000 + PP_SYNC_CONFIG_HEIGHT) ==
				   0xfff0U,
			   "program tear-check height", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, 0x70000 + PP_VSYNC_INIT_VAL) == 2560U,
			   "program tear-check initial line", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, 0x70000 + PP_RD_PTR_IRQ) == 2561U,
			   "program read-pointer IRQ line", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, 0x70000 + PP_START_POS) == 2560U,
			   "program command start line", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, 0x70000 + PP_SYNC_THRESH) ==
				   0x00040004U,
			   "program tear-check thresholds", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, 0x70000 + PP_SYNC_WRCOUNT) == 2565U,
			   "program tear-check write count", &passed, &failed);
	dpu_selftest_check((dpu_read(dpu, DPU_TOP_INTR_EN) & BIT(12)) != 0,
			   "select pingpong read-pointer vblank IRQ", &passed,
			   &failed);
	dpu_crtc_ops.atomic_disable(&pipe->crtc);
	dpu_selftest_check(dpu_read(dpu, 0x70000 + PP_TEAR_CHECK_EN) == 0,
			   "disable command tear check", &passed, &failed);
	memzero(registers, DPU_TEST_REG_SIZE);
	pipe->video_mode = true;
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	dpu_selftest_check(r == 0, "enable SDM845 video-mode CRTC", &passed,
			   &failed);
	dpu_selftest_check(dpu_read(dpu, 0x1000 + CTL_TOP) == 0x30U,
			   "select video mode on DSI interface 2", &passed,
			   &failed);
	dpu_selftest_check(dpu_read(dpu, 0x6b000 + INTF_TIMING_ENGINE_EN) == 1,
			   "enable video timing engine", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, 0x70000 + PP_TEAR_CHECK_EN) == 0,
			   "leave tear check disabled in video mode", &passed,
			   &failed);
	dpu_crtc_ops.atomic_disable(&pipe->crtc);
	memzero(registers, DPU_TEST_REG_SIZE);
	pipe->video_mode = false;
	peer->video_mode = false;
	pipe->split_peer = peer;
	peer->split_owner = pipe;
	pipe->single_intf_split = true;
	peer->single_intf_split = true;
	peer->bound = true;
	peer->intf_id = 2;
	peer->intf_type = QCOM_DPU_INTF_DSI;
	pipe->dsc = dpu_command_test_dsc;
	peer->dsc = dpu_command_test_dsc;
	pipe->dsc_configured = true;
	peer->dsc_configured = true;
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	dpu_selftest_check(r == 0,
			   "enable SDM845 dual-pipe DSC-merge command mode",
			   &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, 0x80000) ==
				   (DSC_MODE_SPLIT_PANEL | DSC_MODE_MULTIPLEX),
			   "configure DSC0 merge mode", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, 0x80400) ==
				   (DSC_MODE_SPLIT_PANEL | DSC_MODE_MULTIPLEX),
			   "configure DSC1 merge mode", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, 0x70000 + PP_DSC_MODE) == 1,
			   "route pingpong 0 through DSC0", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, 0x70800 + PP_DSC_MODE) == 1,
			   "route pingpong 1 through DSC1", &passed, &failed);
	dpu_selftest_check(
		(dpu_read(dpu, 0x70000 + PP_DCE_DATA_OUT_SWAP) & BIT(18)) != 0,
		"enable pingpong 0 DSC endian routing", &passed, &failed);
	dpu_selftest_check(
		(dpu_read(dpu, 0x70800 + PP_DCE_DATA_OUT_SWAP) & BIT(18)) != 0,
		"enable pingpong 1 DSC endian routing", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, DPU_TOP_SPLIT_ENABLE) == 1,
			   "enable pingpong split routing", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, DPU_TOP_SPLIT_LOWER_CTRL) ==
				   DPU_TOP_SPLIT_FREE_RUN,
			   "enable command split lower path", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, DPU_TOP_SPLIT_UPPER_CTRL) ==
				   DPU_TOP_SPLIT_FREE_RUN,
			   "enable command split upper path", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, DPU_TOP_PPB0_CONFIG) ==
				   (DPU_TOP_PPB_SPLIT_ENABLE | (3U << 20)),
			   "route PPB0 to DSI interface 2", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, DPU_TOP_PPB0_CTL) ==
				   DPU_TOP_PPB_HORZ_SPLIT,
			   "enable PPB0 horizontal split", &passed, &failed);
	dpu_crtc_ops.atomic_disable(&pipe->crtc);
	dpu_selftest_check(dpu_read(dpu, 0x70000 + PP_DSC_MODE) == 0 &&
				   dpu_read(dpu, 0x70800 + PP_DSC_MODE) == 0,
			   "disable both DSC pingpong routes", &passed,
			   &failed);
	dpu_selftest_check(
		!(dpu_read(dpu, 0x70000 + PP_DCE_DATA_OUT_SWAP) & BIT(18)) &&
			!(dpu_read(dpu, 0x70800 + PP_DCE_DATA_OUT_SWAP) &
			  BIT(18)),
		"disable both DSC endian routes", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, DPU_TOP_SPLIT_ENABLE) == 0,
			   "disable pingpong split routing", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, DPU_TOP_PPB0_CONFIG) == 0 &&
				   dpu_read(dpu, DPU_TOP_PPB0_CTL) == 0,
			   "disable PPB0 split routing", &passed, &failed);
	dpu_modern_dsc_selftest(registers, &passed, &failed);
	free(registers);
	free(dpu);
	log_info("=== Qualcomm DPU self test: %d passed, %d failed ===", passed,
		 failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(qcom_dpu,"qcom-dpu","Qualcomm DPU command-mode self test",qcom_dpu_command_selftest,SELFTEST_DEFAULT);
