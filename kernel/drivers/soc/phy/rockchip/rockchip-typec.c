/* SPDX-License-Identifier: GPL-2.0-only */
/* RK3399 USB3/DisplayPort Type-C PHY, adapted from Linux mainline. */

#define TAG "rockchip-typec-phy"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/core/regmap.h>
#include<kernel/soc/reset.h>
#include<kernel/usb/usb.h>
#include<platform.h>

#define CMN_PLL0_VCOCAL_INIT             (0x84U<<2)
#define CMN_PLL0_VCOCAL_ITER             (0x85U<<2)
#define CMN_PLL0_INTDIV                  (0x94U<<2)
#define CMN_PLL0_FRACDIV                 (0x95U<<2)
#define CMN_PLL0_HIGH_THR                (0x96U<<2)
#define CMN_PLL0_DSM_DIAG                (0x97U<<2)
#define CMN_PLL0_SS_CTRL1                (0x98U<<2)
#define CMN_PLL0_SS_CTRL2                (0x99U<<2)
#define CMN_PLL1_VCOCAL_START            (0xa1U<<2)
#define CMN_PLL1_VCOCAL_INIT             (0xa4U<<2)
#define CMN_PLL1_VCOCAL_ITER             (0xa5U<<2)
#define CMN_PLL1_INTDIV                  (0xb4U<<2)
#define CMN_PLL1_FRACDIV                 (0xb5U<<2)
#define CMN_PLL1_HIGH_THR                (0xb6U<<2)
#define CMN_PLL1_DSM_DIAG                (0xb7U<<2)
#define CMN_PLL1_SS_CTRL1                (0xb8U<<2)
#define CMN_PLL1_SS_CTRL2                (0xb9U<<2)
#define CMN_PLLSM1_USER_DEF_CTRL         (0x37U<<2)
#define CMN_DIAG_PLL0_FBH_OVRD           (0x1c0U<<2)
#define CMN_DIAG_PLL0_FBL_OVRD           (0x1c1U<<2)
#define CMN_DIAG_PLL0_OVRD               (0x1c2U<<2)
#define CMN_DIAG_PLL0_V2I_TUNE           (0x1c5U<<2)
#define CMN_DIAG_PLL0_CP_TUNE            (0x1c6U<<2)
#define CMN_DIAG_PLL0_LF_PROG            (0x1c7U<<2)
#define CMN_DIAG_PLL1_FBH_OVRD           (0x1d0U<<2)
#define CMN_DIAG_PLL1_FBL_OVRD           (0x1d1U<<2)
#define CMN_DIAG_PLL1_OVRD               (0x1d2U<<2)
#define CMN_DIAG_PLL1_V2I_TUNE           (0x1d5U<<2)
#define CMN_DIAG_PLL1_CP_TUNE            (0x1d6U<<2)
#define CMN_DIAG_PLL1_LF_PROG            (0x1d7U<<2)
#define CMN_DIAG_PLL1_PTATIS_TUNE1       (0x1d8U<<2)
#define CMN_DIAG_PLL1_PTATIS_TUNE2       (0x1d9U<<2)
#define CMN_DIAG_PLL1_INCLK_CTRL         (0x1daU<<2)
#define CMN_DIAG_HSCLK_SEL               (0x1e0U<<2)

#define TX_PSC_A0(n)                     ((0x4100U|((n)<<9))<<2)
#define TX_PSC_A1(n)                     ((0x4101U|((n)<<9))<<2)
#define TX_PSC_A2(n)                     ((0x4102U|((n)<<9))<<2)
#define TX_PSC_A3(n)                     ((0x4103U|((n)<<9))<<2)
#define TX_RCVDET_EN_TMR(n)              ((0x4122U|((n)<<9))<<2)
#define TX_RCVDET_ST_TMR(n)              ((0x4123U|((n)<<9))<<2)
#define TX_TXCC_MGNFS_MULT_000(n)        ((0x4050U|((n)<<9))<<2)
#define XCVR_DIAG_BIDI_CTRL(n)           ((0x40e8U|((n)<<9))<<2)
#define XCVR_DIAG_LANE_FCM_EN_MGN(n)     ((0x40f2U|((n)<<9))<<2)
#define RX_PSC_A0(n)                     ((0x8000U|((n)<<9))<<2)
#define RX_PSC_A1(n)                     ((0x8001U|((n)<<9))<<2)
#define RX_PSC_A2(n)                     ((0x8002U|((n)<<9))<<2)
#define RX_PSC_A3(n)                     ((0x8003U|((n)<<9))<<2)
#define RX_PSC_CAL(n)                    ((0x8006U|((n)<<9))<<2)
#define RX_PSC_RDY(n)                    ((0x8007U|((n)<<9))<<2)
#define RX_SIGDET_HL_FILT_TMR(n)         ((0x8090U|((n)<<9))<<2)
#define RX_REE_CTRL_DATA_MASK(n)         ((0x81bbU|((n)<<9))<<2)
#define RX_DIAG_SIGDET_TUNE(n)           ((0x81dcU|((n)<<9))<<2)

