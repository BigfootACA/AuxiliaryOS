/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Motorcomm YT8511/YT8521/YT8531/YT8531S/YT8821 PHY support.
 */

#define TAG "motorcomm-phy"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<libfdt.h>
#include<linux/mii.h>
#include<kernel/core/log.h>
#include<kernel/net/phy.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>

#define PHY_ID_YT8511   0x0000010aU
#define PHY_ID_YT8521   0x0000011aU
#define PHY_ID_YT8531   0x4f51e91bU
#define PHY_ID_YT8531S  0x4f51e91aU
#define PHY_ID_YT8821   0x4f51ea19U

#define YTPHY_SSR       0x11
#define YTPHY_SSR_SPEED_MASK   (BIT(15)|BIT(14)|BIT(9))
#define YTPHY_SSR_SPEED_10     0
#define YTPHY_SSR_SPEED_100    BIT(14)
#define YTPHY_SSR_SPEED_1000   BIT(15)
#define YTPHY_SSR_SPEED_10G    (BIT(15)|BIT(14))
#define YTPHY_SSR_SPEED_2500   BIT(9)
#define YTPHY_SSR_DUPLEX       BIT(13)
#define YTPHY_SSR_LINK         BIT(10)
#define YTPHY_SSR_TX_PAUSE     BIT(3)
#define YTPHY_SSR_RX_PAUSE     BIT(2)

#define YTPHY_IER       0x12
#define YTPHY_ISR       0x13
#define YTPHY_IRQ_LINK  (BIT(14)|BIT(13)|BIT(11)|BIT(10))
#define YTPHY_EXT_ADDR  0x1e
#define YTPHY_EXT_DATA  0x1f

#define YT8511_EXT_CLK_GATE    0x000c
#define YT8511_EXT_DELAY       0x000d
#define YT8511_EXT_SLEEP       0x0027
#define YT8511_CLK_125M        (BIT(2)|BIT(1))
#define YT8511_PLLON_SLEEP     BIT(14)
#define YT8511_RX_DELAY        BIT(0)
#define YT8511_GE_TX_DELAY_ON  (0xfU<<4)
#define YT8511_GE_TX_DELAY_OFF (0x2U<<4)
#define YT8511_FE_TX_DELAY_ON  (0xfU<<12)
#define YT8511_FE_TX_DELAY_OFF (0x2U<<12)

#define YT8521_CLOCK_GATING    0x000c
#define YT8521_RX_CLK_EN       BIT(12)
#define YT8521_SLEEP_CTRL      0x0027
#define YT8521_SLEEP_SW        BIT(15)
#define YT8521_SPACE_SELECT    0xa000
#define YT8521_SPACE_MASK      BIT(1)
#define YT8521_SPACE_UTP       0
#define YT8521_SPACE_FIBER     BIT(1)
#define YT8521_CHIP_CONFIG     0xa001
#define YT8521_CHIP_RESET      BIT(15)
#define YT8521_RXC_DELAY_EN    BIT(8)
#define YT8521_MODE_MASK       (BIT(2)|BIT(1)|BIT(0))
#define YT8521_RGMII_CONFIG    0xa003
#define YT8521_RX_DELAY_MASK   (0xfU<<10)
#define YT8521_FE_TX_MASK      (0xfU<<4)
#define YT8521_GE_TX_MASK      0xfU
#define YTPHY_SYNCE_CONFIG     0xa012

#define YT8521_SYNCE_EN        BIT(5)
#define YT8521_SYNCE_125M      BIT(3)
#define YT8521_SYNCE_SRC_MASK  (BIT(2)|BIT(1))
#define YT8531_SYNCE_EN        BIT(6)
#define YT8531_SYNCE_125M      BIT(4)
#define YT8531_SYNCE_SRC_MASK  (BIT(3)|BIT(2)|BIT(1))

#define YT8821_SERDES_CSR      0x0023
#define YT8821_SERDES_MASK     (BIT(15)|BIT(8))
#define YT8821_SERDES_SET      BIT(15)
#define YT8821_MODE_AUTO       0
#define YT8821_MODE_2500BX     1

typedef struct yt_tune{
	uint16_t reg;
	uint16_t clear;
	uint16_t set;
}yt_tune;

