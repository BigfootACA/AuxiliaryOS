/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "qcom-dsi-phy"
#include "qcom-dsi-phy.h"

qcom_dsi_phy *dsi_phy_pll_peer(qcom_dsi_phy *d)
{
	phy *lane = d->config.pll_peer;

	return lane && lane->ops == &qcom_dsi_phy_ops ? lane->private : NULL;
}

int dsi_phy_validate_usecase(qcom_dsi_phy *d, const qcom_dsi_phy_config *config)
{
	qcom_dsi_phy *peer;

	if (config->usecase == QCOM_DSI_PHY_STANDALONE)
		return config->pll_peer ? EINVAL : 0;
	if (config->usecase != QCOM_DSI_PHY_MASTER && config->usecase != QCOM_DSI_PHY_SLAVE)
		return EINVAL;
	if (d->variant->generation != QCOM_DSI_PHY_7NM &&
	    d->variant->generation != QCOM_DSI_PHY_10NM)
		return ENOTSUP;
	if (!config->pll_peer || config->pll_peer->ops != &qcom_dsi_phy_ops)
		return EINVAL;
	peer = config->pll_peer->private;
	if (!peer || !peer->variant || peer == d || &peer->lane != config->pll_peer ||
	    peer->variant->generation != d->variant->generation || peer->powered ||
	    peer->id == d->id || (config->usecase == QCOM_DSI_PHY_MASTER && d->id != 0) ||
	    (config->usecase == QCOM_DSI_PHY_SLAVE && d->id != 1))
		return EINVAL;
	if ((d->variant->quirks & DSI_PHY_QUIRK_V7_2) && d->base_length < 0x1b4)
		return ERANGE;
	return 0;
}

int dsi_phy_program_usecase(qcom_dsi_phy *d)
{
	uint32_t value;

	if (d->variant->generation != QCOM_DSI_PHY_7NM &&
	    d->variant->generation != QCOM_DSI_PHY_10NM)
		return d->config.usecase == QCOM_DSI_PHY_STANDALONE ? 0 : ENOTSUP;
	value = phy_read(d, 0x14) & ~(3U << 2);
	if (d->config.usecase == QCOM_DSI_PHY_SLAVE)
		value |= BIT(2);
	if (d->config.usecase == QCOM_DSI_PHY_MASTER && (d->variant->quirks & DSI_PHY_QUIRK_V7_2))
		phy_write(d, 0x1b0, 0x07);
	phy_write(d, 0x14, value);
	return 0;
}

static void dsi_phy_global_clock(qcom_dsi_phy *d, bool enable)
{
	uint32_t value = phy_read(d, 0x14);
	bool v7 = d->variant->generation == QCOM_DSI_PHY_7NM;

	if (enable) {
		if (v7) {
			phy_write(d, 0x128, 1);
			mem_barrier();
			phy_write(d, 0x128, 0);
			phy_write(d, 0x30, 0x04);
		}
		value |= BIT(5) | (v7 ? BIT(4) : 0);
	} else {
		value &= ~BIT(5);
	}
	phy_write(d, 0x14, value);
	phy_write(d, 0x1c, enable ? 1 : 0);
}

int dsi_phy_pixel_dividers(qcom_dsi_phy *d, uint64_t wanted, unsigned int *divider,
			   unsigned int *mux, uint64_t *rate)
{
	uint64_t best_error = UINT64_MAX, input;
	unsigned int bit_div;

	if (!d || !d->variant || !wanted || !d->bit_rate || !divider || !mux || !rate)
		return EINVAL;
	if (d->bit_rate > UINT64_MAX / 30)
		return EOVERFLOW;
	for (bit_div = 1; bit_div <= 15; bit_div++)
		if (d->bit_rate * bit_div >= d->variant->min_pll_rate)
			break;
	if (bit_div > 15 || d->bit_rate * bit_div > d->variant->max_pll_rate)
		return ERANGE;
	for (unsigned int select = 0; select < (d->cphy &&
	     d->variant->generation != QCOM_DSI_PHY_7NM ? 1U : 2U); select++) {
		input = d->cphy && !select ? d->bit_rate * bit_div * 2 / 7 : d->bit_rate;
		for (unsigned int div = 1; div <= 15; div++) {
			uint64_t actual = input / (div * (!d->cphy && select ? 2U : 1U));
			uint64_t error = actual > wanted ? actual - wanted : wanted - actual;

			if (error < best_error) {
				best_error = error;
				*divider = div;
				*mux = d->cphy ? (select ? 0 : 3) : select;
				*rate = actual;
			}
		}
	}
	return 0;
}

