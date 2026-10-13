/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * X-Powers AC300 Ethernet PHY, adapted from Linux drivers/net/phy/ac300.c.
 */

#define TAG "ac300-phy"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<linux/mii.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/task.h>
#include<kernel/net/mdio.h>
#include<kernel/net/phy.h>
#include<kernel/soc/clock.h>
#include<kernel/storage/eeprom.h>

#define AC300_EPHY_ID                   0x00441400U
#define AC300_EPHY_ID_MASK              0x0ffffff0U
#define AC300_TOP_ID                    0xc0000000U
#define AC300_TOP_ID_MASK               UINT32_MAX
#define AC300_PAGE_SELECT               0x1f
#define AC300_CALIBRATION_MASK          0xf000U
#define AC300_CALIBRATION_SHIFT         12U

typedef struct ac300_priv{
	phy_device*top;
	clk*clock;
	uint16_t calibration;
	bool clock_enabled;
	bool top_owned;
}ac300_priv;

static phy_driver ac300_top_driver;

static int ac300_page(phy_device*phydev,unsigned page){
	return phy_write(phydev,AC300_PAGE_SELECT,(uint16_t)(page<<8));
}

static int ac300_enable(phy_device*phydev){
	int r;
	if((r=phy_write(phydev,0x00,0x1f83))<0)return r;
	if((r=phy_write(phydev,0x00,0x1fb7))<0)return r;
	if((r=phy_write(phydev,0x05,0xa819))<0)return r;
	return phy_write(phydev,0x06,0x0000);
}

static int ac300_disable(phy_device*phydev){
	int r;
	if((r=phy_write(phydev,0x00,0x1f40))<0)return r;
	if((r=phy_write(phydev,0x05,0xa800))<0)return r;
	return phy_write(phydev,0x06,0x0001);
}

static int ac300_disable_intelligent_eee(phy_device*phydev){
	int r;
	if((r=ac300_page(phydev,1))<0)return r;
	return phy_modify(phydev,0x17,BIT(3),0);
}

static int ac300_disable_8023az(phy_device*phydev){
	int value,r;
	if((r=ac300_page(phydev,0))<0)return r;
	if((r=phy_write(phydev,0x0d,0x0007))<0)return r;
	if((r=phy_write(phydev,0x0e,0x003c))<0)return r;
	if((r=phy_write(phydev,0x0d,BIT(14)|0x0007))<0)return r;
	if((value=phy_read(phydev,0x0e))<0)return value;
	value&=~BIT(1);
	if((r=phy_write(phydev,0x0d,0x0007))<0)return r;
	if((r=phy_write(phydev,0x0e,0x003c))<0)return r;
	if((r=phy_write(phydev,0x0d,BIT(14)|0x0007))<0)return r;
	if((r=phy_write(phydev,0x0e,(uint16_t)value))<0)return r;
	if((r=ac300_page(phydev,2))<0)return r;
	return phy_write(phydev,0x18,0x0000);
}

static int ac300_config_default(phy_device*phydev){
	int r;
	if((r=ac300_page(phydev,1))<0)return r;
	if((r=phy_write(phydev,0x12,0x4824))<0)return r;
	if((r=ac300_page(phydev,2))<0)return r;
	if((r=phy_write(phydev,0x18,0x0000))<0)return r;
	if((r=ac300_page(phydev,6))<0)return r;
	if((r=phy_write(phydev,0x14,0x708b))<0)return r;
	if((r=phy_write(phydev,0x13,0xf000))<0)return r;
	if((r=phy_write(phydev,0x15,0x1530))<0)return r;
	if((r=ac300_page(phydev,8))<0)return r;
	return phy_write(phydev,0x18,0x00bc);
}

static int ac300_config_fixed(phy_device*phydev){
	int r;
	if((r=ac300_page(phydev,1))<0)return r;
	if((r=phy_write(phydev,0x12,0x4824))<0)return r;
	if((r=ac300_page(phydev,2))<0)return r;
	if((r=phy_write(phydev,0x18,0x0000))<0)return r;
	if((r=ac300_page(phydev,6))<0)return r;
	if((r=phy_write(phydev,0x14,0x7809))<0)return r;
	if((r=phy_write(phydev,0x13,0xf000))<0)return r;
	if((r=phy_write(phydev,0x10,0x5523))<0)return r;
	if((r=phy_write(phydev,0x15,0x3533))<0)return r;
	if((r=ac300_page(phydev,8))<0)return r;
	if((r=phy_write(phydev,0x1d,0x0844))<0)return r;
	return phy_write(phydev,0x18,0x00bc);
}

static int ac300_config_calibration(phy_device*phydev,uint16_t calibration){
	int value=phy_read(phydev,0x06);
	uint16_t setting;
	if(value<0)return value;
	setting=(uint16_t)((3U+calibration)&0x0fU)<<AC300_CALIBRATION_SHIFT;
	value=((uint16_t)value&~AC300_CALIBRATION_MASK)|setting;
	return phy_write(phydev,0x06,(uint16_t)value);
}

static int ac300_init(phy_device*phydev,uint16_t calibration){
	int value,r;
	if((r=ac300_enable(phydev))<0)return r;
	task_msleep(100);
	if((r=ac300_config_calibration(phydev,calibration))<0)return r;
	if(calibration&BIT(9))r=ac300_config_fixed(phydev);
	else r=ac300_config_default(phydev);
	if(r<0)return r;
	if((r=ac300_disable_intelligent_eee(phydev))<0)return r;
	if((r=ac300_disable_8023az(phydev))<0)return r;
	if((r=ac300_page(phydev,0))<0)return r;
	if((value=phy_read(phydev,0x06))<0)return value;
	if((r=phy_write(phydev,0x06,(uint16_t)(value|BIT(11)|BIT(1))))<0)return r;
	return phy_modify(phydev,0x13,0,BIT(12));
}

