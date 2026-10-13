/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Realtek Ethernet PHY support, adapted from Linux realtek_main.c.
 */

#define TAG "realtek-phy"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<libfdt.h>
#include<linux/mii.h>
#include<kernel/net/phy.h>
#include"realtek-phy.h"

#define RTL8201F_IER_PAGE       0x07
#define RTL8201F_IER            0x13
#define RTL8201F_IER_MASK       (BIT(13)|BIT(12)|BIT(11))
#define RTL8201F_ISR            0x1e
#define RTL8201F_ISR_MASK       (BIT(15)|BIT(13)|BIT(11))

#define RTL821X_INER            0x12
#define RTL821X_INSR            0x13
#define RTL821X_PAGE            0x1f
#define RTL821X_EXT_PAGE        0x1e
#define RTL821X_SET_EXT_PAGE    0x07
#define RTL8211B_INER_INIT      0x6400
#define RTL8211E_INER_LINK      BIT(10)
#define RTL8211F_INER_LINK      BIT(4)
#define RTL8211F_INSR           0x1d

#define RTL8211E_RGMII_EXT_PAGE 0xa4
#define RTL8211E_RGMII_DELAY    0x1c
#define RTL8211E_CTRL_DELAY     BIT(13)
#define RTL8211E_TX_DELAY       BIT(12)
#define RTL8211E_RX_DELAY       BIT(11)
#define RTL8211E_DELAY_MASK     (BIT(13)|BIT(12)|BIT(11))

#define RTL8211F_PHYCR1         0x18
#define RTL8211F_PHYCR2         0x19
#define RTL8211F_ALDPS_MASK     (BIT(1)|BIT(2)|BIT(12))
#define RTL8211F_CLKOUT_EN      BIT(0)
#define RTL8211F_EEE_ENABLE     BIT(5)
#define RTL8211F_RGMII_PAGE     0xd08
#define RTL8211F_TXCR           0x11
#define RTL8211F_TX_DELAY       BIT(8)
#define RTL8211F_RXCR           0x15
#define RTL8211F_RX_DELAY       BIT(3)
#define RTL8211FVD_CLKOUT_PAGE  0xd05
#define RTL8211FVD_CLKOUT_REG   0x11
#define RTL8211FVD_CLKOUT_EN    BIT(8)

#define RTL822X_VEND1           30
#define RTL822X_VEND2           31
#define RTL822X_SERDES_OPTION   0x697a
#define RTL822X_SERDES_MASK     0x003f
#define RTL822X_SERDES_2500BX   2

#define RTL8221B_VEND2          31
#define RTL8221B_VEND2_INER     0xa4d2
#define RTL8221B_VEND2_INSR     0xa4d4
#define RTL8221B_INER_LINK      BIT(4)
#define RTL822X_VEND2_C22(_reg) (0xa400U+2U*(_reg))

#define RTL_PHYSR               0x1a
#define RTL_PHYSR_DUPLEX        BIT(3)
#define RTL_PHYSR_SPEED_MASK    (BIT(4)|BIT(5)|BIT(9)|BIT(10))
#define RTL8366RB_POWER_SAVE    0x15
#define RTL8366RB_POWER_SAVE_ON BIT(12)
#define RTL9000A_GINMR          0x14
#define RTL9000A_GINMR_LINK     BIT(4)

static bool rtl_of_has(phy_device*phydev,const char*name){
	fdt tree;
	if(!phydev||!(tree=of_node_get_fdt(&phydev->of_node)))return false;
	return fdt_getprop(tree,phydev->of_node.node,name,NULL)!=NULL;
}

static int rtl_paged_modify(
	phy_device*phydev,uint16_t page,uint16_t reg,uint16_t clear,uint16_t set
){
	int old,r,restore;
	if((old=phy_read(phydev,RTL821X_PAGE))<0)return old;
	if(old!=page&&(r=phy_write(phydev,RTL821X_PAGE,page))<0)return r;
	r=phy_modify(phydev,reg,clear,set);
	restore=old==page?0:phy_write(phydev,RTL821X_PAGE,(uint16_t)old);
	return r<0?r:restore;
}