static int dsi_phy_select_dividers(qcom_dsi_phy *d, unsigned int *bit_div,
				   unsigned int *pixel_div, unsigned int *pixel_mux)
{
	uint64_t vco, pixel_rate;
	unsigned int divider;
	int r;

	if (!d->bit_rate || !d->pixel_rate)
		return EINVAL;
	for (divider = 1; divider <= 15; divider++) {
		if (d->bit_rate > UINT64_MAX / divider)
			break;
		vco = d->bit_rate * divider;
		if (vco >= d->variant->min_pll_rate && vco <= d->variant->max_pll_rate)
			break;
	}
	if (divider > 15)
		return ERANGE;
	d->vco_rate = d->bit_rate * divider;
	*bit_div = divider;
	r = dsi_phy_pixel_dividers(d, d->pixel_rate, pixel_div, pixel_mux, &pixel_rate);
	if (!r)
		d->pixel_rate = pixel_rate;
	return r;
}

static void dsi_phy_program_pll_10nm_downstream_init(qcom_dsi_phy *d)
{
	pll_write(d, 0xa8, 0x10);
	pll_write(d, 0x08, 0x3f);
	pll_write(d, 0x0c, 0);
	pll_write(d, 0x14, 0);
	pll_write(d, 0x18, 0x80);
	pll_write(d, 0x28, 0);
	pll_write(d, 0x34, 0);
	pll_write(d, 0x38, 0x02);
	pll_write(d, 0x3c, 0x82);
	pll_write(d, 0x40, 0);
	pll_write(d, 0x44, 0xff);
	pll_write(d, 0x48, 0);
	pll_write(d, 0x4c, 0);
	pll_write(d, 0x50, 0x25);
	pll_write(d, 0x58, 0x4f);
	pll_write(d, 0x5c, 0x0a);
	pll_write(d, 0x60, 0);
	pll_write(d, 0x84, 0x42);
	pll_write(d, 0x88, 0);
	pll_write(d, 0x8c, 0);
	pll_write(d, 0x90, 0x30);
	pll_write(d, 0x98, 0x04);
	pll_write(d, 0x9c, 0);
	pll_write(d, 0xa0, 0);
	pll_write(d, 0xac, 0x01);
	pll_write(d, 0xb0, 0x08);
	pll_write(d, 0xc8, 0);
	pll_write(d, 0xec, 0x03);
	pll_write(d, 0x108, 0);
	pll_write(d, 0x13c, 0);
	pll_write(d, 0x16c, 0x03);
	pll_write(d, 0x17c, 0);
	pll_write(d, 0x188, 0x19);
	pll_write(d, 0x190, 0);
	pll_write(d, 0x194, 0x40);
	pll_write(d, 0x198, 0x20);
	pll_write(d, 0x19c, 0);
}

static void dsi_phy_enable_pll_10nm_bias(qcom_dsi_phy *d)
{
	phy_write(d, 0x24, phy_read(d, 0x24) | BIT(5));
	pll_write(d, 0x24, 0xc0);
	usleep(1);
}

static void dsi_phy_disable_pll_10nm_bias(qcom_dsi_phy *d)
{
	pll_write(d, 0x24, 0);
	phy_write(d, 0x24, phy_read(d, 0x24) & ~BIT(5));
	usleep(1);
}

/* Same bands and comparisons as Linux dsi_pll_calc_dec_frac() for each 7nm PHY revision. */
static uint32_t dsi_phy_7nm_clock_inverters(const qcom_dsi_phy *d)
{
	static const struct {
		uint64_t below;
		uint8_t value;
	} v7_2[] = {
		{ 163000000ULL, 0xa0 }, { 175000000ULL, 0x20 }, { 325000000ULL, 0xa0 },
		{ 350000000ULL, 0x20 }, { 650000000ULL, 0xa0 }, { 700000000ULL, 0x20 },
		{ 1300000000ULL, 0xa0 }, { 2500000000ULL, 0x20 }, { 4000000000ULL, 0x00 },
	};
	uint32_t quirks = d->variant->quirks;
	uint64_t rate = d->vco_rate;

	if (quirks & DSI_PHY_QUIRK_V4_0)
		return 0x28;
	if (quirks & DSI_PHY_QUIRK_V7_2) {
		for (unsigned int i = 0; i < ARRAY_SIZE(v7_2); i++)
			if (rate < v7_2[i].below)
				return v7_2[i].value;
		return 0x40;
	}
	if (quirks & DSI_PHY_QUIRK_V5_2)
		return rate <= 1300000000ULL ? 0xa0 : rate <= 2500000000ULL ? 0x20 :
		       rate <= 4000000000ULL ? 0x00 : 0x40;
	if (quirks & DSI_PHY_QUIRK_V4_1)
		return rate <= 1000000000ULL ? 0xa0 : rate <= 2500000000ULL ? 0x20 :
		       rate <= 3020000000ULL ? 0x00 : 0x40;
	return rate <= 1000000000ULL ? 0xa0 : rate <= 2500000000ULL ? 0x20 :
	       rate <= 3500000000ULL ? 0x00 : 0x40;
}

