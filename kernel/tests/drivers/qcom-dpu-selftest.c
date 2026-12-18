/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/interaction/display/qcom/dpu/internal.h"
#include "../../drivers/interaction/display/qcom/dpu/catalog/catalog.h"
#include<kernel/tests/selftest.h>
#include<stdlib.h>

#define DPU_TEST_REG_SIZE 0x82000U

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
	.pingpong_dsc=true,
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

struct dpu_overflow_test {
	unsigned int calls;
	unsigned int fail_call;
	bool add;
	bool mul;
	uint64_t left;
	uint64_t right;
};

static struct dpu_overflow_test dpu_overflow_state;

static bool dpu_test_add_overflow(uint64_t left, uint64_t right,
				  uint64_t *result)
{
	struct dpu_overflow_test *state = &dpu_overflow_state;

	state->calls++;
	if (state->add && state->calls == state->fail_call) {
		state->left = left;
		state->right = right;
		return __builtin_add_overflow(UINT64_MAX, 1U, result);
	}
	return __builtin_add_overflow(left, right, result);
}

static bool dpu_test_mul_overflow(uint64_t left, uint64_t right,
				  uint64_t *result)
{
	struct dpu_overflow_test *state = &dpu_overflow_state;

	state->calls++;
	if (state->mul && state->calls == state->fail_call) {
		state->left = left;
		state->right = right;
		return __builtin_mul_overflow(UINT64_MAX, 2U, result);
	}
	return __builtin_mul_overflow(left, right, result);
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
		{&dpu_v8_0_sc8280xp, QCOM_DPU_INTF_DP, 0, 0, 0},
		{&dpu_v8_0_sc8280xp, QCOM_DPU_INTF_DP, 0, 1, 3},
		{&dpu_v8_0_sc8280xp, QCOM_DPU_INTF_DP, 4, 0, 4},
		{&dpu_v8_0_sc8280xp, QCOM_DPU_INTF_DP, 4, 1, 8},
		{&dpu_v8_0_sc8280xp, QCOM_DPU_INTF_DP, 5, 0, 5},
		{&dpu_v8_0_sc8280xp, QCOM_DPU_INTF_DP, 6, 0, 6},
		{&dpu_v8_0_sc8280xp, QCOM_DPU_INTF_DP, 6, 1, 7},
		{&dpu_v8_0_sc8280xp, QCOM_DPU_INTF_DSI, 1, 0, 1},
		{&dpu_v8_0_sc8280xp, QCOM_DPU_INTF_DSI, 2, 0, 2},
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
	qcom_dpu_pipe malformed_pipe;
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
	dpu->variant = &dpu_v9_0_sm8550;
	pipe->dsc = (display_dsc_config) {
		.dsc_version_major=1,.dsc_version_minor=1,.bits_per_component=10,
		.bits_per_pixel=160,.pic_width=1116,.pic_height=2480,
		.slice_width=558,.slice_height=20,.slice_count=2,.slice_chunk_size=698,
		.initial_xmit_delay=410,.line_buf_depth=11,.convert_rgb=true,
	};
	pipe->dsc_video = false;
	peer->dsc = pipe->dsc;
	peer->dsc_video = false;
	dpu_dsc_enable(pipe);
	dpu_dsc_enable(peer);
	dpu_selftest_check((dpu_read(dpu,0x80100)&0xffU)==3U&&
			   (dpu_read(dpu,0x80200)&0xffU)==3U,
			   "merged 10bpp encoders account for pipeline and output latency",passed,failed);
	dpu_selftest_check(dpu_read(dpu,0x80100)>>18==2399U,
			   "RGB encoder keeps its full output buffer",passed,failed);
	pipe->split_peer = NULL;
	peer->split_owner = NULL;
	pipe->single_intf_split = false;
	pipe->dsc = (display_dsc_config) {
		.dsc_version_major = 1, .dsc_version_minor = 1,
		.bits_per_component = 10, .bits_per_pixel = 160,
		.pic_width = 1200, .pic_height = 2480,
		.slice_width = 300, .slice_height = 20, .slice_count = 4,
		.slice_chunk_size = 230, .initial_xmit_delay = 410,
		.line_buf_depth = 11, .convert_rgb = true,
	};
	pipe->dsc_video = false;
	dpu->variant = &dpu_v9_0_sm8550;
	dpu_selftest_check(dpu_dsc_initial_lines(pipe, &pipe->dsc) == 7U,
			   "DSC latency preserves the ordered output buffer formula",
			   passed, failed);
	pipe->dsc.initial_xmit_delay = 745;
	dpu_selftest_check(dpu_dsc_initial_lines(pipe, &pipe->dsc) == 8U,
			   "DSC latency boundary keeps the ordered output buffer",
			   passed, failed);
	dpu->variant = &dpu_v10_0_sm8650;
	malformed_pipe = *pipe;
	malformed_pipe.dpu = dpu;
	malformed_pipe.dsc = (display_dsc_config) {
		.bits_per_component = UINT8_MAX,
		.bits_per_pixel = UINT16_MAX,
		.pic_width = UINT16_MAX,
		.slice_width = UINT16_MAX,
		.slice_count = UINT8_MAX,
		.slice_chunk_size = UINT16_MAX,
		.initial_xmit_delay = 410,
	};
	dpu_overflow_state = (struct dpu_overflow_test){ .mul = true, .fail_call = 1 };
	dpu_dsc_test_set_overflow_hooks(dpu_test_add_overflow,
					dpu_test_mul_overflow);
	dpu_selftest_check(dpu_dsc_initial_lines(&malformed_pipe,
						 &malformed_pipe.dsc) == UINT_MAX &&
			   dpu_overflow_state.calls == 1 &&
			   dpu_overflow_state.left == 92U &&
			   dpu_overflow_state.right == 3U,
			   "reject a genuinely overflowing DSC latency multiplication",
			   passed, failed);
	malformed_pipe.dsc = (display_dsc_config) {
		.bits_per_component = UINT8_MAX,
		.bits_per_pixel = UINT16_MAX,
		.pic_width = UINT16_MAX,
		.slice_width = UINT16_MAX,
		.slice_count = UINT8_MAX,
		.slice_chunk_size = 698,
		.initial_xmit_delay = UINT16_MAX,
	};
	dpu_overflow_state = (struct dpu_overflow_test){ .add = true, .fail_call = 2 };
	dpu_selftest_check(dpu_dsc_initial_lines(&malformed_pipe,
						 &malformed_pipe.dsc) == UINT_MAX &&
			   dpu_overflow_state.calls == 2 &&
			   dpu_overflow_state.left == 276U &&
			   dpu_overflow_state.right == UINT16_MAX,
			   "reject a genuinely overflowing DSC latency addition",
			   passed, failed);
	dpu->variant = &dpu_v9_0_sm8550;
	malformed_pipe = *pipe;
	malformed_pipe.dpu = dpu;
	malformed_pipe.dsc = (display_dsc_config) {
		.bits_per_component = 10,
		.bits_per_pixel = 160,
		.pic_width = 1200,
		.slice_width = 300,
		.slice_count = 4,
		.slice_chunk_size = 230,
		.initial_xmit_delay = 410,
	};
	malformed_pipe.dsc.slice_width = 0;
	dpu_selftest_check(dpu_dsc_initial_lines(&malformed_pipe,
						 &malformed_pipe.dsc) == UINT_MAX,
			   "reject zero slice width in the SM8550 latency branch",
			   passed, failed);
	malformed_pipe.dsc = (display_dsc_config) {
		.bits_per_component = 10,
		.bits_per_pixel = 0,
		.pic_width = 1200,
		.slice_width = 300,
		.slice_count = 4,
		.slice_chunk_size = 230,
		.initial_xmit_delay = 410,
	};
	dpu_selftest_check(dpu_dsc_initial_lines(&malformed_pipe,
						 &malformed_pipe.dsc) == UINT_MAX,
			   "reject zero bits per pixel in the SM8550 latency branch",
			   passed, failed);
	qcom_dpu_variant zero_output_variant = dpu_v9_0_sm8550;

	zero_output_variant.dsc_latency.output_width = 0;
	dpu->variant = &zero_output_variant;
	malformed_pipe.dsc = (display_dsc_config) {
		.bits_per_component = 10,
		.bits_per_pixel = 160,
		.pic_width = 1200,
		.slice_width = 300,
		.slice_count = 4,
		.slice_chunk_size = 230,
		.initial_xmit_delay = 410,
	};
	dpu_selftest_check(dpu_dsc_initial_lines(&malformed_pipe,
						 &malformed_pipe.dsc) == UINT_MAX,
			   "reject zero output width in the SM8550 latency branch",
			   passed, failed);
	dpu->variant = &dpu_v9_0_sm8550;
	malformed_pipe.dsc = (display_dsc_config) {
		.bits_per_component = 10,
		.bits_per_pixel = 160,
		.pic_width = 1200,
		.slice_width = 300,
		.slice_count = 1,
		.slice_chunk_size = 230,
		.initial_xmit_delay = 410,
	};
	malformed_pipe.single_intf_split = true;
	dpu_selftest_check(dpu_dsc_initial_lines(&malformed_pipe,
						 &malformed_pipe.dsc) == UINT_MAX,
			   "reject one slice with SM8550 multiplexing",
			   passed, failed);
	malformed_pipe.single_intf_split = false;
	dpu_overflow_state = (struct dpu_overflow_test){ .add = true, .fail_call = 12 };
	dpu_dsc_test_set_overflow_hooks(dpu_test_add_overflow,
					dpu_test_mul_overflow);
	malformed_pipe.dsc = (display_dsc_config) {
		.bits_per_component = 10,
		.bits_per_pixel = 160,
		.pic_width = 1200,
		.slice_width = 300,
		.slice_count = 4,
		.slice_chunk_size = 230,
		.initial_xmit_delay = 410,
	};
	dpu_selftest_check(dpu_dsc_initial_lines(&malformed_pipe,
						 &malformed_pipe.dsc) == UINT_MAX &&
			   dpu_overflow_state.calls == 12 &&
			   dpu_overflow_state.left == 576U &&
			   dpu_overflow_state.right == 48U,
			   "reject checked SM8550 latency addition overflow",
			   passed, failed);
	dpu_overflow_state = (struct dpu_overflow_test){ .mul = true, .fail_call = 11 };
	dpu_selftest_check(dpu_dsc_initial_lines(&malformed_pipe,
						 &malformed_pipe.dsc) == UINT_MAX &&
			   dpu_overflow_state.calls == 11 &&
			   dpu_overflow_state.left == 64U &&
			   dpu_overflow_state.right == 9U,
			   "reject checked SM8550 latency multiplication overflow",
			   passed, failed);
	dpu_dsc_test_set_overflow_hooks(NULL, NULL);
	dpu_dsc_disable(peer);
	dpu_dsc_disable(pipe);
	free(dpu);
}

