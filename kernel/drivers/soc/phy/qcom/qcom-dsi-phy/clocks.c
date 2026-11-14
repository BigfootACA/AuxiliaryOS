/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qcom-dsi-phy.h"
#include<kernel/core/of.h>

static qcom_dsi_phy_clock*dsi_phy_clock_from_hw(clk_hw*hw){
	return hw?hw->private:NULL;
}

static uint64_t dsi_phy_clock_recalc(clk_hw*hw,uint64_t parent_rate){
	qcom_dsi_phy_clock*clock=dsi_phy_clock_from_hw(hw);
	(void)parent_rate;
	if(!clock||!clock->phy)return 0;
	if(clock->id==DSI_PHY_BYTE_PLL_CLK)return clock->phy->byte_rate;
	return clock->phy->pixel_rate;
}

static int64_t dsi_phy_clock_round_value(clk_hw *hw, uint64_t rate, uint64_t *parent_rate)
{
	qcom_dsi_phy_clock *clock = dsi_phy_clock_from_hw(hw);
	uint64_t minimum, maximum;
	uint64_t actual;
	unsigned int divider, mux;
	int r;
	(void)parent_rate;
	if (!clock || !clock->phy || !rate)
		return -EINVAL;
	minimum = 1000000U;
	maximum = clock->phy->variant->max_pll_rate;
	if (clock->id == DSI_PHY_BYTE_PLL_CLK) {
		unsigned int divisor = clock->phy->cphy ? 7U : 8U;

		minimum = clock->phy->variant->min_pll_rate / (15U * divisor);
		maximum = clock->phy->variant->max_pll_rate / divisor;
	} else if (clock->phy->variant->generation == QCOM_DSI_PHY_7NM ||
		   clock->phy->variant->generation == QCOM_DSI_PHY_10NM) {
		r = dsi_phy_pixel_dividers(clock->phy, rate, &divider, &mux, &actual);
		return r ? -r : (int64_t)actual;
	}
	return (int64_t)MAX(minimum, MIN(rate, maximum));
}

static int64_t dsi_phy_clock_round(clk_hw *hw, uint64_t rate, uint64_t *parent_rate)
{
	qcom_dsi_phy_clock *clock = dsi_phy_clock_from_hw(hw);
	qcom_dsi_phy *peer;
	int64_t result;
	int r;

	if (!clock || !clock->phy)
		return -EINVAL;
	peer = dsi_phy_pll_peer(clock->phy);
	r = dsi_phy_change_begin(clock->phy, peer);
	if (r)
		return -r;
	result = dsi_phy_clock_round_value(hw, rate, parent_rate);
	dsi_phy_change_end(clock->phy, peer);
	return result;
}

static int dsi_phy_clock_set(clk_hw *hw, uint64_t rate, uint64_t parent_rate)
{
	qcom_dsi_phy_clock *clock = dsi_phy_clock_from_hw(hw);
	qcom_dsi_phy *d;
	qcom_dsi_phy *peer;
	uint64_t actual;
	unsigned int divider, mux;
	int r;
	(void)parent_rate;
	if (unlikely(!clock || !clock->phy || !rate))
		return EINVAL;
	d = clock->phy;
	peer = dsi_phy_pll_peer(d);
	r = dsi_phy_change_begin(d, peer);
	if (r)
		return r;
	if (clock->id == DSI_PHY_PIXEL_PLL_CLK && (d->variant->generation == QCOM_DSI_PHY_7NM ||
						   d->variant->generation == QCOM_DSI_PHY_10NM)) {
		r = dsi_phy_pixel_dividers(d, rate, &divider, &mux, &actual);
		if (r)
			goto out;
		if (d->powered) {
			phy_write(d, 0x10, (phy_read(d, 0x10) & 0xfU) | (divider << 4));
			phy_write(d, 0x14, (phy_read(d, 0x14) & ~3U) | mux);
		}
		d->pixel_rate = actual;
		goto out;
	}
	if (d->powered) {
		r = rate == dsi_phy_clock_recalc(hw, parent_rate) ? 0 : EBUSY;
		goto out;
	}
	if (clock->id == DSI_PHY_BYTE_PLL_CLK) {
		if (rate > UINT64_MAX / (clock->phy->cphy ? 7U : 8U)) {
			r = EOVERFLOW;
			goto out;
		}
		clock->phy->byte_rate = rate;
		clock->phy->bit_rate = rate * (clock->phy->cphy ? 7U : 8U);
	} else
		clock->phy->pixel_rate = rate;
out:
	dsi_phy_change_end(d, peer);
	return r;
}

static const clk_ops dsi_phy_clock_ops={
	.recalc_rate=dsi_phy_clock_recalc,
	.round_rate=dsi_phy_clock_round,
	.set_rate=dsi_phy_clock_set,
};

