// SPDX-License-Identifier: LGPL-3.0-or-later
/* Qualcomm SAT and rate governor follow the downstream DP catalog. */
#define TAG "qcom-dp"
#include "qcom-dp.h"
#include <platform.h>
#include <kernel/task/task.h>
#include <stdio.h>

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

int qcom_dp_mst_port_power(qcom_dp *dp, uint8_t port, bool enabled)
{
	int error;

	if (!dp || port > 15)
		return EINVAL;
	if (enabled)
		/* A sent power-up with no reply leaves the PHY state ambiguous. */
		dp->mst_powered_ports |= BIT(port);
	error = display_dp_mst_port_power(&dp->mst, port, enabled);
	if (error)
		return error;
	if (!enabled)
		dp->mst_powered_ports &= ~BIT(port);
	return 0;
}

static void mst_assign_streams(qcom_dp *dp)
{
	uint32_t used = BIT(dp->mst_port);

	for (unsigned int s = 0; s < QCOM_DP_MAX_STREAMS - 1; s++) {
		qcom_dp_stream *stream = &dp->streams[s];

		if (stream->port_powered || stream->payload.local || stream->payload.remote) {
			used |= BIT(stream->mst_port);
			continue;
		}
		uint8_t previous = stream->mst_port;
		stream->mst_port = 0;
		for (unsigned int i = 0; i < dp->mst.root.port_count; i++) {
			const struct display_dp_mst_port *port = &dp->mst.root.ports[i];

			if (port->input || (port->peer_type != 3 && port->peer_type != 4) ||
			    (!port->plugged && !port->legacy_plugged) ||
			    (used & BIT(port->number)))
				continue;
			if (stream->requested_port && port->number != stream->requested_port)
				continue;
			stream->mst_port = port->number;
			used |= BIT(port->number);
			break;
		}
		if (previous != stream->mst_port && stream->dev)
			stream->identity_dirty = true;
	}
}

int qcom_dp_mst_connector_key(qcom_dp *dp, uint8_t port, char *key,
				      size_t capacity)
{
	static const char digits[] = "0123456789abcdef";
	const struct display_dp_mst_port *terminal = NULL;
	int written;

	if (!dp || !dp->dev || !port || !key || !capacity)
		return EINVAL;
	for (unsigned int index = 0; index < dp->mst.root.port_count; index++)
		if (dp->mst.root.ports[index].number == port) {
			terminal = &dp->mst.root.ports[index];
			break;
		}
	if (!terminal || terminal->input ||
	    (terminal->peer_type != 3 && terminal->peer_type != 4))
		return ENODEV;
	written = snprintf(key, capacity, "mst:%s#port=%u#guid=", dp->dev->id, port);
	if (written < 0 || (size_t)written + sizeof(terminal->guid) * 2U >= capacity)
		return ENAMETOOLONG;
	for (size_t index = 0; index < sizeof(terminal->guid); index++) {
		key[written + index * 2U] = digits[terminal->guid[index] >> 4];
		key[written + index * 2U + 1U] = digits[terminal->guid[index] & 0xfU];
	}
	key[written + sizeof(terminal->guid) * 2U] = 0;
	return 0;
}

