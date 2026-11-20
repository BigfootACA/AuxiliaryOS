// SPDX-License-Identifier: GPL-2.0
/* Based on Linux dwmac-tc956x.c and pcs-xpcs.c. */
/* Copyright 2026 RISCstar Solutions; Copyright 2020 Synopsys. */
#include "tc956x.h"
#include<linux/mii.h>
#include<platform.h>

int tc956x_mac_select(phy_interface_t interface,int speed,uint32_t*select,uint32_t*rate){
	if(!select||!rate)return EINVAL;
	*rate=0;
	if(interface==PHY_INTERFACE_MODE_USXGMII){
		switch(speed){
			case SPEED_10000:*select=8;break;
			case SPEED_5000:*select=9;break;
			case SPEED_2500:*select=11;break;
			case SPEED_1000:*select=8;*rate=1;break;
			case SPEED_100:*select=9;*rate=3;break;
			case SPEED_10:*select=9;*rate=7;break;
			default:return ENOTSUP;
		}
	}else if(interface==PHY_INTERFACE_MODE_2500BASEX&&speed==SPEED_2500)*select=4;
	else if(interface==PHY_INTERFACE_MODE_1000BASEX&&speed==SPEED_1000)*select=5;
	else if(interface==PHY_INTERFACE_MODE_SGMII){
		switch(speed){
			case SPEED_1000:*select=5;break;
			case SPEED_100:*select=6;break;
			case SPEED_10:*select=7;break;
			default:return ENOTSUP;
		}
	}else return ENOTSUP;
	return 0;
}

static int tc956x_control(struct tc956x_mac*mac,bool reset,bool set,unsigned bit){
	return tc956x_reset_clock_set(mac->lease.function,reset,!mac->res->mac_id,set,bit);
}

static int tc956x_speed(struct tc956x_mac*mac,phy_interface_t interface,int speed){
	uint32_t select,rate;
	unsigned shift=mac->res->mac_id?24:16;
	int r=tc956x_mac_select(interface,speed,&select,&rate);
	if(r)return r;
	r=regmap_update_bits(mac->res->sfr,mac->res->emac_ctl_offset,0x17f,
		BIT(8)|BIT(4)|select);
	if(!r)r=regmap_update_bits(mac->res->sfr,0x1800,7U<<shift,rate<<shift);
	return r;
}

static int tc956x_pma(struct tc956x_mac*mac){
	uint8_t*base=mac->port+TC956X_PMA;
	uint64_t start;
	int r;
	if((r=tc956x_control(mac,true,true,MAC_RESET_PMA))!=0)return r;
	mmio_write32(base+0x1b8,0);
	for(unsigned i=0;i<5;i++){
		mmio_write32(base+0x1080+i*0x14,0);
		mmio_write32(base+0x1090+i*0x14,0);
		mmio_write32(base+0x1888+i*8,(0xf7U<<9)|BIT(8)|4);
	}
	if((r=tc956x_control(mac,true,false,MAC_RESET_PMA))!=0)return r;
	start=timer_read_milliseconds();
	do{
		uint32_t value=mmio_read32(base+0x168);
		if(value==UINT32_MAX)return EIO;
		if(value&BIT(0))return 0;
		cpu_relax();
	}while(timer_read_milliseconds()-start<100);
	return ETIMEDOUT;
}

int tc956x_port_disable(struct tc956x_mac*mac){
	const unsigned resets[]={MAC_RESET_MAC,MAC_RESET_PMA,MAC_RESET_XPCS};
	const unsigned clocks[]={MAC_CLOCK_ALL,MAC_CLOCK_RX,MAC_CLOCK_TX,
		MAC_CLOCK_125M,MAC_CLOCK_312_5M};
	int r;
	if(!mac->dirty)return 0;
	for(unsigned i=0;i<ARRAYLEN(resets);i++)
		if((r=tc956x_control(mac,true,true,resets[i]))!=0)return r;
	for(unsigned i=0;i<ARRAYLEN(clocks);i++)
		if((r=tc956x_control(mac,false,false,clocks[i]))!=0)return r;
	if(mac->res->mac_id&&(r=tc956x_control(mac,false,false,MAC_CLOCK_RMII))!=0)return r;
	mac->dirty=mac->configured=false;
	return 0;
}

int tc956x_port_enable(struct tc956x_mac*mac){
	const unsigned clocks[]={MAC_CLOCK_TX,MAC_CLOCK_RX,MAC_CLOCK_ALL,
		MAC_CLOCK_125M,MAC_CLOCK_312_5M};
	const unsigned common[]={COMMON_CLOCK_PLL,COMMON_CLOCK_SGMII,COMMON_CLOCK_REFCLK};
	int r,speed=mac->interface==PHY_INTERFACE_MODE_USXGMII?SPEED_10000:
		mac->interface==PHY_INTERFACE_MODE_2500BASEX?SPEED_2500:SPEED_1000;
	mac->dirty=true;
	if((r=tc956x_port_disable(mac))!=0)return r;
	mac->dirty=true;
	for(unsigned i=0;i<ARRAYLEN(common);i++){
		r=tc956x_reset_clock_set(mac->lease.function,false,true,true,common[i]);
		if(r)return r;
	}
	for(unsigned i=0;i<ARRAYLEN(clocks);i++)
		if((r=tc956x_control(mac,false,true,clocks[i]))!=0)return r;
	if(mac->res->mac_id&&(r=tc956x_control(mac,false,true,MAC_CLOCK_RMII))!=0)return r;
	if((r=tc956x_speed(mac,mac->interface,speed))!=0)return r;
	if((r=tc956x_control(mac,true,false,MAC_RESET_MAC))!=0)return r;
	if((r=tc956x_pma(mac))!=0)return r;
	return tc956x_control(mac,true,false,MAC_RESET_XPCS);
}