/* Same per-revision selection as Linux dsi_pll_config_hzindep_reg(). */
static uint32_t dsi_phy_7nm_vco_config(const qcom_dsi_phy *d)
{
	uint32_t quirks = d->variant->quirks;
	uint64_t rate = d->vco_rate;
	uint32_t value = 0;

	if (quirks & DSI_PHY_QUIRK_V4_1) {
		if (rate < 1520000000ULL)
			value = 0x08;
		else if (rate < 2990000000ULL)
			value = 0x01;
	}
	if (quirks & (DSI_PHY_QUIRK_V4_2 | DSI_PHY_QUIRK_V4_3)) {
		if (rate < 1520000000ULL)
			value = 0x08;
		else if (rate >= 2990000000ULL)
			value = 0x01;
	}
	if (quirks & (DSI_PHY_QUIRK_V5_2 | DSI_PHY_QUIRK_V7_2))
		value = rate < 1557000000ULL ? 0x08 : 0x01;
	return value;
}

static int dsi_phy_program_pll_modern(qcom_dsi_phy *d)
{
	qcom_dsi_phy *peer = d->config.usecase == QCOM_DSI_PHY_MASTER ? dsi_phy_pll_peer(d) : NULL;
	uint64_t scaled, divider = DSI_PHY_REF_RATE * 2U;
	uint32_t dec, frac, inverters;
	unsigned int bit_div, pixel_div, pixel_mux;
	bool v7 = d->variant->generation == QCOM_DSI_PHY_7NM;
	int r;
	if (d->config.usecase == QCOM_DSI_PHY_MASTER &&
	    (!peer || !peer->powered || !peer->configured ||
	     peer->config.usecase != QCOM_DSI_PHY_SLAVE || peer->config.pll_peer != &d->lane ||
	     peer->bit_rate != d->bit_rate || peer->config.pixel_rate != d->config.pixel_rate ||
	     peer->cphy != d->cphy))
		return EINVAL;
	CHKRET(dsi_phy_select_dividers(d, &bit_div, &pixel_div, &pixel_mux));
	scaled = d->vco_rate * BIT(18) / divider;
	dec = (uint32_t)(scaled >> 18);
	frac = (uint32_t)(scaled & BITMASK(18));
	if (v7) {
		inverters = dsi_phy_7nm_clock_inverters(d);
		pll_write(d, 0xbc, 0x12);
		pll_write(d, 0xe0, dec);
		pll_write(d, 0xe4, frac & 0xff);
		pll_write(d, 0xe8, (frac >> 8) & 0xff);
		pll_write(d, 0xec, (frac >> 16) & 3);
		pll_write(d, 0x158, 0x40);
		pll_write(d, 0x194, 0x06);
		pll_write(d, 0x250, d->cphy ? 0 : 0x10);
		pll_write(d, 0x248, inverters);
		pll_write(d, 0x258,
			  !(d->variant->quirks & DSI_PHY_QUIRK_V4_0) && d->vco_rate >= 3100000000ULL ? 3 : 1);
		pll_write(d, 0x240, dsi_phy_7nm_vco_config(d));
		pll_write(d, 0x04, 0x03);
		pll_write(d, 0x10, 0);
		pll_write(d, 0x20, 0);
		pll_write(d, 0x24, 0x4e);
		pll_write(d, 0x44, 0x40);
		pll_write(d, 0x68, 0xba);
		pll_write(d, 0x78, 0x0c);
		pll_write(d, 0xa8, 0);
		pll_write(d, 0xb8, 0);
		pll_write(d, 0xc8, 0x08);
		pll_write(d, 0x160, 0x0a);
		pll_write(d, 0x168, 0xc0);
		pll_write(d, 0x170, 0x82);
		pll_write(d, 0x178, 0x4c);
		pll_write(d, 0x190, 0x80);
		pll_write(d, 0x90, 0x2f);
		pll_write(d, 0x94, (d->variant->quirks & DSI_PHY_QUIRK_V4_0) ? 0x22 : 0x3f);
		if (!(d->variant->quirks & DSI_PHY_QUIRK_V4_0)) {
			pll_write(d, 0x260, 0x22);
			/* As Linux dsi_pll_config_hzindep_reg(), the slave PLL gets it too. */
			if (peer)
				pll_write(peer, 0x260, 0x22);
		}
		pll_write(d, 0x154, 0);
	} else {
		if (d->variant->downstream_pll_provider)
			dsi_phy_program_pll_10nm_downstream_init(d);
		inverters = d->vco_rate < 1100000000ULL ? 8 : 0;
		pll_write(d, 0xa8, 0x12);
		pll_write(d, 0xcc, dec);
		pll_write(d, 0xd0, frac & 0xff);
		pll_write(d, 0xd4, (frac >> 8) & 0xff);
		pll_write(d, 0xd8, (frac >> 16) & 3);
		pll_write(d, 0x144, 0x40);
		pll_write(d, 0x184, 0x06);
		pll_write(d, 0x2c, 0x10);
		pll_write(d, 0x18c, inverters);
		pll_write(d, 0x00, 0x80);
		pll_write(d, 0x04, 0x03);
		pll_write(d, 0x10, 0);
		pll_write(d, 0x1c, 0);
		pll_write(d, 0x20, 0x4e);
		pll_write(d, 0x30, 0x40);
		pll_write(d, 0x54, 0xba);
		pll_write(d, 0x64, 0x0c);
		pll_write(d, 0x94, 0);
		pll_write(d, 0xa4, 0);
		pll_write(d, 0xb4, 0x08);
		pll_write(d, 0x14c,
			  d->vco_rate <= 1900000000ULL	 ? 8
			  : d->vco_rate <= 3000000000ULL ? 10
							 : 12);
		pll_write(d, 0x154, 0xc0);
		pll_write(d, 0x15c, 0xfa);
		pll_write(d, 0x164, 0x4c);
		pll_write(d, 0x180, 0x80);
		pll_write(d, 0x7c, 0x29);
		pll_write(d, 0x80, 0x3f);
		pll_write(d, 0x140, 0);
	}
	phy_write(d, 0x10, (uint32_t)bit_div | ((uint32_t)pixel_div << 4));
	phy_write(d, 0x14, (phy_read(d, 0x14) & ~3U) | pixel_mux);
	if (peer) {
		peer->pixel_rate = d->pixel_rate;
		phy_write(peer, 0x10, (uint32_t)bit_div | ((uint32_t)pixel_div << 4));
		phy_write(peer, 0x14, (phy_read(peer, 0x14) & ~3U) | pixel_mux);
		if (v7) {
			phy_write(peer, 0x24, phy_read(peer, 0x24) | BIT(5));
			pll_write(peer, 0x28, 0xc0);
		} else {
			dsi_phy_enable_pll_10nm_bias(peer);
		}
	}
	if (v7)
		pll_write(d, 0x28, 0xc0);
	if (!v7)
		dsi_phy_enable_pll_10nm_bias(d);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	phy_write(d, v7 ? 0x3c : 0x38, 1);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	r = dsi_phy_wait(d->pll_base, v7 ? 0x1b0 : 0x1a0, BIT(0), true, DSI_PHY_PLL_TIMEOUT_US);
	if (r) {
		phy_write(d, v7 ? 0x3c : 0x38, 0);
		if (!v7)
			dsi_phy_disable_pll_10nm_bias(d);
		if (peer) {
			dsi_phy_global_clock(peer, false);
			if (v7)
				pll_write(peer, 0x28, 0);
			else
				dsi_phy_disable_pll_10nm_bias(peer);
		}
		dev_err(d->dev, "%s PLL failed to lock at %llu Hz, status %#x", d->variant->name,
			(unsigned long long)d->vco_rate, pll_read(d, v7 ? 0x1b0 : 0x1a0));
		return r;
	}
	dsi_phy_global_clock(d, true);
	if (peer)
		dsi_phy_global_clock(peer, true);
	/* As Linux dsi_pll_7nm_vco_prepare(), release the clock return buffer on both PHYs. */
	if (v7) {
		phy_write(d, 0x1c, 1);
		if (peer)
			phy_write(peer, 0x1c, 1);
	}
	d->pll_on = true;
	return 0;
}