int qcom_dp_mst_probe(qcom_dp *dp)
{
	display_timing modes[8];
	uint8_t edid[128];
	size_t mode_count;
	unsigned int i;
	int error;

	if (!dp->mst_only)
		return 0;
	if (dp->mst_preferred_port > 15)
		return EINVAL;
	if (!dp->variant->mst)
		return ENOTSUP;
	if (dp->link_regs.length < REG_DP_MST_ACT + sizeof(uint32_t) ||
	    dp->ahb.length < REG_DP_INTR_STATUS5 + sizeof(uint32_t))
		return ERANGE;
	if (dp->mst_port_powered) {
		mst_assign_streams(dp);
		return 0;
	}
	error = display_dp_mst_enable(&dp->mst, dp->mst_only);
	if (error)
		return error;
	error = display_dp_mst_discover(&dp->mst);
	if (error)
		return error;
	if (dp->mst_preferred_port)
		for (i = 0; i < dp->mst.root.port_count; i++) {
			const struct display_dp_mst_port *port = &dp->mst.root.ports[i];

			dev_dbg(dp->dev, "MST port %u: input %u peer %u plugged %u/%u PBN %u/%u",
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
		error = qcom_dp_mst_port_power(dp, dp->mst_port, true);
		if (!error)
			dp->mst_port_powered = true;
		if (!error)
			error = display_dp_mst_read_edid(&dp->mst, dp->mst_port, 0, edid);
		if (!error && mst_edid_valid(edid)) {
			mode_count = 0;
			if (!dp->mst_preferred_port)
				error = display_edid_append_timings(&dp->connector,
						edid, true, modes,
						ARRAY_SIZE(modes), &mode_count);
			if (error == ENOSPC && mode_count)
				error = 0;
			if (!error && (dp->mst_preferred_port || mode_count)) {
				dev_dbg(dp->dev, "MST branch: %u ports, selected port %u, PBN %u/%u",
					 dp->mst.root.port_count, dp->mst_port,
					 port->available_pbn, port->full_pbn);
				mst_assign_streams(dp);
				return 0;
			}
		}
		error = qcom_dp_mst_port_power(dp, dp->mst_port, false);
		if (error && error != EREMOTEIO)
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
	if (!dp->streams[0].source_programmed) {
		qcom_dp_link_write(dp, REG_DP_MST_STREAM1_SLOTS_LOW, 0);
		qcom_dp_link_write(dp, REG_DP_MST_STREAM1_SLOTS_HIGH, 0);
	}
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
		task_yield_if_safe();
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
		dev_dbg(dp->dev, "MST stream 0 active: port %u, VCPI %u, slots %u+%u, PBN %u",
			 dp->payload.port, dp->payload.vcpi, dp->payload.start_slot,
			 dp->payload.slots, dp->payload.pbn);
	return error;
}

static int mst_push_vcpf(qcom_dp *dp, const struct qcom_dp_stream_layout *layout)
{
	uint32_t masks;

	if (dp->ahb.length < REG_DP_INTR_STATUS5 + sizeof(uint32_t))
		return ERANGE;
	/* This completion is polled; preserve other streams' interrupt masks. */
	masks = qcom_dp_ahb_read(dp, REG_DP_INTR_STATUS5) &
		(DP_MST_VCPF_IRQS << DP_INTR_MASK_SHIFT);
	masks &= ~(layout->vcpf_sent << DP_INTR_MASK_SHIFT);
	qcom_dp_ahb_write(dp, REG_DP_INTR_STATUS5,
			  masks | (layout->vcpf_sent << DP_INTR_ACK_SHIFT));
	/* Make each VCPF request observable to hardware that samples STATE_CTRL. */
	qcom_dp_link_write(dp, REG_DP_STATE_CTRL, 0);
	mem_barrier();
	task_yield_if_safe();
	qcom_dp_link_write(dp, REG_DP_STATE_CTRL, layout->vcpf_push);
	mem_barrier();
	for (unsigned int retry = 0; retry < 100; retry++) {
		if (qcom_dp_ahb_read(dp, REG_DP_INTR_STATUS5) & layout->vcpf_sent) {
			qcom_dp_ahb_write(dp, REG_DP_INTR_STATUS5,
				masks | (layout->vcpf_sent << DP_INTR_ACK_SHIFT));
			return 0;
		}
		usleep(1000);
		task_yield_if_safe();
	}
	return ETIMEDOUT;
}

static int mst_drain_stream(qcom_dp *dp)
{
	int error;

	if (!dp->mst_drain_pending && !dp->streaming && !dp->sink.stream_enabled)
		return 0;
	if (!(dp->clock_phases & BIT(QCOM_DP_CLOCK_LINK)) ||
	    !(dp->clock_phases & BIT(QCOM_DP_CLOCK_CORE)) ||
	    !(dp->clock_phases & BIT(QCOM_DP_CLOCK_STREAM0)))
		return EAGAIN;
	error = mst_push_vcpf(dp, qcom_dp_stream_layout(0));
	if (error)
		return error;
	dp->mst_drain_pending = false;
	dp->streaming = false;
	dp->sink.stream_enabled = false;
	return 0;
}

int qcom_dp_mst_release_payload(qcom_dp *dp)
{
	uint32_t clocks = BIT(QCOM_DP_CLOCK_CORE) | BIT(QCOM_DP_CLOCK_LINK) |
			  BIT(QCOM_DP_CLOCK_STREAM0);
	int error;

	if (!dp->mst_only)
		return 0;
	/* Later streams share the link and retire first. */
	for (unsigned int i = QCOM_DP_MAX_STREAMS - 1; i > 0; i--) {
		error = qcom_dp_mst_stream_stop(dp, i);
		if (error)
			goto out;
	}
	if (!dp->payload.local && !dp->payload.remote && !dp->payload.retiring &&
	    !dp->mst_source_programmed && !dp->mst_drain_pending &&
	    !dp->streaming && !dp->sink.stream_enabled) {
		dp->mst_retire_error = 0;
		return 0;
	}
	if (dp->mst_source_programmed && (dp->clock_phases & clocks) != clocks) {
		error = EAGAIN;
		goto out;
	}
	error = mst_drain_stream(dp);
	if (error)
		goto out;
	error = display_dp_mst_payload_release_begin(&dp->mst, &dp->payload);
	if (error)
		goto out;
	if (dp->mst_source_programmed) {
		qcom_dp_link_write(dp, REG_DP_MST_SLOTS_LOW, 0);
		qcom_dp_link_write(dp, REG_DP_MST_SLOTS_HIGH, 0);
		qcom_dp_link_write(dp, REG_DP_MST_RATE_GOVERNOR, 0);
		mem_barrier();
		error = mst_source_act(dp);
		if (!error)
			error = display_dp_mst_wait_act(&dp->mst);
	}
	error = display_dp_mst_payload_release_complete(&dp->mst, &dp->payload, error);
	if (!error)
		dp->mst_source_programmed = false;
out:
	dp->mst_retire_error = error;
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
	for (uint8_t port = 1; port <= 15; port++) {
		if (!(dp->mst_powered_ports & BIT(port)))
			continue;
		error = qcom_dp_mst_port_power(dp, port, false);
		if (error)
			return error;
		if (port == dp->mst_port)
			dp->mst_port_powered = false;
	}
	return display_dp_mst_disable(&dp->mst);
}

static int mst_stream_slots(qcom_dp *dp, unsigned int index, uint32_t clock_khz,
			    const struct display_dp_mst_payload *payload)
{
	const struct qcom_dp_stream_layout *layout = qcom_dp_stream_layout(index);
	uint32_t low = 0, high = 0, governor = 0;
	int error;

	if (payload) {
		error = qcom_dp_mst_values(clock_khz, dp->selected_rate_khz,
				dp->selected_lanes, payload->pbn,
				payload->start_slot, payload->slots,
				&low, &high, &governor);
		if (error)
			return error;
	}
	qcom_dp_link_write(dp, layout->slots_low, low);
	qcom_dp_link_write(dp, layout->slots_high, high);
	qcom_dp_link_write(dp, layout->rate_governor, governor);
	mem_barrier();
	return 0;
}

static void mst_stream_regs(qcom_dp *dp, unsigned int index, const display_timing *mode)
{
	const struct qcom_dp_stream_layout *layout = qcom_dp_stream_layout(index);
	qcom_dp_region *regs = &dp->streams[index - 1].regs;
	uint32_t value;

	qcom_dp_link_write(dp, layout->configuration, qcom_dp_link_configuration(dp));
	qcom_dp_stream_timing(dp, index, mode);
	value = qcom_dp_region_read(regs, MMSS_DP_INTF_CONFIG);
	if (qcom_dp_pixels_per_clock(dp) == 2)
		value |= DP_INTF_CONFIG_DATABUS_WIDEN;
	else
		value &= ~DP_INTF_CONFIG_DATABUS_WIDEN;
	qcom_dp_region_write(regs, MMSS_DP_INTF_CONFIG, value);
	qcom_dp_region_write(regs, MMSS_DP_DSC_DTO_COUNT, 0);
	qcom_dp_region_write(regs, MMSS_DP_DSC_DTO, 0);
	qcom_dp_region_write(regs, MMSS_DP_ASYNC_FIFO_CONFIG, 1);
	value = qcom_dp_region_read(regs, MMSS_DP_TIMING_ENGINE_EN);
	qcom_dp_region_write(regs, MMSS_DP_TIMING_ENGINE_EN, value | DP_TIMING_ENGINE_MST);
	mem_barrier();
}

static qcom_dp_stream *mst_stream(qcom_dp *dp, unsigned int index)
{
	if (!dp || !index || index >= QCOM_DP_MAX_STREAMS)
		return NULL;
	return &dp->streams[index - 1];
}

bool qcom_dp_mst_port_plugged(qcom_dp *dp, uint8_t port)
{
	bool plugged = false;

	if (!port)
		return false;
	mutex_lock_uninterruptible(&dp->mst.lock);
	if (dp->mst.enabled && dp->mst.discovered)
		for (unsigned int i = 0; i < dp->mst.root.port_count; i++) {
			const struct display_dp_mst_port *entry = &dp->mst.root.ports[i];

			if (entry->number != port || entry->input)
				continue;
			plugged = (entry->peer_type == 3 || entry->peer_type == 4) &&
				  (entry->plugged || entry->legacy_plugged);
			break;
		}
	mutex_unlock(&dp->mst.lock);
	return plugged;
}

/* The stream shares the link that stream 0 trained. */
int qcom_dp_mst_stream_prepare(qcom_dp *dp, unsigned int index, const display_timing *mode)
{
	qcom_dp_stream *stream = mst_stream(dp, index);
	uint64_t rate;
	int error;

	if (!stream || !mode)
		return EINVAL;
	if (!dp->mst_only || !dp->trained || !dp->streaming || !dp->payload.remote)
		return EAGAIN;
	if (!stream->mst_port || stream->mst_port == dp->mst_port)
		return ENODEV;
	if (!stream->regs.base || !stream->pixel_clock ||
	    dp->link_regs.length < REG_DP1_COMPRESSION_MODE_CTRL + sizeof(uint32_t))
		return ENODEV;
	if (stream->payload.local || stream->payload.remote || stream->source_programmed)
		return EBUSY;
	if (!stream->port_powered) {
		error = qcom_dp_mst_port_power(dp, stream->mst_port, true);
		if (error)
			return error;
		stream->port_powered = true;
	}
	stream->payload = (struct display_dp_mst_payload) { .port = stream->mst_port };
	error = display_dp_mst_bandwidth(mode->clock_khz, 24, dp->selected_rate_khz,
			dp->selected_lanes, &stream->payload.pbn, &stream->payload.slots);
	if (!error)
		error = display_dp_mst_payload_prepare(&dp->mst, &stream->payload);
	if (error)
		return error;
	/* Like Linux, clock the stream before the DPU starts its interface timing. */
	rate = (uint64_t)mode->clock_khz * 1000U / qcom_dp_pixels_per_clock(dp);
	error = clk_set_rate(stream->pixel_clock, rate);
	if (!error)
		error = qcom_dp_enable_clocks(dp, qcom_dp_stream_layout(index)->clock_phase);
	return error;
}

int qcom_dp_mst_stream_enable(qcom_dp *dp, unsigned int index, const display_timing *mode)
{
	const struct qcom_dp_stream_layout *layout = qcom_dp_stream_layout(index);
	qcom_dp_stream *stream = mst_stream(dp, index);
	uint32_t values[DP_TPG_REGISTER_COUNT];
	int error;

	if (!stream || !mode)
		return EINVAL;
	if (!stream->payload.local || stream->payload.remote || stream->source_programmed)
		return EINVAL;
	if (stream->test_pattern) {
		error = qcom_dp_tpg_timing(mode, qcom_dp_pixels_per_clock(dp), values);
		if (error)
			return error;
	}
	/* P registers are only accessible with this stream's pixel clock running. */
	if (!(dp->clock_phases & BIT(layout->clock_phase)))
		return EAGAIN;
	mst_stream_regs(dp, index, mode);
	if (stream->test_pattern)
		qcom_dp_tpg_program(&stream->regs, values);
	stream->source_programmed = true;
	error = mst_stream_slots(dp, index, mode->clock_khz, &stream->payload);
	if (error)
		return error;
	qcom_dp_link_write(dp, REG_DP_STATE_CTRL, DP_STATE_SEND_VIDEO);
	error = mst_source_act(dp);
	if (!error)
		error = display_dp_mst_payload_complete(&dp->mst, &stream->payload);
	if (error)
		return error;
	stream->streaming = true;
	dev_dbg(dp->dev, "MST stream %u active%s: port %u, VCPI %u, slots %u+%u, PBN %u",
		 index, stream->test_pattern ? " (checker)" : "", stream->payload.port,
		 stream->payload.vcpi, stream->payload.start_slot, stream->payload.slots,
		 stream->payload.pbn);
	return 0;
}

int qcom_dp_mst_stream_retire(qcom_dp *dp, unsigned int index)
{
	const struct qcom_dp_stream_layout *layout = qcom_dp_stream_layout(index);
	qcom_dp_stream *stream = mst_stream(dp, index);
	int error = 0;

	if (!stream)
		return EINVAL;
	if (stream->source_programmed) {
		uint32_t clocks = BIT(QCOM_DP_CLOCK_CORE) | BIT(QCOM_DP_CLOCK_LINK) |
				  BIT(layout->clock_phase);

		if ((dp->clock_phases & clocks) != clocks)
			return EAGAIN;
		if (stream->streaming) {
			error = mst_push_vcpf(dp, layout);
			if (error)
				return error;
			stream->streaming = false;
		}
		qcom_dp_tpg_disable(&stream->regs);
	}
	if (stream->payload.local || stream->payload.remote || stream->payload.retiring) {
		error = display_dp_mst_payload_release_begin(&dp->mst, &stream->payload);
		if (error)
			return error;
		if (stream->source_programmed) {
			error = mst_stream_slots(dp, index, 0, NULL);
			if (!error)
				error = mst_source_act(dp);
			if (!error)
				error = display_dp_mst_wait_act(&dp->mst);
		}
		error = display_dp_mst_payload_release_complete(&dp->mst, &stream->payload,
								error);
		if (error)
			return error;
	} else if (stream->source_programmed) {
		mst_stream_slots(dp, index, 0, NULL);
	}
	stream->source_programmed = false;
	return 0;
}

int qcom_dp_mst_stream_stop(qcom_dp *dp, unsigned int index)
{
	const struct qcom_dp_stream_layout *layout = qcom_dp_stream_layout(index);
	qcom_dp_stream *stream = mst_stream(dp, index);
	int error;

	if (!stream)
		return EINVAL;
	error = qcom_dp_mst_stream_retire(dp, index);
	if (error)
		return error;
	error = qcom_dp_disable_clocks(dp, layout->clock_phase);
	if (error)
		return error;
	if (stream->port_powered && dp->mst.enabled) {
		error = qcom_dp_mst_port_power(dp, stream->mst_port, false);
		if (error)
			return error;
	}
	stream->port_powered = false;
	return 0;
}

/* The link is gone; sink-side payload state went with it. */
void qcom_dp_mst_streams_lost(qcom_dp *dp)
{
	for (unsigned int i = 1; i < QCOM_DP_MAX_STREAMS; i++) {
		qcom_dp_stream *stream = &dp->streams[i - 1];

		(void)qcom_dp_disable_clocks(dp, qcom_dp_stream_layout(i)->clock_phase);
		memzero(&stream->payload, sizeof(stream->payload));
		stream->port_powered = false;
		stream->source_programmed = false;
		stream->streaming = false;
	}
}

/* Remote payloads disappear with the link; source power cleanup still needs a checked retry. */
void qcom_dp_mst_link_lost(qcom_dp *dp)
{
	if (!dp)
		return;
	if (dp->aux_registered)
		display_dp_mst_link_lost(&dp->mst);
	memzero(&dp->payload, sizeof(dp->payload));
	qcom_dp_mst_streams_lost(dp);
	dp->mst_port_powered = false;
	dp->mst_source_programmed = false;
	dp->mst_drain_pending = false;
	dp->mst_retire_error = 0;
}
