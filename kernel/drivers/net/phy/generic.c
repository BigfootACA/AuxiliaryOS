/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Generic IEEE 802.3 Clause 22 and Clause 45 PHY support.
 */

#define TAG "genphy"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<linux/mii.h>
#include<kernel/log.h>
#include<kernel/net/phy.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>

#define MDIO_MMD_PCS    3
#define MDIO_MMD_AN     7

#define MDIO_CTRL1      0
#define MDIO_STAT1      1
#define MDIO_AN_STAT1   1
#define MDIO_AN_ADVERTISE 16
#define MDIO_AN_LPA       19
#define MDIO_AN_10GBT_CTRL 32
#define MDIO_AN_10GBT_STAT 33

#define MDIO_STAT1_LSTATUS       BMSR_LSTATUS
#define MDIO_AN_STAT1_COMPLETE   BMSR_ANEGCOMPLETE
#define MDIO_CTRL1_SPEEDSELEXT   (BMCR_SPEED1000|BMCR_SPEED100)
#define MDIO_CTRL1_SPEEDSEL      (MDIO_CTRL1_SPEEDSELEXT|0x003c)
#define MDIO_CTRL1_SPEED10G      (MDIO_CTRL1_SPEEDSELEXT|0x0000)
#define MDIO_CTRL1_SPEED2_5G     (MDIO_CTRL1_SPEEDSELEXT|0x0018)
#define MDIO_CTRL1_SPEED5G       (MDIO_CTRL1_SPEEDSELEXT|0x001c)
#define MDIO_CTRL1_SPEED1000     BMCR_SPEED1000
#define MDIO_CTRL1_SPEED100      BMCR_SPEED100
#define MDIO_DEVS_AN             BIT(MDIO_MMD_AN)
#define MDIO_AN_ADV_2_5G         0x0080
#define MDIO_AN_ADV_5G           0x0100
#define MDIO_AN_ADV_10G          0x1000
#define MDIO_AN_LPA_2_5G         0x0020
#define MDIO_AN_LPA_5G           0x0040
#define MDIO_AN_LPA_10G          0x0800

static bool genphy_clause22_match(phy_device*phydev){
	return phydev&&!phydev->is_c45;
}

static bool genphy_clause45_match(phy_device*phydev){
	return phydev&&phydev->is_c45;
}

static int genphy_clause45_probe(phy_device*phydev){
	if(!phydev||!phydev->drv)return -EINVAL;
	phydev->supported=phydev->drv->features;
	phydev->advertising=phydev->supported;
	return 0;
}

static int genphy_c45_link(phy_device*phydev){
	static const uint8_t link_mmds[]={MDIO_MMD_PMAPMD,MDIO_MMD_PCS};
	bool checked=false,link=true;
	for(unsigned i=0;i<ARRAYLEN(link_mmds);i++){
		int first,second;
		if(!(phydev->c45_devices&BIT(link_mmds[i])))continue;
		first=phy_read_mmd(phydev,link_mmds[i],MDIO_STAT1);
		if(first==-EOPNOTSUPP||first==0xffff)continue;
		if(first<0)return first;
		if((second=phy_read_mmd(phydev,link_mmds[i],MDIO_STAT1))<0)return second;
		checked=true;
		link&=!!(second&MDIO_STAT1_LSTATUS);
	}
	if(!checked)return -EOPNOTSUPP;
	phydev->link=link;
	return 0;
}

static int genphy_c45_speed(phy_device*phydev){
	int ctrl=phy_read_mmd(phydev,MDIO_MMD_PMAPMD,MDIO_CTRL1);
	if(ctrl<0)return ctrl;
	switch(ctrl&MDIO_CTRL1_SPEEDSEL){
		case MDIO_CTRL1_SPEED10G: phydev->speed=SPEED_10000;break;
		case MDIO_CTRL1_SPEED5G: phydev->speed=SPEED_5000;break;
		case MDIO_CTRL1_SPEED2_5G: phydev->speed=SPEED_2500;break;
		case MDIO_CTRL1_SPEED1000: phydev->speed=SPEED_1000;break;
		case MDIO_CTRL1_SPEED100: phydev->speed=SPEED_100;break;
		default: phydev->speed=SPEED_10;break;
	}
	phydev->duplex=DUPLEX_FULL;
	return 0;
}