#define PMA_LANE_CFG                     (0xc000U<<2)
#define DP_MODE_CTL                      (0xc008U<<2)
#define DP_CLK_CTL                       (0xc009U<<2)
#define PMA_CMN_CTRL1                    (0xc800U<<2)
#define CMN_READY                        BIT(0)
#define DP_MODE_ENTER_A2                 0xc104U
#define DP_PLL_CLOCK_ENABLE              BIT(2)
#define DP_PLL_ENABLE                    BIT(0)
#define DP_PLL_DATA_RATE_RBR             ((2U<<12)|(4U<<8))
#define PIN_ASSIGN_D_F                   0x5100U
#define CLK_PLL_CONFIG                   0x30U
#define CLK_PLL_MASK                     0x33U

typedef struct rk_tcphy_grf{
	uint32_t offset;
	uint8_t bit;
	uint8_t write_bit;
}rk_tcphy_grf;

typedef struct rk_tcphy_cfg{
	uint64_t base;
	rk_tcphy_grf conn_dir;
	rk_tcphy_grf usb3_to_usb2;
	rk_tcphy_grf external_psm;
	rk_tcphy_grf pipe_status;
	rk_tcphy_grf host_disable;
	rk_tcphy_grf host_port;
	rk_tcphy_grf dp_select;
}rk_tcphy_cfg;

typedef struct rk_tcphy_reg{
	uint32_t value;
	uint32_t offset;
}rk_tcphy_reg;

typedef struct rk_tcphy rk_tcphy;
typedef struct rk_tcphy_lane{
	rk_tcphy*tcphy;
	phy lane;
	bool dp;
}rk_tcphy_lane;

struct rk_tcphy{
	device*dev;
	uint8_t*base;
	size_t length;
	const rk_tcphy_cfg*cfg;
	regmap*grf;
	clk*core_clk;
	clk*ref_clk;
	reset_control*uphy_reset;
	reset_control*pipe_reset;
	reset_control*tcphy_reset;
	rk_tcphy_lane usb3;
	rk_tcphy_lane dp;
	phy*lanes[2];
	phy_provider provider;
	usb_role_switch*connector_switch;
	mutex lock;
	phy_mode usb_mode;
	bool powered;
	bool clocks_enabled;
	bool provider_registered;
	bool flip;
};

static const rk_tcphy_cfg rk3399_tcphy_cfgs[]={
	{0xff7c0000ULL,{0xe580,0,16},{0xe580,3,19},{0xe588,14,30},
	{0xe5c0,0,0},{0x2434,0,16},{0x2434,12,28},{0x6268,19,19}},
	{0xff800000ULL,{0xe58c,0,16},{0xe58c,3,19},{0xe594,14,30},
	{0xe5c0,16,16},{0x2444,0,16},{0x2444,12,28},{0x6268,3,19}},
	{0},
};

