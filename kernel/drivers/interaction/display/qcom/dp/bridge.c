/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "qcom-dp"
#include"qcom-dp.h"

static int dp_bridge_mode_valid(display_bridge*bridge,const display_timing*mode){
	qcom_dp*dp=bridge?bridge->private:NULL;
	return qcom_dp_mode_valid(dp,mode);
}

size_t qcom_dp_build_link_candidates(qcom_dp *dp, const display_timing *mode,
		struct qcom_dp_link_candidate candidates[DP_MAX_LINK_CANDIDATES])
{
	static const unsigned int lane_counts[] = { 1, 2, 4 };
	const uint32_t *rates;
	size_t rate_count;
	size_t count = 0;

	if (!dp || !mode || !candidates)
		return 0;
	rates = dp->sink.use_rate_table ? dp->sink.supported_rates_khz : qcom_dp_standard_rates;
	rate_count = dp->sink.use_rate_table ? dp->sink.supported_rate_count :
		     DP_STANDARD_RATE_COUNT;
	for (size_t l = 0; l < ARRAY_SIZE(lane_counts); l++) {
		for (size_t r = 0; r < rate_count; r++) {
			bool duplicate = false;

			if (lane_counts[l] > dp->source_lanes ||
			    lane_counts[l] > dp->sink.max_lanes ||
			    !qcom_dp_sink_rate_supported(dp, rates[r]) ||
			    !qcom_dp_mode_fits(mode->clock_khz, rates[r], lane_counts[l]))
				continue;
			for (size_t i = 0; i < count; i++) {
				if (candidates[i].rate == rates[r] &&
				    candidates[i].lanes == lane_counts[l]) {
					duplicate = true;
					break;
				}
			}
			if (duplicate)
				continue;
			if (unlikely(count >= DP_MAX_LINK_CANDIDATES))
				return count;
			candidates[count++] = (struct qcom_dp_link_candidate) {
				.rate = rates[r], .lanes = lane_counts[l],
			};
		}
	}
	for (size_t i = 1; i < count; i++) {
		struct qcom_dp_link_candidate candidate = candidates[i];
		size_t at = i;

		while (at) {
			const struct qcom_dp_link_candidate *previous = &candidates[at - 1];

			if (previous->lanes > candidate.lanes ||
			    (previous->lanes == candidate.lanes &&
			     previous->rate >= candidate.rate))
				break;
			candidates[at] = candidates[at - 1];
			at--;
		}
		candidates[at] = candidate;
	}
	return count;
}

/*
 * The CRTC starts its interface timing engine between bridge pre_enable and
 * enable, and a timing engine started without its pixel clock never finishes
 * its first frame. Clock the first stream here, as MST streams already are.
 * The rate is set after link training, because the clock divides the PHY link
 * rate that training selects.
 */
static int dp_bridge_clock_stream(qcom_dp *dp, const display_timing *mode)
{
	uint64_t rate = (uint64_t)mode->clock_khz * 1000U / qcom_dp_pixels_per_clock(dp);
	int r;

	if (dp->pixel_clock) {
		r = clk_set_rate(dp->pixel_clock, rate);
		if (r)
			return r;
	}
	return qcom_dp_enable_clocks(dp, QCOM_DP_CLOCK_STREAM0);
}

static int dp_bridge_pre_enable(display_bridge*bridge,const display_timing*mode){
	qcom_dp*dp=bridge?bridge->private:NULL;
	struct qcom_dp_link_candidate candidates[DP_MAX_LINK_CANDIDATES];
	size_t candidate_count;
	int r=ERANGE;
	int last=ERANGE;
	if(unlikely(!dp||!mode))return EINVAL;
	if (qcom_dp_mst_retained(dp))
		return EBUSY;
	if(!dp->variant->edp&&!dp->connected)return ENODEV;
	if(!dp->link_probed&&(r=qcom_dp_probe_sink(dp))!=0)return r;
	if((r=qcom_dp_mode_valid(dp,mode))!=0)return r;
	if(dp->sink.revision>=0x11U&&(r=qcom_dp_dpcd_write_byte(dp,DP_DPCD_SET_POWER,DP_SET_POWER_D0))!=0)return r;
	usleep(1000);
	candidate_count = qcom_dp_build_link_candidates(dp, mode, candidates);
	for(size_t i=0;i<candidate_count;i++){
		const struct qcom_dp_link_candidate *candidate = &candidates[i];
		if(
			candidate->lanes>dp->source_lanes||candidate->lanes>dp->sink.max_lanes||
			!qcom_dp_sink_rate_supported(dp,candidate->rate)||
			!qcom_dp_mode_fits(mode->clock_khz,candidate->rate,candidate->lanes)
		)continue;
		if (dp->diagnostics)
			dev_info(dp->dev, "DP training: %u kHz, %u lanes",
				 candidate->rate, candidate->lanes);
		last=qcom_dp_try_link(dp,candidate->rate,candidate->lanes);
		if (dp->diagnostics)
			dev_info(dp->dev, "DP training result: %s", strerror(last));
		if (!last) {
			last = qcom_dp_mst_prepare(dp, mode);
			if (!last)
				return dp_bridge_clock_stream(dp, mode);
			r = qcom_dp_mst_release_payload(dp);
			if (r)
				return r;
		}
	}
	return last;
}

