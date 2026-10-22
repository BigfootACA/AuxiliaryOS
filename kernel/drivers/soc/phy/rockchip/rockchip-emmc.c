/* SPDX-License-Identifier: GPL-2.0-only */
/* Rockchip RK3399 eMMC PHY, adapted from Linux mainline. */

#define TAG "rockchip-emmc-phy"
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
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/core/regmap.h>
#include<platform.h>

#define GRF_EMMCPHY_CON0                 0x00U
#define GRF_EMMCPHY_CON2                 0x08U
#define GRF_EMMCPHY_CON6                 0x18U
#define GRF_EMMCPHY_STATUS               0x20U

#define PHYCTRL_PDB                      BIT(0)
#define PHYCTRL_ENDLL                    BIT(1)
#define PHYCTRL_DLLRDY                   BIT(5)
#define PHYCTRL_CALDONE                  BIT(6)
#define PHYCTRL_DR_SHIFT                 4U
#define PHYCTRL_DR_MASK                  (7U<<PHYCTRL_DR_SHIFT)
#define PHYCTRL_OTAPDLYSEL_SHIFT         7U
#define PHYCTRL_OTAPDLYSEL_MASK          (0xfU<<PHYCTRL_OTAPDLYSEL_SHIFT)
#define PHYCTRL_OTAPDLYENA               BIT(11)
#define PHYCTRL_FREQSEL_SHIFT            12U
#define PHYCTRL_FREQSEL_MASK             (3U<<PHYCTRL_FREQSEL_SHIFT)
#define PHYCTRL_REN_STRB                 BIT(9)

#define PHYCTRL_DR_50OHM                 0U
#define PHYCTRL_DR_33OHM                 1U
#define PHYCTRL_DR_66OHM                 2U
#define PHYCTRL_DR_100OHM                3U
#define PHYCTRL_DR_40OHM                 4U
#define PHYCTRL_OTAPDLYSEL_DEFAULT       4U

typedef struct rockchip_emmc_phy{
	device*dev;
	regmap*grf;
	clk*emmcclk;
	phy lane;
	phy*lanes[1];
	phy_provider provider;
	uint32_t offset;
	uint32_t drive_impedance;
	uint32_t output_tapdelay;
	bool strobe_pulldown;
	bool provider_registered;
}rockchip_emmc_phy;

static bool rk_emmc_dt_bool(device*dev,const char*name){
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	return tree&&fdt_getprop(tree,dev->of.node,name,NULL)!=NULL;
}

static uint32_t rk_emmc_wm16(uint32_t mask,uint32_t value){
	return (mask<<16)|(value&mask);
}

static int rk_emmc_update(rockchip_emmc_phy*rk,uint32_t reg,uint32_t mask,uint32_t value){
	return regmap_write(rk->grf,rk->offset+reg,rk_emmc_wm16(mask,value));
}

/* The PHY clock points back at the SDHCI node.  During SDHCI probe that
 * clock provider is not yet publishable in this kernel, so acquire its
 * already-enabled clk_xin input directly.  This preserves the Linux binding
 * and avoids inventing a fixed DLL frequency. */
static int rk_emmc_get_clock(rockchip_emmc_phy*rk){
	of_phandle_args args;
	device*host;
	fdt tree;
	int r;
	if(rk->emmcclk)return 0;
	r=of_parse_phandle_with_args(&rk->dev->of,"clocks","#clock-cells",0,&args);
	if(r)return r;
	tree=of_node_get_fdt(&args.node);
	host=device_find_by_node(tree,args.node.node);
	if(!host)return EPROBE_DEFER;
	rk->emmcclk=clk_get(host,"clk_xin");
	return rk->emmcclk?0:(errno?:EPROBE_DEFER);
}

static int rk_emmc_phy_init(phy*lane){
	rockchip_emmc_phy*rk=lane?lane->private:NULL;
	if(rk)return rk_emmc_get_clock(rk);
	return EINVAL;
}

static void rk_emmc_phy_exit(phy*lane){
	rockchip_emmc_phy*rk=lane?lane->private:NULL;
	if(rk&&rk->emmcclk)clk_put(rk->emmcclk),rk->emmcclk=NULL;
}

static int rk_emmc_phy_power(rockchip_emmc_phy*rk,bool on){
	uint64_t rate;
	uint32_t status=0,freqsel=0;
	int r;
	if((r=rk_emmc_update(rk,GRF_EMMCPHY_CON6,PHYCTRL_PDB|PHYCTRL_ENDLL,0))!=0)return r;
	if(!on)return 0;
	rate=rk->emmcclk?clk_get_rate(rk->emmcclk):0;
	if(rate&&rate<75000000ULL)freqsel=1;
	else if(rate<125000000ULL)freqsel=2;
	else if(rate<175000000ULL)freqsel=3;
	usleep(3);
	if((r=rk_emmc_update(rk,GRF_EMMCPHY_CON6,PHYCTRL_PDB,PHYCTRL_PDB))!=0)return r;
	for(unsigned elapsed=0;elapsed<=50;elapsed++){
		if((r=regmap_read(rk->grf,rk->offset+GRF_EMMCPHY_STATUS,&status))!=0)return r;
		if(status&PHYCTRL_CALDONE)break;
		if(elapsed==50)return ETIMEDOUT;
		usleep(1);
	}
	if((r=rk_emmc_update(rk,GRF_EMMCPHY_CON0,PHYCTRL_FREQSEL_MASK,freqsel<<PHYCTRL_FREQSEL_SHIFT))!=0)return r;
	if((r=rk_emmc_update(rk,GRF_EMMCPHY_CON6,PHYCTRL_ENDLL,PHYCTRL_ENDLL))!=0)return r;
	if(!rate)return 0;
	for(unsigned elapsed=0;elapsed<=50000;elapsed+=10){
		if((r=regmap_read(rk->grf,rk->offset+GRF_EMMCPHY_STATUS,&status))!=0)return r;
		if(status&PHYCTRL_DLLRDY)return 0;
		if(elapsed==50000)return ETIMEDOUT;
		usleep(10);
	}
	return ETIMEDOUT;
}