static const rk_tcphy_reg rk_usb3_pll_cfg[]={
	{0xf0,CMN_PLL0_VCOCAL_INIT},{0x18,CMN_PLL0_VCOCAL_ITER},
	{0xd0,CMN_PLL0_INTDIV},{0x4a4a,CMN_PLL0_FRACDIV},
	{0x34,CMN_PLL0_HIGH_THR},{0x1ee,CMN_PLL0_SS_CTRL1},
	{0x7f03,CMN_PLL0_SS_CTRL2},{0x20,CMN_PLL0_DSM_DIAG},
	{0,CMN_DIAG_PLL0_OVRD},{0,CMN_DIAG_PLL0_FBH_OVRD},
	{0,CMN_DIAG_PLL0_FBL_OVRD},{7,CMN_DIAG_PLL0_V2I_TUNE},
	{0x45,CMN_DIAG_PLL0_CP_TUNE},{8,CMN_DIAG_PLL0_LF_PROG},
};

static const rk_tcphy_reg rk_dp_pll_cfg[]={
	{0xf0,CMN_PLL1_VCOCAL_INIT},{0x18,CMN_PLL1_VCOCAL_ITER},
	{0x30b9,CMN_PLL1_VCOCAL_START},{0x21c,CMN_PLL1_INTDIV},
	{0,CMN_PLL1_FRACDIV},{5,CMN_PLL1_HIGH_THR},
	{0x35,CMN_PLL1_SS_CTRL1},{0x7f1e,CMN_PLL1_SS_CTRL2},
	{0x20,CMN_PLL1_DSM_DIAG},{0,CMN_PLLSM1_USER_DEF_CTRL},
	{0,CMN_DIAG_PLL1_OVRD},{0,CMN_DIAG_PLL1_FBH_OVRD},
	{0,CMN_DIAG_PLL1_FBL_OVRD},{6,CMN_DIAG_PLL1_V2I_TUNE},
	{0x45,CMN_DIAG_PLL1_CP_TUNE},{8,CMN_DIAG_PLL1_LF_PROG},
	{0x100,CMN_DIAG_PLL1_PTATIS_TUNE1},
	{7,CMN_DIAG_PLL1_PTATIS_TUNE2},{4,CMN_DIAG_PLL1_INCLK_CTRL},
};

static int rk_tcphy_grf_write(rk_tcphy*tcphy,const rk_tcphy_grf*field,bool enable){
	return regmap_write(tcphy->grf,field->offset,(enable?BIT(field->bit):0)|BIT(field->write_bit));
}

static void rk_tcphy_write_table(rk_tcphy*tcphy,const rk_tcphy_reg*table,size_t count){
	for(size_t i=0;i<count;i++)
		mmio_write32(tcphy->base+table[i].offset,table[i].value);
}

static void rk_tcphy_cfg_24m(rk_tcphy*tcphy){
	uint32_t value;
	mmio_write32(tcphy->base+PMA_CMN_CTRL1,0x830);
	for(unsigned lane=0;lane<4;lane++){
		mmio_write32(tcphy->base+XCVR_DIAG_LANE_FCM_EN_MGN(lane),0x90);
		mmio_write32(tcphy->base+TX_RCVDET_EN_TMR(lane),0x960);
		mmio_write32(tcphy->base+TX_RCVDET_ST_TMR(lane),0x30);
	}
	value=mmio_read32(tcphy->base+CMN_DIAG_HSCLK_SEL);
	mmio_write32(tcphy->base+CMN_DIAG_HSCLK_SEL,(value&~CLK_PLL_MASK)|CLK_PLL_CONFIG);
}

static void rk_tcphy_tx_usb3(rk_tcphy*tcphy,unsigned lane){
	mmio_write32(tcphy->base+TX_PSC_A0(lane),0x7799);
	mmio_write32(tcphy->base+TX_PSC_A1(lane),0x7798);
	mmio_write32(tcphy->base+TX_PSC_A2(lane),0x5098);
	mmio_write32(tcphy->base+TX_PSC_A3(lane),0x5098);
	mmio_write32(tcphy->base+TX_TXCC_MGNFS_MULT_000(lane),0);
	mmio_write32(tcphy->base+XCVR_DIAG_BIDI_CTRL(lane),0xbf);
}

