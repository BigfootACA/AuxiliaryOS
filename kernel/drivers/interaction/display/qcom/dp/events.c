// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-dp"
#include "qcom-dp.h"
#include <kernel/task/handoff.h>

static void dp_event_snapshot(qcom_dp *dp, display_dp_event_snapshot *state)
{
	uintn_t flags = spinlock_lock_irqsave(&dp->event_lock);

	*state = dp->event_state;
	spinlock_unlock_irqrestore(&dp->event_lock, flags);
}

static void dp_event_notify(const display_dp_event_snapshot *state, void *private)
{
	qcom_dp *dp = private;
	uintn_t flags = spinlock_lock_irqsave(&dp->event_lock);

	dp->event_state = *state;
	spinlock_unlock_irqrestore(&dp->event_lock, flags);
	complete(&dp->event_ready);
}

bool qcom_dp_events_connected(qcom_dp *dp)
{
	display_dp_event_snapshot state;

	if (__atomic_load_n(&dp->events_quiescing, __ATOMIC_ACQUIRE))
		return false;
	if (!dp->virtual_hpd)
		return dp->connected;
	dp_event_snapshot(dp, &state);
	if (!dp->event_worker) {
		dp->event_generation = state.link_generation;
		dp->event_irq_sequence = state.irq_sequence;
	}
	dp->source_lanes = state.active && state.lanes ?
		MIN(dp->physical_lanes, state.lanes) : dp->physical_lanes;
	return state.available && state.active && state.hpd && state.lanes;
}

static int dp_event_phy_output(const of_node *node, const of_node *incoming,
			       unsigned int *output)
{
	static const char * const compatible[] = {
		"qcom,glymur-qmp-usb3-dp-phy",
		"qcom,sar2130p-qmp-usb3-dp-phy",
		"qcom,sc7180-qmp-usb3-dp-phy",
		"qcom,sc7280-qmp-usb3-dp-phy",
		"qcom,sc8180x-qmp-usb3-dp-phy",
		"qcom,sc8280xp-qmp-usb43dp-phy",
		"qcom,sdm845-qmp-usb3-dp-phy",
		"qcom,sm6350-qmp-usb3-dp-phy",
		"qcom,sm8150-qmp-usb3-dp-phy",
		"qcom,sm8250-qmp-usb3-dp-phy",
		"qcom,sm8350-qmp-usb3-dp-phy",
		"qcom,sm8450-qmp-usb3-dp-phy",
		"qcom,sm8550-qmp-usb3-dp-phy",
		"qcom,sm8650-qmp-usb3-dp-phy",
		"qcom,sm8750-qmp-usb3-dp-phy",
		"qcom,x1e80100-qmp-usb3-dp-phy",
	};
	fdt tree = of_node_get_fdt((of_node *)node);
	uint32_t port;
	int parent;

	for (unsigned int i = 0; i < ARRAY_SIZE(compatible); i++) {
		if (fdt_node_check_compatible(tree, node->node, compatible[i]))
			continue;
		parent = fdt_parent_offset(tree, incoming->node);
		if (parent < 0 || fdt_getprop_u32(tree, parent, "reg", 0, &port) < 0)
			return EPROTO;
		/* Combo PHY port 2 receives DP; port 0 carries the physical output. */
		if (port != 2)
			return EPROTO;
		*output = 0;
		return 0;
	}
	return ENODEV;
}

static int dp_event_connector(qcom_dp *dp, of_node *connector)
{
	of_node current = dp->dev->of, endpoint, incoming, remote;
	fdt tree;
	int visited[8];
	unsigned int depth, i, output = 1;
	int error;

	for (depth = 0; depth < ARRAY_SIZE(visited); depth++) {
		for (i = 0; i < depth; i++)
			if (visited[i] == current.node)
				return ELOOP;
		visited[depth] = current.node;
		error = of_graph_get_endpoint_by_id(&current, output, 0, &endpoint);
		if (error)
			return error;
		error = of_graph_get_remote_endpoint(&endpoint, &incoming);
		if (error)
			return error;
		error = of_graph_get_remote_port_parent(&endpoint, &remote);
		if (error)
			return error;
		for (i = 0; i <= depth; i++)
			if (visited[i] == remote.node)
				return ELOOP;
		tree = of_node_get_fdt(&remote);
		if (!fdt_node_check_compatible(tree, remote.node, "usb-c-connector")) {
			*connector = remote;
			return 0;
		}
		error = dp_event_phy_output(&remote, &incoming, &output);
		if (error)
			return error;
		current = remote;
	}
	return ELOOP;
}

