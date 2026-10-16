// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-dp-retraining-test"
#include "../../drivers/interaction/display/qcom/dp/qcom-dp.h"
#include <kernel/tests/selftest.h>

struct retraining_fixture {
	qcom_dp dp;
	qcom_dp_variant variant;
	device dev;
	phy lane;
	phy *lanes[1];
	phy_provider provider;
	uint32_t ahb[0x40 / 4];
	uint32_t link[0x400 / 4];
	uint32_t expected_reset;
	unsigned int inits, exits, powers, unpowers, rates, patterns, reads;
	unsigned int rate, lanes_used;
	uint8_t pattern, power;
	int sink_error, status_error;
	bool reset_before_sink;
};

static struct retraining_fixture *retained;
static unsigned int passed, failed;

static void check(bool good, const char *description)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", description);
	}
}

static int fixture_init(phy *lane)
{
	struct retraining_fixture *f = lane->private;

	f->inits++;
	return 0;
}

static int fixture_exit(phy *lane)
{
	struct retraining_fixture *f = lane->private;

	f->exits++;
	return 0;
}

static int fixture_on(phy *lane)
{
	struct retraining_fixture *f = lane->private;

	f->powers++;
	return 0;
}

static int fixture_off(phy *lane)
{
	struct retraining_fixture *f = lane->private;

	f->unpowers++;
	return 0;
}

static int fixture_configure(phy *lane, const void *options)
{
	const phy_configure_opts_dp *opts = options;
	struct retraining_fixture *f = lane->private;

	if (opts->set_rate) {
		f->rate = opts->link_rate;
		f->lanes_used = opts->lanes;
	}
	return 0;
}

static const phy_ops fixture_phy_ops = {
	.init = fixture_init,
	.exit_checked = fixture_exit,
	.power_on = fixture_on,
	.power_off_checked = fixture_off,
	.configure = fixture_configure,
};

static int fixture_transfer(display_dp_aux *aux, uint8_t request, uint32_t address,
			    void *buffer, size_t size)
{
	struct retraining_fixture *f = aux->private;
	uint8_t *bytes = buffer;
	qcom_dp *dp = &f->dp;

	if (request == DISPLAY_DP_AUX_NATIVE_WRITE) {
		if (address == DP_DPCD_LINK_BW_SET && size == 2) {
			f->rates++;
			f->reset_before_sink &= dp->ahb.base &&
				f->ahb[REG_DP_SW_RESET / 4] == f->expected_reset &&
				(dp->clock_phases & BIT(QCOM_DP_CLOCK_LINK)) && dp->phy_powered;
			if (f->sink_error)
				return -f->sink_error;
		} else if (address == DP_DPCD_TRAINING_PATTERN_SET && size == 1) {
			f->patterns++;
			f->pattern = bytes[0] & ~DP_LINK_SCRAMBLING_DISABLE;
		} else if (address == DP_DPCD_SET_POWER && size == 1) {
			f->power = bytes[0];
		}
		return (int)size;
	}
	if (request != DISPLAY_DP_AUX_NATIVE_READ || address != DP_DPCD_LANE_STATUS || size != 6)
		return -ENOTSUP;
	f->reads++;
	if (f->status_error)
		return -f->status_error;
	memset(bytes, 0, size);
	bytes[0] = bytes[1] = 0x77;
	bytes[2] = DP_INTERLANE_ALIGN_DONE;
	return (int)size;
}

static const display_dp_aux_ops fixture_aux_ops = { .transfer = fixture_transfer };

static void seed_attempt(struct retraining_fixture *f, uint32_t marker)
{
	f->expected_reset = marker;
	f->ahb[REG_DP_SW_RESET / 4] = marker | DP_SW_RESET;
	f->reset_before_sink = true;
	f->link[REG_DP_MAINLINK_READY / 4] = DP_MAINLINK_READY_VIDEO |
		((DP_STATE_TPS1 | DP_STATE_TPS2) << DP_MAINLINK_READY_TRAIN_SHIFT);
}

static bool retired(const struct retraining_fixture *f)
{
	return !f->dp.trained && !f->dp.phy_powered && !f->lane.power_count &&
	       !f->dp.sink.configured && f->lane.init_count == 1 &&
	       f->dp.clock_phases == BIT(QCOM_DP_CLOCK_CORE);
}