static void rk_tcphy_rx_usb3(rk_tcphy*tcphy,unsigned lane){
	mmio_write32(tcphy->base+RX_PSC_A0(lane),0xa6fd);
	mmio_write32(tcphy->base+RX_PSC_A1(lane),0xa6fd);
	mmio_write32(tcphy->base+RX_PSC_A2(lane),0xa410);
	mmio_write32(tcphy->base+RX_PSC_A3(lane),0x2410);
	mmio_write32(tcphy->base+RX_PSC_CAL(lane),0x23ff);
	mmio_write32(tcphy->base+RX_SIGDET_HL_FILT_TMR(lane),0x13);
	mmio_write32(tcphy->base+RX_REE_CTRL_DATA_MASK(lane),0x03e7);
	mmio_write32(tcphy->base+RX_DIAG_SIGDET_TUNE(lane),0x1004);
	mmio_write32(tcphy->base+RX_PSC_RDY(lane),0x2010);
	mmio_write32(tcphy->base+XCVR_DIAG_BIDI_CTRL(lane),0xfb);
}

static void rk_tcphy_deinit_locked(rk_tcphy*tcphy){
	(void)reset_control_assert(tcphy->tcphy_reset);
	(void)reset_control_assert(tcphy->uphy_reset);
	(void)reset_control_assert(tcphy->pipe_reset);
	if(tcphy->clocks_enabled){
		clk_disable_unprepare(tcphy->ref_clk);
		clk_disable_unprepare(tcphy->core_clk);
		tcphy->clocks_enabled=false;
	}
	tcphy->powered=false;
}

static int rk_tcphy_usb3_power_on_locked(rk_tcphy*tcphy){
	const rk_tcphy_grf*status=&tcphy->cfg->pipe_status;
	uint32_t value=0;
	int r;
	if(tcphy->powered)return 0;
	if(tcphy->connector_switch){
		int orientation=usb_role_switch_get_orientation(tcphy->connector_switch);
		if(orientation>=0)tcphy->flip=orientation!=0;
	}
	if((r=clk_prepare_enable(tcphy->core_clk))!=0)return r;
	if((r=clk_prepare_enable(tcphy->ref_clk))!=0){
		clk_disable_unprepare(tcphy->core_clk);
		return r;
	}
	tcphy->clocks_enabled=true;
	if((r=reset_control_deassert(tcphy->tcphy_reset))!=0)goto fail;
	if((r=rk_tcphy_grf_write(tcphy,&tcphy->cfg->conn_dir,tcphy->flip))!=0)goto fail;
	rk_tcphy_cfg_24m(tcphy);
	rk_tcphy_write_table(tcphy,rk_usb3_pll_cfg,ARRAY_SIZE(rk_usb3_pll_cfg));
	mmio_write32(tcphy->base+DP_CLK_CTL,DP_PLL_CLOCK_ENABLE|DP_PLL_ENABLE|DP_PLL_DATA_RATE_RBR);
	rk_tcphy_write_table(tcphy,rk_dp_pll_cfg,ARRAY_SIZE(rk_dp_pll_cfg));
	if(tcphy->flip)rk_tcphy_tx_usb3(tcphy,3),rk_tcphy_rx_usb3(tcphy,2);
	else rk_tcphy_tx_usb3(tcphy,0),rk_tcphy_rx_usb3(tcphy,1);
	mmio_write32(tcphy->base+PMA_LANE_CFG,PIN_ASSIGN_D_F);
	mmio_write32(tcphy->base+DP_MODE_CTL,DP_MODE_ENTER_A2);
	if((r=reset_control_deassert(tcphy->uphy_reset))!=0)goto fail;
	for(unsigned elapsed=0;elapsed<=100000;elapsed+=10){
		value=mmio_read32(tcphy->base+PMA_CMN_CTRL1);
		if(value&CMN_READY)break;
		if(elapsed==100000){
			r=ETIMEDOUT;
			goto fail;
		}
		usleep(10);
	}
	if((r=reset_control_deassert(tcphy->pipe_reset))!=0)goto fail;
	for(unsigned elapsed=0;elapsed<=10000;elapsed+=100){
		if((r=regmap_read(tcphy->grf,status->offset,&value))!=0)goto fail;
		if(!(value&BIT(status->bit)))break;
		if(elapsed==10000){
			r=ETIMEDOUT;
			goto fail;
		}
		usleep(100);
	}
	if((r=rk_tcphy_grf_write(tcphy,&tcphy->cfg->usb3_to_usb2,false))!=0)goto fail;
	if((r=rk_tcphy_grf_write(tcphy,&tcphy->cfg->host_disable,false))!=0)goto fail;
	if((r=rk_tcphy_grf_write(tcphy,&tcphy->cfg->host_port,true))!=0)goto fail;
	tcphy->powered=true;
	return 0;
fail:
	rk_tcphy_deinit_locked(tcphy);
	return r;
}