static const yt_tune yt8821_utp_tuning[]={
	{0x034e,0x80ff,0x8080},{0x04d2,0x00ff,0x0000},
	{0x04d3,0x00ff,0x0000},{0x0372,0x7f7f,0x5a3c},
	{0x0374,0x007f,0x006c},{0x0336,0x7f00,0x2a00},
	{0x0340,0x007f,0x0022},{0x036a,0xffff,0x8000},
	{0x04b3,0x7700,0x7700},{0x04b5,0x7700,0x2200},
	{0x0097,0xff00,0x3800},{0x0660,BIT(3),BIT(3)},
	{0x0450,0x00ff,0x00e9},{0x0466,0x7f7f,0x6464},
	{0x0467,0x7f7f,0x6464},{0x0468,0x7f7f,0x6464},
	{0x0469,0x7f7f,0x6464},
};

static bool yt_of_has(phy_device*phydev,const char*name){
	fdt tree;
	if(!phydev||!(tree=of_node_get_fdt(&phydev->of_node)))return false;
	return fdt_getprop(tree,phydev->of_node.node,name,NULL)!=NULL;
}

static int yt_ext_read(phy_device*phydev,uint16_t reg){
	int r;
	if((r=phy_write(phydev,YTPHY_EXT_ADDR,reg))<0)return r;
	return phy_read(phydev,YTPHY_EXT_DATA);
}

static int yt_ext_write(phy_device*phydev,uint16_t reg,uint16_t value){
	int r;
	if((r=phy_write(phydev,YTPHY_EXT_ADDR,reg))<0)return r;
	return phy_write(phydev,YTPHY_EXT_DATA,value);
}

static int yt_ext_modify(
	phy_device*phydev,uint16_t reg,uint16_t clear,uint16_t set
){
	int value=yt_ext_read(phydev,reg);
	if(value<0)return value;
	value=((uint16_t)value&~clear)|set;
	return yt_ext_write(phydev,reg,(uint16_t)value);
}

static int yt_set_space(phy_device*phydev,uint16_t space){
	return yt_ext_modify(
		phydev,YT8521_SPACE_SELECT,YT8521_SPACE_MASK,
		space&YT8521_SPACE_MASK
	);
}

static int yt_delay_value(
	phy_device*phydev,const char*property,bool rx,bool*extra
){
	uint32_t delay=1950;
	if(of_read_u32(&phydev->of_node,property,&delay)<0)delay=1950;
	*extra=false;
	if(rx&&delay>2250){
		delay-=1900;
		*extra=true;
	}
	if(delay>2250||delay%150)return 13;
	return (int)(delay/150);
}

static int yt8511_config_init(phy_device*phydev){
	uint16_t ge,fe;
	int r;
	switch(phydev->interface){
		case PHY_INTERFACE_MODE_RGMII:
			ge=YT8511_GE_TX_DELAY_OFF;
			fe=YT8511_FE_TX_DELAY_OFF;
			break;
		case PHY_INTERFACE_MODE_RGMII_RXID:
			ge=YT8511_RX_DELAY|YT8511_GE_TX_DELAY_OFF;
			fe=YT8511_FE_TX_DELAY_OFF;break;
		case PHY_INTERFACE_MODE_RGMII_TXID:
			ge=YT8511_GE_TX_DELAY_ON;
			fe=YT8511_FE_TX_DELAY_ON;
			break;
		case PHY_INTERFACE_MODE_RGMII_ID:
			ge=YT8511_RX_DELAY|YT8511_GE_TX_DELAY_ON;
			fe=YT8511_FE_TX_DELAY_ON;break;
		default:return -EOPNOTSUPP;
	}
	if((r=yt_ext_modify(
		phydev,YT8511_EXT_CLK_GATE,
		YT8511_RX_DELAY|YT8511_GE_TX_DELAY_ON,ge
	))<0)return r;
	if((r=yt_ext_modify(
		phydev,YT8511_EXT_CLK_GATE,0,YT8511_CLK_125M
	))<0)return r;
	if((r=yt_ext_modify(
		phydev,YT8511_EXT_DELAY,YT8511_FE_TX_DELAY_ON,fe
	))<0)return r;
	return yt_ext_modify(
		phydev,YT8511_EXT_SLEEP,0,YT8511_PLLON_SLEEP
	);
}

