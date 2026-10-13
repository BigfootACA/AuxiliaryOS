/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner sun8i/sun50i EMAC glue setup and resource lifetime. */

#define TAG "dwmac-sun8i"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/power/regulator.h>
#include<kernel/core/driver.h>
#include<platform.h>
#include"../stmmac.h"
#include"sun8i.h"

static bool sun8i_property_present(of_node*node,const char*name){
	fdt tree=of_node_get_fdt(node);
	int length;
	return tree&&fdt_getprop(tree,node->node,name,&length)!=NULL;
}

static int sun8i_get_phy_node(
	stmmac_priv*priv,of_node*out,unsigned*address,bool*internal
){
	uint32_t phandle,reg=0,parent_reg=UINT32_MAX;
	fdt tree=of_node_get_fdt(&priv->dev->of);
	int parent;
	if(of_read_u32(&priv->dev->of,"phy-handle",&phandle)<0)return ENOENT;
	if(of_find_node_by_phandle(&priv->dev->of,phandle,out)!=0)return ENOENT;
	(void)of_read_u32(out,"reg",&reg);
	parent=tree?fdt_parent_offset(tree,out->node):-1;
	if(parent>=0){
		of_node parent_node={
			.fdt=out->fdt,
			.node=parent,
		};
		(void)of_read_u32(&parent_node,"reg",&parent_reg);
	}
	if(address)*address=reg&31;
	if(internal)*internal=parent_reg==1||sun8i_property_present(out,"resets");
	return 0;
}

static int sun8i_map_syscon(stmmac_priv*priv,sun8i_glue*glue){
	of_node node;
	uint32_t phandle;
	uint64_t base,size;
	memory_map_flags flags={.num=MEM_FLAG_RW};
	if(of_read_u32(&priv->dev->of,"syscon",&phandle)<0)return ENODEV;
	if(of_find_node_by_phandle(&priv->dev->of,phandle,&node)!=0)return ENODEV;
	if(!of_get_reg(&node,0,&base,&size)||size<=glue->variant->syscon_reg)
		return ERANGE;
	glue->syscon_mapping_size=(size_t)round_up(size,PAGE_SIZE);
	glue->syscon_mapping=mm_map_kernel_phy_mem(
		(uintn_t)base,glue->syscon_mapping_size,MEM_MMIO,flags
	);
	if(!glue->syscon_mapping)return errno?:ENOMEM;
	glue->syscon=(uint8_t*)glue->syscon_mapping+glue->variant->syscon_reg;
	return 0;
}

static int sun8i_power_ephy(stmmac_priv*priv,sun8i_glue*glue,of_node*node){
	int r;
	memzero(&glue->phy_consumer,sizeof(glue->phy_consumer));
	glue->phy_consumer.of=*node;
	glue->phy_consumer.status=DEVICE_STARTED;
	glue->phy_consumer.parent=priv->dev;
	strlcpy(glue->phy_consumer.id,"sun8i-ephy",sizeof(glue->phy_consumer.id));
	glue->ephy_clock=clk_get_optional(&glue->phy_consumer,NULL);
	if(!glue->ephy_clock&&errno)return errno;
	if(glue->ephy_clock&&(r=clk_prepare_enable(glue->ephy_clock))!=0)return r;
	glue->ephy_reset=reset_control_get_optional(&glue->phy_consumer,NULL);
	if(!glue->ephy_reset&&errno){
		r=errno;
		goto fail_clock;
	}
	if(glue->ephy_reset&&(r=reset_control_reset(glue->ephy_reset))!=0)
		goto fail_reset;
	return 0;
fail_reset:
	reset_control_put(glue->ephy_reset);
	glue->ephy_reset=NULL;
fail_clock:
	if(glue->ephy_clock)clk_disable_unprepare(glue->ephy_clock);
	clk_put(glue->ephy_clock);
	glue->ephy_clock=NULL;
	return r;
}

int sun8i_teardown(stmmac_priv*priv){
	sun8i_glue*glue=priv?priv->glue:NULL;
	int first=0,r;
	if(!glue)return 0;
	if(glue->syscon)mmio_write32(glue->syscon,glue->syscon_saved);
	if(glue->ephy_reset&&(r=reset_control_assert(glue->ephy_reset))!=0)first=r;
	if(glue->supply_enabled){
		if((r=regulator_disable(glue->phy_supply))!=0){
			if(!first)first=r;
		}else glue->supply_enabled=false;
	}
	if(glue->syscon_mapping){
		r=mm_unmap_virt(glue->syscon_mapping,glue->syscon_mapping_size);
		if(r){
			if(!first)first=r;
		}else{
			glue->syscon_mapping=0;
			glue->syscon_mapping_size=0;
			glue->syscon=NULL;
		}
	}
	return first;
}