static phy_device*ac300_find_top(phy_device*phydev){
	phy_device*top;
	of_node node;
	uint32_t phandle;
	if(of_read_u32(&phydev->of_node,"phy-top-handle",&phandle)<0||!phandle){
		SETERR(ENODEV);
		return NULL;
	}
	if(of_find_node_by_phandle(&phydev->of_node,phandle,&node)!=0){
		SETERR(ENODEV);
		return NULL;
	}
	top=mdiobus_find_phy_by_node_on_bus(phydev->bus,&node);
	if(!top){
		SETERR(EPROBE_DEFER);
		return NULL;
	}
	if((top->phy_id&AC300_TOP_ID_MASK)!=(AC300_TOP_ID&AC300_TOP_ID_MASK)){
		phy_device_put(top);
		SETERR(ENODEV);
		return NULL;
	}
	return top;
}

static void ac300_release(ac300_priv*priv,phy_device*phydev){
	if(!priv)return;
	if(phydev)(void)ac300_disable(phydev);
	if(priv->clock&&priv->top&&priv->top!=phydev)(void)ac300_disable(priv->top);
	if(priv->clock){
		if(priv->clock_enabled)clk_disable_unprepare(priv->clock);
		clk_put(priv->clock);
	}
	if(priv->top_owned)phy_device_put(priv->top);
	free(priv);
}

static int ac300_prepare_top(ac300_priv*priv,phy_device*top,bool initialize){
	int r;
	priv->top=top;
	errno=0;
	priv->clock=clk_get_optional(top->dev,NULL);
	if(!priv->clock&&errno)return -errno;
	if(priv->clock){
		if((r=clk_prepare_enable(priv->clock))!=0)return -r;
		priv->clock_enabled=true;
	}
	if((r=nvmem_cell_read_u16(top->dev,"calibration",&priv->calibration))!=0)return -r;
	if(initialize)return ac300_init(top,priv->calibration);
	return 0;
}

static int ac300_top_probe(phy_device*phydev){
	ac300_priv*priv;
	int r;
	if(unlikely(!phydev||!phydev->dev))return -EINVAL;
	if(unlikely(!(priv=zalloc(sizeof(*priv)))))return -ENOMEM;
	if((r=ac300_prepare_top(priv,phydev,true))<0){
		ac300_release(priv,NULL);
		return r;
	}
	phydev->private=priv;
	return 0;
}

static int ac300_ephy_probe(phy_device*phydev){
	ac300_priv*priv;
	ac300_priv*top_priv;
	phy_device*top;
	int r;
	if(unlikely(!phydev||!phydev->dev))return -EINVAL;
	if(!(top=ac300_find_top(phydev)))return -(errno?:EPROBE_DEFER);
	if(unlikely(!(priv=zalloc(sizeof(*priv))))){
		phy_device_put(top);
		return -ENOMEM;
	}
	priv->top=top;
	priv->top_owned=true;
	if((r=mutex_lock(&top->lock))!=0){
		ac300_release(priv,NULL);
		return -r;
	}
	top_priv=top->drv==&ac300_top_driver?top->private:NULL;
	if(top_priv){
		priv->top=top;
		priv->calibration=top_priv->calibration;
		r=0;
	}else r=ac300_prepare_top(priv,top,true);
	mutex_unlock(&top->lock);
	if(r<0){
		ac300_release(priv,NULL);
		return r;
	}
	phydev->private=priv;
	return 0;
}

static int ac300_config_init(phy_device*phydev){
	ac300_priv*priv=phydev?phydev->private:NULL;
	if(unlikely(!priv))return -EINVAL;
	return ac300_init(phydev,priv->calibration);
}

static void ac300_remove(phy_device*phydev){
	ac300_priv*priv=phydev?phydev->private:NULL;
	if(!phydev)return;
	phydev->private=NULL;
	ac300_release(priv,phydev);
}

static phy_driver ac300_ephy_driver={
	.name="X-Powers AC300 EPHY",
	.phy_id=AC300_EPHY_ID,
	.phy_id_mask=AC300_EPHY_ID_MASK,
	.features=PHY_FEATURE_10|PHY_FEATURE_100|PHY_FEATURE_PAUSE|PHY_FEATURE_ASYM,
	.probe=ac300_ephy_probe,
	.remove=ac300_remove,
	.soft_reset=genphy_soft_reset,
	.config_init=ac300_config_init,
	.config_aneg=genphy_config_aneg,
	.read_status=genphy_read_status,
	.suspend=genphy_suspend,
	.resume=genphy_resume,
};

static phy_driver ac300_top_driver={
	.name="X-Powers AC300 TOP",
	.phy_id=AC300_TOP_ID,
	.phy_id_mask=AC300_TOP_ID_MASK,
	.features=PHY_FEATURE_10|PHY_FEATURE_100,
	.probe=ac300_top_probe,
	.remove=ac300_remove,
	.soft_reset=genphy_soft_reset,
	.suspend=ac300_disable,
	.resume=ac300_enable,
};

static void ac300_register(void){
	int r;
	if((r=phy_driver_register(&ac300_ephy_driver))!=0&&r!=EEXIST)log_warn("register AC300 EPHY failed: %d",r);
	if((r=phy_driver_register(&ac300_top_driver))!=0&&r!=EEXIST)log_warn("register AC300 TOP failed: %d",r);
}

KERNEL_CONSTRUCTOR(ac300_register);