static int rtl_ext_modify(
	phy_device*phydev,uint16_t ext_page,uint16_t reg,uint16_t clear,uint16_t set
){
	int old,r,restore;
	if((old=phy_read(phydev,RTL821X_PAGE))<0)return old;
	if((r=phy_write(phydev,RTL821X_PAGE,RTL821X_SET_EXT_PAGE))<0)return r;
	if((r=phy_write(phydev,RTL821X_EXT_PAGE,ext_page))>=0)
		r=phy_modify(phydev,reg,clear,set);
	restore=phy_write(phydev,RTL821X_PAGE,(uint16_t)old);
	return r<0?r:restore;
}

static void rtl_decode_status(phy_device*phydev,uint16_t status){
	phydev->duplex=(status&RTL_PHYSR_DUPLEX)?DUPLEX_FULL:DUPLEX_HALF;
	switch(status&RTL_PHYSR_SPEED_MASK){
		case 0x0000:phydev->speed=SPEED_10;break;
		case 0x0010:phydev->speed=SPEED_100;break;
		case 0x0020:phydev->speed=SPEED_1000;break;
		case 0x0200:phydev->speed=SPEED_10000;break;
		case 0x0210:phydev->speed=SPEED_2500;break;
		case 0x0220:phydev->speed=SPEED_5000;break;
		default:break;
	}
}

int rtl_read_status(phy_device*phydev){
	int r,status;
	if(phydev->is_c45)r=genphy_c45_read_status(phydev);
	else r=genphy_read_status(phydev);
	if(r<0||!phydev->link)return r;
	if(phydev->is_c45)status=phy_read_mmd(
		phydev,RTL822X_VEND2,RTL822X_VEND2_C22(RTL_PHYSR)
	);
	else status=phy_read(phydev,RTL_PHYSR);
	if(status<0)return status;
	rtl_decode_status(phydev,(uint16_t)status);
	return 0;
}

int rtl_soft_reset(phy_device*phydev){
	if(phydev->is_c45)
		return genphy_c45_soft_reset(phydev);
	return genphy_soft_reset(phydev);
}

int rtl_config_aneg(phy_device*phydev){
	int value,r;
	uint16_t set=0,mask=0x1180;
	if(phydev->is_c45)return genphy_c45_config_aneg(phydev);
	if((r=genphy_config_aneg(phydev))<0)return r;
	if(!(phydev->supported&(PHY_FEATURE_2500|PHY_FEATURE_5000|PHY_FEATURE_10000)))return 0;
	value=phy_read_mmd(phydev,RTL822X_VEND2,0xa5d4);
	if(value<0||value==0xffff)return 0;
	if(phydev->advertising&PHY_FEATURE_2500)set|=0x0080;
	if(phydev->advertising&PHY_FEATURE_5000)set|=0x0100;
	if(phydev->advertising&PHY_FEATURE_10000)set|=0x1000;
	return phy_modify_mmd(phydev,RTL822X_VEND2,0xa5d4,mask,set);
}

int rtl_detect_nbase_features(phy_device*phydev){
	int value=phy_read_mmd(phydev,RTL822X_VEND2,0xa616);
	uint64_t high=0;
	if(value<0||value==0xffff)return 0;
	if(value&0x2000)high|=PHY_FEATURE_2500;
	if(value&0x4000)high|=PHY_FEATURE_5000;
	if(value&0x0001)high|=PHY_FEATURE_10000;
	phydev->supported|=high;
	phydev->advertising|=high;
	return 0;
}

int rtl_known_nbase_features(phy_device*phydev){
	uint64_t high;
	if(!phydev||!phydev->drv)return -EINVAL;
	high=phydev->drv->features&
		(PHY_FEATURE_2500|PHY_FEATURE_5000|PHY_FEATURE_10000);
	phydev->supported|=high;
	phydev->advertising|=high;
	return 0;
}

int rtl8211_config_aneg(phy_device*phydev){
	int r=genphy_config_aneg(phydev);
	if(r<0)return r;
	if(!phydev->autoneg&&phydev->speed==SPEED_100){
		if((r=phy_write(phydev,0x17,0x2138))<0)return r;
		return phy_write(phydev,0x0e,0x0260);
	}
	if((r=phy_write(phydev,0x17,0x2108))<0)return r;
	return phy_write(phydev,0x0e,0x0000);
}

int rtl8211c_config_init(phy_device*phydev){
	return phy_modify(phydev,MII_CTRL1000,0,0x1800);
}