/*
 * Xiaomi Pad 8 Pro: two DSI interfaces, each fed by its own encoder with two
 * 800x24 slices of a 3200x2136 10 bpc/8 bpp DSC 1.1 picture. The NT36532 DDIC
 * register 0x91 carries the decoder's own model: scale increment 671, scale
 * decrement 11 and first-line BPG 1158, which the encoders must match.
 */
static int dpu_piano_dsc(display_dsc_config *dsc)
{
	static const uint16_t thresholds[] = {
		896, 1792, 2688, 3584, 4480, 5376, 6272, 6720, 7168, 7616, 7744, 7872, 8000, 8064,
	};
	static const int8_t ranges[][3] = {
		{ 0, 8, 2 }, { 4, 8, 0 }, { 5, 9, 0 }, { 5, 10, -2 }, { 7, 11, -4 },
		{ 7, 11, -6 }, { 7, 11, -8 }, { 7, 12, -8 }, { 7, 13, -8 }, { 7, 14, -10 },
		{ 9, 15, -10 }, { 9, 16, -12 }, { 9, 17, -12 }, { 11, 17, -12 }, { 17, 19, -12 },
	};

	*dsc = (display_dsc_config) {
		.dsc_version_major = 1, .dsc_version_minor = 1, .line_buf_depth = 11,
		.bits_per_component = 10, .slice_count = 2, .slice_width = 800, .slice_height = 24,
		.pic_width = 3200, .pic_height = 2136, .bits_per_pixel = 8U << 4,
		.convert_rgb = true, .block_pred_enable = true,
		.rc_tgt_offset_high = 3, .rc_tgt_offset_low = 3, .rc_edge_factor = 6,
		.rc_quant_incr_limit0 = 15, .rc_quant_incr_limit1 = 15,
		.initial_xmit_delay = 512, .first_line_bpg_offset = 13, .initial_offset = 6144,
		.rc_model_size = 8192, .flatness_min_qp = 7, .flatness_max_qp = 16,
		.initial_scale_value = 32, .mux_word_size = 48,
	};
	for (unsigned int i = 0; i < ARRAY_SIZE(thresholds); i++)
		dsc->rc_buf_thresh[i] = thresholds[i] >> 6;
	for (unsigned int i = 0; i < ARRAY_SIZE(ranges); i++)
		dsc->rc_range_params[i] = (display_dsc_rc_range) {
			.range_min_qp = (uint8_t)ranges[i][0],
			.range_max_qp = (uint8_t)ranges[i][1],
			.range_bpg_offset = (uint8_t)ranges[i][2] & 0x3fU,
		};
	return display_dsc_compute_rc_parameters(dsc);
}

