/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qcom-dsi-phy.h"

static spinlock dsi_phy_change_lock = spinlock_initiator;

int dsi_phy_change_begin(qcom_dsi_phy *d, qcom_dsi_phy *peer)
{
	int r = 0;

	spinlock_lock(&dsi_phy_change_lock);
	if (d->changing || (peer && peer->changing))
		r = EBUSY;
	else {
		d->changing = true;
		if (peer)
			peer->changing = true;
	}
	spinlock_unlock(&dsi_phy_change_lock);
	return r;
}

void dsi_phy_change_end(qcom_dsi_phy *d, qcom_dsi_phy *peer)
{
	spinlock_lock(&dsi_phy_change_lock);
	d->changing = false;
	if (peer)
		peer->changing = false;
	spinlock_unlock(&dsi_phy_change_lock);
}

static int dsi_phy_enable_supplies(qcom_dsi_phy *d)
{
	while (d->supplies_enabled < d->supply_count) {
		int r = regulator_enable(d->supplies[d->supplies_enabled]);

		if (r)
			return r;
		d->supplies_enabled++;
	}
	return 0;
}

static int dsi_phy_power_off(qcom_dsi_phy *d)
{
	if (d->config.usecase == QCOM_DSI_PHY_SLAVE) {
		qcom_dsi_phy *peer = dsi_phy_pll_peer(d);

		if (peer && peer->pll_on)
			return EBUSY;
	}
	if (d->hardware_on) {
		dsi_phy_stop_pll(d);
		dsi_phy_disable_hardware(d);
		d->hardware_on = false;
		d->powered = false;
	}
	while (d->supplies_enabled) {
		int r = regulator_disable(d->supplies[d->supplies_enabled - 1]);

		if (r)
			return r;
		d->supplies_enabled--;
	}
	return 0;
}

static int qcom_dsi_phy_power_off_checked(phy *lane)
{
	qcom_dsi_phy *d = lane ? lane->private : NULL;
	qcom_dsi_phy *peer;
	int r;

	if (!d)
		return EINVAL;
	peer = dsi_phy_pll_peer(d);
	r = dsi_phy_change_begin(d, peer);
	if (r)
		return r;
	r = dsi_phy_power_off(d);
	dsi_phy_change_end(d, peer);
	return r;
}

static int qcom_dsi_phy_init(phy*lane){
	qcom_dsi_phy*d=lane?lane->private:NULL;
	int r;
	if(unlikely(!d))return EINVAL;
	if(d->initialized)return 0;
	if(d->iface_clk&&(r=clk_prepare_enable(d->iface_clk))!=0)return r;
	if(d->ref_clk&&(r=clk_prepare_enable(d->ref_clk))!=0){
		if(d->iface_clk)clk_disable_unprepare(d->iface_clk);
		return r;
	}
	d->initialized=true;
	return 0;
}

static int qcom_dsi_phy_exit_checked(phy *lane)
{
	qcom_dsi_phy *d = lane ? lane->private : NULL;
	qcom_dsi_phy *peer;
	int r;

	if (!d)
		return EINVAL;
	peer = dsi_phy_pll_peer(d);
	r = dsi_phy_change_begin(d, peer);
	if (r)
		return r;
	r = dsi_phy_power_off(d);
	if (r)
		goto out;
	if (d->initialized) {
		if (d->ref_clk)
			clk_disable_unprepare(d->ref_clk);
		if (d->iface_clk)
			clk_disable_unprepare(d->iface_clk);
		d->initialized = false;
	}
	d->config = (qcom_dsi_phy_config) { 0 };
	d->configured = false;
out:
	dsi_phy_change_end(d, peer);
	return r;
}

static void qcom_dsi_phy_exit(phy *lane)
{
	(void)qcom_dsi_phy_exit_checked(lane);
}

static int qcom_dsi_phy_set_mode(phy*lane,phy_mode mode,unsigned submode){
	qcom_dsi_phy*d=lane?lane->private:NULL;
	(void)submode;
	if(unlikely(!d||mode!=PHY_MODE_MIPI_DPHY))return ENOTSUP;
	return 0;
}

