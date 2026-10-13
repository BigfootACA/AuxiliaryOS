/* SPDX-License-Identifier: GPL-2.0-only */
/* Rockchip RK3399 PCIe PHY, adapted from Linux mainline. */

#define TAG "rockchip-pcie-phy"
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
#include<kernel/soc/reset.h>
#include<platform.h>

#define RK_PCIE_PHY_MAX_LANES 4U

#define RK3399_PCIEPHY_CONF     0xe220U
#define RK3399_PCIEPHY_STATUS   0xe2a4U
#define RK3399_PCIEPHY_LANEOFF  0xe214U

#define PHY_CFG_DATA_MASK       0x00000780U
#define PHY_CFG_ADDR_MASK       0x0000007eU
#define PHY_CFG_WR_MASK         BIT(0)
#define PHY_CFG_PLL_LOCK        0x10U
#define PHY_CFG_CLK_TEST        0x10U
#define PHY_CFG_CLK_SCC         0x12U
#define PHY_CFG_SEPE_RATE       BIT(3)
#define PHY_CFG_PLL_100M        BIT(3)
#define PHY_PLL_LOCKED          BIT(9)
#define PHY_PLL_OUTPUT          BIT(10)
#define PHY_LANE_IDLE_BASE      3U

typedef struct rockchip_pcie_phy rockchip_pcie_phy;

typedef struct rockchip_pcie_phy_lane{
	rockchip_pcie_phy*parent;
	phy lane;
	unsigned index;
}rockchip_pcie_phy_lane;

struct rockchip_pcie_phy{
	device*dev;
	regmap*grf;
	reset_control*reset;
	clk*refclk;
	mutex lock;
	rockchip_pcie_phy_lane lanes[RK_PCIE_PHY_MAX_LANES];
	phy*provider_lanes[RK_PCIE_PHY_MAX_LANES];
	phy_provider provider;
	unsigned lane_count;
	unsigned init_users;
	unsigned power_users;
	bool clock_enabled;
	bool reset_asserted;
	bool provider_registered;
};

static uint32_t rk_pcie_phy_field_wm16(uint32_t mask,uint32_t value){
	unsigned shift;
	if(!mask)return 0;
	shift=(unsigned)__builtin_ctz(mask);
	return (mask<<16)|((value<<shift)&mask);
}

static int rk_pcie_phy_select(rockchip_pcie_phy*pcie,uint32_t address){
	return regmap_write(pcie->grf,RK3399_PCIEPHY_CONF,rk_pcie_phy_field_wm16(PHY_CFG_ADDR_MASK,address));
}

static int rk_pcie_phy_write_cfg(
	rockchip_pcie_phy*pcie,uint32_t address,uint32_t data
){
	uint32_t value;
	int r;
	value=rk_pcie_phy_field_wm16(PHY_CFG_DATA_MASK,data)|
		rk_pcie_phy_field_wm16(PHY_CFG_ADDR_MASK,address);
	if((r=regmap_write(pcie->grf,RK3399_PCIEPHY_CONF,value))!=0)return r;
	usleep(1);
	if((r=regmap_write(pcie->grf,RK3399_PCIEPHY_CONF,rk_pcie_phy_field_wm16(PHY_CFG_WR_MASK,1)))!=0)return r;
	usleep(1);
	return regmap_write(pcie->grf,RK3399_PCIEPHY_CONF,rk_pcie_phy_field_wm16(PHY_CFG_WR_MASK,0));
}

static int rk_pcie_phy_set_idle(
	rockchip_pcie_phy*pcie,unsigned index,bool idle
){
	uint32_t bit;
	if(index>=RK_PCIE_PHY_MAX_LANES)return ERANGE;
	bit=(uint32_t)BIT(PHY_LANE_IDLE_BASE+index);
	return regmap_write(pcie->grf,RK3399_PCIEPHY_LANEOFF,(bit<<16)|(idle?bit:0));
}

static int rk_pcie_phy_poll(
	rockchip_pcie_phy*pcie,uint32_t mask,bool set,const char*what
){
	uint32_t status=0;
	int r;
	for(unsigned elapsed=0;;elapsed+=200){
		if((r=regmap_read(pcie->grf,RK3399_PCIEPHY_STATUS,&status))!=0)
			return r;
		if(!!(status&mask)==set)return 0;
		if(elapsed>=100000){
			dev_err(pcie->dev,"%s timeout (status 0x%08x)",what,status);
			return ETIMEDOUT;
		}
		usleep(200);
	}
}