static int yt_config_clock_output(phy_device*phydev,bool yt8531){
	uint32_t frequency=0;
	uint16_t mask,set=0;
	(void)of_read_u32(
		&phydev->of_node,"motorcomm,clk-out-frequency-hz",&frequency
	);
	if(yt8531){
		mask=YT8531_SYNCE_EN|YT8531_SYNCE_125M|YT8531_SYNCE_SRC_MASK;
		if(frequency==25000000)
			set=YT8531_SYNCE_EN|(4U<<1);
		else if(frequency==125000000)
			set=YT8531_SYNCE_EN|YT8531_SYNCE_125M;
	}else{
		mask=YT8521_SYNCE_EN|YT8521_SYNCE_125M|YT8521_SYNCE_SRC_MASK;
		if(frequency==25000000)
			set=YT8521_SYNCE_EN|(3U<<1);
		else if(frequency==125000000)
			set=YT8521_SYNCE_EN|YT8521_SYNCE_125M;
	}
	if(frequency&&frequency!=25000000&&frequency!=125000000)return -EINVAL;
	return yt_ext_modify(phydev,YTPHY_SYNCE_CONFIG,mask,set);
}

static int yt_rgmii_config(phy_device*phydev){
	uint16_t set=0;
	bool rx_extra=false,unused=false;
	int rx=yt_delay_value(phydev,"rx-internal-delay-ps",true,&rx_extra);
	int tx=yt_delay_value(phydev,"tx-internal-delay-ps",false,&unused);
	int r;
	switch(phydev->interface){
		case PHY_INTERFACE_MODE_RGMII:rx_extra=false;break;
		case PHY_INTERFACE_MODE_RGMII_RXID:set=(uint16_t)(rx<<10);break;
		case PHY_INTERFACE_MODE_RGMII_TXID:
			rx_extra=false;
			set=(uint16_t)tx;
			break;
		case PHY_INTERFACE_MODE_RGMII_ID:
			set=(uint16_t)((rx<<10)|tx);break;
		case PHY_INTERFACE_MODE_GMII:
			return phydev->phy_id==PHY_ID_YT8531S?0:-EOPNOTSUPP;
		case PHY_INTERFACE_MODE_SGMII:return 0;
		default:return -EOPNOTSUPP;
	}
	if((r=yt_ext_modify(
		phydev,YT8521_CHIP_CONFIG,YT8521_RXC_DELAY_EN,
		rx_extra?YT8521_RXC_DELAY_EN:0
	))<0)return r;
	return yt_ext_modify(
		phydev,YT8521_RGMII_CONFIG,
		YT8521_RX_DELAY_MASK|YT8521_GE_TX_MASK,set
	);
}

static int yt8521_config_init(phy_device*phydev){
	int r;
	if((r=yt_set_space(phydev,YT8521_SPACE_UTP))<0)return r;
	if((r=yt_rgmii_config(phydev))<0)return r;
	if(yt_of_has(phydev,"motorcomm,auto-sleep-disabled")&&(r=yt_ext_modify(phydev,YT8521_SLEEP_CTRL,YT8521_SLEEP_SW,0))<0)return r;
	if(yt_of_has(phydev,"motorcomm,keep-pll-enabled")&&(r=yt_ext_modify(phydev,YT8521_CLOCK_GATING,YT8521_RX_CLK_EN,0))<0)return r;
	return yt_config_clock_output(
		phydev,phydev->phy_id==PHY_ID_YT8531||
		phydev->phy_id==PHY_ID_YT8531S
	);
}

static void yt_decode_status(phy_device*phydev,uint16_t status,bool fiber){
	phydev->link=!!(status&YTPHY_SSR_LINK);
	if(!phydev->link){
		phydev->speed=SPEED_UNKNOWN;
		phydev->duplex=DUPLEX_UNKNOWN;
		return;
	}
	phydev->duplex=fiber?DUPLEX_FULL:
		((status&YTPHY_SSR_DUPLEX)?DUPLEX_FULL:DUPLEX_HALF);
	switch(status&YTPHY_SSR_SPEED_MASK){
		case YTPHY_SSR_SPEED_10:phydev->speed=SPEED_10;break;
		case YTPHY_SSR_SPEED_100:phydev->speed=SPEED_100;break;
		case YTPHY_SSR_SPEED_1000:phydev->speed=SPEED_1000;break;
		case YTPHY_SSR_SPEED_2500:phydev->speed=SPEED_2500;break;
		case YTPHY_SSR_SPEED_10G:phydev->speed=SPEED_10000;break;
		default:phydev->speed=SPEED_UNKNOWN;break;
	}
	phydev->pause=!!(status&YTPHY_SSR_RX_PAUSE);
	phydev->asym_pause=!!((status&YTPHY_SSR_RX_PAUSE)!=(status&YTPHY_SSR_TX_PAUSE));
}