static void dpu_piano_dsc_selftest(uint8_t *registers, int *passed, int *failed)
{
	static const uint32_t encoders[] = { 0x80100, 0x80200 };
	static const uint32_t controls[] = { 0x80f04, 0x80f84 };
	qcom_dpu *dpu = zalloc(sizeof(*dpu));
	display_dsc_config dsc;
	bool good = true;

	if (!dpu) {
		dpu_selftest_check(false, "allocate piano DSC fixture", passed, failed);
		return;
	}
	dpu_selftest_check(!dpu_piano_dsc(&dsc) && dsc.slice_chunk_size == 800,
			   "piano DSC model computes 800 byte slice chunks", passed, failed);
	memzero(registers, DPU_TEST_REG_SIZE);
	dpu->base = registers;
	dpu->variant = &dpu_v12_0_sm8750;
	for (unsigned int i = 0; i < 2; i++) {
		dpu->pipes[i].dpu = dpu;
		dpu->pipes[i].dsc = dsc;
		dpu->pipes[i].dsc_video = true;
	}
	dpu->pipes[0].split_peer = &dpu->pipes[1];
	dpu->pipes[1].split_owner = &dpu->pipes[0];
	dpu_dsc_enable(&dpu->pipes[0]);
	dpu_dsc_enable(&dpu->pipes[1]);
	dpu_selftest_check(dpu_read(dpu, 0x80000) == (BIT(0) | (2U << 7)),
			   "piano encoders split the panel without merging slices", passed, failed);
	for (unsigned int i = 0; i < ARRAY_SIZE(encoders); i++) {
		uint32_t enc = encoders[i];

		/*
		 * The SM8750 Hardent latency gives 3 initial lines, as Android
		 * reads back; a v10+ encoder with 10-bpc input sets bit 12.
		 */
		good &= dpu_read(dpu, enc + DSC_ENC_DF_CTRL) ==
			(3U | BIT(9) | BIT(12) | (599U << 18));
		good &= dpu_read(dpu, enc + DSC_MAIN_CONF) == 0x101202daU;
		good &= dpu_read(dpu, enc + DSC_PICTURE_SIZE) == ((2136U << 16) | 3200U);
		good &= dpu_read(dpu, enc + DSC_SLICE_SIZE) == ((24U << 16) | 800U);
		good &= dpu_read(dpu, enc + DSC_RC_SCALE_INC_DEC) == ((11U << 16) | 671U);
		good &= (dpu_read(dpu, enc + DSC_RC_OFFSETS_2) & 0xffffU) == 1158U;
		good &= dpu_read(dpu, controls[i]) == (BIT(0) | BIT(12));
	}
	dpu_selftest_check(good, "piano encoders match the NT36532 decoder rate model", passed, failed);
	dpu_dsc_disable(&dpu->pipes[1]);
	dpu_dsc_disable(&dpu->pipes[0]);
	free(dpu);
}

