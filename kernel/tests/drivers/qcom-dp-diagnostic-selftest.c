// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-dp-diagnostic-test"
#include "../../drivers/interaction/display/qcom/dpu/internal.h"
#include "../../drivers/interaction/display/qcom/dpu/catalog/catalog.h"
#include "../../drivers/interaction/display/qcom/dp/qcom-dp.h"
#include <kernel/tests/selftest.h>

struct diagnostic_fixture {
	qcom_dpu dpu;
	qcom_dp dp;
	qcom_dp_variant variant;
	device dev;
	clk_hw pixel_hw;
	clk pixel;
	uint64_t pixel_rate;
	unsigned int rate_sets;
	uint32_t ahb[0x40 / 4];
	uint32_t link[0x600 / 4];
	uint32_t p0[0x100 / 4];
	uint32_t saved_p0[0x100 / 4];
	uint32_t saved_link[0x600 / 4];
	uint8_t *mdp;
	task *worker;
	bool stop, drain_armed, invalid;
	uint8_t table_slots;
};

static struct diagnostic_fixture *diagnostic_retained;
static unsigned int passed, failed;
static const display_timing mode = {
	.clock_khz = 148500,
	.hdisplay = 1920, .hsync_start = 2008, .hsync_end = 2052, .htotal = 2200,
	.vdisplay = 1080, .vsync_start = 1084, .vsync_end = 1089, .vtotal = 1125,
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

static int pixel_set_rate(clk_hw *hw, uint64_t rate, uint64_t parent)
{
	struct diagnostic_fixture *f = hw->private;

	(void)parent;
	f->pixel_rate = rate;
	f->rate_sets++;
	return 0;
}

static const clk_ops pixel_ops = { .set_rate = pixel_set_rate };

static int diagnostic_aux_transfer(display_dp_aux *aux, uint8_t request,
				   uint32_t address, void *buffer, size_t length)
{
	struct diagnostic_fixture *f = aux->private;
	uint8_t *data = buffer;

	if (request == DISPLAY_DP_AUX_NATIVE_READ && address == 0x2c0 && length == 1) {
		data[0] = 3;
		return length;
	}
	if (request == DISPLAY_DP_AUX_NATIVE_WRITE) {
		if ((address == 0x2c0 && length == 1 && data[0] == 1) ||
		    (address == 0x111 && length == 1 && !data[0]))
			return length;
		if (address == 0x1c0 && length == 3 && data[0] == 1 && data[1] == 1 &&
		    (!data[2] || data[2] == 54)) {
			f->table_slots = data[2];
			return length;
		}
	}
	f->invalid = true;
	return -EPROTO;
}

static const display_dp_aux_ops diagnostic_aux_ops = {
	.transfer = diagnostic_aux_transfer,
};

static int diagnostic_worker(void *private)
{
	struct diagnostic_fixture *f = private;
	uint32_t ack = DP_INTR_MST0_VCPF_SENT << DP_INTR_ACK_SHIFT;

	while (!__atomic_load_n(&f->stop, __ATOMIC_ACQUIRE)) {
		bool armed = __atomic_load_n(&f->drain_armed, __ATOMIC_ACQUIRE);
		uint32_t state = __atomic_load_n(&f->link[REG_DP_STATE_CTRL / 4],
						__ATOMIC_RELAXED);

		if (__atomic_load_n(&f->ahb[REG_DP_INTR_STATUS5 / 4], __ATOMIC_RELAXED) & ack)
			__atomic_and_fetch(&f->ahb[REG_DP_INTR_STATUS5 / 4],
					   ~(ack | DP_INTR_MST0_VCPF_SENT), __ATOMIC_RELEASE);
		if (armed && state == DP_STATE_MST0_PUSH_VCPF) {
			__atomic_store_n(&f->drain_armed, false, __ATOMIC_RELEASE);
			__atomic_or_fetch(&f->ahb[REG_DP_INTR_STATUS5 / 4],
					  DP_INTR_MST0_VCPF_SENT, __ATOMIC_RELEASE);
		}
		if (__atomic_load_n(&f->link[REG_DP_MST_ACT / 4], __ATOMIC_RELAXED))
			__atomic_store_n(&f->link[REG_DP_MST_ACT / 4], 0, __ATOMIC_RELEASE);
		task_msleep(1);
	}
	return 0;
}

static int prepare_mst(struct diagnostic_fixture *f)
{
	qcom_dp *dp = &f->dp;

	if (qcom_dp_mst_retained(dp) || dp->mst.slots_used || dp->mst.vcpi_used)
		return EBUSY;
	dp->mst.enabled = dp->mst.discovered = true;
	dp->mst.root.port_count = 1;
	dp->mst.root.ports[0] = (struct display_dp_mst_port) {
		.number = 1, .peer_type = 4, .plugged = true, .available_pbn = 2520,
	};
	dp->payload = (struct display_dp_mst_payload) {
		.vcpi = 1, .pbn = 532, .start_slot = 1, .slots = 54, .port = 1,
	};
	__atomic_store_n(&f->link[REG_DP_STATE_CTRL / 4], 0, __ATOMIC_RELAXED);
	__atomic_store_n(&f->drain_armed, true, __ATOMIC_RELEASE);
	return display_dp_mst_payload_prepare(&dp->mst, &dp->payload);
}

static void seed_registers(struct diagnostic_fixture *f)
{
	for (unsigned int i = 0; i < ARRAY_SIZE(f->p0); i++)
		f->p0[i] = 0xa5000000 | (i << 8);
	f->p0[MMSS_DP_TIMING_ENGINE_EN / 4] = BIT(9);
	memcpy(f->saved_p0, f->p0, sizeof(f->p0));
	f->link[REG_DP_MAINLINK_READY / 4] = DP_MAINLINK_READY_VIDEO;
}

static void prepare_link(struct diagnostic_fixture *f)
{
	qcom_dp *dp = &f->dp;

	dp->trained = dp->phy_powered = true;
	dp->clock_phases = BIT(QCOM_DP_CLOCK_CORE) | BIT(QCOM_DP_CLOCK_LINK);
	dp->selected_rate_khz = 270000;
	dp->selected_lanes = 2;
}

static bool checker_registers(const struct diagnostic_fixture *f)
{
	static const struct {
		unsigned int offset;
		uint32_t narrow, wide;
	} words[] = {
		{ 0x00, 1, 1 }, { 0x18, 0x0898002c, 0x04d8002c },
		{ 0x1c, 0x0025c3f8, 0x00154938 }, { 0x20, 0, 0 },
		{ 0x24, 0x2af8, 0x1838 }, { 0x28, 0, 0 },
		{ 0x2c, 0x16118, 0xc758 }, { 0x30, 0, 0 },
		{ 0x34, 0x25a13f, 0x15357f }, { 0x38, 0, 0 }, { 0x3c, 0, 0 },
		{ 0x40, 0, 0 }, { 0x44, 0, 0 }, { 0x48, 0, 0 },
		{ 0x4c, 0x083f00c0, 0x047f00c0 }, { 0x50, 0, 0 },
		{ 0x58, 0, 0 }, { 0x60, 0x100, 0x100 }, { 0x64, 5, 5 },
	};

	for (unsigned int i = 0; i < ARRAY_SIZE(words); i++)
		if (f->p0[words[i].offset / 4] !=
		    (qcom_dp_pixels_per_clock(&f->dp) == 2 ? words[i].wide : words[i].narrow))
			return false;
	return true;
}

static void configuration_checks(struct diagnostic_fixture *f)
{
	qcom_dp *dp = &f->dp;
	uint8_t *p0 = dp->p0.base;

	check(!qcom_dp_diagnostic_configure(dp, 0, 0) &&
	      qcom_dp_pixels_per_clock(dp) == 2 && !dp->test_pattern,
	      "default diagnostic configuration keeps matched wide input");
	check(qcom_dp_diagnostic_configure(dp, 3, 0) == EINVAL &&
	      qcom_dp_diagnostic_configure(dp, UINT_MAX, 0) == EINVAL &&
	      qcom_dp_pixels_per_clock(dp) == 2,
	      "unsupported input widths cannot change cached configuration");
	check(qcom_dp_diagnostic_configure(dp, 0, 2) == EINVAL && !dp->test_pattern,
	      "reject unsupported pattern numbers instead of enabling a different pattern");
	check(!qcom_dp_diagnostic_configure(dp, 2, 1) &&
	      qcom_dp_pixels_per_clock(dp) == 2 && dp->test_pattern,
	      "accept an explicit wide checker without changing its requested input width");
	check(!qcom_dp_diagnostic_configure(dp, 1, 0) &&
	      qcom_dp_pixels_per_clock(dp) == 1 && !dp->test_pattern && f->variant.wide_bus,
	      "narrow normal input preserves immutable match capabilities");
	check(!qcom_dp_diagnostic_configure(dp, 0, 1) &&
	      qcom_dp_pixels_per_clock(dp) == 1 && dp->test_pattern,
	      "checker automatically selects the same static narrow input");
	dp->dpu_bound = true;
	check(qcom_dp_diagnostic_configure(dp, 2, 0) == EBUSY &&
	      qcom_dp_pixels_per_clock(dp) == 1 && dp->test_pattern,
	      "probe configuration cannot change after DPU binding");
	dp->dpu_bound = false;
	f->variant.wide_bus = false;
	check(qcom_dp_diagnostic_configure(dp, 2, 0) == ENOTSUP &&
	      !qcom_dp_diagnostic_configure(dp, 0, 0) && qcom_dp_pixels_per_clock(dp) == 1,
	      "a narrow-only match rejects an unsupported wide request");
	f->variant.wide_bus = true;
	dp->p0.base = NULL;
	check(!qcom_dp_diagnostic_configure(dp, 0, 0) && !qcom_dp_tpg_start(dp, NULL) &&
	      !qcom_dp_tpg_stop(dp), "default-off TPG does not access unpowered P0 state");
	dp->p0.base = p0;
}

static int bridge_checks(struct diagnostic_fixture *f)
{
	static const struct {
		unsigned int width, pattern, effective;
	} cases[] = {
		{ 0, 0, 2 }, { 1, 0, 1 }, { 0, 1, 1 }, { 1, 1, 1 }, { 2, 0, 2 }, { 2, 1, 2 },
	};
	qcom_dpu_pipe *pipe = &f->dpu.pipes[0];
	qcom_dp *dp = &f->dp;
	uint32_t base = f->dpu.variant->intf[0];
	int r;

	for (unsigned int i = 0; i < ARRAY_SIZE(cases); i++) {
		unsigned int width = cases[i].effective;
		unsigned int requests;
		uint32_t after[ARRAY_SIZE(f->p0)];

		r = qcom_dp_diagnostic_configure(dp, cases[i].width, cases[i].pattern);
		if (!r)
			r = dpu_output_bus_configure(pipe, qcom_dp_pixels_per_clock(dp));
		if (!r)
			r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
		check(!r && pipe->pixels_per_clock == width &&
		      dpu_read(&f->dpu, base + INTF_HSYNC_CTL) ==
			((width == 1 ? 2200U : 1100U) << 16 | (width == 1 ? 44U : 22U)),
		      "real DPU timing uses the cached static input width");
		if (r)
			return r;
		seed_registers(f);
		prepare_link(f);
		dp->mst_only = false;
		r = qcom_dp_bridge_ops.atomic_enable(&dp->bridge, &mode);
		check(!r && f->pixel_rate == 148500000U / width &&
		      !!(f->p0[MMSS_DP_INTF_CONFIG / 4] & DP_INTF_CONFIG_DATABUS_WIDEN) ==
			(width == 2), "real bridge programs the same pixel clock and P0 width");
		if (r)
			return r;
		f->saved_p0[MMSS_DP_DSC_DTO / 4] = 0;
		f->saved_p0[MMSS_DP_DSC_DTO_COUNT / 4] = 0;
		if (width == 2)
			f->saved_p0[MMSS_DP_INTF_CONFIG / 4] |= DP_INTF_CONFIG_DATABUS_WIDEN;
		else
			f->saved_p0[MMSS_DP_INTF_CONFIG / 4] &= ~DP_INTF_CONFIG_DATABUS_WIDEN;
		check(f->variant.wide_bus && qcom_dp_pixels_per_clock(dp) == width,
		      "clock programming does not mutate match data or cached width");
		if (cases[i].pattern) {
			check(dp->tpg_active && checker_registers(f) &&
			      f->p0[MMSS_DP_TIMING_ENGINE_EN / 4] == (BIT(9) | BIT(0)),
			      "real bridge enables the full 1080p RGB8 checker after video readiness");
			memcpy(after, f->p0, sizeof(after));
			requests = f->rate_sets;
			check(!qcom_dp_tpg_start(dp, &mode) &&
			      !memcmp(after, f->p0, sizeof(after)) &&
			      qcom_dp_bridge_ops.atomic_enable(&dp->bridge, &mode) == EBUSY &&
			      requests == f->rate_sets,
			      "an active checker is idempotent and cannot reprogram its pixel clock");
		} else {
			check(!dp->tpg_active && !memcmp(f->p0, f->saved_p0, sizeof(f->p0)),
			      "normal DPU input leaves all TPG-owned registers untouched");
		}
		check(qcom_dp_diagnostic_configure(dp, 1, 0) == EBUSY,
		      "a live source cannot change the cached diagnostic axes");
		f->ahb[REG_DP_INTR_STATUS2 / 4] = DP_INTR_IDLE_PATTERN_SENT;
		qcom_dp_bridge_ops.atomic_disable(&dp->bridge);
		check(!dp->streaming && !dp->tpg_active &&
		      !memcmp(f->p0, f->saved_p0, sizeof(f->p0)),
		      "real bridge disable restores its entire P0 snapshot before link stop");
		r = qcom_dp_mainlink_disable(dp);
		check(!r && dp->clock_phases == BIT(QCOM_DP_CLOCK_CORE),
		      "source retirement gates clocks only after checker restoration");
		if (r)
			return r;
		r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
		if (r)
			return r;
	}
	return 0;
}

static int mst_and_failure_checks(struct diagnostic_fixture *f)
{
	qcom_dp *dp = &f->dp;
	display_timing bad = mode;
	uint8_t *p0 = dp->p0.base, *link = dp->link_regs.base;
	unsigned int requests;
	uint32_t phases;
	int r;

	r = qcom_dp_diagnostic_configure(dp, 1, 1);
	if (r)
		return r;
	r = dpu_output_bus_configure(&f->dpu.pipes[0], qcom_dp_pixels_per_clock(dp));
	if (!r)
		r = dpu_crtc_ops.atomic_enable(&f->dpu.pipes[0].crtc, &mode);
	if (r)
		return r;
	r = clk_set_rate(dp->pixel_clock, 148500000);
	if (r)
		return r;
	seed_registers(f);
	prepare_link(f);
	dp->clock_phases |= BIT(QCOM_DP_CLOCK_STREAM0);
	dp->mst_only = true;
	r = prepare_mst(f);
	if (r)
		return r;
	r = qcom_dp_program_stream(dp, &mode);
	check(!r && f->dpu.pipes[0].pixels_per_clock == 1 &&
	      f->pixel_rate == 148500000 && dp->mst_stream_configured &&
	      f->p0[MMSS_DP_TIMING_ENGINE_EN / 4] == (BIT(9) | BIT(8)),
	      "real MST0 programming establishes the timing context before the pattern");
	if (r)
		return r;
	memcpy(f->saved_p0, f->p0, sizeof(f->p0));
	memcpy(f->saved_link, f->link, sizeof(f->link));
	dp->streaming = true;
	requests = f->rate_sets;
	r = qcom_dp_tpg_start(dp, &mode);
	check(!r && checker_registers(f) &&
	      f->p0[MMSS_DP_TIMING_ENGINE_EN / 4] == (BIT(9) | BIT(8) | BIT(0)),
	      "MST0 checker preserves bit8 when enabling only timing-engine bit0");
	check(!memcmp(f->saved_link, f->link, sizeof(f->link)) && requests == f->rate_sets,
	      "MST0 pattern leaves source SAT, RG, MSA, ACT and clocks unchanged");
	if (r)
		return r;
	f->p0[MMSS_DP_TIMING_ENGINE_EN / 4] |= BIT(10);
	f->saved_p0[MMSS_DP_TIMING_ENGINE_EN / 4] |= BIT(10);
	check(!qcom_dp_tpg_stop(dp) && !dp->tpg_active &&
	      !memcmp(f->saved_p0, f->p0, sizeof(f->p0)),
	      "stop restores all owned P0 words while preserving newly set unrelated bits");
	check(!qcom_dp_tpg_stop(dp), "repeated pattern stop is idempotent");
	f->p0[MMSS_DP_TIMING_ENGINE_EN / 4] |= BIT(0);
	f->p0[MMSS_DP_BIST_ENABLE / 4] |= BIT(0);
	memcpy(f->saved_p0, f->p0, sizeof(f->p0));
	check(!qcom_dp_tpg_start(dp, &mode) && checker_registers(f),
	      "replace an enabled prior timing generator only after capturing its state");
	check(!qcom_dp_tpg_stop(dp) && !memcmp(f->saved_p0, f->p0, sizeof(f->p0)),
	      "restore a previously enabled timing generator and BIST state");
	f->p0[MMSS_DP_TIMING_ENGINE_EN / 4] &= ~BIT(0);
	f->p0[MMSS_DP_BIST_ENABLE / 4] &= ~BIT(0);
	memcpy(f->saved_p0, f->p0, sizeof(f->p0));
	bad.htotal = 65536;
	requests = f->rate_sets;
	check(qcom_dp_bridge_ops.atomic_enable(&dp->bridge, &bad) == ERANGE &&
	      requests == f->rate_sets &&
	      !memcmp(f->saved_p0, f->p0, sizeof(f->p0)),
	      "real bridge rejects bad pattern timing before changing clocks or P0");
	bad = mode;
	bad.vtotal = UINT32_MAX;
	check(qcom_dp_tpg_start(dp, &bad) == EOVERFLOW && !dp->tpg_active,
	      "reject a vertical timing product overflow before taking a snapshot");
	bad = mode;
	bad.flags |= DISPLAY_TIMING_INTERLACE;
	check(qcom_dp_tpg_start(dp, &bad) == EINVAL && !dp->tpg_active,
	      "reject unsupported interlaced pattern timing");
	dp->p0.length = MMSS_DP_TPG_VIDEO_CONFIG;
	check(qcom_dp_tpg_start(dp, &mode) == ERANGE && !dp->tpg_active,
	      "bound every P0 pattern register before access");
	dp->p0.length = sizeof(f->p0);
	dp->clock_phases &= ~BIT(QCOM_DP_CLOCK_STREAM0);
	dp->p0.base = NULL;
	check(qcom_dp_tpg_start(dp, &mode) == EAGAIN && !dp->tpg_active,
	      "gated start never touches an unavailable pixel register bank");
	dp->p0.base = p0;
	dp->clock_phases |= BIT(QCOM_DP_CLOCK_STREAM0);
	r = qcom_dp_tpg_start(dp, &mode);
	if (r)
		return r;
	dp->clock_phases &= ~BIT(QCOM_DP_CLOCK_STREAM0);
	phases = dp->clock_phases;
	dp->p0.base = dp->link_regs.base = NULL;
	check(qcom_dp_tpg_stop(dp) == EAGAIN && dp->tpg_active,
	      "failed gated stop retains the restoration snapshot");
	qcom_dp_bridge_ops.atomic_disable(&dp->bridge);
	qcom_dp_bridge_ops.atomic_post_disable(&dp->bridge);
	check(dp->tpg_active && dp->streaming && dp->trained && dp->clock_phases == phases,
	      "legacy bridge cleanup retains live ownership when pattern restoration fails");
	check(qcom_dp_mainlink_disable(dp) == EAGAIN && dp->clock_phases == phases &&
	      dp->tpg_active && dp->trained,
	      "mainlink cleanup cannot proceed past an unrestored checker");
	check(qcom_dp_disable_clocks(dp, QCOM_DP_CLOCK_CORE) == EAGAIN &&
	      qcom_dp_put_clocks(dp) == EAGAIN && dp->clock_phases == phases &&
	      dp->pixel_clock == &f->pixel,
	      "clock retirement preserves handles and phase ownership for restoration retry");
	dp->p0.base = p0;
	dp->link_regs.base = link;
	dp->clock_phases |= BIT(QCOM_DP_CLOCK_STREAM0);
	qcom_dp_bridge_ops.atomic_disable(&dp->bridge);
	check(!qcom_dp_mainlink_disable(dp) && !dp->tpg_active &&
	      !dp->mst_stream_configured && dp->clock_phases == BIT(QCOM_DP_CLOCK_CORE) &&
	      !qcom_dp_mst_retained(dp) && !dp->mst.slots_used && !dp->mst.vcpi_used &&
	      !f->table_slots && !f->invalid &&
	      f->p0[MMSS_DP_TIMING_ENGINE_EN / 4] == (BIT(9) | BIT(10)),
	      "central cleanup retries restoration before retiring the MST timing context");
	dp->p0.base = dp->link_regs.base = NULL;
	check(!qcom_dp_tpg_stop(dp) && !qcom_dp_mainlink_disable(dp),
	      "completed cleanup is safe with gated register banks");
	dp->p0.base = p0;
	dp->link_regs.base = link;
	return 0;
}

static int wide_mst_checks(struct diagnostic_fixture *f)
{
	qcom_dp *dp = &f->dp;
	display_timing bad = mode;
	unsigned int requests = f->rate_sets;
	int r;

	r = qcom_dp_diagnostic_configure(dp, 2, 1);
	check(!r && qcom_dp_pixels_per_clock(dp) == 2 && dp->test_pattern,
	      "wide MST checker is an explicit static input configuration");
	if (r)
		return r;
	seed_registers(f);
	prepare_link(f);
	bad.hdisplay--;
	check(qcom_dp_bridge_ops.atomic_enable(&dp->bridge, &bad) == EINVAL &&
	      qcom_dp_tpg_check(dp, &bad) == EINVAL && requests == f->rate_sets &&
	      !memcmp(f->p0, f->saved_p0, sizeof(f->p0)),
	      "odd wide active pixels are rejected before any pixel register or clock change");
	bad = mode;
	bad.htotal = UINT32_MAX;
	check(qcom_dp_tpg_check(dp, &bad) == ERANGE,
	      "wide horizontal timing cannot exceed its register field");
	bad = mode;
	bad.vtotal = UINT32_MAX;
	check(qcom_dp_tpg_check(dp, &bad) == EOVERFLOW,
	      "wide vertical timing products cannot wrap their register field");
	prepare_link(f);
	dp->clock_phases |= BIT(QCOM_DP_CLOCK_STREAM0);
	dp->mst_only = true;
	r = prepare_mst(f);
	if (r)
		return r;
	r = clk_set_rate(dp->pixel_clock, 74250000);
	if (r)
		return r;
	r = qcom_dp_program_stream(dp, &mode);
	check(!r && dp->mst_stream_configured &&
	      f->p0[MMSS_DP_INTF_CONFIG / 4] & DP_INTF_CONFIG_DATABUS_WIDEN &&
	      f->p0[MMSS_DP_TIMING_ENGINE_EN / 4] == (BIT(9) | BIT(8)),
	      "wide MST stream establishes its normal timing context before checker start");
	if (r)
		return r;
	memcpy(f->saved_p0, f->p0, sizeof(f->p0));
	memcpy(f->saved_link, f->link, sizeof(f->link));
	requests = f->rate_sets;
	dp->streaming = true;
	r = qcom_dp_tpg_start(dp, &mode);
	check(!r && checker_registers(f) && dp->tpg_active &&
	      f->p0[MMSS_DP_TIMING_ENGINE_EN / 4] == (BIT(9) | BIT(8) | BIT(0)) &&
	      f->pixel_rate == 74250000 && requests == f->rate_sets &&
	      !memcmp(f->saved_link, f->link, sizeof(f->link)),
	      "wide MST checker retains MSA, payload, clocks and MST timing ownership");
	if (r)
		return r;
	check(!qcom_dp_tpg_stop(dp) && !dp->tpg_active &&
	      !memcmp(f->saved_p0, f->p0, sizeof(f->p0)),
	      "wide checker restores all owned P0 state before source retirement");
	f->ahb[REG_DP_INTR_STATUS2 / 4] = DP_INTR_IDLE_PATTERN_SENT;
	qcom_dp_bridge_ops.atomic_disable(&dp->bridge);
	r = qcom_dp_mainlink_disable(dp);
	check(!r && !dp->streaming && !dp->mst_stream_configured &&
	      !qcom_dp_mst_retained(dp) && !dp->mst.slots_used && !dp->mst.vcpi_used &&
	      !f->table_slots && !f->invalid &&
	      dp->clock_phases == BIT(QCOM_DP_CLOCK_CORE),
	      "wide checker permits link clock retirement only after restoration");
	return r;
}

static int diagnostic_selftest(void)
{
	struct diagnostic_fixture *f = zalloc(sizeof(*f));
	qcom_dpu_pipe *pipe;
	int r = ENOMEM, cleanup = 0, worker_result, error;

	if (diagnostic_retained) {
		free(f);
		return EBUSY;
	}
	if (!f)
		return r;
	f->mdp = zalloc(dpu_v12_0_sm8750.maximum_offset + 4);
	if (!f->mdp)
		goto out;
	passed = failed = 0;
	memcpy(f->dev.id, "dp-diagnostic-fixture", sizeof("dp-diagnostic-fixture"));
	f->dpu.dev = &f->dev;
	f->dpu.base = f->mdp;
	f->dpu.variant = &dpu_v12_0_sm8750;
	spinlock_init(&f->dpu.irq_lock);
	pipe = &f->dpu.pipes[0];
	pipe->dpu = &f->dpu;
	pipe->crtc.private = pipe;
	pipe->active_dma = UINT64_MAX;
	pipe->bound = pipe->video_mode = true;
	pipe->intf_type = QCOM_DPU_INTF_DP;
	f->variant = (qcom_dp_variant) { .wide_bus = true, .mst = true };
	f->dp.dev = &f->dev;
	f->dp.variant = &f->variant;
	f->dp.bridge.private = &f->dp;
	f->dp.ahb = (qcom_dp_region) { .base = (uint8_t *)f->ahb, .length = sizeof(f->ahb) };
	f->dp.link_regs = (qcom_dp_region) {
		.base = (uint8_t *)f->link, .length = sizeof(f->link),
	};
	f->dp.p0 = (qcom_dp_region) { .base = (uint8_t *)f->p0, .length = sizeof(f->p0) };
	f->pixel_hw = (clk_hw) {
		.name = "dp-diagnostic-pixel", .ops = &pixel_ops, .private = f,
	};
	f->pixel = (clk) { .hw = &f->pixel_hw };
	f->dp.pixel_clock = &f->pixel;
	f->dp.aux = (display_dp_aux) {
		.dev = &f->dev, .name = "dp-diagnostic-fixture",
		.ops = &diagnostic_aux_ops, .private = f,
	};
	r = display_dp_aux_register(&f->dp.aux);
	if (r)
		goto out;
	f->dp.aux_registered = true;
	display_dp_mst_init(&f->dp.mst, &f->dp.aux);
	f->worker = task_create_kernel_ex("dp-diagnostic-ram", diagnostic_worker, f,
					 TASK_PRIORITY_DEFAULT, false);
	r = f->worker ? task_start(f->worker) : ENOMEM;
	if (r && f->worker) {
		task_free(f->worker);
		f->worker = NULL;
	}
	if (r)
		goto out;
	configuration_checks(f);
	r = bridge_checks(f);
	if (!r)
		r = wide_mst_checks(f);
	if (!r)
		r = mst_and_failure_checks(f);
	if (pipe->mode_on)
		dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	log_info("DP diagnostic self test: %u passed, %u failed", passed, failed);
out:
	if (f->dp.aux_registered) {
		cleanup = qcom_dp_tpg_stop(&f->dp);
		if (!cleanup)
			cleanup = qcom_dp_mst_release_payload(&f->dp);
		if (!cleanup)
			cleanup = display_dp_mst_disable(&f->dp.mst);
	}
	if (f->worker) {
		__atomic_store_n(&f->stop, true, __ATOMIC_RELEASE);
		error = task_join(f->worker, &worker_result);
		if (!error)
			f->worker = NULL;
		if (!cleanup)
			cleanup = error ?: worker_result;
	}
	if (!cleanup && f->dp.aux_registered)
		cleanup = display_dp_aux_unregister(&f->dp.aux);
	if (cleanup)
		diagnostic_retained = f;
	else {
		free(f->mdp);
		free(f);
	}
	return cleanup ?: r ?: (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(qcom_dp_diagnostic, "qcom-dp-diagnostic",
			 "Qualcomm DP input and checker diagnostics", diagnostic_selftest,
			 SELFTEST_DEFAULT);