int rtl8211e_config_init(phy_device*phydev){
	uint16_t set;
	switch(phydev->interface){
		case PHY_INTERFACE_MODE_RGMII:
			set=RTL8211E_CTRL_DELAY;break;
		case PHY_INTERFACE_MODE_RGMII_ID:
			set=RTL8211E_CTRL_DELAY|RTL8211E_TX_DELAY|RTL8211E_RX_DELAY;break;
		case PHY_INTERFACE_MODE_RGMII_RXID:
			set=RTL8211E_CTRL_DELAY|RTL8211E_RX_DELAY;break;
		case PHY_INTERFACE_MODE_RGMII_TXID:
			set=RTL8211E_CTRL_DELAY|RTL8211E_TX_DELAY;break;
		default:return 0;
	}
	return rtl_ext_modify(
		phydev,RTL8211E_RGMII_EXT_PAGE,RTL8211E_RGMII_DELAY,
		RTL8211E_DELAY_MASK,set
	);
}

int rtl8211f_config_init(phy_device*phydev){
	uint16_t tx=0,rx=0;
	int r;
	switch(phydev->interface){
		case PHY_INTERFACE_MODE_RGMII:break;
		case PHY_INTERFACE_MODE_RGMII_ID:
			tx=RTL8211F_TX_DELAY;
			rx=RTL8211F_RX_DELAY;
			break;
		case PHY_INTERFACE_MODE_RGMII_RXID:rx=RTL8211F_RX_DELAY;break;
		case PHY_INTERFACE_MODE_RGMII_TXID:tx=RTL8211F_TX_DELAY;break;
		default:goto board_options;
	}
	if((r=rtl_paged_modify(
		phydev,RTL8211F_RGMII_PAGE,RTL8211F_TXCR,RTL8211F_TX_DELAY,tx
	))<0)return r;
	if((r=rtl_paged_modify(
		phydev,RTL8211F_RGMII_PAGE,RTL8211F_RXCR,RTL8211F_RX_DELAY,rx
	))<0)return r;
	board_options:
	if(rtl_of_has(phydev,"realtek,aldps-enable")&&(r=phy_modify(phydev,RTL8211F_PHYCR1,RTL8211F_ALDPS_MASK,RTL8211F_ALDPS_MASK))<0)return r;
	if((r=phy_modify(phydev,RTL8211F_PHYCR2,RTL8211F_EEE_ENABLE,0))<0)return r;
	if(rtl_of_has(phydev,"realtek,clkout-disable")){
		if(phydev->phy_id==RTL_8211FVD_PHYID)
			r=rtl_paged_modify(
				phydev,RTL8211FVD_CLKOUT_PAGE,RTL8211FVD_CLKOUT_REG,
				RTL8211FVD_CLKOUT_EN,0
			);
		else r=phy_modify(phydev,RTL8211F_PHYCR2,RTL8211F_CLKOUT_EN,0);
		if(r<0)return r;
	}
	return 0;
}

int rtl822x_config_init(phy_device*phydev){
	uint16_t mode=phydev->interface==PHY_INTERFACE_MODE_2500BASEX?
		RTL822X_SERDES_2500BX:0;
	int r=phy_read_mmd(phydev,RTL822X_VEND1,RTL822X_SERDES_OPTION);
	if(r<0)return r;
	return phy_write_mmd(
		phydev,RTL822X_VEND1,RTL822X_SERDES_OPTION,
		(uint16_t)((r&~RTL822X_SERDES_MASK)|mode)
	);
}

int rtl8366rb_config_init(phy_device*phydev){
	return phy_modify(
		phydev,RTL8366RB_POWER_SAVE,0,RTL8366RB_POWER_SAVE_ON
	);
}

int rtl9000a_config_init(phy_device*phydev){
	phydev->autoneg=false;
	phydev->speed=SPEED_100;
	phydev->duplex=DUPLEX_FULL;
	return 0;
}

int rtl9000a_read_status(phy_device*phydev){
	int bmsr;
	if((bmsr=phy_read(phydev,MII_BMSR))<0)return bmsr;
	if((bmsr=phy_read(phydev,MII_BMSR))<0)return bmsr;
	phydev->link=!!(bmsr&BMSR_LSTATUS);
	phydev->speed=phydev->link?SPEED_100:SPEED_UNKNOWN;
	phydev->duplex=phydev->link?DUPLEX_FULL:DUPLEX_UNKNOWN;
	return 0;
}