void dsi_phy_stop_pll(qcom_dsi_phy *d)
{
	if (!d->pll_on)
		return;
	if (d->config.usecase == QCOM_DSI_PHY_MASTER) {
		qcom_dsi_phy *peer = dsi_phy_pll_peer(d);

		if (peer) {
			dsi_phy_global_clock(peer, false);
			if (d->variant->generation == QCOM_DSI_PHY_7NM)
				pll_write(peer, 0x28, 0);
			else
				dsi_phy_disable_pll_10nm_bias(peer);
		}
	}
	switch (d->variant->generation) {
	case QCOM_DSI_PHY_7NM:
		phy_write(d, 0x14, phy_read(d, 0x14) & ~BIT(5));
		phy_write(d, 0x3c, 0);
		pll_write(d, 0x28, 0);
		break;
	case QCOM_DSI_PHY_10NM:
		phy_write(d, 0x14, phy_read(d, 0x14) & ~BIT(5));
		phy_write(d, 0x38, 0);
		phy_write(d, 0x1c, 0);
		dsi_phy_disable_pll_10nm_bias(d);
		break;
	case QCOM_DSI_PHY_14NM:
		phy_write(d, 0x48, 0);
		break;
	case QCOM_DSI_PHY_28NM:
		pll_write(d, 0x20, 0);
		break;
	case QCOM_DSI_PHY_28NM_8960:
		pll_write(d, 0x00, 0);
		break;
	case QCOM_DSI_PHY_20NM:
		break;
	}
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	d->pll_on = false;
}