/*
 * Xiaomi Pad 8 Pro scans out through INTF1 and INTF2. Linux drives the pair
 * from one CTL with INTF1 as master and requests the split flush.
 */
static void dpu_piano_ctl_selftest(uint8_t *registers, int *passed, int *failed)
{
	static const display_timing mode = {
		.clock_khz = 969645,
		.hdisplay = 3200, .hsync_start = 3434, .hsync_end = 3466, .htotal = 3498,
		.vdisplay = 2136, .vsync_start = 2204, .vsync_end = 2206, .vtotal = 2310,
		.flags = DISPLAY_TIMING_NHSYNC | DISPLAY_TIMING_NVSYNC,
	};
	qcom_dpu *dpu = zalloc(sizeof(*dpu));
	const qcom_dpu_variant *v = &dpu_v12_0_sm8750;
	uint32_t compressed = INTF_CFG2_DATABUS_WIDEN | INTF_CFG2_DCE_DATA_COMPRESS;
	display_dsc_config dsc;
	bool good = true;
	int r;

	if (!dpu || dpu_piano_dsc(&dsc)) {
		dpu_selftest_check(false, "prepare piano CTL fixture", passed, failed);
		free(dpu);
		return;
	}
	memzero(registers, DPU_TEST_REG_SIZE);
	dpu->base = registers;
	dpu->variant = v;
	for (unsigned int i = 0; i < 2; i++) {
		qcom_dpu_pipe *pipe = &dpu->pipes[i];

		pipe->dpu = dpu;
		pipe->bound = true;
		pipe->intf_id = 1 + i;
		pipe->intf_type = QCOM_DPU_INTF_DSI;
		pipe->video_mode = true;
		pipe->dsc = dsc;
		pipe->dsc_configured = true;
		pipe->dsc_video = true;
	}
	dpu->pipes[0].split_peer = &dpu->pipes[1];
	dpu->pipes[1].split_owner = &dpu->pipes[0];
	dpu->pipes[0].crtc.private = &dpu->pipes[0];
	r = dpu_crtc_ops.atomic_enable(&dpu->pipes[0].crtc, &mode);
	dpu_selftest_check(r == 0, "enable the piano bonded video CRTC", passed, failed);
	dpu_selftest_check(dpu_read(dpu, v->ctl[0] + CTL_INTF_ACTIVE) == (BIT(1) | BIT(2)) &&
			   dpu_read(dpu, v->ctl[0] + CTL_INTF_MASTER) == BIT(1) &&
			   dpu_read(dpu, v->ctl[0] + CTL_DSC_ACTIVE) == (BIT(0) | BIT(1)) &&
			   !dpu_read(dpu, v->ctl[1] + CTL_INTF_ACTIVE) &&
			   !dpu_read(dpu, v->ctl[1] + CTL_DSC_ACTIVE),
			   "piano drives both interfaces and encoders from CTL0", passed, failed);
	dpu_selftest_check(dpu_read(dpu, DPU_TOP_SSPP_SPARE) == 1 &&
			   dpu_read(dpu, DPU_TOP_SPLIT_ENABLE) == 1,
			   "piano requests the single split flush", passed, failed);
	for (unsigned int i = 1; i <= 2; i++) {
		good &= dpu_read(dpu, v->intf[i] + INTF_HSYNC_CTL) == ((576U << 16) | 16U);
		good &= (dpu_read(dpu, v->intf[i] + INTF_CONFIG2) & compressed) == compressed;
		good &= dpu->pipes[i - 1].timing_engine_pending &&
			!dpu_read(dpu, v->intf[i] + INTF_TIMING_ENGINE_EN);
	}
	dpu_selftest_check(good, "piano interfaces run 576 cycle compressed lines", passed, failed);
	dpu_crtc_ops.atomic_disable(&dpu->pipes[0].crtc);
	dpu_selftest_check(!dpu_read(dpu, v->ctl[0] + CTL_INTF_ACTIVE) &&
			   !dpu_read(dpu, v->ctl[0] + CTL_INTF_MASTER) &&
			   !dpu_read(dpu, v->ctl[0] + CTL_DSC_ACTIVE) &&
			   !dpu_read(dpu, DPU_TOP_SPLIT_ENABLE),
			   "piano disable releases the shared CTL and split", passed, failed);
	free(dpu);
}