static int rk_emmc_phy_power_on(phy*lane){
	rockchip_emmc_phy*rk=lane?lane->private:NULL;
	int r;
	if(!rk)return EINVAL;
	if((r=rk_emmc_update(rk,GRF_EMMCPHY_CON6,PHYCTRL_DR_MASK,rk->drive_impedance<<PHYCTRL_DR_SHIFT))!=0)return r;
	if((r=rk_emmc_update(rk,GRF_EMMCPHY_CON0,PHYCTRL_OTAPDLYENA,PHYCTRL_OTAPDLYENA))!=0)return r;
	if((r=rk_emmc_update(rk,GRF_EMMCPHY_CON0,PHYCTRL_OTAPDLYSEL_MASK,rk->output_tapdelay<<PHYCTRL_OTAPDLYSEL_SHIFT))!=0)return r;
	if((r=rk_emmc_update(rk,GRF_EMMCPHY_CON2,PHYCTRL_REN_STRB,rk->strobe_pulldown?PHYCTRL_REN_STRB:0))!=0)return r;
	return rk_emmc_phy_power(rk,true);
}

static void rk_emmc_phy_power_off(phy*lane){
	rockchip_emmc_phy*rk=lane?lane->private:NULL;
	if(rk)(void)rk_emmc_phy_power(rk,false);
}

static const phy_ops rk_emmc_phy_ops={
	.init=rk_emmc_phy_init,
	.exit=rk_emmc_phy_exit,
	.power_on=rk_emmc_phy_power_on,
	.power_off=rk_emmc_phy_power_off,
};

static uint32_t rk_emmc_impedance(device*dev,uint32_t ohms){
	switch(ohms){
		case 100:return PHYCTRL_DR_100OHM;
		case 66:return PHYCTRL_DR_66OHM;
		case 50:return PHYCTRL_DR_50OHM;
		case 40:return PHYCTRL_DR_40OHM;
		case 33:return PHYCTRL_DR_33OHM;
		default:
			dev_warn(dev,"invalid drive-impedance-ohm %u, using 50",ohms);
			return PHYCTRL_DR_50OHM;
	}
}

static int rockchip_emmc_phy_probe(device*dev){
	rockchip_emmc_phy*rk;
	uint32_t value=50;
	int r;
	if(!dev||!(rk=dev->data)||!dev->parent)return EINVAL;
	memzero(rk,sizeof(*rk));
	rk->dev=dev;
	rk->grf=syscon_node_to_regmap(&dev->parent->of);
	if(!rk->grf)return errno?:EPROBE_DEFER;
	if(of_read_u32(&dev->of,"reg",&rk->offset)<0)return EINVAL;
	if(of_read_u32(&dev->of,"drive-impedance-ohm",&value))value=50;
	rk->drive_impedance=rk_emmc_impedance(dev,value);
	rk->strobe_pulldown=rk_emmc_dt_bool(dev,"rockchip,enable-strobe-pulldown");
	rk->output_tapdelay=PHYCTRL_OTAPDLYSEL_DEFAULT;
	if(of_read_u32(&dev->of,"rockchip,output-tapdelay-select",&value)>=0){
		if(value<=0xfU)rk->output_tapdelay=value;
		else dev_warn(dev,"output tap delay %u exceeds 4-bit field",value);
	}
	rk->lane=(phy){.dev=dev,.ops=&rk_emmc_phy_ops,.private=rk,.of_node=dev->of.node,.of_node_valid=true};
	rk->lanes[0]=&rk->lane;
	rk->provider=(phy_provider){.dev=dev,.phys=rk->lanes,.count=1,.cells=0};
	if((r=phy_provider_register(&rk->provider))!=0)return r;
	rk->provider_registered=true;
	dev_info(dev,"RK3399 eMMC PHY at GRF + 0x%x",rk->offset);
	return 0;
}

static int rockchip_emmc_phy_remove(device*dev){
	rockchip_emmc_phy*rk=dev?dev->data:NULL;
	int r;
	if(!rk)return EINVAL;
	if(rk->provider_registered){
		if((r=phy_provider_unregister(&rk->provider))!=0)return r;
		rk->provider_registered=false;
	}
	(void)rk_emmc_phy_power(rk,false);
	if(rk->emmcclk)clk_put(rk->emmcclk),rk->emmcclk=NULL;
	return 0;
}

static const of_match rockchip_emmc_phy_of_match[]={
	{"rockchip,rk3399-emmc-phy",NULL},
	{NULL,NULL},
};

static driver rockchip_emmc_phy_driver={
	.id="rockchip-emmc-phy",
	.name="Rockchip RK3399 eMMC PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rockchip_emmc_phy),
	.probe=rockchip_emmc_phy_probe,
	.remove=rockchip_emmc_phy_remove,
	.of=(of_match*)rockchip_emmc_phy_of_match,
	.features={.translatable=true},
};

REGISTER_DRIVER(rockchip_emmc_phy_driver);