static int dsi_phy_program_pll_14nm(qcom_dsi_phy*d){
	uint64_t scaled;
	uint32_t dec,frac,lock_cmp,vco_count;
	unsigned bit_div,pixel_div,pixel_mux;
	int r;
	CHKRET(dsi_phy_select_dividers(d,&bit_div,&pixel_div,&pixel_mux));
	scaled=d->vco_rate*BIT(20)/DSI_PHY_REF_RATE;
	dec=(uint32_t)(scaled>>20);
	frac=(uint32_t)(scaled&BITMASK(20));
	lock_cmp=(uint32_t)MIN(div_round_up_u64(d->vco_rate,1000000U),(uint64_t)BITMASK(18));
	vco_count=(uint32_t)MIN(div_round_up_u64(d->vco_rate,10000000U),(uint64_t)UINT16_MAX);
	pll_write(d,0x00,0x04);
	pll_write(d,0x04,0x04);
	pll_write(d,0x10,0x07);
	pll_write(d,0x1c,0x0f);
	pll_write(d,0x28,0x00);
	pll_write(d,0x2c,0x20);
	pll_write(d,0x30,0x00);
	pll_write(d,0x34,0x00);
	pll_write(d,0x38,0x00);
	pll_write(d,0x3c,0x00);
	pll_write(d,0x48,vco_count&0xff);
	pll_write(d,0x4c,vco_count>>8);
	pll_write(d,0x74,vco_count&0xff);
	pll_write(d,0x78,vco_count>>8);
	pll_write(d,0x7c,lock_cmp&0xff);
	pll_write(d,0x80,(lock_cmp>>8)&0xff);
	pll_write(d,0x84,(lock_cmp>>16)&3);
	pll_write(d,0x88,0x03);
	pll_write(d,0x90,dec);
	pll_write(d,0x94,0);
	pll_write(d,0xb4,frac&0xff);
	pll_write(d,0xb8,(frac>>8)&0xff);
	pll_write(d,0xbc,(frac>>16)&0x0f);
	pll_write(d,0xc0,0x01);
	pll_write(d,0xf0,0x02);
	phy_write(d,0x10,((uint32_t)bit_div<<4)|pixel_div);
	phy_write(d,0x14,(phy_read(d,0x14)&~1U)|pixel_mux);
	pll_write(d,0x100,0x10);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	phy_write(d,0x48,1);
	r=dsi_phy_wait(d->pll_base,0xcc,BIT(5)|BIT(0),true,DSI_PHY_PLL_TIMEOUT_US);
	if(r){
		phy_write(d,0x48,0);
		dev_err(d->dev,"%s PLL failed to lock at %llu Hz",d->variant->name,(unsigned long long)d->vco_rate);
		return r;
	}
	d->pll_on=true;
	return 0;
}

static void dsi_phy_program_28nm_rate(qcom_dsi_phy*d){
	uint64_t integer=d->vco_rate/DSI_PHY_REF_RATE;
	uint64_t remainder=d->vco_rate%DSI_PHY_REF_RATE;
	uint32_t seed=(uint32_t)(remainder*BIT(16)/DSI_PHY_REF_RATE);
	pll_write(d,0x00,0x01);
	pll_write(d,0x04,0x00);
	pll_write(d,0x08,0x02);
	pll_write(d,0x0c,0x31);
	pll_write(d,0x10,0x00);
	pll_write(d,0x14,0x00);
	pll_write(d,0x18,0x00);
	pll_write(d,0x1c,0x00);
	pll_write(d,0x2c,d->vco_rate>1000000000ULL?0x3f:0x0f);
	pll_write(d,0x30,0x00);
	pll_write(d,0x34,0x00);
	if(remainder){
		pll_write(d,0x38,0x00);
		pll_write(d,0x3c,(uint32_t)(integer-1U));
		pll_write(d,0x40,seed&0xff);
		pll_write(d,0x44,seed>>8);
	}else{
		pll_write(d,0x38,0x20);
		pll_write(d,0x3c,(uint32_t)(integer-1U));
		pll_write(d,0x40,0);
		pll_write(d,0x44,0);
	}
	pll_write(d,0x48,0);
	pll_write(d,0x4c,0);
	pll_write(d,0x50,0);
	pll_write(d,0x54,0);
	pll_write(d,0x58,0);
	pll_write(d,0x5c,0x04);
	pll_write(d,0x60,0xff);
	pll_write(d,0x64,0x00);
	pll_write(d,0x68,0);
	pll_write(d,0x6c,0x12);
	pll_write(d,0x70,0x30);
	pll_write(d,0x74,0x00);
	pll_write(d,0x78,0x00);
	pll_write(d,0x7c,0x60);
	pll_write(d,0x80,0x00);
	pll_write(d,0x84,0x00);
}