static void dpu_dsc_topology_selftest(uint8_t *registers, const display_timing *mode,
				     int *passed, int *failed)
{
	qcom_dpu_variant legacy = dpu_command_test_variant;
	qcom_dpu *dpu = zalloc(sizeof(*dpu));
	device dev = {0};

	if (!dpu) {
		dpu_selftest_check(false, "allocate DSC topology fixture", passed, failed);
		return;
	}
	legacy.intf[1] = 0x6a000;
	legacy.intf_type[1] = DPU_INTF_DSI;
	for (unsigned int modern = 0; modern < 2; modern++)
		for (unsigned int bonded = 0; bonded < 2; bonded++)
			for (unsigned int video = 0; video < 2; video++) {
				const qcom_dpu_variant *v = modern ? &dpu_v12_0_sm8750 : &legacy;
				qcom_dpu_pipe *pipe = &dpu->pipes[0], *peer = &dpu->pipes[1];
				uint32_t top, active;
				int r;

				memzero(registers, DPU_TEST_REG_SIZE);
				memzero(dpu, sizeof(*dpu));
				dpu->base = registers;
				dpu->dev = &dev;
				dpu->variant = v;
				dpu->vsync_rate = 19200000U;
				for (unsigned int i = 0; i <= bonded; i++) {
					qcom_dpu_pipe *part = &dpu->pipes[i];

					part->dpu = dpu;
					part->bound = true;
					part->intf_id = 1 + i;
					part->intf_type = QCOM_DPU_INTF_DSI;
					part->video_mode = video;
					part->dsc = dpu_command_test_dsc;
					if (bonded)
						part->dsc.slice_count = 1;
					part->dsc_configured = true;
					part->dsc_video = video;
				}
				pipe->crtc.private = pipe;
				if (bonded) {
					pipe->split_peer = peer;
					peer->split_owner = pipe;
				}
				r = dpu_crtc_ops.atomic_enable(&pipe->crtc, mode);
				dpu_selftest_check(!r, bonded ? "enable two-interface DSC topology" :
						   "enable 1LM/1DSC topology", passed, failed);
				if (r)
					continue;
				dpu_selftest_check(dpu_read(dpu, DPU_TOP_SPLIT_ENABLE) == bonded &&
						   !dpu_read(dpu, DPU_TOP_PPB0_CONFIG) &&
						   !dpu_read(dpu, DPU_TOP_PPB1_CONFIG),
						   "DSC topology keeps interface split separate from PP output split",
						   passed, failed);
				dpu_selftest_check(v->pingpong_dsc ?
						   dpu_read(dpu, v->pingpong[0] + PP_DSC_MODE) == 1 &&
						   dpu_read(dpu, v->pingpong[1] + PP_DSC_MODE) == bonded :
						   !dpu_read(dpu, v->pingpong[0] + PP_DSC_MODE) &&
						   !dpu_read(dpu, v->pingpong[1] + PP_DSC_MODE),
						   "DSC topology enables only its own pingpong encoders", passed, failed);
				if (modern) {
					dpu_selftest_check(dpu_read(dpu, v->ctl[0] + CTL_INTF_ACTIVE) ==
							   (BIT(1) | (bonded ? BIT(2) : 0)) &&
							   dpu_read(dpu, v->ctl[0] + CTL_DSC_ACTIVE) ==
							   (BIT(0) | (bonded ? BIT(1) : 0)) &&
							   !dpu_read(dpu, v->ctl[1] + CTL_INTF_ACTIVE),
							   "modern DSC topology shares the owner's CTL", passed, failed);
				} else {
					uint32_t common = (video ? DSC_MODE_VIDEO : 0) |
						(bonded ? DSC_MODE_SPLIT_PANEL : 0);

					dpu_selftest_check(dpu_read(dpu, 0x80000) == common &&
							   (!bonded || dpu_read(dpu, 0x80400) == common) &&
							   dpu_read(dpu, v->ctl[0] + CTL_TOP) ==
							   (0x20U | (video ? 0 : BIT(17))) &&
							   dpu_read(dpu, v->ctl[1] + CTL_TOP) ==
							   (bonded ? 0x30U | (video ? 0 : BIT(17)) : 0),
							   "legacy DSC topology uses separate CTLs without multiplexing",
							   passed, failed);
				}
				dpu_selftest_check(dpu_firmware_route_valid(pipe),
						   "adopt the matching DSC topology in command and video mode",
						   passed, failed);
				if (modern && bonded) {
					uint32_t odd = 0x80000U + DSC_CTL_BASE_ODD + DSC_CFG;
					uint32_t config = dpu_read(dpu, odd);

					/* Hardware reads a DSC 1.2 ping-pong's DSC registers as 0. */
					for (unsigned int i = 0; i < 2; i++) {
						dpu_write(dpu, v->pingpong[i] + PP_DSC_MODE, 0);
						dpu_write(dpu, v->pingpong[i] + PP_DCE_DATA_OUT_SWAP, 0);
					}
					dpu_selftest_check(dpu_firmware_route_valid(pipe),
							   "adopt a split DSC 1.2 topology from its encoders",
							   passed, failed);
					dpu_write(dpu, odd, config & ~BIT(0));
					dpu_selftest_check(!dpu_firmware_route_valid(pipe),
							   "reject a split DSC topology with one encoder off",
							   passed, failed);
					dpu_write(dpu, odd, config);
				}
				if (bonded) {
					top = dpu_read(dpu, v->ctl[1] + CTL_TOP);
					active = dpu_read(dpu, v->ctl[0] + CTL_INTF_ACTIVE);
					if (modern)
						dpu_write(dpu, v->ctl[0] + CTL_INTF_ACTIVE, BIT(1));
					else
						dpu_write(dpu, v->ctl[1] + CTL_TOP, top ^ BIT(17));
					dpu_selftest_check(!dpu_firmware_route_valid(pipe),
							   "two-interface DSC adoption checks the peer route and mode",
							   passed, failed);
					dpu_write(dpu, v->ctl[0] + CTL_INTF_ACTIVE, active);
					dpu_write(dpu, v->ctl[1] + CTL_TOP, top);
				}
				dpu_crtc_ops.atomic_disable(&pipe->crtc);
				dpu_selftest_check(!dpu_read(dpu, DPU_TOP_SPLIT_ENABLE) &&
						   !dpu_read(dpu, v->pingpong[0] + PP_DSC_MODE) &&
						   !dpu_read(dpu, v->pingpong[1] + PP_DSC_MODE),
						   "disable every DSC topology route", passed, failed);
			}
	free(dpu);
}

/* The DPU "mdp" region starts one page into MDSS, as Linux maps it. */
#define DPU_TEST_MDP_IN_MDSS 0x1000U