static int yt8521_read_status(phy_device*phydev){
	int old,status,r;
	if((old=yt_ext_read(phydev,YT8521_SPACE_SELECT))<0)return old;
	if((r=yt_set_space(phydev,YT8521_SPACE_UTP))<0)return r;
	if((r=genphy_read_status(phydev))<0)goto restore;
	if((status=phy_read(phydev,YTPHY_SSR))<0){
		r=status;
		goto restore;
	}
	yt_decode_status(phydev,(uint16_t)status,false);
	if(!phydev->link&&phydev->phy_id!=PHY_ID_YT8531){
		if((r=yt_set_space(phydev,YT8521_SPACE_FIBER))<0)goto restore;
		if((status=phy_read(phydev,YTPHY_SSR))<0){
			r=status;
			goto restore;
		}
		yt_decode_status(phydev,(uint16_t)status,true);
	}
	r=0;
	restore:
	if(yt_set_space(phydev,(uint16_t)old)<0&&r==0)r=-EIO;
	return r;
}

static int yt8521_soft_reset(phy_device*phydev){
	int old,r=0;
	if((old=yt_ext_read(phydev,YT8521_SPACE_SELECT))<0)return old;
	for(unsigned i=0;i<2;i++){
		if(i&&phydev->phy_id==PHY_ID_YT8531)break;
		if((r=yt_set_space(
			phydev,i?YT8521_SPACE_FIBER:YT8521_SPACE_UTP
		))<0)break;
		if((r=phy_modify(phydev,MII_BMCR,0,BMCR_RESET))<0)break;
		for(unsigned retry=0;retry<500;retry++){
			int value=phy_read(phydev,MII_BMCR);
			if(value<0){
				r=value;
				break;
			}
			if(!(value&BMCR_RESET)){
				r=0;
				break;
			}
			if(retry==499)r=-ETIMEDOUT;
			task_msleep(1);
		}
		if(r<0)break;
	}
	if(yt_set_space(phydev,(uint16_t)old)<0&&r==0)r=-EIO;
	return r;
}

static int yt8821_config_init(phy_device*phydev){
	uint16_t mode=phydev->interface==PHY_INTERFACE_MODE_2500BASEX?
		YT8821_MODE_2500BX:YT8821_MODE_AUTO;
	int r,saved;
	if((r=yt_ext_modify(
		phydev,YT8521_CHIP_CONFIG,YT8521_MODE_MASK,mode
	))<0)return r;
	if((r=yt_set_space(phydev,YT8521_SPACE_FIBER))<0)return r;
	if((r=phy_modify(phydev,MII_BMCR,BMCR_ANENABLE,0))<0)return r;
	if((r=yt_ext_modify(
		phydev,YT8821_SERDES_CSR,YT8821_SERDES_MASK,YT8821_SERDES_SET
	))<0)return r;
	if((r=yt_set_space(phydev,YT8521_SPACE_UTP))<0)return r;
	for(unsigned i=0;i<ARRAYLEN(yt8821_utp_tuning);i++)
		if((r=yt_ext_modify(
			phydev,yt8821_utp_tuning[i].reg,
			yt8821_utp_tuning[i].clear,yt8821_utp_tuning[i].set
		))<0)return r;
	if((saved=yt_ext_read(phydev,0x0056))<0)return saved;
	if((r=yt_ext_modify(phydev,0x0056,0x001f,0))<0)return r;
	if((r=yt_ext_write(phydev,0x0056,(uint16_t)saved))<0)return r;
	if((r=yt_ext_modify(
		phydev,YT8521_SLEEP_CTRL,YT8521_SLEEP_SW,0
	))<0)return r;
	return yt_ext_modify(
		phydev,YT8521_CHIP_CONFIG,YT8521_CHIP_RESET,0
	);
}

static int yt8821_probe(phy_device*phydev){
	if(!phydev)return -EINVAL;
	phydev->supported|=PHY_FEATURE_2500;
	phydev->advertising|=PHY_FEATURE_2500;
	return 0;
}

static int yt8821_config_aneg(phy_device*phydev){
	int r,value;
	if((r=genphy_config_aneg(phydev))<0)return r;
	value=phy_read_mmd(phydev,7,32);
	if(value<0||value==0xffff)return r;
	return phy_modify_mmd(
		phydev,7,32,0x0080,
		(phydev->advertising&PHY_FEATURE_2500)?0x0080:0
	);
}

static int yt8821_soft_reset(phy_device*phydev){
	return yt_ext_modify(
		phydev,YT8521_CHIP_CONFIG,YT8521_CHIP_RESET,0
	);
}