static int dsi_phy_program_pll_28nm(qcom_dsi_phy*d){
	unsigned bit_div,pixel_div,pixel_mux;
	uint32_t value;
	int r=ETIMEDOUT;
	CHKRET(dsi_phy_select_dividers(d,&bit_div,&pixel_div,&pixel_mux));
	dsi_phy_program_28nm_rate(d);
	pll_write(d,0x04,bit_div-1U);
	pll_write(d,0x24,pixel_div-1U);
	pll_write(d,0x28,pixel_mux);
	for(unsigned retry=0;retry<3;retry++){
		pll_write(d,0x20,0);
		usleep(1);
		pll_write(d,0x20,BIT(0));
		usleep(200);
		pll_write(d,0x20,BIT(0)|BIT(1));
		usleep(500);
		pll_write(d,0x20,BIT(0)|BIT(1)|BIT(2)|BIT(3));
		usleep(600);
		pll_write(d,0x64,0x0c);
		usleep(100);
		pll_write(d,0x64,0x0d);
		__atomic_thread_fence(__ATOMIC_SEQ_CST);
		if(!(r=dsi_phy_wait(d->pll_base,0xc0,BIT(0),true,500)))break;
	}
	if(r){
		pll_write(d,0x20,0);
		dev_err(d->dev,"%s PLL failed to lock at %llu Hz",d->variant->name,(unsigned long long)d->vco_rate);
		return r;
	}
	value=phy_read(d,0x1d4);
	phy_write(d,0x1d4,value|BIT(0));
	d->pll_on=true;
	return 0;
}

static int dsi_phy_program_pll_28nm_8960(qcom_dsi_phy*d){
	uint64_t fb;
	unsigned bit_div,pixel_div,pixel_mux;
	int r;
	CHKRET(dsi_phy_select_dividers(d,&bit_div,&pixel_div,&pixel_mux));
	fb=div_round_up_u64(d->vco_rate,DSI_PHY_REF_RATE*2U);
	if(!fb||fb>2048)return ERANGE;
	pll_write(d,0x00,0);
	pll_write(d,0x04,(uint32_t)(fb-1U)&0xff);
	pll_write(d,0x08,(uint32_t)(fb-1U)>>8);
	pll_write(d,0x0c,0);
	pll_write(d,0x10,0x05);
	pll_write(d,0x14,0x0f);
	pll_write(d,0x18,0x01);
	pll_write(d,0x1c,0x00);
	pll_write(d,0x20,bit_div-1U);
	pll_write(d,0x24,pixel_div*8U-1U);
	pll_write(d,0x28,pixel_mux);
	pll_write(d,0x2c,0);
	pll_write(d,0x30,0);
	pll_write(d,0x34,0);
	pll_write(d,0x38,0);
	pll_write(d,0x3c,0);
	pll_write(d,0x40,0);
	pll_write(d,0x44,0);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	pll_write(d,0x00,1);
	r=dsi_phy_wait(d->pll_base,0x80,BIT(0),true,DSI_PHY_PLL_TIMEOUT_US);
	if(r){
		pll_write(d,0x00,0);
		dev_err(d->dev,"%s PLL failed to lock at %llu Hz",d->variant->name,(unsigned long long)d->vco_rate);
		return r;
	}
	d->pll_on=true;
	return 0;
}

static bool dsi_phy_rate_matches(uint64_t actual, uint64_t wanted, int64_t *ppm)
{
	int64_t delta;

	if (!wanted || actual > INT64_MAX / 1000000 || wanted > INT64_MAX / 1000000)
		return false;
	delta = (int64_t)actual - (int64_t)wanted;
	*ppm = delta * 1000000 / (int64_t)wanted;
	return (uint64_t)(delta < 0 ? -delta : delta) <= wanted / 200;
}

static bool dsi_phy_firmware_value(qcom_dsi_phy *d, const char *field,
				   uint32_t actual, uint32_t mask, uint32_t expected)
{
	if ((actual & mask) == expected)
		return true;
	if (d->dev)
		dev_dbg(d->dev, "firmware %s: actual %#x expected %#x mask %#x", field,
			 actual & mask, expected, mask);
	return false;
}

static bool dsi_phy_pixel_matches(qcom_dsi_phy *d, uint64_t parent, uint64_t wanted,
				 uint64_t *host, int64_t *ppm)
{
	/* Linux clk_pixel_ops supplies these RCG ratios after the PHY divider. */
	static const unsigned int ratios[][2] = {
		{1, 1}, {3, 8}, {2, 9}, {4, 9}, {2, 3}, {16, 35}, {4, 15},
	};
	unsigned int count = d->variant->generation == QCOM_DSI_PHY_7NM ? ARRAY_SIZE(ratios) : 1;

	*host = parent;
	if (dsi_phy_rate_matches(parent, wanted, ppm))
		return true;
	for (unsigned int i = 1; i < count; i++) {
		uint64_t rate = parent * ratios[i][0] / ratios[i][1];
		int64_t error = 0;

		if (dsi_phy_rate_matches(rate, wanted, &error)) {
			*host = rate;
			*ppm = error;
			return true;
		}
	}
	return false;
}