void sun8i_cleanup(stmmac_priv*priv){
	sun8i_glue*glue=priv?priv->glue:NULL;
	if(!glue)return;
	reset_control_put(glue->ephy_reset);
	if(glue->ephy_clock)clk_disable_unprepare(glue->ephy_clock);
	clk_put(glue->ephy_clock);
	regulator_put(glue->phy_supply);
	free(glue);
	priv->glue=NULL;
}

int sun8i_setup(stmmac_priv*priv){
	const sun8i_variant*variant=priv&&priv->plat?priv->plat->private:NULL;
	sun8i_glue*glue;
	of_node phy_node;
	char*mode_name;
	phy_interface_t mode;
	uint32_t value=0,delay;
	unsigned phy_addr=0;
	bool internal=false;
	int r;
	if(unlikely(!variant||!(glue=zalloc(sizeof(*glue)))))return ENOMEM;
	glue->variant=variant;
	priv->glue=glue;
	glue->phy_supply=regulator_get_optional(priv->dev,"phy");
	if(!glue->phy_supply&&errno!=ENODEV){
		r=errno;
		goto fail;
	}
	if(!glue->phy_supply)errno=0;
	else if((r=regulator_enable(glue->phy_supply))!=0)goto fail;
	else glue->supply_enabled=true;
	if((r=sun8i_map_syscon(priv,glue))!=0)goto fail;
	glue->syscon_saved=mmio_read32(glue->syscon);
	if(sun8i_get_phy_node(priv,&phy_node,&phy_addr,&internal)==0){
		glue->internal_phy=internal&&variant->internal_phy;
		if(glue->internal_phy&&(r=sun8i_power_ephy(priv,glue,&phy_node))!=0)
			goto fail;
	}
	mode_name=of_read_string(&priv->dev->of,"phy-mode",NULL);
	if(!mode_name)mode_name=of_read_string(&priv->dev->of,"phy-connection-type",NULL);
	mode=phy_interface_by_name(mode_name);
	free(mode_name);
	switch(mode){
		case PHY_INTERFACE_MODE_MII:
			if(!variant->mii){
				r=EINVAL;
				goto fail;
			}
			break;
		case PHY_INTERFACE_MODE_RMII:
			if(!variant->rmii){
				r=EINVAL;
				goto fail;
			}
			value|=SYSCON_RMII_EN|SYSCON_ETCS_EXT_GMII;
			break;
		case PHY_INTERFACE_MODE_RGMII:
		case PHY_INTERFACE_MODE_RGMII_ID:
		case PHY_INTERFACE_MODE_RGMII_RXID:
		case PHY_INTERFACE_MODE_RGMII_TXID:
			if(!variant->rgmii){
				r=EINVAL;
				goto fail;
			}
			value|=SYSCON_EPIT|SYSCON_ETCS_INT_GMII;
			break;
		default:r=EINVAL;goto fail;
	}
	if(of_read_u32(&priv->dev->of,"allwinner,tx-delay-ps",&delay)>=0){
		if(delay%100||delay/100>variant->tx_delay_max){
			r=EINVAL;
			goto fail;
		}
		value|=(delay/100)<<SYSCON_ETXDC_SHIFT;
	}
	if(of_read_u32(&priv->dev->of,"allwinner,rx-delay-ps",&delay)>=0){
		if(delay%100||delay/100>variant->rx_delay_max){
			r=EINVAL;
			goto fail;
		}
		value|=(delay/100)<<SYSCON_ERXDC_SHIFT;
	}
	if(variant->internal_phy){
		value|=H3_EPHY_CLK_SEL|(phy_addr<<H3_EPHY_ADDR_SHIFT);
		if(sun8i_property_present(&priv->dev->of,"allwinner,leds-active-low"))
			value|=H3_EPHY_LED_POL;
		if(glue->internal_phy)value|=H3_EPHY_SELECT;
		else value|=H3_EPHY_SHUTDOWN;
	}
	mmio_write32(glue->syscon,value);
	return 0;
fail:
	{
		int teardown=sun8i_teardown(priv);
		if(teardown)return teardown;
	}
	sun8i_cleanup(priv);
	return r;
}
