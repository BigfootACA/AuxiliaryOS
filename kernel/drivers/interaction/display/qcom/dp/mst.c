// SPDX-License-Identifier: LGPL-3.0-or-later
/* Qualcomm SAT and rate governor follow the downstream DP catalog. */
#define TAG "qcom-dp"
#include "qcom-dp.h"
#include <platform.h>

static bool mst_edid_valid(const uint8_t data[128])
{
	static const uint8_t header[] = { 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0 };
	unsigned int sum = 0, i;

	if (memcmp(data, header, sizeof(header)))
		return false;
	for (i = 0; i < 128; i++)
		sum += data[i];
	return !(sum & 0xff);
}

int qcom_dp_mst_probe(qcom_dp *dp)
{
	uint8_t edid[128];
	unsigned int i;
	int error;

	if (!dp->mst_only)
		return 0;
	if (dp->mst_preferred_port > 15)
		return EINVAL;
	if (!dp->variant->mst)
		return ENOTSUP;
	if (dp->link_regs.length < REG_DP_MST_ACT + sizeof(uint32_t))
		return ERANGE;
	if (dp->mst_port_powered)
		return 0;
	error = display_dp_mst_enable(&dp->mst);
	if (error)
		return error;
	error = display_dp_mst_discover(&dp->mst);
	if (error)
		return error;
	if (dp->mst_preferred_port)
		for (i = 0; i < dp->mst.root.port_count; i++) {
			const struct display_dp_mst_port *port = &dp->mst.root.ports[i];

			dev_info(dp->dev, "MST port %u: input %u peer %u plugged %u/%u PBN %u/%u",
				 port->number, port->input, port->peer_type,
				 port->plugged, port->legacy_plugged,
				 port->available_pbn, port->full_pbn);
		}
	for (i = 0; i < dp->mst.root.port_count; i++) {
		const struct display_dp_mst_port *port = &dp->mst.root.ports[i];

		/* This source currently drives one terminal port of the primary branch. */
		if (port->input || (port->peer_type != 3 && port->peer_type != 4) ||
		    (!port->plugged && !port->legacy_plugged))
			continue;
		if (dp->mst_preferred_port && port->number != dp->mst_preferred_port)
			continue;
		dp->mst_port = port->number;
		dp->mst_port_powered = true;
		error = display_dp_mst_port_power(&dp->mst, dp->mst_port, true);
		if (!error)
			error = display_dp_mst_read_edid(&dp->mst, dp->mst_port, 0, edid);
		if (!error && mst_edid_valid(edid)) {
			dev_info(dp->dev, "MST branch: %u ports, selected port %u, PBN %u/%u",
				 dp->mst.root.port_count, dp->mst_port,
				 port->available_pbn, port->full_pbn);
			return 0;
		}
		error = display_dp_mst_port_power(&dp->mst, dp->mst_port, false);
		if (error)
			return error;
		dp->mst_port_powered = false;
	}
	return ENODEV;
}

int qcom_dp_mst_values(uint32_t clock_khz, uint32_t link_khz,
			unsigned int lanes, uint16_t pbn,
			unsigned int start, unsigned int slots,
			uint32_t *low, uint32_t *high, uint32_t *governor)
{
	uint64_t minimum, maximum, denominator, whole, fraction, target, mask;

	if (!clock_khz || !link_khz || !pbn || !low || !high || !governor ||
	    (lanes != 1 && lanes != 2 && lanes != 4) || !start || start > 63 ||
	    !slots || slots > 63 || start + slots > 64)
		return EINVAL;
	mask = ((UINT64_C(1) << slots) - 1) << (start - 1);
	*low = mask;
	*high = mask >> 32;
	minimum = (uint64_t)clock_khz * 24 * 8;
	maximum = (uint64_t)pbn * 54000;
	denominator = (uint64_t)link_khz * lanes * 2;
	whole = (minimum + maximum) / denominator;
	fraction = (minimum + maximum) % denominator;
	/* Round to the same 1/(256 * lanes) slot quantum as the DP controller. */
	fraction = fraction ? fraction * 256 * lanes / denominator : 256 * lanes;
	target = whole * lanes * 256 + fraction;
	if (target / 256 > UINT16_MAX)
		return ERANGE;
	*governor = (target / 256) << 16 | (target & 0xff);
	return 0;
}

int qcom_dp_mst_prepare(qcom_dp *dp, const display_timing *mode)
{
	struct display_dp_mst_payload payload = {
		.vcpi = 1, .start_slot = 1, .port = dp->mst_port,
	};
	int error;

	if (!dp->mst_only)
		return 0;
	if (!dp->mst.enabled || !dp->mst_port_powered)
		return ENODEV;
	if (dp->payload.local || dp->payload.remote)
		return EBUSY;
	error = display_dp_mst_bandwidth(mode->clock_khz, 24,
			dp->selected_rate_khz, dp->selected_lanes,
			&payload.pbn, &payload.slots);
	if (error)
		return error;
	dp->payload = payload;
	return display_dp_mst_payload_prepare(&dp->mst, &dp->payload);
}