static int rk_tcphy_set_mode(phy*lane,phy_mode mode,unsigned submode){
	rk_tcphy_lane*port=lane?lane->private:NULL;
	(void)submode;
	if(!port||!port->tcphy)return EINVAL;
	if(port->dp)return mode==PHY_MODE_DP?0:ENOTSUP;
	if(
		mode!=PHY_MODE_USB_HOST&&mode!=PHY_MODE_USB_HOST_SS&&
		mode!=PHY_MODE_USB_DEVICE&&mode!=PHY_MODE_USB_DEVICE_SS&&mode!=PHY_MODE_USB_OTG
	)return ENOTSUP;
	port->tcphy->usb_mode=mode;
	return 0;
}

static int rk_tcphy_power_on(phy*lane){
	rk_tcphy_lane*port=lane?lane->private:NULL;
	rk_tcphy*tcphy=port?port->tcphy:NULL;
	int r;
	if(!tcphy)return EINVAL;
	if(port->dp)return ENOTSUP; /* CDN DP is intentionally outside this port. */
	if((r=mutex_lock(&tcphy->lock))!=0)return r;
	r=rk_tcphy_usb3_power_on_locked(tcphy);
	mutex_unlock(&tcphy->lock);
	return r;
}

static void rk_tcphy_power_off(phy*lane){
	rk_tcphy_lane*port=lane?lane->private:NULL;
	rk_tcphy*tcphy=port?port->tcphy:NULL;
	if(!tcphy||port->dp||mutex_lock_uninterruptible(&tcphy->lock)!=0)return;
	(void)rk_tcphy_grf_write(tcphy,&tcphy->cfg->host_port,false);
	(void)rk_tcphy_grf_write(tcphy,&tcphy->cfg->host_disable,true);
	(void)rk_tcphy_grf_write(tcphy,&tcphy->cfg->usb3_to_usb2,true);
	rk_tcphy_deinit_locked(tcphy);
	mutex_unlock(&tcphy->lock);
}

static const phy_ops rk_tcphy_ops={.power_on=rk_tcphy_power_on,.power_off=rk_tcphy_power_off,.set_mode=rk_tcphy_set_mode};

static int rk_tcphy_register_lanes(rk_tcphy*tcphy){
	fdt tree=of_node_get_fdt(&tcphy->dev->of);
	unsigned found=0;
	int node;
	if(!tree)return ENODEV;
	for(node=fdt_first_subnode(tree,tcphy->dev->of.node);node>=0;
	node=fdt_next_subnode(tree,node)){
		const char*name=fdt_get_name(tree,node,NULL);
		rk_tcphy_lane*port;
		of_node child={.fdt=tcphy->dev->of.fdt,.node=node};
		if(!name||!of_is_enabled(&child))continue;
		if(!strcmp(name,"usb3-port"))port=&tcphy->usb3;
		else if(!strcmp(name,"dp-port"))port=&tcphy->dp;
		else continue;
		port->tcphy=tcphy,port->dp=port==&tcphy->dp;
		port->lane=(phy){.dev=tcphy->dev,.ops=&rk_tcphy_ops,.private=port,.of_node=node,.of_node_valid=true};
		tcphy->lanes[port->dp?1:0]=&port->lane;
		found++;
	}
	if(!found)return ENODEV;
	tcphy->provider=(phy_provider){.dev=tcphy->dev,.phys=tcphy->lanes,.count=2,.cells=0};
	return phy_provider_register(&tcphy->provider);
}

static void rk_tcphy_put_resources(rk_tcphy*tcphy){
	reset_control_put(tcphy->tcphy_reset),tcphy->tcphy_reset=NULL;
	reset_control_put(tcphy->pipe_reset),tcphy->pipe_reset=NULL;
	reset_control_put(tcphy->uphy_reset),tcphy->uphy_reset=NULL;
	clk_put(tcphy->ref_clk),tcphy->ref_clk=NULL;
	clk_put(tcphy->core_clk),tcphy->core_clk=NULL;
}

