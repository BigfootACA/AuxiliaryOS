/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Optional RK3399 DSI1 receive-mode D-PHY provider. */

#define TAG "rockchip-dw-mipi-dsi-rx"
#include<defines.h>
#include<errno.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include"rockchip-dsi.h"
#include"rockchip-dsi-registers.h"

#define HSFREQRANGE_SEL(v) (((v)&0x3fU)<<1)
#define HS_RX_CONTROL_OF_LANE_CLK 0x34U
#define HS_RX_CONTROL_OF_LANE_0 0x44U
#define HS_RX_CONTROL_OF_LANE_1 0x54U
#define HS_RX_CONTROL_OF_LANE_2 0x84U
#define HS_RX_CONTROL_OF_LANE_3 0x94U

static bool rockchip_dsi_property_present(of_node*node,const char*name){
	fdt tree=node?of_node_get_fdt(node):NULL;
	return tree&&fdt_getprop(tree,node->node,name,NULL)!=NULL;
}

static int rockchip_dsi_rx_set_mode(phy*lane,phy_mode mode,unsigned submode){
	(void)submode;
	return lane&&mode==PHY_MODE_MIPI_DPHY?0:EINVAL;
}

static int rockchip_dsi_rx_init(phy*lane){
	rockchip_dw_dsi*dsi=lane?lane->private:NULL;
	uint32_t mask;
	int r;
	if(!dsi)return EINVAL;
	if((r=rockchip_dsi_rx_claim(dsi)))return r;
	if(!dsi->chip->rk3399_tx1rx1)return 0;
	if((r=clk_prepare_enable(dsi->pclk)))goto fail_usage;
	if(dsi->grf_clk&&(r=clk_prepare_enable(dsi->grf_clk)))goto fail_pclk;
	mask=RK3399_TXRX_SRC_SEL_ISP0|RK3399_TXRX_MASTERSLAVEZ|RK3399_TXRX_BASEDIR;
	r=regmap_write(dsi->grf,RK3399_GRF_SOC_CON24,rockchip_dsi_write_mask(mask,0));
	if(r)goto fail_grf;
	r=regmap_write(dsi->grf,RK3399_GRF_SOC_CON23,rockchip_dsi_write_mask(RK3399_DSI1_ENABLE,0));
	if(r)goto fail_grf;
	if(dsi->grf_clk)clk_disable_unprepare(dsi->grf_clk);
	clk_disable_unprepare(dsi->pclk);
	return 0;
fail_grf:
	if(dsi->grf_clk)clk_disable_unprepare(dsi->grf_clk);
fail_pclk:
	clk_disable_unprepare(dsi->pclk);
fail_usage:
	rockchip_dsi_rx_release(dsi);
	return r;
}

static void rockchip_dsi_rx_exit(phy*lane){
	rockchip_dw_dsi*dsi=lane?lane->private:NULL;
	rockchip_dsi_rx_release(dsi);
}

static int rockchip_dsi_rx_configure(phy*lane,const void*options){
	rockchip_dw_dsi*dsi=lane?lane->private:NULL;
	const phy_configure_opts_mipi_dphy*config=options;
	int r;
	if(!dsi||!config)return EINVAL;
	if(!dsi->rx_in_use||dsi->rx_powered)return EBUSY;
	if((r=phy_mipi_dphy_config_validate(config)))return r;
	if(config->hs_clk_rate>1500000000ULL)return ERANGE;
	dsi->rx_config=*config;
	return 0;
}