static int yt_power(phy_device*phydev,bool down){
	int old,r=0;
	if(phydev->phy_id==PHY_ID_YT8511||phydev->phy_id==PHY_ID_YT8531)
		return phy_modify(
			phydev,MII_BMCR,BMCR_PDOWN,down?BMCR_PDOWN:0
		);
	if((old=yt_ext_read(phydev,YT8521_SPACE_SELECT))<0)return old;
	for(unsigned i=0;i<2;i++){
		if((r=yt_set_space(
			phydev,i?YT8521_SPACE_FIBER:YT8521_SPACE_UTP
		))<0)break;
		if((r=phy_modify(
			phydev,MII_BMCR,BMCR_PDOWN,down?BMCR_PDOWN:0
		))<0)break;
	}
	if(yt_set_space(phydev,(uint16_t)old)<0&&r==0)r=-EIO;
	return r;
}

static int yt_suspend(phy_device*phydev){
	return yt_power(phydev,true);
}

static int yt_resume(phy_device*phydev){
	int r;
	if(phydev->phy_id!=PHY_ID_YT8511&&(r=yt_ext_modify(phydev,YT8521_SLEEP_CTRL,YT8521_SLEEP_SW,0))<0)return r;
	return yt_power(phydev,false);
}

int motorcomm_phy_config_intr(phy_device*phydev,bool enable){
	int r;
	if(enable){
		if((r=phy_read(phydev,YTPHY_ISR))<0)return r;
		return phy_modify(phydev,YTPHY_IER,YTPHY_IRQ_LINK,YTPHY_IRQ_LINK);
	}
	if((r=phy_modify(phydev,YTPHY_IER,YTPHY_IRQ_LINK,0))<0)return r;
	r=phy_read(phydev,YTPHY_ISR);
	return r<0?r:0;
}

int motorcomm_phy_handle_interrupt(phy_device*phydev){
	int status=phy_read(phydev,YTPHY_ISR);
	return status<0?status:!!(status&YTPHY_IRQ_LINK);
}

#define YT_DRIVER(_var,_name,_id,_features,_reset,_init,_aneg,_status) \
	static phy_driver _var={ \
		.name=_name, \
		.phy_id=_id, \
		.phy_id_mask=UINT32_MAX, \
		.features=_features, \
		.soft_reset=_reset, \
		.config_init=_init, \
		.config_aneg=_aneg, \
		.read_status=_status, \
		.suspend=yt_suspend, \
		.resume=yt_resume, \
	}

YT_DRIVER(yt8511,"YT8511 Gigabit Ethernet",PHY_ID_YT8511,PHY_FEATURE_GBIT,NULL,yt8511_config_init,NULL,NULL);
YT_DRIVER(yt8521,"YT8521 Gigabit Ethernet",PHY_ID_YT8521,PHY_FEATURE_GBIT,yt8521_soft_reset,yt8521_config_init,genphy_config_aneg,yt8521_read_status);
YT_DRIVER(yt8531,"YT8531 Gigabit Ethernet",PHY_ID_YT8531,PHY_FEATURE_GBIT,genphy_soft_reset,yt8521_config_init,genphy_config_aneg,yt8521_read_status);
YT_DRIVER(yt8531s,"YT8531S Gigabit Ethernet",PHY_ID_YT8531S,PHY_FEATURE_GBIT,yt8521_soft_reset,yt8521_config_init,genphy_config_aneg,yt8521_read_status);
YT_DRIVER(
	yt8821,"YT8821 2.5Gbps PHY",PHY_ID_YT8821,PHY_FEATURE_GBIT|PHY_FEATURE_2500,
	yt8821_soft_reset,yt8821_config_init,yt8821_config_aneg,yt8521_read_status
);

static phy_driver*const motorcomm_drivers[]={
	&yt8511,&yt8521,&yt8531,&yt8531s,&yt8821,
};

static void motorcomm_phy_register(void){
	int r;
	for(unsigned i=0;i<ARRAYLEN(motorcomm_drivers);i++){
		if(motorcomm_drivers[i]->phy_id==PHY_ID_YT8821)
			motorcomm_drivers[i]->probe=yt8821_probe;
		motorcomm_drivers[i]->config_intr=motorcomm_phy_config_intr;
		motorcomm_drivers[i]->handle_interrupt=
			motorcomm_phy_handle_interrupt;
		if((r=phy_driver_register(motorcomm_drivers[i]))!=0&&r!=EEXIST)
			log_warn("register %s failed: %d",motorcomm_drivers[i]->name,r);
	}
}
KERNEL_CONSTRUCTOR(motorcomm_phy_register);