/* Read the running clocks; firmware rounding may differ by up to 0.5%. */
int dsi_phy_adopt_pll(qcom_dsi_phy *d)
{
	qcom_dsi_phy *peer = d->config.usecase == QCOM_DSI_PHY_MASTER ? dsi_phy_pll_peer(d) : NULL;
	bool v7 = d->variant->generation == QCOM_DSI_PHY_7NM;
	unsigned int bit_div, pixel_div, pixel_mux, running_out_div, running_bit_div;
	unsigned int running_pixel_div, running_mux, total_div;
	uint32_t dec, frac, running_dec, running_frac, running_dividers, lock;
	uint64_t input, scaled, vco, bit, byte, pixel, host_pixel, wanted_pixel = d->pixel_rate;
	int64_t vco_ppm = 0, byte_ppm = 0, pixel_ppm = 0;
	bool rates_valid;

	if (d->variant->generation != QCOM_DSI_PHY_7NM && d->variant->generation != QCOM_DSI_PHY_10NM)
		return ENOTSUP;
	CHKRET(dsi_phy_select_dividers(d, &bit_div, &pixel_div, &pixel_mux));
	scaled = d->vco_rate * BIT(18) / (DSI_PHY_REF_RATE * 2U);
	dec = (uint32_t)(scaled >> 18);
	frac = (uint32_t)(scaled & BITMASK(18));
	running_dec = pll_read(d, v7 ? 0xe0 : 0xcc);
	running_frac = (pll_read(d, v7 ? 0xe4 : 0xd0) & 0xffU) |
		((pll_read(d, v7 ? 0xe8 : 0xd4) & 0xffU) << 8) |
		((pll_read(d, v7 ? 0xec : 0xd8) & 3U) << 16);
	running_out_div = 1U << (pll_read(d, v7 ? 0x154 : 0x140) & 3U);
	running_dividers = phy_read(d, 0x10);
	running_bit_div = running_dividers & 0xfU;
	total_div = running_bit_div ? running_out_div * running_bit_div : 0U;
	running_pixel_div = (running_dividers >> 4) & 0xfU;
	running_mux = phy_read(d, 0x14) & 3U;
	lock = pll_read(d, v7 ? 0x1b0 : 0x1a0);
	/* Keep the established 7nm video acceptance and clock publication. */
	if (v7 && d->config.video_mode) {
		if (!dsi_phy_firmware_value(d, "video PLL lock", lock, BIT(0), BIT(0)) ||
		    !dsi_phy_firmware_value(d, "video PLL multiplier", running_dec, UINT32_MAX, dec) ||
		    !dsi_phy_firmware_value(d, "video bit divider", total_div, UINT32_MAX, bit_div))
			return ENXIO;
		if (!running_pixel_div || (d->cphy ? (running_mux != 0U && running_mux != 3U) : running_mux > 1U)) {
			dev_dbg(d->dev, "firmware video pixel divider actual %u expected 1..15, mux actual %u expected %s",
				 running_pixel_div, running_mux, d->cphy ? "0 or 3" : "0 or 1");
			return ENXIO;
		}
		input = running_mux == 3U ? (d->vco_rate / running_out_div) * 2 / 7 : d->bit_rate;
		d->pixel_rate = input / (running_pixel_div * (running_mux == 1 ? 2U : 1U));
		if (peer)
			peer->pixel_rate = d->pixel_rate;
		d->pll_on = true;
		return 0;
	}
	dev_dbg(d->dev, "firmware PLL: power %#x enable %#x ready %#x lock %#x mux %u",
		 phy_read(d, 0x24), phy_read(d, v7 ? 0x3c : 0x38),
		 phy_read(d, v7 ? 0x140 : 0xec), lock, running_mux);
	dev_dbg(d->dev, "firmware PLL: multiplier %#x/%#x fractional %#x/%#x outdiv %u dividers %#x bit divider %u",
		 running_dec, dec, running_frac, frac, running_out_div, running_dividers, bit_div);
	/* Both PHY modes can use the bit clock; C-PHY also has VCO / outdiv * 2/7. */
	if (!dsi_phy_firmware_value(d, "PLL enable", phy_read(d, v7 ? 0x3c : 0x38), BIT(0), BIT(0)) ||
	    !dsi_phy_firmware_value(d, "PHY power", phy_read(d, 0x24), BIT(5), BIT(5)) ||
	    !dsi_phy_firmware_value(d, "PHY ready", phy_read(d, v7 ? 0x140 : 0xec), BIT(0), BIT(0)) ||
	    !dsi_phy_firmware_value(d, "PLL lock", lock, BIT(0), BIT(0)) ||
	    !dsi_phy_firmware_value(d, "PLL multiplier", running_dec, UINT32_MAX, dec) ||
	    !dsi_phy_firmware_value(d, "bit divider", total_div, UINT32_MAX, bit_div))
		return ENXIO;
	if (!running_pixel_div || (d->cphy ? (running_mux != 0U && running_mux != 3U) : running_mux > 1U)) {
		dev_dbg(d->dev, "firmware pixel divider actual %u expected 1..15, mux actual %u expected %s",
			 running_pixel_div, running_mux, d->cphy ? "0 or 3" : "0 or 1");
		return ENXIO;
	}
	vco = (((uint64_t)running_dec << 18) | running_frac) * (DSI_PHY_REF_RATE * 2U) / BIT(18);
	bit = vco / total_div;
	byte = bit / (d->cphy ? 7U : 8U);
	input = running_mux == 3U ? (vco / running_out_div) * 2 / 7 : bit;
	pixel = input / (running_pixel_div * (running_mux == 1 ? 2U : 1U));
	rates_valid = dsi_phy_rate_matches(vco, d->vco_rate, &vco_ppm);
	rates_valid &= dsi_phy_rate_matches(byte, d->bit_rate / (d->cphy ? 7U : 8U), &byte_ppm);
	rates_valid &= dsi_phy_pixel_matches(d, pixel, wanted_pixel, &host_pixel, &pixel_ppm);
	dev_dbg(d->dev, "firmware rates: VCO %llu (%lld ppm), byte %llu (%lld ppm), pixel parent %llu host %llu (%lld ppm)",
		 (unsigned long long)vco, (long long)vco_ppm, (unsigned long long)byte,
		 (long long)byte_ppm, (unsigned long long)pixel, (unsigned long long)host_pixel,
		 (long long)pixel_ppm);
	if (!rates_valid || vco < d->variant->min_pll_rate || vco > d->variant->max_pll_rate) {
		dev_dbg(d->dev, "firmware rate rejection: VCO actual %llu expected %llu, byte actual %llu expected %llu, host pixel actual %llu expected %llu (0.5%%)",
			 (unsigned long long)vco, (unsigned long long)d->vco_rate,
			 (unsigned long long)byte, (unsigned long long)(d->bit_rate / (d->cphy ? 7U : 8U)),
			 (unsigned long long)host_pixel, (unsigned long long)wanted_pixel);
		return ENXIO;
	}
	d->vco_rate = vco;
	d->bit_rate = bit;
	d->byte_rate = byte;
	d->pixel_rate = pixel;
	if (peer) {
		peer->bit_rate = bit;
		peer->byte_rate = byte;
		peer->pixel_rate = pixel;
	}
	d->pll_on = true;
	return 0;
}