int genphy_c45_read_status(phy_device*phydev){
	int r,an,adv,lpa,high_adv,high_lpa;
	if(!phydev)return -EINVAL;
	phydev->pause=false,phydev->asym_pause=false;
	if((r=genphy_c45_link(phydev))<0)return r;
	if(!phydev->link){
		phydev->speed=SPEED_UNKNOWN;
		phydev->duplex=DUPLEX_UNKNOWN;
		phydev->autoneg_complete=false;
		return 0;
	}
	if(!(phydev->c45_devices&MDIO_DEVS_AN)){
		phydev->autoneg=false;
		phydev->autoneg_complete=true;
		an=0;
	}else an=phy_read_mmd(phydev,MDIO_MMD_AN,MDIO_AN_STAT1);
	if((phydev->c45_devices&MDIO_DEVS_AN)&&an>=0){
		phydev->autoneg=true;
		phydev->autoneg_complete=!!(an&MDIO_AN_STAT1_COMPLETE);
	}else if((phydev->c45_devices&MDIO_DEVS_AN)&&an==-EOPNOTSUPP){
		phydev->autoneg=false;
		phydev->autoneg_complete=true;
	}else if(an<0)return an;
	if((r=genphy_c45_speed(phydev))<0)return r;
	if(!phydev->autoneg||!phydev->autoneg_complete)return 0;
	adv=phy_read_mmd(phydev,MDIO_MMD_AN,MDIO_AN_ADVERTISE);
	lpa=phy_read_mmd(phydev,MDIO_MMD_AN,MDIO_AN_LPA);
	high_adv=phy_read_mmd(phydev,MDIO_MMD_AN,MDIO_AN_10GBT_CTRL);
	high_lpa=phy_read_mmd(phydev,MDIO_MMD_AN,MDIO_AN_10GBT_STAT);
	if(high_adv>=0&&high_lpa>=0){
		if((high_adv&MDIO_AN_ADV_10G)&&(high_lpa&MDIO_AN_LPA_10G))
			phydev->speed=SPEED_10000;
		else if((high_adv&MDIO_AN_ADV_5G)&&(high_lpa&MDIO_AN_LPA_5G))
			phydev->speed=SPEED_5000;
		else if((high_adv&MDIO_AN_ADV_2_5G)&&
		        (high_lpa&MDIO_AN_LPA_2_5G))phydev->speed=SPEED_2500;
	}
	if(adv>=0&&lpa>=0){
		phydev->pause=!!((adv&ADVERTISE_PAUSE_CAP)&&
		                 (lpa&LPA_PAUSE_CAP));
		phydev->asym_pause=!!((adv&ADVERTISE_PAUSE_ASYM)&&
		                      (lpa&(LPA_PAUSE_CAP|LPA_PAUSE_ASYM)));
	}
	return 0;
}

int genphy_c45_config_aneg(phy_device*phydev){
	int ctrl,adv,high,r;
	if(!phydev)return -EINVAL;
	if(!phydev->autoneg){
		uint16_t speed;
		switch(phydev->speed){
			case SPEED_10:speed=0;break;
			case SPEED_100:speed=MDIO_CTRL1_SPEED100;break;
			case SPEED_1000:speed=MDIO_CTRL1_SPEED1000;break;
			case SPEED_2500:speed=MDIO_CTRL1_SPEED2_5G;break;
			case SPEED_5000:speed=MDIO_CTRL1_SPEED5G;break;
			case SPEED_10000:speed=MDIO_CTRL1_SPEED10G;break;
			default:return -EINVAL;
		}
		ctrl=phy_read_mmd(phydev,MDIO_MMD_PMAPMD,MDIO_CTRL1);
		if(ctrl<0)return ctrl;
		ctrl=(ctrl&~MDIO_CTRL1_SPEEDSEL)|speed|BMCR_FULLDPLX;
		return phy_write_mmd(
			phydev,MDIO_MMD_PMAPMD,MDIO_CTRL1,(uint16_t)ctrl
		);
	}
	if(!(phydev->c45_devices&MDIO_DEVS_AN))return 0;
	adv=ADVERTISE_CSMA;
	if(phydev->advertising&PHY_FEATURE_10)
		adv|=ADVERTISE_10HALF|ADVERTISE_10FULL;
	if(phydev->advertising&PHY_FEATURE_100)
		adv|=ADVERTISE_100HALF|ADVERTISE_100FULL;
	if(phydev->advertising&PHY_FEATURE_PAUSE)adv|=ADVERTISE_PAUSE_CAP;
	if(phydev->advertising&PHY_FEATURE_ASYM)adv|=ADVERTISE_PAUSE_ASYM;
	if((r=phy_write_mmd(
		phydev,MDIO_MMD_AN,MDIO_AN_ADVERTISE,(uint16_t)adv
	))<0)return r;
	high=0;
	if(phydev->advertising&PHY_FEATURE_2500)high|=MDIO_AN_ADV_2_5G;
	if(phydev->advertising&PHY_FEATURE_5000)high|=MDIO_AN_ADV_5G;
	if(phydev->advertising&PHY_FEATURE_10000)high|=MDIO_AN_ADV_10G;
	if((r=phy_write_mmd(
		phydev,MDIO_MMD_AN,MDIO_AN_10GBT_CTRL,(uint16_t)high
	))<0&&r!=-EOPNOTSUPP)return r;
	ctrl=phy_read_mmd(phydev,MDIO_MMD_AN,MDIO_CTRL1);
	if(ctrl<0)return ctrl;
	ctrl|=BMCR_ANENABLE|BMCR_ANRESTART;
	return phy_write_mmd(phydev,MDIO_MMD_AN,MDIO_CTRL1,(uint16_t)ctrl);
}