static int dp_event_release_link(void *private)
{
	qcom_dp *dp = private;
	int error;

	if (dp->mst_only) {
		error = qcom_dp_mst_release_payload(dp);
		if (error && (dp->mst_drain_pending || dp->streaming || dp->sink.stream_enabled))
			return error;
	}
	error = qcom_dp_mainlink_disable(dp);
	if (error)
		return error;
	if (dp->phy_powered) {
		error = phy_power_off_checked(dp->dp_phy);
		if (error)
			return error;
		dp->phy_powered = false;
	}
	if (dp->phy_initialized) {
		error = phy_exit_checked(dp->dp_phy);
		if (error)
			return error;
		dp->phy_initialized = false;
	}
	if (dp->mst_only) {
		if (dp->aux_registered)
			display_dp_mst_link_lost(&dp->mst);
		memzero(&dp->payload, sizeof(dp->payload));
		qcom_dp_mst_streams_lost(dp);
		dp->mst_port_powered = false;
		dp->mst_source_programmed = false;
		dp->mst_drain_pending = false;
		dp->mst_retire_error = 0;
	}
	dp->streaming = false;
	dp->sink.stream_enabled = false;
	dp->connected = qcom_dp_events_connected(dp);
	dp->connector.status = dp->connected ? DISPLAY_CONNECTOR_STATUS_CONNECTED :
		DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
	dp->trained = false;
	dp->sink.configured = false;
	dp->link_probed = false;
	return 0;
}

static int dp_event_update_link(void *private)
{
	qcom_dp *dp = private;
	int error;

	error = dp_event_release_link(dp);
	if (error)
		return error;
	if (!dp->connected)
		return 0;
	error = phy_init(dp->dp_phy);
	if (error)
		return error;
	dp->phy_initialized = true;
	return qcom_dp_probe_sink(dp);
}

bool qcom_dp_events_physical_change(const qcom_dp *dp, unsigned int physical)
{
	if (physical & (DP_HPD_REPLUG | DP_HPD_UNPLUG))
		return true;
	/* Like Linux, a PLUG for an already probed connection is a duplicate. */
	return (physical & DP_HPD_PLUG) && !(dp->connected && dp->link_probed);
}

static int dp_event_worker(void *private)
{
	qcom_dp *dp = private;
	unsigned int physical;
	display_dp_event_snapshot state;
	uintn_t flags;
	bool changed, irq;
	int error;

	for (;;) {
		error = wait_for_completion_handoff(&dp->event_ready);
		if (__atomic_load_n(&dp->events_stopping, __ATOMIC_ACQUIRE))
			return 0;
		if (error)
			continue;
		if (dp->dev->status != DEVICE_STARTED) {
			task_msleep(1);
			complete(&dp->event_ready);
			continue;
		}
		flags = spinlock_lock_irqsave(&dp->event_lock);
		state = dp->event_state;
		physical = dp->event_physical;
		dp->event_physical = 0;
		spinlock_unlock_irqrestore(&dp->event_lock, flags);
		changed = dp->virtual_hpd ? state.link_generation != dp->event_generation :
			qcom_dp_events_physical_change(dp, physical);
		if (changed)
			dp->event_retries = 0;
		changed |= dp->event_retries != 0;
		irq = dp->virtual_hpd ? state.irq_sequence != dp->event_irq_sequence :
			!!(physical & DP_HPD_IRQ);
		dp->event_generation = state.link_generation;
		dp->event_irq_sequence = state.irq_sequence;
		if (dp->virtual_hpd && state.preparing) {
			if (state.lease_id == dp->event_lease_id)
				continue;
			dp->event_lease_id = state.lease_id;
			qcom_dp_streams_quiesce(dp);
			error = display_output_quiesce_checked(&dp->output);
			if (!error)
				error = display_output_update_link(&dp->output,
							 dp_event_release_link, dp);
			if (error)
				dev_warn(dp->dev, "DP lease drain failed: %s", strerror(error));
			error = display_dp_events_ack(dp->events, state.lease_id, error);
			if (error && error != ESTALE && error != ENODEV)
				dev_warn(dp->dev, "DP lease ACK failed: %s", strerror(error));
			continue;
		}
		if (!changed && irq && dp->mst.enabled) {
			error = display_dp_mst_poll(&dp->mst, &changed);
			if (error)
				dev_warn(dp->dev, "MST IRQ service failed: %s", strerror(error));
		} else if (!changed && irq && dp->trained) {
			uint8_t status[6];
			unsigned int lane;

			error = display_dp_dpcd_read(&dp->aux, DP_DPCD_LANE_STATUS,
						    status, sizeof(status));
			changed = error != 0;
			for (lane = 0; !changed && lane < dp->selected_lanes; lane++)
				changed = ((status[lane / 2] >> ((lane & 1) * 4)) & 7) != 7;
		}
		if (changed) {
			qcom_dp_streams_quiesce(dp);
			error = display_output_refresh_link(&dp->output, dp_event_update_link, dp);
			if (dp->diagnostics)
				dev_info(dp->dev, "DP refresh: %s, connected %u, modes %zu, active %u",
					 strerror(error), dp->connected, dp->output.mode_count,
					 dp->output.active);
			if (!error && dp->connected) {
				display_mode mode;
				size_t index;

				error = display_mode_current(dp->dev, &index, &mode);
				if (!error) {
					area full = { { 0, 0 }, { mode.width, mode.height } };

					error = display_refresh_area(dp->dev, &full);
					if (error == EBUSY)
						error = 0;
				}
			}
			if (error)
				dev_warn(dp->dev, "DP link update failed: %s", strerror(error));
			else
				qcom_dp_streams_refresh(dp);
			if ((error == EBUSY || error == EAGAIN) && dp->event_retries < 3) {
				dp->event_retries++;
				task_msleep(250);
				complete(&dp->event_ready);
			} else {
				dp->event_retries = 0;
			}
		}
	}
}