static int rockchip_typec_phy_probe(device*dev){
	rk_tcphy*tcphy;
	uint64_t physical;
	int r;
	if(!dev||!(tcphy=dev->data)||!dev->res)return EINVAL;
	memzero(tcphy,sizeof(*tcphy));
	tcphy->dev=dev,tcphy->base=(uint8_t*)(uintn_t)dev->res->base;
	tcphy->length=(size_t)dev->res->length,physical=dev->res->real;
	for(unsigned i=0;rk3399_tcphy_cfgs[i].base;i++)
		if(rk3399_tcphy_cfgs[i].base==physical)
			tcphy->cfg=&rk3399_tcphy_cfgs[i];
	if(!tcphy->cfg)return ENODEV;
	tcphy->grf=syscon_regmap_lookup_by_phandle(dev,"rockchip,grf");
	if(!tcphy->grf)return errno?:EPROBE_DEFER;
	tcphy->core_clk=clk_get(dev,"tcpdcore");
	if(!tcphy->core_clk)return errno?:EPROBE_DEFER;
	tcphy->ref_clk=clk_get(dev,"tcpdphy-ref");
	if(!tcphy->ref_clk){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	tcphy->uphy_reset=reset_control_get(dev,"uphy");
	if(!tcphy->uphy_reset){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	tcphy->pipe_reset=reset_control_get(dev,"uphy-pipe");
	if(!tcphy->pipe_reset){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	tcphy->tcphy_reset=reset_control_get(dev,"uphy-tcphy");
	if(!tcphy->tcphy_reset){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	mutex_init(&tcphy->lock,"rk3399-typec-phy");
	if(fdt_getprop(of_node_get_fdt(&dev->of),dev->of.node,"extcon",NULL)){
		tcphy->connector_switch=usb_role_switch_get(dev);
		if(!tcphy->connector_switch){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
	}
	if((r=reset_control_assert(tcphy->tcphy_reset))!=0)goto fail;
	if((r=reset_control_assert(tcphy->uphy_reset))!=0)goto fail;
	if((r=reset_control_assert(tcphy->pipe_reset))!=0)goto fail;
	if((r=rk_tcphy_grf_write(tcphy,&tcphy->cfg->external_psm,true))!=0)goto fail;
	if((r=rk_tcphy_grf_write(tcphy,&tcphy->cfg->usb3_to_usb2,false))!=0)goto fail;
	if((r=rk_tcphy_register_lanes(tcphy))!=0)goto fail;
	tcphy->provider_registered=true;
	dev_info(dev,"RK3399 Type-C PHY at 0x%" FMT_H64,physical);
	return 0;
fail:
	if(tcphy->connector_switch){
		usb_role_switch_put(tcphy->connector_switch);
		tcphy->connector_switch=NULL;
	}
	rk_tcphy_put_resources(tcphy);
	return r;
}

static int rockchip_typec_phy_remove(device*dev){
	rk_tcphy*tcphy=dev?dev->data:NULL;
	int r;
	if(!tcphy)return EINVAL;
	if(tcphy->provider_registered){
		if((r=phy_provider_unregister(&tcphy->provider))!=0)return r;
		tcphy->provider_registered=false;
	}
	if(mutex_lock_uninterruptible(&tcphy->lock)==0){
		rk_tcphy_deinit_locked(tcphy);
		mutex_unlock(&tcphy->lock);
	}
	rk_tcphy_put_resources(tcphy);
	if(tcphy->connector_switch){
		usb_role_switch_put(tcphy->connector_switch);
		tcphy->connector_switch=NULL;
	}
	return 0;
}

static const of_match rockchip_typec_phy_of_match[]={
	{"rockchip,rk3399-typec-phy",rk3399_tcphy_cfgs},
	{NULL,NULL},
};

static driver rockchip_typec_phy_driver={
	.id="rockchip-typec-phy",
	.name="Rockchip RK3399 Type-C PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rk_tcphy),
	.probe=rockchip_typec_phy_probe,
	.remove=rockchip_typec_phy_remove,
	.of=(of_match*)rockchip_typec_phy_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(rockchip_typec_phy_driver);