static void training_checks(struct retraining_fixture *f)
{
	qcom_dp *dp = &f->dp;
	unsigned int patterns, rates;
	int r;

	seed_attempt(f, BIT(5));
	r = qcom_dp_try_link(dp, 540000, 4);
	check(!r && dp->trained && dp->sink.configured && f->lane.power_count == 1,
	      "first real training completes clock recovery and channel equalization");
	check(f->reset_before_sink && f->ahb[REG_DP_SW_RESET / 4] == BIT(5),
	      "training clears an inherited controller reset and preserves unrelated AHB bits");
	check(!dp->p0.base && !(dp->clock_phases & BIT(QCOM_DP_CLOCK_STREAM0)),
	      "controller training does not need a powered pixel register bank");
	check(f->patterns == 3 && !f->pattern && f->reads == 3,
	      "real source and sink complete both training patterns and clear them");
	dp->streaming = dp->sink.stream_enabled = true;
	f->ahb[REG_DP_INTR_STATUS2 / 4] = DP_INTR_IDLE_PATTERN_SENT;
	qcom_dp_bridge_disable(&dp->bridge);
	qcom_dp_bridge_post_disable(&dp->bridge);
	check(retired(f) && !dp->streaming &&
	      f->link[REG_DP_STATE_CTRL / 4] == DP_STATE_PUSH_IDLE,
	      "real SST bridge teardown leaves PUSH_IDLE before the next training");
	check(f->power == DP_SET_POWER_D3 && f->unpowers == 1 && f->inits == 1,
	      "SST teardown powers down the sink and retains initialized PHY ownership");

	seed_attempt(f, BIT(6));
	r = qcom_dp_try_link(dp, 270000, 2);
	check(!r && dp->trained && f->powers == 2 && f->lane.power_count == 1,
	      "a second real training reuses the initialized PHY after SST teardown");
	check(f->reset_before_sink && f->ahb[REG_DP_SW_RESET / 4] == BIT(6) &&
	      !f->link[REG_DP_STATE_CTRL / 4],
	      "every training performs controller reset before configuring the sink");
	check(f->rate == 2700 && f->lanes_used == 2 && dp->selected_rate_khz == 270000 &&
	      dp->selected_lanes == 2,
	      "retraining keeps the requested rate and lane configuration");

	f->sink_error = EIO;
	patterns = f->patterns;
	seed_attempt(f, BIT(7));
	r = qcom_dp_try_link(dp, 162000, 1);
	check(r == EIO && retired(f),
	      "sink configuration failure retires link clocks and PHY power");
	check(patterns == f->patterns && f->reset_before_sink,
	      "a failed sink configuration cannot enter source pattern training");
	f->sink_error = 0;
	seed_attempt(f, BIT(8));
	check(!qcom_dp_try_link(dp, 540000, 4) && f->reset_before_sink,
	      "a new training can recover after sink configuration failure");

	rates = f->rates;
	dp->ahb.base = NULL;
	check(qcom_dp_try_link(dp, 540000, 4) == ERANGE && retired(f) && rates == f->rates,
	      "an unavailable AHB bank rejects reset before accessing it or configuring the sink");
	dp->ahb.base = (uint8_t *)f->ahb;
	dp->ahb.length = REG_DP_SW_RESET;
	seed_attempt(f, BIT(9));
	check(qcom_dp_try_link(dp, 540000, 4) == ERANGE && retired(f) &&
	      f->ahb[REG_DP_SW_RESET / 4] == (BIT(9) | DP_SW_RESET),
	      "a short AHB bank prevents an out-of-range reset write");
	dp->ahb.length = sizeof(f->ahb);
	dp->clock_phases = 0;
	dp->ahb.base = NULL;
	check(qcom_dp_try_link(dp, 540000, 4) == EAGAIN && !dp->phy_powered &&
	      !f->lane.power_count && !dp->clock_phases && rates == f->rates,
	      "missing core clocks fail before touching gated AHB registers");
	dp->clock_phases = BIT(QCOM_DP_CLOCK_CORE);
	dp->ahb.base = (uint8_t *)f->ahb;

	seed_attempt(f, BIT(10));
	f->link[REG_DP_MAINLINK_READY / 4] = DP_MAINLINK_READY_VIDEO;
	patterns = f->patterns;
	check(qcom_dp_try_link(dp, 540000, 4) == ETIMEDOUT && retired(f),
	      "video-ready alone cannot satisfy source TPS1 readiness");
	check(f->patterns == patterns + 1 && !f->pattern &&
	      !f->link[REG_DP_STATE_CTRL / 4],
	      "source readiness failure still clears the source and sink pattern");
	f->status_error = EIO;
	seed_attempt(f, BIT(11));
	check(qcom_dp_try_link(dp, 540000, 4) == EIO && retired(f) && !f->pattern,
	      "AUX link-status failure preserves the error and clears training state");
	f->status_error = 0;
	seed_attempt(f, BIT(12));
	check(!qcom_dp_try_link(dp, 540000, 4) && f->reset_before_sink && dp->trained,
	      "repeated training recovers after source readiness and AUX failures");
	check(f->inits == 1 && !f->exits && f->lane.init_count == 1 &&
	      f->powers == f->unpowers + 1,
	      "controller reset keeps the existing PHY init and power reference lifetime");
	r = qcom_dp_mainlink_disable(dp);
	if (!r)
		r = phy_power_off_checked(&f->lane);
	if (!r)
		dp->phy_powered = false;
	check(!r && retired(f), "final cleanup retires the last real training attempt");
}