static int tc956x_pcs_modify(struct tc956x_mac*mac,int devad,uint16_t reg,uint16_t mask,uint16_t set){
	int value=mdiobus_read_c45(mac->pcs,0,devad,reg);
	if(value<0)return -value;
	int r=mdiobus_write_c45(mac->pcs,0,devad,reg,((uint16_t)value&~mask)|set);
	return r<0?-r:r;
}

static int tc956x_pcs_wait(struct tc956x_mac*mac,int devad,uint16_t reg,uint16_t mask){
	uint64_t start=timer_read_milliseconds();
	do{
		int value=mdiobus_read_c45(mac->pcs,0,devad,reg);
		if(value<0)return -value;
		if(!(value&mask))return 0;
		cpu_relax();
	}while(timer_read_milliseconds()-start<600);
	return ETIMEDOUT;
}

int tc956x_pcs_config(struct tc956x_mac*mac,phy_interface_t interface){
	bool usx=interface==PHY_INTERFACE_MODE_USXGMII;
	bool sgmii=interface==PHY_INTERFACE_MODE_SGMII;
	bool base2500=interface==PHY_INTERFACE_MODE_2500BASEX;
	int r;
	if((r=tc956x_pcs_modify(mac,3,7,15,usx?0:base2500&&!mac->sgmii_plus?14:1))!=0)return r;
	if((r=tc956x_pcs_modify(mac,3,0x8000,BIT(9)|BIT(2),usx?BIT(9):0))!=0)return r;
	if((r=tc956x_pcs_modify(mac,3,0x8007,0x3c00,0))!=0)return r;
	if(usx){
		if((r=tc956x_pcs_modify(mac,3,0x8000,BIT(15),BIT(15)))!=0)return r;
		return tc956x_pcs_wait(mac,3,0x8000,BIT(15));
	}
	/* Port reset initialized the PCS; only SGMII autonegotiates in band. */
	if((r=tc956x_pcs_modify(mac,31,MII_BMCR,BMCR_ANENABLE,0))!=0)return r;
	if((r=tc956x_pcs_modify(mac,31,0x8001,14,sgmii||(base2500&&mac->sgmii_plus)?4:0))!=0)return r;
	if((r=tc956x_pcs_modify(mac,31,0x8000,BIT(9)|BIT(2),
		sgmii?BIT(9):base2500?BIT(2):0))!=0)return r;
	return tc956x_pcs_modify(mac,31,MII_BMCR,
		BMCR_ANENABLE|BMCR_ANRESTART|BMCR_SPEED1000|BMCR_SPEED100,
		BMCR_FULLDPLX|BMCR_SPEED1000|(sgmii?
			BMCR_ANENABLE|BMCR_ANRESTART:0));
}

int tc956x_port_link(stmmac_priv*priv,int speed){
	struct tc956x_mac*mac=priv->plat->private;
	phy_interface_t interface=priv->phydev?priv->phydev->interface:mac->interface;
	int r=tc956x_irq_status(mac->lease.function);
	uint32_t select,rate;
	if(r)return r;
	if(priv->phydev&&priv->phydev->duplex!=DUPLEX_FULL)return ENOTSUP;
	if((r=tc956x_mac_select(interface,speed,&select,&rate))!=0)return r;
	/* Reinitialize the PMA and PCS after every physical link recovery. */
	if((r=tc956x_control(mac,true,true,MAC_RESET_XPCS))!=0)return r;
	mac->configured=false;
	if((r=tc956x_speed(mac,interface,speed))!=0)return r;
	if((r=tc956x_pma(mac))!=0)return r;
	if((r=tc956x_control(mac,true,false,MAC_RESET_XPCS))!=0)return r;
	mac->interface=interface;
	if(!mac->configured){
		if((r=tc956x_pcs_config(mac,interface))!=0)return r;
		mac->configured=true;
	}
	if((r=tc956x_speed(mac,interface,speed))!=0)return r;
	if(interface==PHY_INTERFACE_MODE_USXGMII){
		uint16_t encoding=speed==SPEED_10000?BIT(13)|BIT(6):
			speed==SPEED_5000?BIT(13)|BIT(5):speed==SPEED_2500?BIT(5):
			speed==SPEED_1000?BIT(6):speed==SPEED_100?BIT(13):0;
		r=tc956x_pcs_modify(mac,31,MII_BMCR,0x3160,encoding|BMCR_FULLDPLX);
		if(!r)r=tc956x_pcs_modify(mac,3,0x8000,BIT(10),BIT(10));
		if(!r)r=tc956x_pcs_wait(mac,3,0x8000,BIT(10));
	}
	return r;
}