static int dp_bridge_enable(display_bridge*bridge,const display_timing*mode){
	qcom_dp*dp=bridge?bridge->private:NULL;
	int r;
	if(unlikely(!dp||!mode||!dp->trained||!dp->phy_powered))return EINVAL;
	if (dp->tpg_active)
		return EBUSY;
	r = qcom_dp_tpg_check(dp, mode);
	if (r)
		return r;
	r = dp_bridge_clock_stream(dp, mode);
	if (r)
		return r;
	if((r=qcom_dp_program_stream(dp,mode))!=0)return r;
	if (dp->mst_only)
		dp->mst_drain_pending = true;
	qcom_dp_link_write(dp,REG_DP_STATE_CTRL,DP_STATE_SEND_VIDEO);
	r = qcom_dp_mst_activate(dp);
	if (r) {
		int cleanup = qcom_dp_mst_release_payload(dp);

		if (cleanup)
			dev_warn(dp->dev, "MST activation rollback failed: %s", strerror(cleanup));
		if (!dp->mst_only)
			qcom_dp_link_write(dp, REG_DP_STATE_CTRL, DP_STATE_PUSH_IDLE);
		return r;
	}
	for(unsigned timeout=50000;timeout;timeout--){
		if(qcom_dp_link_read(dp,REG_DP_MAINLINK_READY)&DP_MAINLINK_READY_VIDEO){
			dp->streaming=true;
			dp->sink.stream_enabled=true;
			r = qcom_dp_tpg_start(dp, mode);
			if (r) {
				qcom_dp_bridge_disable(bridge);
				return r;
			}
			return 0;
		}
		usleep(10);
	}
	r = qcom_dp_mst_release_payload(dp);
	if (r)
		dev_warn(dp->dev, "MST video timeout rollback failed: %s", strerror(r));
	if (!dp->mst_only)
		qcom_dp_link_write(dp, REG_DP_STATE_CTRL, DP_STATE_PUSH_IDLE);
	return ETIMEDOUT;
}

void qcom_dp_bridge_disable(display_bridge*bridge){
	qcom_dp*dp=bridge?bridge->private:NULL;
	int r;
	if (!dp)
		return;
	r = qcom_dp_tpg_stop(dp);
	if (r) {
		dev_warn(dp->dev, "DP checker cleanup failed: %s", strerror(r));
		return;
	}
	if (dp->mst_only) {
		r = qcom_dp_mst_release_payload(dp);
		if (r)
			dev_warn(dp->dev, "MST payload retirement failed: %s", strerror(r));
		return;
	}
	if (!dp->streaming)
		return;
	r = qcom_dp_mst_release_payload(dp);
	if (r)
		dev_warn(dp->dev, "MST payload retirement failed: %s", strerror(r));
	qcom_dp_link_write(dp,REG_DP_STATE_CTRL,DP_STATE_PUSH_IDLE);
	for(unsigned timeout=3000;timeout;timeout--){
		uint32_t active=qcom_dp_ahb_read(dp,REG_DP_INTR_STATUS2)&DP_INTR_IDLE_PATTERN_SENT;
		if(active){
			qcom_dp_ack_ahb(dp,REG_DP_INTR_STATUS2,DP_STREAM_IRQS,active);
			break;
		}
		usleep(10);
	}
	dp->streaming=false;
	dp->sink.stream_enabled=false;
}

void qcom_dp_bridge_post_disable(display_bridge*bridge){
	qcom_dp*dp=bridge?bridge->private:NULL;
	int r;
	if(!dp)return;
	r = qcom_dp_tpg_stop(dp);
	if (r) {
		dev_warn(dp->dev, "DP checker cleanup failed: %s", strerror(r));
		return;
	}
	r = qcom_dp_mst_release_payload(dp);
	if (r) {
		dev_warn(dp->dev, "MST payload rollback failed: %s", strerror(r));
		return;
	}
	r = qcom_dp_mainlink_disable(dp);
	if (r) {
		dev_warn(dp->dev, "DP link cleanup failed: %s", strerror(r));
		return;
	}
	if (!dp->mst_only)
		(void)qcom_dp_dpcd_write_byte(dp, DP_DPCD_SET_POWER, DP_SET_POWER_D3);
	/* Keep AUX reachable until the retained MST branch ownership is released. */
	if (dp->phy_powered && (!dp->mst_only || !dp->mst.enabled)) {
		r = phy_power_off_checked(dp->dp_phy);
		if (r)
			dev_warn(dp->dev, "DP PHY power off failed: %s", strerror(r));
		else
			dp->phy_powered = false;
	}
	dp->trained=false;
	dp->sink.configured=false;
}

const display_bridge_ops qcom_dp_bridge_ops={
	.mode_valid=dp_bridge_mode_valid,
	.atomic_pre_enable=dp_bridge_pre_enable,
	.atomic_enable=dp_bridge_enable,
	.atomic_disable=qcom_dp_bridge_disable,
	.atomic_post_disable=qcom_dp_bridge_post_disable,
};