int qcom_dp_events_init(qcom_dp *dp)
{
	of_node connector;
	int error;

	spinlock_init(&dp->event_lock);
	completion_init(&dp->event_ready, "dp-link-events");
	memzero(&dp->event_state, sizeof(dp->event_state));
	dp->event_physical = 0;
	dp->event_retries = 0;
	dp->event_generation = 0;
	dp->event_irq_sequence = 0;
	dp->event_lease_id = 0;
	dp->events_stopping = false;
	dp->events_quiescing = false;
	dp->virtual_hpd = false;
	dp->physical_lanes = dp->source_lanes;
	dp->events_initialized = true;
	if (dp->variant->edp)
		return 0;
	error = dp_event_connector(dp, &connector);
	if (error == ENOENT || error == ENODEV)
		return 0;
	if (error)
		return error;
	dp->events = display_dp_events_subscribe(&connector, dp_event_notify, dp);
	if (!dp->events)
		return errno == ENODEV ? EPROBE_DEFER : (errno ? errno : EPROBE_DEFER);
	dp->virtual_hpd = true;
	dp->connected = qcom_dp_events_connected(dp);
	return 0;
}

int qcom_dp_events_start(qcom_dp *dp)
{
	int error;

	if (dp->variant->edp)
		return 0;
	dp->event_worker = task_create_kernel_ex("dp-link-events", dp_event_worker,
						dp, TASK_PRIORITY_DEFAULT, false);
	if (!dp->event_worker)
		return errno ? errno : ENOMEM;
	error = task_start(dp->event_worker);
	if (error) {
		task_free(dp->event_worker);
		dp->event_worker = NULL;
	}
	return error;
}

void qcom_dp_events_irq(qcom_dp *dp, unsigned int events)
{
	uintn_t flags;

	if (!dp->events_initialized || dp->virtual_hpd)
		return;
	flags = spinlock_lock_irqsave(&dp->event_lock);
	dp->event_physical |= events;
	spinlock_unlock_irqrestore(&dp->event_lock, flags);
	complete(&dp->event_ready);
}

int qcom_dp_events_stop(qcom_dp *dp)
{
	int error;

	if (!dp->events_initialized)
		return 0;
	__atomic_store_n(&dp->events_quiescing, true, __ATOMIC_RELEASE);
	qcom_dp_streams_quiesce(dp);
	if (dp->output_initialized) {
		error = display_output_quiesce_checked(&dp->output);
		if (!error)
			error = display_output_update_link(&dp->output,
							 dp_event_release_link, dp);
	} else if (dp->phy_initialized || dp->phy_powered) {
		error = dp_event_release_link(dp);
	} else {
		error = 0;
	}
	if (error) {
		__atomic_store_n(&dp->events_quiescing, false, __ATOMIC_RELEASE);
		return error;
	}
	__atomic_store_n(&dp->events_stopping, true, __ATOMIC_RELEASE);
	complete_all(&dp->event_ready);
	if (dp->event_worker) {
		do {
			error = task_join(dp->event_worker, NULL);
		} while (error == EINTR);
		if (error)
			return error;
		dp->event_worker = NULL;
	}
	if (dp->events) {
		display_dp_events_unsubscribe(dp->events);
		dp->events = NULL;
	}
	dp->virtual_hpd = false;
	dp->events_initialized = false;
	return 0;
}