static int rockchip_dsi_rx_power_on(phy*lane){
	rockchip_dw_dsi*dsi=lane?lane->private:NULL;
	const rk_dsi_phy_range*entry;
	uint32_t lanes,mask,value;
	int r;
	if(!dsi||!dsi->rx_in_use||!dsi->rx_config.hs_clk_rate)return EINVAL;
	dsi->lane_mbps=(unsigned)((dsi->rx_config.hs_clk_rate+999999U)/1000000U);
	if(!(entry=rockchip_dsi_phy_range_find(dsi->lane_mbps)))return ERANGE;
	if((r=clk_prepare_enable(dsi->pclk)))return r;
	if(dsi->grf_clk&&(r=clk_prepare_enable(dsi->grf_clk)))goto fail_pclk;
	if(dsi->phy_cfg&&(r=clk_prepare_enable(dsi->phy_cfg)))goto fail_grf;
	if(dsi->chip->rk3399_tx1rx1){
		mmio_write32(dsi->base+RK_DSI_PHY_TST_CTRL0,RK_PHY_TESTCLK|RK_PHY_TESTCLR);
		usleep(100);
		lanes=((uint32_t)BIT(dsi->rx_config.lanes)-1U)&0xfU;
		mask=RK3399_TXRX_SRC_SEL_ISP0|RK3399_TXRX_MASTERSLAVEZ|RK3399_TXRX_BASEDIR;
		value=RK3399_TXRX_BASEDIR;
		r=regmap_write(dsi->grf,RK3399_GRF_SOC_CON24,rockchip_dsi_write_mask(mask,value));
		if(r)goto fail_phy;
		mask=RK3399_DSI1_FORCERXMODE|RK3399_DSI1_FORCETXSTOPMODE|RK3399_DSI1_TURNDISABLE|RK3399_DSI1_ENABLE;
		value=RK3399_DSI1_TURNDISABLE|lanes;
		r=regmap_write(dsi->grf,RK3399_GRF_SOC_CON23,rockchip_dsi_write_mask(mask,value));
		if(r)goto fail_phy;
		r=regmap_write(dsi->grf,RK3399_GRF_SOC_CON24,rockchip_dsi_write_mask(RK3399_TXRX_TURNREQUEST,0));
		if(r)goto fail_phy;
		usleep(100);
		mmio_write32(dsi->base+RK_DSI_PHY_TST_CTRL0,RK_PHY_TESTCLK);
		usleep(100);
	}
	rockchip_dsi_phy_test_write(dsi,HS_RX_CONTROL_OF_LANE_CLK,0);
	rockchip_dsi_phy_test_write(dsi,HS_RX_CONTROL_OF_LANE_0,HSFREQRANGE_SEL(entry->hsfreqrange));
	rockchip_dsi_phy_test_write(dsi,HS_RX_CONTROL_OF_LANE_1,0);
	rockchip_dsi_phy_test_write(dsi,HS_RX_CONTROL_OF_LANE_2,0);
	rockchip_dsi_phy_test_write(dsi,HS_RX_CONTROL_OF_LANE_3,0);
	rockchip_dsi_phy_test_write(dsi,0,0);
	if(dsi->phy_cfg)clk_disable_unprepare(dsi->phy_cfg);
	if(dsi->grf_clk)clk_disable_unprepare(dsi->grf_clk);
	dsi->rx_powered=true;
	return 0;
fail_phy:
	if(dsi->phy_cfg)clk_disable_unprepare(dsi->phy_cfg);
fail_grf:
	if(dsi->grf_clk)clk_disable_unprepare(dsi->grf_clk);
fail_pclk:
	clk_disable_unprepare(dsi->pclk);
	return r;
}

static void rockchip_dsi_rx_power_off(phy*lane){
	rockchip_dw_dsi*dsi=lane?lane->private:NULL;
	int r=0;
	if(!dsi||!dsi->rx_powered)return;
	if(dsi->chip->rk3399_tx1rx1){
		if(dsi->grf_clk)r=clk_prepare_enable(dsi->grf_clk);
		if(!r){
			r=regmap_write(dsi->grf,RK3399_GRF_SOC_CON23,rockchip_dsi_write_mask(RK3399_DSI1_ENABLE,0));
			if(dsi->grf_clk)clk_disable_unprepare(dsi->grf_clk);
		}
		if(r)dev_warn(dsi->dev,"failed to disable RX D-PHY lanes: %d",r);
	}
	clk_disable_unprepare(dsi->pclk);
	dsi->rx_powered=false;
}

static const phy_ops rockchip_dsi_rx_phy_ops={
	.init=rockchip_dsi_rx_init,
	.exit=rockchip_dsi_rx_exit,
	.power_on=rockchip_dsi_rx_power_on,
	.power_off=rockchip_dsi_rx_power_off,
	.set_mode=rockchip_dsi_rx_set_mode,
	.configure=rockchip_dsi_rx_configure,
};

int rockchip_dsi_register_rx_provider(rockchip_dw_dsi*dsi){
	int r;
	if(!rockchip_dsi_property_present(&dsi->dev->of,"#phy-cells"))return 0;
	dsi->rx_phy=(phy){
		.dev=dsi->dev,
		.ops=&rockchip_dsi_rx_phy_ops,
		.private=dsi,
	};
	dsi->rx_phys[0]=&dsi->rx_phy;
	dsi->rx_provider=(phy_provider){
		.dev=dsi->dev,
		.phys=dsi->rx_phys,
		.count=1,
		.cells=0,
	};
	if((r=phy_provider_register(&dsi->rx_provider)))return r;
	dsi->rx_provider_registered=true;
	return 0;
}