static int qcom_dsi_phy_configure(phy *lane, const void *options)
{
	qcom_dsi_phy *d = lane ? lane->private : NULL;
	qcom_dsi_phy *peer;
	const qcom_dsi_phy_config *cfg = options;
	qcom_dsi_phy_timing requested = {0};
	int r;
	if (unlikely(!d || !cfg || !cfg->bit_rate || !cfg->pixel_rate || !cfg->esc_rate ||
		     !cfg->lanes || cfg->lanes > (cfg->cphy ? 3U : 4U)))
		return EINVAL;
	if (cfg->cphy && !d->variant->supports_cphy)
		return ENOTSUP;
	peer = cfg->pll_peer && cfg->pll_peer->ops == &qcom_dsi_phy_ops ? cfg->pll_peer->private
									: NULL;
	r = dsi_phy_change_begin(d, peer);
	if (r)
		return r;
	if (d->powered) {
		r = EBUSY;
		goto out;
	}
	r = dsi_phy_validate_usecase(d, cfg);
	if (r)
		goto out;
	d->configured = false;
	d->config = *cfg;
	d->bit_rate = cfg->bit_rate;
	d->pixel_rate = cfg->pixel_rate;
	d->cphy = cfg->cphy;
	d->byte_rate = cfg->bit_rate / (d->cphy ? 7U : 8U);
	if (cfg->timing)
		requested = *cfg->timing;
	if (d->cphy)
		r = dsi_phy_calc_cphy_timing(d);
	else
		r = dsi_phy_calc_dphy_timing(d);
	if (r)
		goto out;
	/*
	 * As downstream, a C-PHY panel's timing bytes are TIMING_CTRL values
	 * as they are; the calculated set puts the D-PHY CLK_PRE and CLK_POST
	 * into T3_PREBEGIN and T3_POST, which the panel's two trailing bytes
	 * then clear.
	 */
	d->cphy_timing_valid = d->cphy && requested.dphy_timing_valid;
	if (d->cphy_timing_valid)
		memcpy(d->cphy_timing, requested.dphy_timing, sizeof(d->cphy_timing));
	if (!d->cphy && requested.dphy_timing_valid) {
		r = dsi_phy_apply_dphy_timing(d, &requested);
		if (r)
			goto out;
	}
	if (requested.clk_pre_valid)
		d->timing.shared.clk_pre = requested.clk_pre;
	if (requested.clk_post_valid)
		d->timing.shared.clk_post = requested.clk_post;
	if (requested.clk_pre_valid)
		d->timing.shared.clk_pre_inc_by_2 = false;
	if (cfg->timing) {
		cfg->timing->clk_pre = d->timing.shared.clk_pre;
		cfg->timing->clk_post = d->timing.shared.clk_post;
		cfg->timing->clk_pre_inc_by_2 = d->timing.shared.clk_pre_inc_by_2;
		cfg->timing->byte_intf_clk_div_2 = d->timing.shared.byte_intf_clk_div_2;
	}
	d->configured = true;
out:
	dsi_phy_change_end(d, peer);
	return r;
}

static int qcom_dsi_phy_power_on(phy *lane)
{
	qcom_dsi_phy *d = lane ? lane->private : NULL;
	qcom_dsi_phy *peer;
	int r, cleanup;

	if (!d || !d->initialized || !d->configured)
		return EINVAL;
	if (d->powered)
		return 0;
	peer = dsi_phy_pll_peer(d);
	r = dsi_phy_change_begin(d, peer);
	if (r)
		return r;
	r = dsi_phy_enable_supplies(d);
	if (r)
		goto fail;
	if (d->config.adopt) {
		/* The lanes keep streaming; a slave runs from its master's PLL. */
		if (!(phy_read(d, 0x24) & BIT(5)) ||
		    !(phy_read(d, d->variant->generation == QCOM_DSI_PHY_7NM ? 0x140 : 0xec) & BIT(0)) ||
		    (d->config.usecase == QCOM_DSI_PHY_SLAVE &&
		     (phy_read(d, 0x14) & (3U << 2)) != BIT(2))) {
			r = ENXIO;
			goto fail;
		}
		if (d->config.usecase != QCOM_DSI_PHY_SLAVE) {
			r = dsi_phy_adopt_pll(d);
			if (r)
				goto fail;
		}
		d->hardware_on = true;
		d->powered = true;
		dsi_phy_change_end(d, peer);
		return 0;
	}
	d->hardware_on = true;
	r = dsi_phy_program_hardware(d);
	if (r)
		goto fail;
	r = dsi_phy_program_usecase(d);
	if (r)
		goto fail;
	if (d->config.usecase != QCOM_DSI_PHY_SLAVE) {
		r = dsi_phy_program_pll(d);
		if (r)
			goto fail;
	}
	d->powered = true;
	dsi_phy_change_end(d, peer);
	return 0;
fail:
	cleanup = dsi_phy_power_off(d);
	if (cleanup)
		(void)phy_mark_cleanup_pending(lane, PHY_CLEANUP_POWER);
	dsi_phy_change_end(d, peer);
	return cleanup ? cleanup : r;
}

static void qcom_dsi_phy_power_off(phy *lane)
{
	(void)qcom_dsi_phy_power_off_checked(lane);
}

const phy_ops qcom_dsi_phy_ops={
	.init=qcom_dsi_phy_init,
	.exit=qcom_dsi_phy_exit,
	.power_on=qcom_dsi_phy_power_on,
	.power_off=qcom_dsi_phy_power_off,
	.set_mode=qcom_dsi_phy_set_mode,
	.configure=qcom_dsi_phy_configure,
	.power_off_checked = qcom_dsi_phy_power_off_checked,
	.exit_checked = qcom_dsi_phy_exit_checked,
};