int genphy_c45_soft_reset(phy_device*phydev){
	int ctrl,r;
	if(!phydev)return -EINVAL;
	ctrl=phy_read_mmd(phydev,MDIO_MMD_PMAPMD,MDIO_CTRL1);
	if(ctrl<0)return ctrl;
	if((r=phy_write_mmd(
		phydev,MDIO_MMD_PMAPMD,MDIO_CTRL1,(uint16_t)(ctrl|BMCR_RESET)
	))<0)return r;
	for(unsigned i=0;i<500;i++){
		ctrl=phy_read_mmd(phydev,MDIO_MMD_PMAPMD,MDIO_CTRL1);
		if(ctrl<0)return ctrl;
		if(!(ctrl&BMCR_RESET))return 0;
		task_msleep(1);
	}
	return -ETIMEDOUT;
}

int genphy_c45_read_devices(phy_device*phydev,uint32_t*devices){
	int low,high;
	if(!phydev||!devices)return -EINVAL;
	low=phy_read_mmd(phydev,MDIO_MMD_PMAPMD,MDIO_DEVS1);
	if(low<0)return low;
	high=phy_read_mmd(phydev,MDIO_MMD_PMAPMD,MDIO_DEVS2);
	if(high<0)return high;
	*devices=(uint16_t)low|((uint32_t)(uint16_t)high<<16);
	return 0;
}

int genphy_suspend(phy_device*phydev){
	int value;
	if(!phydev)return -EINVAL;
	if(phydev->is_c45){
		value=phy_read_mmd(phydev,MDIO_MMD_PMAPMD,MDIO_CTRL1);
		if(value<0)return value;
		return phy_write_mmd(
			phydev,MDIO_MMD_PMAPMD,MDIO_CTRL1,
			(uint16_t)(value|BMCR_PDOWN)
		);
	}
	return phy_modify(phydev,MII_BMCR,0,BMCR_PDOWN);
}

int genphy_resume(phy_device*phydev){
	int value;
	if(!phydev)return -EINVAL;
	if(phydev->is_c45){
		value=phy_read_mmd(phydev,MDIO_MMD_PMAPMD,MDIO_CTRL1);
		if(value<0)return value;
		return phy_write_mmd(
			phydev,MDIO_MMD_PMAPMD,MDIO_CTRL1,
			(uint16_t)(value&~BMCR_PDOWN)
		);
	}
	return phy_modify(phydev,MII_BMCR,BMCR_PDOWN,0);
}

static phy_driver generic_clause22_driver={
	.name="Generic Clause 22 PHY",
	.match=genphy_clause22_match,
	.features=PHY_FEATURE_GBIT,
	.soft_reset=genphy_soft_reset,
	.config_aneg=genphy_config_aneg,
	.read_status=genphy_read_status,
	.suspend=genphy_suspend,
	.resume=genphy_resume,
};

/* Clause 45 discovery binds this fallback explicitly rather than by ID. */
static phy_driver generic_clause45_driver={
	.name="Generic Clause 45 PHY",
	.match=genphy_clause45_match,
	.features=PHY_FEATURE_10|PHY_FEATURE_100|PHY_FEATURE_1000|
		PHY_FEATURE_2500|PHY_FEATURE_5000|PHY_FEATURE_10000|
		PHY_FEATURE_PAUSE|PHY_FEATURE_ASYM,
	.probe=genphy_clause45_probe,
	.soft_reset=genphy_c45_soft_reset,
	.config_aneg=genphy_c45_config_aneg,
	.read_status=genphy_c45_read_status,
	.suspend=genphy_suspend,
	.resume=genphy_resume,
};

phy_driver*genphy_c45_driver(void){return &generic_clause45_driver;}

static void generic_phy_register(void){
	int r;
	if((r=phy_driver_register(&generic_clause22_driver))!=0&&r!=EEXIST)
		log_warn("register Clause 22 fallback failed: %d",r);
	if((r=phy_driver_register(&generic_clause45_driver))!=0&&r!=EEXIST)
		log_warn("register Clause 45 fallback failed: %d",r);
}
KERNEL_CONSTRUCTOR(generic_phy_register);