static int rk_pcie_phy_set_mode(phy*lane,phy_mode mode,unsigned submode){
	rockchip_pcie_phy_lane*instance=lane?lane->private:NULL;
	if(!instance||!instance->parent)return EINVAL;
	if(mode!=PHY_MODE_PCIE)return ENOTSUP;
	return submode==PHY_MODE_PCIE_RC||submode==PHY_MODE_PCIE_EP||
		submode==PHY_MODE_PCIE_BIFURCATION?0:EINVAL;
}

static int rk_pcie_phy_init(phy*lane){
	rockchip_pcie_phy_lane*instance=lane?lane->private:NULL;
	rockchip_pcie_phy*pcie=instance?instance->parent:NULL;
	int r;
	if(!pcie)return EINVAL;
	if((r=mutex_lock_uninterruptible(&pcie->lock))!=0)return r;
	if(pcie->init_users++){
		mutex_unlock(&pcie->lock);
		return 0;
	}
	r=reset_control_assert(pcie->reset);
	if(r)pcie->init_users--;
	else pcie->reset_asserted=true;
	mutex_unlock(&pcie->lock);
	return r;
}

static void rk_pcie_phy_exit(phy*lane){
	rockchip_pcie_phy_lane*instance=lane?lane->private:NULL;
	rockchip_pcie_phy*pcie=instance?instance->parent:NULL;
	if(!pcie||mutex_lock_uninterruptible(&pcie->lock)!=0)return;
	if(pcie->init_users)pcie->init_users--;
	mutex_unlock(&pcie->lock);
}

static int rk_pcie_phy_power_on(phy*lane){
	rockchip_pcie_phy_lane*instance=lane?lane->private:NULL;
	rockchip_pcie_phy*pcie=instance?instance->parent:NULL;
	int r;
	if(!pcie)return EINVAL;
	if((r=mutex_lock_uninterruptible(&pcie->lock))!=0)return r;
	if((r=rk_pcie_phy_set_idle(pcie,instance->index,false))!=0)goto out;
	if(pcie->power_users++)goto out;
	if((r=reset_control_deassert(pcie->reset))!=0)goto fail;
	pcie->reset_asserted=false;
	if((r=rk_pcie_phy_select(pcie,PHY_CFG_PLL_LOCK))!=0)goto fail_reset;
	if((r=rk_pcie_phy_poll(pcie,PHY_PLL_LOCKED,true,"PLL lock"))!=0)
		goto fail_reset;
	if((r=rk_pcie_phy_write_cfg(pcie,PHY_CFG_CLK_TEST,PHY_CFG_SEPE_RATE))!=0)goto fail_reset;
	if((r=rk_pcie_phy_write_cfg(pcie,PHY_CFG_CLK_SCC,PHY_CFG_PLL_100M))!=0)goto fail_reset;
	if((r=rk_pcie_phy_poll(pcie,PHY_PLL_OUTPUT,false,"PLL output enable"))!=0)goto fail_reset;
	if((r=rk_pcie_phy_select(pcie,PHY_CFG_PLL_LOCK))!=0)goto fail_reset;
	if((r=rk_pcie_phy_poll(pcie,PHY_PLL_LOCKED,true,"PLL relock"))!=0)
		goto fail_reset;
	goto out;
fail_reset:
	{
		int reset_r=reset_control_assert(pcie->reset);
		pcie->reset_asserted=reset_r==0;
		if(reset_r)dev_err(pcie->dev,"failed to restore PCIe PHY reset: %d",reset_r);
	}
fail:
	pcie->power_users--;
	(void)rk_pcie_phy_set_idle(pcie,instance->index,true);
out:
	mutex_unlock(&pcie->lock);
	return r;
}

static void rk_pcie_phy_power_off(phy*lane){
	rockchip_pcie_phy_lane*instance=lane?lane->private:NULL;
	rockchip_pcie_phy*pcie=instance?instance->parent:NULL;
	int r;
	if(!pcie||mutex_lock_uninterruptible(&pcie->lock)!=0)return;
	r=rk_pcie_phy_set_idle(pcie,instance->index,true);
	if(r)dev_err(pcie->dev,"failed to idle PCIe PHY lane %u: %d",instance->index,r);
	if(!pcie->power_users)goto out;
	if(--pcie->power_users)goto out;
	r=reset_control_assert(pcie->reset);
	if(r){
		dev_err(pcie->dev,"failed to assert PCIe PHY reset: %d",r);
	}else pcie->reset_asserted=true;
out:
	mutex_unlock(&pcie->lock);
}