static int retraining_selftest(void)
{
	struct retraining_fixture *f;
	int r;

	if (retained)
		return EBUSY;
	f = zalloc(sizeof(*f));
	if (!f)
		return ENOMEM;
	passed = failed = 0;
	memcpy(f->dev.id, "dp-retraining-fixture", sizeof("dp-retraining-fixture"));
	f->dev.status = DEVICE_PROBING;
	f->lane.ops = &fixture_phy_ops;
	f->lane.private = f;
	f->lanes[0] = &f->lane;
	f->provider = (phy_provider) { .dev = &f->dev, .phys = f->lanes, .count = 1 };
	r = phy_provider_register(&f->provider);
	if (r)
		goto out;
	f->variant.wide_bus = true;
	f->dp.dev = &f->dev;
	f->dp.variant = &f->variant;
	f->dp.dp_phy = &f->lane;
	f->dp.bridge.private = &f->dp;
	f->dp.ahb = (qcom_dp_region) { .base = (uint8_t *)f->ahb, .length = sizeof(f->ahb) };
	f->dp.link_regs = (qcom_dp_region) {
		.base = (uint8_t *)f->link, .length = sizeof(f->link),
	};
	f->dp.aux = (display_dp_aux) {
		.dev = &f->dev, .name = "dp-retraining-aux", .private = f, .ops = &fixture_aux_ops,
	};
	f->dp.clock_phases = BIT(QCOM_DP_CLOCK_CORE);
	for (unsigned int i = 0; i < 4; i++)
		f->dp.lane_map[i] = i;
	r = display_dp_aux_register(&f->dp.aux);
	if (r)
		goto unregister_provider;
	r = phy_init(&f->lane);
	if (!r) {
		f->dp.phy_initialized = true;
		training_checks(f);
	}
	if (f->lane.power_count)
		phy_power_off_checked(&f->lane);
	check(!phy_exit_checked(&f->lane) && !f->lane.init_count && f->exits == 1,
	      "release the fixture PHY only after all training power references retire");
	check(!display_dp_aux_unregister(&f->dp.aux), "unregister the RAM-only AUX provider");
unregister_provider:
	check(!phy_provider_unregister(&f->provider), "unregister the RAM-only PHY provider");
	if (f->provider.registered || f->dp.aux.registered) {
		retained = f;
		return EBUSY;
	}
	log_info("DP retraining self test: %u passed, %u failed", passed, failed);
out:
	free(f);
	return r ?: (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(qcom_dp_retraining, "qcom-dp-retraining",
			 "Qualcomm DP controller retraining", retraining_selftest,
			 SELFTEST_DEFAULT);