int qcom_dp_mst_source(qcom_dp *dp, const display_timing *mode)
{
	uint32_t low, high, governor;
	int error;

	if (!dp->mst_only)
		return 0;
	if (!dp->payload.local)
		return EINVAL;
	error = qcom_dp_mst_values(mode->clock_khz, dp->selected_rate_khz,
			dp->selected_lanes, dp->payload.pbn,
			dp->payload.start_slot, dp->payload.slots,
			&low, &high, &governor);
	if (error)
		return error;
	qcom_dp_link_write(dp, REG_DP_MST_SLOTS_LOW, low);
	qcom_dp_link_write(dp, REG_DP_MST_SLOTS_HIGH, high);
	qcom_dp_link_write(dp, REG_DP_MST_STREAM1_SLOTS_LOW, 0);
	qcom_dp_link_write(dp, REG_DP_MST_STREAM1_SLOTS_HIGH, 0);
	qcom_dp_link_write(dp, REG_DP_MST_RATE_GOVERNOR, governor);
	mem_barrier();
	dp->mst_source_programmed = true;
	return 0;
}

void qcom_dp_mst_stream_config(qcom_dp *dp, bool enabled)
{
	uint32_t timing;

	if (enabled) {
		if (!dp->mst_only || dp->mst_stream_configured)
			return;
		timing = qcom_dp_region_read(&dp->p0, MMSS_DP_TIMING_ENGINE_EN);
		dp->mst_timing_previous = timing & DP_TIMING_ENGINE_MST;
		dp->mst_fifo_previous = qcom_dp_region_read(&dp->p0,
							    MMSS_DP_ASYNC_FIFO_CONFIG);
		qcom_dp_region_write(&dp->p0, MMSS_DP_ASYNC_FIFO_CONFIG, 1);
		qcom_dp_region_write(&dp->p0, MMSS_DP_TIMING_ENGINE_EN,
				     timing | DP_TIMING_ENGINE_MST);
		dp->mst_stream_configured = true;
	} else if (dp->mst_stream_configured) {
		timing = qcom_dp_region_read(&dp->p0, MMSS_DP_TIMING_ENGINE_EN);
		qcom_dp_region_write(&dp->p0, MMSS_DP_TIMING_ENGINE_EN,
				     (timing & ~DP_TIMING_ENGINE_MST) | dp->mst_timing_previous);
		qcom_dp_region_write(&dp->p0, MMSS_DP_ASYNC_FIFO_CONFIG,
				     dp->mst_fifo_previous);
		dp->mst_stream_configured = false;
	}
	mem_barrier();
}

static int mst_source_act(qcom_dp *dp)
{
	unsigned int retry;

	qcom_dp_link_write(dp, REG_DP_MST_ACT, 1);
	mem_barrier();
	for (retry = 0; retry < 100; retry++) {
		if (!qcom_dp_link_read(dp, REG_DP_MST_ACT))
			return 0;
		usleep(1000);
	}
	return ETIMEDOUT;
}

int qcom_dp_mst_activate(qcom_dp *dp)
{
	int error;

	if (!dp->mst_only)
		return 0;
	error = mst_source_act(dp);
	if (!error)
		error = display_dp_mst_payload_complete(&dp->mst, &dp->payload);
	if (!error)
		dev_info(dp->dev, "MST stream 0 active: port %u, VCPI %u, slots %u+%u, PBN %u",
			 dp->payload.port, dp->payload.vcpi, dp->payload.start_slot,
			 dp->payload.slots, dp->payload.pbn);
	return error;
}

int qcom_dp_mst_release_payload(qcom_dp *dp)
{
	bool local = dp->payload.local;
	int error;

	if (!dp->mst_only || (!local && !dp->payload.remote &&
			     !dp->mst_source_programmed))
		return 0;
	error = display_dp_mst_payload_release(&dp->mst, &dp->payload);
	if (error || !dp->mst_source_programmed)
		return error;
	qcom_dp_link_write(dp, REG_DP_MST_SLOTS_LOW, 0);
	qcom_dp_link_write(dp, REG_DP_MST_SLOTS_HIGH, 0);
	qcom_dp_link_write(dp, REG_DP_MST_RATE_GOVERNOR, 0);
	error = mst_source_act(dp);
	if (!error)
		error = display_dp_mst_wait_act(&dp->mst);
	if (!error)
		dp->mst_source_programmed = false;
	return error;
}

int qcom_dp_mst_shutdown(qcom_dp *dp)
{
	int error;

	if (!dp->mst_only || !dp->aux_registered)
		return 0;
	error = qcom_dp_mst_release_payload(dp);
	if (error)
		return error;
	if (dp->mst_port_powered) {
		error = display_dp_mst_port_power(&dp->mst, dp->mst_port, false);
		if (error)
			return error;
		dp->mst_port_powered = false;
	}
	return display_dp_mst_disable(&dp->mst);
}
