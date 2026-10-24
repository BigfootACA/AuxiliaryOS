/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm MSM dual-DSI graph resolution and lifetime coordination. */

#include "qcom-dsi-host.h"
#include <errno.h>
#include <kernel/core/of.h>

static spinlock dsi_bond_lock = spinlock_initiator;
static mutex dsi_link_mutex = mutex_initiator("qcom-dsi-link");

int dsi_link_lock(void)
{
	return mutex_lock_uninterruptible(&dsi_link_mutex);
}

void dsi_link_unlock(void)
{
	mutex_unlock(&dsi_link_mutex);
}

static int dsi_remote_panel_node(qcom_dsi *d, of_node *panel)
{
	of_node endpoint;
	if (unlikely(!d || !panel))
		return EINVAL;
	if (of_graph_get_endpoint_by_id(&d->dev->of, 1, 0, &endpoint) ||
	    of_graph_get_remote_port_parent(&endpoint, panel))
		return ENODEV;
	return 0;
}

display_panel *dsi_find_panel(qcom_dsi *d)
{
	of_node panel;
	if (d && d->downstream_panel_valid)
		return display_panel_find(&d->downstream_panel);
	if (dsi_remote_panel_node(d, &panel))
		return NULL;
	return display_panel_find(&panel);
}

int dsi_bond_peer_node(qcom_dsi *d, of_node *controller)
{
	of_node panel;
	of_node endpoint;
	unsigned port;
	if (unlikely(!d || !controller || !d->bonded))
		return EINVAL;
	if (d->downstream)
		return dsi_downstream_peer_node(d, controller);
	if (dsi_remote_panel_node(d, &panel))
		return EPROBE_DEFER;
	port = d->bond_master ? 1U : 0U;
	if (of_graph_get_endpoint_by_id(&panel, port, 0, &endpoint) ||
	    of_graph_get_remote_port_parent(&endpoint, controller))
		return ENODEV;
	return 0;
}

int dsi_resolve_bond(qcom_dsi *d, qcom_dsi **peer)
{
	display_mipi_dsi_host *host;
	qcom_dsi *candidate;
	of_node controller;
	int r = 0;

	if (unlikely(!d || !peer))
		return EINVAL;
	spinlock_lock(&dsi_bond_lock);
	*peer = d->bond_peer;
	if (*peer && (*peer)->host_registered) {
		spinlock_unlock(&dsi_bond_lock);
		return 0;
	}
	if (*peer) {
		if ((*peer)->bond_peer == d)
			(*peer)->bond_peer = NULL;
		d->bond_peer = NULL;
		*peer = NULL;
	}
	spinlock_unlock(&dsi_bond_lock);
	if (!d->bonded)
		return 0;
	if (dsi_bond_peer_node(d, &controller))
		return EPROBE_DEFER;
	host = display_mipi_dsi_host_find(&controller);
	if (!host || host == &d->host || host->ops != &qcom_dsi_host_ops || !host->private)
		return EPROBE_DEFER;
	candidate = host->private;
	if (!candidate->bonded || candidate->bond_master == d->bond_master ||
	    candidate->sync_dual != d->sync_dual || candidate->retiring)
		return EINVAL;
	spinlock_lock(&dsi_bond_lock);
	if ((d->bond_peer && d->bond_peer != candidate) ||
	    (candidate->bond_peer && candidate->bond_peer != d))
		r = EBUSY;
	else {
		d->bond_peer = candidate;
		candidate->bond_peer = d;
		*peer = candidate;
	}
	spinlock_unlock(&dsi_bond_lock);
	return r;
}

qcom_dsi *dsi_bond_peer_get(qcom_dsi *d)
{
	qcom_dsi *peer;
	spinlock_lock(&dsi_bond_lock);
	peer = d ? d->bond_peer : NULL;
	spinlock_unlock(&dsi_bond_lock);
	return peer;
}

void dsi_bond_disconnect(qcom_dsi *d)
{
	qcom_dsi *peer;

	if (!d)
		return;
	spinlock_lock(&dsi_bond_lock);
	peer = d->bond_peer;
	d->bond_peer = NULL;
	if (peer && peer->bond_peer == d)
		peer->bond_peer = NULL;
	spinlock_unlock(&dsi_bond_lock);
}

static int dsi_bond_remove_check_locked(qcom_dsi *d)
{
	qcom_dsi *peer = NULL;
	bool active;
	int r;
	if (!d || !d->bonded || d->bond_master)
		return 0;
	r = dsi_resolve_bond(d, &peer);
	if (r)
		return r == EPROBE_DEFER ? 0 : r;
	spinlock_lock(&dsi_bond_lock);
	active = peer && peer->bond_master &&
		 (peer->output_initialized || peer->panel_cleanup_pending || peer->powered ||
		  peer->phy_powered || peer->phy_initialized || peer->dma_dirty);
	spinlock_unlock(&dsi_bond_lock);
	return active ? EBUSY : 0;
}

int dsi_bond_remove_check(qcom_dsi *d)
{
	int r = dsi_link_lock();

	if (r)
		return r;
	r = dsi_bond_remove_check_locked(d);
	dsi_link_unlock();
	return r;
}