/*
 * Ping-pong bases from the Linux dpu1 catalogs (dpu_4_0_sdm845.h,
 * dpu_9_0_sm8550.h, dpu_12_0_sm8750.h, dpu_12_4_eliza.h), all relative to
 * the "mdp" region. The downstream SDM845 variant maps MDSS itself, so its
 * bases sit one page higher. Only cores before 7 carry PP_DSC_MODE.
 */
static void dpu_pingpong_catalog_selftest(int *passed, int *failed)
{
	static const struct {
		const qcom_dpu_variant *variant;
		uint32_t shift, first, stride;
		unsigned int count;
		bool pingpong_dsc;
	} tables[] = {
		{&dpu_v4_0_sdm845, 0, 0x70000, 0x800, 4, true},
		{&dpu_v4_0_sdm845_downstream, DPU_TEST_MDP_IN_MDSS, 0x70000, 0x800, 4, true},
		{&dpu_v9_0_sm8550, 0, 0x69000, 0x1000, 6, false},
		{&dpu_v12_0_sm8750, 0, 0x69000, 0x1000, 8, false},
		{&dpu_v12_4_eliza, 0, 0x69000, 0x1000, 4, false},
	};
	bool bases = true, features = true, generations = true;

	for (unsigned int i = 0; i < ARRAY_SIZE(tables); i++) {
		const qcom_dpu_variant *v = tables[i].variant;

		for (unsigned int j = 0; j < QCOM_DPU_MAX_PIPES; j++) {
			uint32_t expected = j < tables[i].count ?
				tables[i].shift + tables[i].first + j * tables[i].stride : 0;

			if (v->pingpong[j] != expected) {
				log_error("%s pingpong %u at %#x, expected %#x",
					  v->name, j, v->pingpong[j], expected);
				bases = false;
			}
		}
		if (v->pingpong_dsc != tables[i].pingpong_dsc) {
			log_error("%s pingpong DSC registers %u", v->name, v->pingpong_dsc);
			features = false;
		}
	}
	dpu_selftest_check(bases, "catalog ping-pong bases follow the Linux MDP-relative tables",
			   passed, failed);
	dpu_selftest_check(dpu_v12_0_sm8750.pingpong[0] + DPU_TEST_MDP_IN_MDSS == 0x6a000U &&
			   dpu_v12_0_sm8750.pingpong[1] + DPU_TEST_MDP_IN_MDSS == 0x6b000U,
			   "SM8750 ping-pong 0 and 1 sit at MDSS 0x6a000 and 0x6b000", passed, failed);
	dpu_selftest_check(features, "catalog marks ping-pong DSC registers per generation",
			   passed, failed);
	for (const of_match *m = qcom_dpu_of_match; m->compatible; m++) {
		const qcom_dpu_variant *v = m->data;
		bool legacy = v->core_major < 7U && v->pingpong[0];

		if (v->pingpong_dsc != (legacy && v->dsc_count)) {
			log_error("%s pingpong DSC registers %u on core %u",
				  v->name, v->pingpong_dsc, v->core_major);
			generations = false;
		}
	}
	dpu_selftest_check(generations, "only DSC targets before core 7 have ping-pong DSC registers",
			   passed, failed);
}

/*
 * DSC enable and disable touch PP_DSC_MODE and PP_DCE_DATA_OUT_SWAP only
 * where the ping-pong has them; DSC 1.2 adoption reads the encoder instead.
 */