int dsi_phy_downstream_pll_node(qcom_dsi_phy*d,of_node*out){
	fdt tree;
	uint32_t id;
	uint32_t cells;
	int parent;
	int node=-1;
	if(unlikely(!d||!d->dev||!out))return EINVAL;
	if(!(tree=of_node_get_fdt(&d->dev->of)))return ENODEV;
	if((parent=of_parent_offset(tree,d->dev->of.node))<0)return ENODEV;
	while((node=of_node_offset_by_compatible(tree,node,"qcom,mdss_dsi_pll_10nm"))>=0){
		of_node candidate=d->dev->of;
		if(of_parent_offset(tree,node)!=parent)continue;
		candidate.node=node;
		candidate.match=NULL;
		if(of_read_u32(&candidate,"cell-index",&id)||id!=d->id)continue;
		if(of_read_u32(&candidate,"#clock-cells",&cells)||cells!=1U)return EINVAL;
		*out=candidate;
		return 0;
	}
	return ENOENT;
}

int dsi_phy_register_clocks(qcom_dsi_phy*d){
	clk_hw**provider_hws=d->clock_hws;
	of_node provider_node;
	unsigned provider_count=DSI_PHY_CLOCK_COUNT;
	bool explicit_provider=false;
	int cleanup,r;
	for(unsigned i=0;i<DSI_PHY_CLOCK_COUNT;i++){
		snprintf(
			d->clock_names[i],sizeof(d->clock_names[i]),"dsi%u_phy_pll_out_%s",d->id,
			i==DSI_PHY_BYTE_PLL_CLK?"byteclk":"dsiclk"
		);
		d->clocks[i]=(qcom_dsi_phy_clock){
			.phy=d,
			.id=i,
		};
		d->clocks[i].hw=(clk_hw){
			.name=d->clock_names[i],
			.ops=&dsi_phy_clock_ops,
			.private=&d->clocks[i],
		};
		d->clock_hws[i]=&d->clocks[i].hw;
		if((r=clk_hw_register(d->clock_hws[i]))!=0)goto fail;
		d->clock_hw_count++;
	}
	if(d->variant->downstream_pll_provider){
		unsigned base=d->id?10U:0U;
		if((r=dsi_phy_downstream_pll_node(d,&provider_node))!=0)goto fail;
		memzero(d->provider_hws,sizeof(d->provider_hws));
		d->provider_hws[base+DSI_PHY_DOWNSTREAM_BYTE_CLOCK]=d->clock_hws[DSI_PHY_BYTE_PLL_CLK];
		d->provider_hws[base+DSI_PHY_DOWNSTREAM_PIXEL_CLOCK]=d->clock_hws[DSI_PHY_PIXEL_PLL_CLK];
		provider_hws=d->provider_hws;
		provider_count=DSI_PHY_DOWNSTREAM_CLOCK_COUNT;
		explicit_provider=true;
	}else if(d->variant->clock_id_base){
		unsigned base=d->variant->clock_id_base(of_node_get_fdt(&d->dev->of),d->id);
		if(base>ARRAY_SIZE(d->provider_hws)-DSI_PHY_CLOCK_COUNT){r=EINVAL;goto fail;}
		memzero(d->provider_hws,sizeof(d->provider_hws));
		for(unsigned i=0;i<DSI_PHY_CLOCK_COUNT;i++)d->provider_hws[base+i]=d->clock_hws[i];
		provider_hws=d->provider_hws;
		provider_count=base+DSI_PHY_CLOCK_COUNT;
	}
	d->clock_provider=(clk_provider){
		.dev=d->dev,
		.clocks=provider_hws,
		.num_clocks=provider_count,
		.clock_cells=1,
		.xlate=clk_provider_simple_xlate,
	};
	if(explicit_provider){
		d->clock_provider.of_fdt=of_node_get_fdt(&provider_node);
		d->clock_provider.of_node=provider_node.node;
		d->clock_provider.of_node_valid=true;
	} else if (d->dev && of_node_get_fdt(&d->dev->of)) {
		d->clock_provider.of_fdt = of_node_get_fdt(&d->dev->of);
		d->clock_provider.of_node = d->dev->of.node;
		d->clock_provider.of_node_valid = true;
	}
	if((r=clk_provider_register(&d->clock_provider))!=0)goto fail;
	d->clock_provider_registered=true;
	return 0;
fail:
	cleanup=dsi_phy_unregister_clocks(d);
	if(cleanup)return cleanup;
	return r;
}

int dsi_phy_unregister_clocks(qcom_dsi_phy*d){
	int r;
	if(d->clock_provider_registered){
		if((r=clk_provider_unregister(&d->clock_provider))!=0)return r;
		d->clock_provider_registered=false;
	}
	while(d->clock_hw_count){
		unsigned index=d->clock_hw_count-1U;
		if((r=clk_hw_unregister(d->clock_hws[index]))!=0)return r;
		d->clock_hw_count=index;
	}
	return 0;
}