int dsi_phy_check_adoption(qcom_dsi_phy *d, const qcom_dsi_phy_config *config)
{
	qcom_dsi_phy probe;
	unsigned int divider;
	bool v7;
	int r;

	if (!d || !d->variant || !config || !d->base || !d->pll_base ||
	    !config->bit_rate || !config->pixel_rate || !config->lanes ||
	    config->lanes > (config->cphy ? 3U : 4U))
		return EINVAL;
	if (config->cphy && !d->variant->supports_cphy)
		return ENOTSUP;
	v7 = d->variant->generation == QCOM_DSI_PHY_7NM;
	if ((d->variant->generation != QCOM_DSI_PHY_7NM &&
	     d->variant->generation != QCOM_DSI_PHY_10NM) ||
	    d->base_length < (v7 ? 0x144U : 0xf0U) ||
	    d->pll_length < (v7 ? 0x1b4U : 0x1a4U))
		return ENOTSUP;
	if (!dsi_phy_firmware_value(d, "preflight PHY power", phy_read(d, 0x24), BIT(5), BIT(5)) ||
	    !dsi_phy_firmware_value(d, "preflight PHY ready", phy_read(d, v7 ? 0x140 : 0xec), BIT(0), BIT(0)) ||
	    (config->usecase == QCOM_DSI_PHY_SLAVE &&
	     !dsi_phy_firmware_value(d, "preflight slave PLL source", phy_read(d, 0x14), 3U << 2, BIT(2))))
		return ENXIO;
	r = dsi_phy_validate_usecase(d, config);
	if (r)
		return r;
	probe = *d;
	probe.config = *config;
	probe.config.video_mode = false;
	probe.config.pll_peer = NULL;
	probe.bit_rate = config->bit_rate;
	probe.pixel_rate = config->pixel_rate;
	probe.byte_rate = config->bit_rate / (config->cphy ? 7U : 8U);
	probe.cphy = config->cphy;
	for (divider = 1; divider <= 15; divider++) {
		if (probe.bit_rate <= UINT64_MAX / divider &&
		    probe.bit_rate * divider >= probe.variant->min_pll_rate)
			break;
	}
	if (divider > 15 || probe.bit_rate * divider > probe.variant->max_pll_rate)
		return ERANGE;
	probe.vco_rate = probe.bit_rate * divider;
	if (config->usecase == QCOM_DSI_PHY_SLAVE)
		return 0;
	return dsi_phy_adopt_pll(&probe);
}

int dsi_phy_program_pll(qcom_dsi_phy*d){
	switch(d->variant->generation){
	case QCOM_DSI_PHY_7NM:
	case QCOM_DSI_PHY_10NM:return dsi_phy_program_pll_modern(d);
	case QCOM_DSI_PHY_14NM:return dsi_phy_program_pll_14nm(d);
	case QCOM_DSI_PHY_28NM:return dsi_phy_program_pll_28nm(d);
	case QCOM_DSI_PHY_28NM_8960:return dsi_phy_program_pll_28nm_8960(d);
	case QCOM_DSI_PHY_20NM:
		d->vco_rate=d->bit_rate;
		d->pll_on=false;
		return 0;
	}
	return ENOTSUP;
}