static void dpu_pingpong_dsc_selftest(uint8_t *registers, int *passed, int *failed)
{
	static const struct {
		const qcom_dpu_variant *variant;
		bool pingpong_dsc;
	} variants[] = {
		{&dpu_v4_0_sdm845, true}, {&dpu_v4_0_sdm845_downstream, true},
		{&dpu_v9_0_sm8550, false}, {&dpu_v12_0_sm8750, false},
		{&dpu_v12_4_eliza, false},
	};
	uint32_t enc = 0x80000U + DSC_ENC_BASE_EVEN, size;
	const uint32_t sentinel = 0x5a5a0000U;
	const uint32_t control = 0x80000U + DSC_CTL_BASE_EVEN;
	qcom_dpu *dpu = zalloc(sizeof(*dpu));
	qcom_dpu_pipe *pipe;
	uint32_t mux;

	if (!dpu) {
		dpu_selftest_check(false, "allocate ping-pong DSC fixture", passed, failed);
		return;
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(variants); i++) {
		const qcom_dpu_variant *v = variants[i].variant;
		bool expect = variants[i].pingpong_dsc;
		bool enabled = true, disabled = true, bound = true;

		memzero(registers, DPU_TEST_REG_SIZE);
		memzero(dpu, sizeof(*dpu));
		dpu->base = registers;
		dpu->variant = v;
		for (unsigned int p = 0; p < 2; p++) {
			uint32_t pp = v->pingpong[p];

			pipe = &dpu->pipes[p];
			pipe->dpu = dpu;
			pipe->dsc = dpu_command_test_dsc;
			pipe->dsc.dsc_version_minor = v->core_major < 5U ? 1 : 2;
			pipe->dsc_video = true;
			dpu_write(dpu, pp + PP_DSC_MODE, sentinel);
			dpu_write(dpu, pp + PP_DCE_DATA_OUT_SWAP, sentinel);
			dpu_dsc_enable(pipe);
			if (expect)
				enabled &= dpu_read(dpu, pp + PP_DSC_MODE) == 1 &&
					dpu_read(dpu, pp + PP_DCE_DATA_OUT_SWAP) == (sentinel | BIT(18));
			else
				enabled &= dpu_read(dpu, pp + PP_DSC_MODE) == sentinel &&
					dpu_read(dpu, pp + PP_DCE_DATA_OUT_SWAP) == sentinel;
			if (v->core_major >= 5U)
				bound &= dpu_read(dpu, control + (p ? DSC_CTL_BASE_ODD - DSC_CTL_BASE_EVEN : 0) +
						  DSC_CTL) == (v->lm_id[p] & 7U);
			dpu_dsc_disable(pipe);
			if (expect)
				disabled &= !dpu_read(dpu, pp + PP_DSC_MODE) &&
					dpu_read(dpu, pp + PP_DCE_DATA_OUT_SWAP) == sentinel;
			else
				disabled &= dpu_read(dpu, pp + PP_DSC_MODE) == sentinel &&
					dpu_read(dpu, pp + PP_DCE_DATA_OUT_SWAP) == sentinel;
		}
		if (!enabled || !disabled || !bound)
			log_error("%s ping-pong DSC enable %u disable %u bind %u",
				  v->name, enabled, disabled, bound);
		dpu_selftest_check(enabled, expect ?
				   "DSC enable routes the ping-pong DSC registers" :
				   "DSC 1.2 enable leaves the ping-pong alone", passed, failed);
		dpu_selftest_check(disabled, expect ?
				   "DSC disable clears the ping-pong DSC registers" :
				   "DSC 1.2 disable leaves the ping-pong alone", passed, failed);
		if (v->core_major >= 5U)
			dpu_selftest_check(bound, "DSC 1.2 binds its encoder to the pipe's ping-pong",
					   passed, failed);
	}

	memzero(registers, DPU_TEST_REG_SIZE);
	memzero(dpu, sizeof(*dpu));
	dpu->base = registers;
	dpu->variant = &dpu_v12_0_sm8750;
	pipe = &dpu->pipes[0];
	pipe->dpu = dpu;
	pipe->dsc = dpu_command_test_dsc;
	pipe->dsc.dsc_version_minor = 2;
	pipe->dsc_video = true;
	pipe->dsc_configured = true;
	dpu_dsc_enable(pipe);
	/* The hardware reads these back as zero: there is nothing there. */
	dpu_write(dpu, dpu->variant->pingpong[0] + PP_DSC_MODE, 0);
	dpu_write(dpu, dpu->variant->pingpong[0] + PP_DCE_DATA_OUT_SWAP, 0);
	dpu_selftest_check(dpu_dsc_firmware_valid(pipe),
			   "DSC 1.2 adoption reads the encoder state, not the ping-pong", passed, failed);
	/* A PP_DSC_MODE of 1 must not vouch for an encoder fed elsewhere. */
	dpu_write(dpu, dpu->variant->pingpong[0] + PP_DSC_MODE, 1);
	mux = dpu_read(dpu, control + DSC_CTL);
	dpu_write(dpu, control + DSC_CTL, mux ^ 1U);
	dpu_selftest_check(!dpu_dsc_firmware_valid(pipe),
			   "DSC 1.2 adoption rejects an encoder fed by another ping-pong", passed, failed);
	dpu_write(dpu, control + DSC_CTL, mux);
	size = dpu_read(dpu, enc + DSC_SLICE_SIZE);
	dpu_write(dpu, enc + DSC_SLICE_SIZE, size + 1U);
	dpu_selftest_check(!dpu_dsc_firmware_valid(pipe),
			   "DSC 1.2 adoption rejects a different slice size", passed, failed);
	dpu_write(dpu, enc + DSC_SLICE_SIZE, size);
	size = dpu_read(dpu, enc + DSC_PICTURE_SIZE);
	dpu_write(dpu, enc + DSC_PICTURE_SIZE, size + 1U);
	dpu_selftest_check(!dpu_dsc_firmware_valid(pipe),
			   "DSC 1.2 adoption rejects a different picture size", passed, failed);
	dpu_write(dpu, enc + DSC_PICTURE_SIZE, size);
	dpu_write(dpu, dpu->variant->pingpong[0] + PP_DSC_MODE, 0);
	pipe->dsc_configured = false;
	dpu_selftest_check(!dpu_dsc_firmware_valid(pipe),
			   "DSC 1.2 adoption rejects a running encoder on a plain pipe", passed, failed);
	dpu_write(dpu, control + DSC_CFG, 0);
	dpu_selftest_check(dpu_dsc_firmware_valid(pipe),
			   "DSC 1.2 adoption accepts a plain pipe with its encoder off", passed, failed);

	memzero(registers, DPU_TEST_REG_SIZE);
	dpu->variant = &dpu_v4_0_sdm845;
	dpu_write(dpu, dpu->variant->pingpong[0] + PP_DSC_MODE, 1);
	dpu_selftest_check(!dpu_dsc_firmware_valid(pipe),
			   "ping-pong DSC adoption still reads PP_DSC_MODE", passed, failed);
	dpu_write(dpu, dpu->variant->pingpong[0] + PP_DSC_MODE, 0);
	dpu_selftest_check(dpu_dsc_firmware_valid(pipe),
			   "ping-pong DSC adoption accepts a plain pipe", passed, failed);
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
	device dev = {0};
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
	dpu->dev = &dev;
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
	pipe->staged_valid = true;
	pipe->staged_slot = 1;
	r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	dpu_selftest_check(!r && pipe->command_kicks == 1 && pipe->frame_pending &&
			   (pipe->first_kick_flush & (BIT(29) | CTL_FLUSH_MASK_CTL)) ==
			   (BIT(29) | CTL_FLUSH_MASK_CTL) &&
			   dpu_read(dpu, 0x1000 + CTL_START) == 1,
			   "legacy command flush precedes the CTL start write", &passed, &failed);
	/* Abandon the register-only submission without claiming a DMA completion. */
	pipe->frame_pending = pipe->staged_valid = false;
	pipe->pending_slot = pipe->staged_slot = 0;
	dpu_block_write(dpu, 0x1000, CTL_FLUSH, 0);
	dpu_block_write(dpu, 0x1000, CTL_START, 0);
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
	dpu_selftest_check(pipe->timing_engine_pending &&
			   !dpu_read(dpu, 0x6b000 + INTF_TIMING_ENGINE_EN),
			   "defer video timing until the first scanout flush", &passed, &failed);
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
	dpu_write(dpu, DPU_TOP_SPLIT_ENABLE, 1);
	dpu_write(dpu, DPU_TOP_PPB0_CONFIG, DPU_TOP_PPB_SPLIT_ENABLE | (3U << 20));
	dpu_write(dpu, DPU_TOP_PPB0_CTL, DPU_TOP_PPB_HORZ_SPLIT);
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
	dpu_selftest_check(dpu_read(dpu, DPU_TOP_SPLIT_ENABLE) == 0,
			   "DSC merge disables stale output splitting", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, DPU_TOP_SPLIT_LOWER_CTRL) ==
				   0,
			   "DSC merge leaves the split lower path disabled", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, DPU_TOP_SPLIT_UPPER_CTRL) ==
				   0,
			   "DSC merge leaves the split upper path disabled", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, DPU_TOP_PPB0_CONFIG) ==
				   0,
			   "DSC merge clears the PP output split configuration", &passed, &failed);
	dpu_selftest_check(dpu_read(dpu, DPU_TOP_PPB0_CTL) ==
				   0,
			   "DSC merge leaves horizontal output splitting disabled", &passed, &failed);
	dpu_selftest_check(dpu_firmware_route_valid(pipe),
			   "adopt a matching two-encoder DSC merge route", &passed, &failed);
	dpu_write(dpu, DPU_TOP_SPLIT_ENABLE, 1);
	dpu_selftest_check(!dpu_firmware_route_valid(pipe),
			   "DSC merge rejects a firmware split-display route", &passed, &failed);
	dpu_write(dpu, DPU_TOP_SPLIT_ENABLE, 0);
	dpu_write(dpu, DPU_TOP_PPB0_CONFIG, DPU_TOP_PPB_SPLIT_ENABLE);
	dpu_selftest_check(!dpu_firmware_route_valid(pipe),
			   "DSC merge rejects firmware PP output splitting", &passed, &failed);
	dpu_write(dpu, DPU_TOP_PPB0_CONFIG, 0);
	dpu_write(dpu, 0x80410, 721U << 16);
	dpu_selftest_check(!dpu_firmware_route_valid(pipe),
			   "DSC merge validates the second firmware encoder", &passed, &failed);
	dpu_write(dpu, 0x80410, 720U << 16);
	dpu_crtc_ops.atomic_disable(&pipe->crtc);
	{
		qcom_dpu_pipe *saved_peer = pipe->split_peer;
		bool saved_adopted = pipe->firmware_adopted;
		bool saved_completed = pipe->firmware_completed;
		bool saved_pending = pipe->frame_pending;
		unsigned int saved_slot = pipe->active_slot;

		pipe->split_peer = NULL;
		pipe->firmware_adopted = false;
		pipe->firmware_completed = true;
		pipe->frame_pending = false;
		pipe->active_slot = 1;
		dpu_selftest_check(
			dpu_complete_firmware(pipe) == 0,
			"a completed handoff accepts frames while retirement is queued",
			&passed, &failed);
		pipe->split_peer = saved_peer;
		pipe->firmware_adopted = saved_adopted;
		pipe->firmware_completed = saved_completed;
		pipe->frame_pending = saved_pending;
		pipe->active_slot = saved_slot;
	}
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
	pipe->video_mode = peer->video_mode = true;
	pipe->dsc_video = peer->dsc_video = true;
	dpu_write(dpu, DPU_TOP_SPLIT_ENABLE, 1);
	dpu_write(dpu, DPU_TOP_PPB0_CONFIG, DPU_TOP_PPB_SPLIT_ENABLE);
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	dpu_selftest_check(!r && !dpu_read(dpu, DPU_TOP_SPLIT_ENABLE) &&
			   !dpu_read(dpu, DPU_TOP_PPB0_CONFIG) &&
			   dpu_read(dpu, 0x80000) ==
			   (DSC_MODE_SPLIT_PANEL | DSC_MODE_MULTIPLEX | DSC_MODE_VIDEO),
			   "video DSC merge clears stale output splits and retains multiplexing", &passed, &failed);
	dpu_crtc_ops.atomic_disable(&pipe->crtc);
	dpu_modern_dsc_selftest(registers, &passed, &failed);
	dpu_pingpong_catalog_selftest(&passed, &failed);
	dpu_pingpong_dsc_selftest(registers, &passed, &failed);
	dpu_piano_dsc_selftest(registers, &passed, &failed);
	dpu_piano_ctl_selftest(registers, &passed, &failed);
	dpu_dsc_topology_selftest(registers, &mode, &passed, &failed);
	free(registers);
	free(dpu);
	log_info("=== Qualcomm DPU self test: %d passed, %d failed ===", passed,
		 failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(qcom_dpu,"qcom-dpu","Qualcomm DPU command-mode self test",qcom_dpu_command_selftest,SELFTEST_DEFAULT);