static const phy_ops rk_pcie_phy_ops={
	.init=rk_pcie_phy_init,
	.exit=rk_pcie_phy_exit,
	.power_on=rk_pcie_phy_power_on,
	.power_off=rk_pcie_phy_power_off,
	.set_mode=rk_pcie_phy_set_mode,
};

static int rk_pcie_phy_reset_all(rockchip_pcie_phy*pcie){
	int r;
	for(unsigned i=0;i<RK_PCIE_PHY_MAX_LANES;i++)
		if((r=rk_pcie_phy_set_idle(pcie,i,true))!=0)return r;
	if((r=reset_control_assert(pcie->reset))!=0)return r;
	pcie->reset_asserted=true;
	return 0;
}

static void rk_pcie_phy_put_resources(rockchip_pcie_phy*pcie){
	if(pcie->clock_enabled)
		clk_disable_unprepare(pcie->refclk),pcie->clock_enabled=false;
	clk_put(pcie->refclk),pcie->refclk=NULL;
	reset_control_put(pcie->reset),pcie->reset=NULL;
}

static int rockchip_pcie_phy_probe(device*dev){
	rockchip_pcie_phy*pcie;
	uint32_t cells;
	int r;
	if(!dev||!(pcie=dev->data)||!dev->parent)return EINVAL;
	if(of_read_u32(&dev->of,"#phy-cells",&cells)<0||cells>1)return EINVAL;
	pcie->dev=dev;
	mutex_init(&pcie->lock,"rockchip-pcie-phy");
	pcie->grf=syscon_node_to_regmap(&dev->parent->of);
	if(!pcie->grf)return errno?:EPROBE_DEFER;
	pcie->reset=reset_control_get(dev,"phy");
	if(!pcie->reset)return errno?:EPROBE_DEFER;
	pcie->refclk=clk_get(dev,"refclk");
	if(!pcie->refclk){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=clk_prepare_enable(pcie->refclk))!=0)goto fail;
	pcie->clock_enabled=true;
	if((r=rk_pcie_phy_reset_all(pcie))!=0)goto fail;
	pcie->lane_count=cells?RK_PCIE_PHY_MAX_LANES:1;
	for(unsigned i=0;i<pcie->lane_count;i++){
		pcie->lanes[i].parent=pcie,pcie->lanes[i].index=i;
		pcie->lanes[i].lane=(phy){
			.dev=dev,
			.ops=&rk_pcie_phy_ops,
			.private=&pcie->lanes[i],
		};
		pcie->provider_lanes[i]=&pcie->lanes[i].lane;
	}
	pcie->provider=(phy_provider){
		.dev=dev,
		.phys=pcie->provider_lanes,
		.count=pcie->lane_count,
		.cells=cells,
	};
	if((r=phy_provider_register(&pcie->provider))!=0)goto fail;
	pcie->provider_registered=true;
	dev_info(dev,"RK3399 PCIe PHY registered (%u lane provider%s)",pcie->lane_count,cells?"s":"");
	return 0;
fail:
	if(pcie->reset&&!pcie->reset_asserted)
		(void)reset_control_assert(pcie->reset);
	rk_pcie_phy_put_resources(pcie);
	return r;
}

static int rockchip_pcie_phy_remove(device*dev){
	rockchip_pcie_phy*pcie;
	int r;
	if(!dev||!(pcie=dev->data))return EINVAL;
	if(pcie->provider_registered){
		if((r=phy_provider_unregister(&pcie->provider))!=0)return r;
		pcie->provider_registered=false;
	}
	if((r=rk_pcie_phy_reset_all(pcie))!=0)return r;
	rk_pcie_phy_put_resources(pcie);
	return 0;
}

static const of_match rockchip_pcie_phy_of_match[]={
	{"rockchip,rk3399-pcie-phy",NULL},
	{NULL,NULL},
};

static driver rockchip_pcie_phy_driver={
	.id="rockchip-pcie-phy",
	.name="Rockchip RK3399 PCIe PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rockchip_pcie_phy),
	.probe=rockchip_pcie_phy_probe,
	.remove=rockchip_pcie_phy_remove,
	.of=(of_match*)rockchip_pcie_phy_of_match,
	.features={.translatable=true},
};

REGISTER_DRIVER(rockchip_pcie_phy_driver);