int rtl9000a_config_intr(phy_device*phydev,bool enable){
	int r;
	if((r=phy_read(phydev,RTL8211F_INSR))<0)return r;
	return rtl_paged_modify(
		phydev,0xa42,RTL9000A_GINMR,UINT16_MAX,
		enable?(uint16_t)~RTL9000A_GINMR_LINK:UINT16_MAX
	);
}

int rtl9000a_handle_interrupt(phy_device*phydev){
	int status=phy_read(phydev,RTL8211F_INSR);
	return status<0?status:!!(status&RTL8211F_INER_LINK);
}

int rtl8201_phy_config_intr(phy_device*phydev,bool enable){
	int r;
	if(enable){
		if((r=phy_read(phydev,RTL8201F_ISR))<0)return r;
		return rtl_paged_modify(
			phydev,RTL8201F_IER_PAGE,RTL8201F_IER,UINT16_MAX,
			RTL8201F_IER_MASK
		);
	}
	if((r=rtl_paged_modify(
		phydev,RTL8201F_IER_PAGE,RTL8201F_IER,UINT16_MAX,0
	))<0)return r;
	r=phy_read(phydev,RTL8201F_ISR);
	return r<0?r:0;
}

int rtl8201_phy_handle_interrupt(phy_device*phydev){
	int status=phy_read(phydev,RTL8201F_ISR);
	return status<0?status:!!(status&RTL8201F_ISR_MASK);
}

int rtl821x_phy_config_intr(phy_device*phydev,bool enable){
	uint16_t mask=phydev->phy_id==0x001cc912U?
		RTL8211B_INER_INIT:RTL8211E_INER_LINK;
	int r;
	if(enable){
		if((r=phy_read(phydev,RTL821X_INSR))<0)return r;
		return phy_write(phydev,RTL821X_INER,mask);
	}
	if((r=phy_write(phydev,RTL821X_INER,0))<0)return r;
	r=phy_read(phydev,RTL821X_INSR);
	return r<0?r:0;
}

int rtl821x_phy_handle_interrupt(phy_device*phydev){
	int status=phy_read(phydev,RTL821X_INSR);
	int enabled;
	if(status<0)return status;
	if((enabled=phy_read(phydev,RTL821X_INER))<0)return enabled;
	return !!(status&enabled);
}

int rtl8211f_phy_config_intr(phy_device*phydev,bool enable){
	int r;
	if(enable&&((r=phy_read(phydev,RTL8211F_INSR))<0))return r;
	r=rtl_paged_modify(
		phydev,0xa42,RTL821X_INER,UINT16_MAX,
		enable?RTL8211F_INER_LINK:0
	);
	if(r<0||enable)return r;
	r=phy_read(phydev,RTL8211F_INSR);
	return r<0?r:0;
}

int rtl8211f_phy_handle_interrupt(phy_device*phydev){
	int status=phy_read(phydev,RTL8211F_INSR);
	return status<0?status:!!(status&RTL8211F_INER_LINK);
}

int rtl8221b_phy_config_intr(phy_device*phydev,bool enable){
	int r;
	if(enable&&(r=phy_read_mmd(
		phydev,RTL8221B_VEND2,RTL8221B_VEND2_INSR
	))<0)return r;
	r=phy_read_mmd(phydev,RTL8221B_VEND2,RTL8221B_VEND2_INER);
	if(r<0)return r;
	r=phy_write_mmd(
		phydev,RTL8221B_VEND2,RTL8221B_VEND2_INER,
		(uint16_t)((r&~RTL8221B_INER_LINK)|
		(enable?RTL8221B_INER_LINK:0))
	);
	if(r<0||enable)return r;
	r=phy_read_mmd(phydev,RTL8221B_VEND2,RTL8221B_VEND2_INSR);
	return r<0?r:0;
}

int rtl8221b_phy_handle_interrupt(phy_device*phydev){
	int status=phy_read_mmd(phydev,RTL8221B_VEND2,RTL8221B_VEND2_INSR);
	return status<0?status:!!(status&RTL8221B_INER_LINK);
}
