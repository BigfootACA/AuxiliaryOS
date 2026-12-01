/* SPDX-License-Identifier: GPL-2.0-only */

#define TAG "tulip"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<linux/mii.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/net/netdevice.h>
#include<platform.h>
#include"tulip.h"

#define TULIP_MDIO_SHIFT_CLK 0x00010000U
#define TULIP_MDIO_DATA_WRITE 0x00020000U
#define TULIP_MDIO_ENABLE_INPUT 0x00040000U
#define TULIP_MDIO_DATA_READ 0x00080000U

#define TULIP_SIA_LINK_100_FAIL 0x00000002U
#define TULIP_SIA_LINK_10_FAIL 0x00000004U
#define TULIP_SIA_NWAY_STATE 0x00007000U
#define TULIP_SIA_NWAY_COMPLETE 0x00005000U
#define TULIP_SIA_ADVERTISE 0x01E0U

static void tulip_mdio_delay(tulip_private*p){
	(void)tulip_read32(p,TULIP_CSR9);
}

static uint16_t tulip_mdio_read(tulip_private*p,unsigned phy,unsigned reg){
	uint32_t command=(0xF6U<<10)|((phy&0x1FU)<<5)|(reg&0x1FU);
	uint32_t value=0;
	for(unsigned i=0;i<33;i++){
		tulip_write32(p,TULIP_CSR9,TULIP_MDIO_DATA_WRITE);
		tulip_mdio_delay(p);
		tulip_write32(p,TULIP_CSR9,TULIP_MDIO_DATA_WRITE|TULIP_MDIO_SHIFT_CLK);
		tulip_mdio_delay(p);
	}
	for(int i=15;i>=0;i--){
		uint32_t data=command&(1U<<i)?TULIP_MDIO_DATA_WRITE:0;
		tulip_write32(p,TULIP_CSR9,data);
		tulip_mdio_delay(p);
		tulip_write32(p,TULIP_CSR9,data|TULIP_MDIO_SHIFT_CLK);
		tulip_mdio_delay(p);
	}
	for(unsigned i=0;i<19;i++){
		tulip_write32(p,TULIP_CSR9,TULIP_MDIO_ENABLE_INPUT);
		tulip_mdio_delay(p);
		value=(value<<1)|!!(tulip_read32(p,TULIP_CSR9)&TULIP_MDIO_DATA_READ);
		tulip_write32(p,TULIP_CSR9,TULIP_MDIO_ENABLE_INPUT|TULIP_MDIO_SHIFT_CLK);
		tulip_mdio_delay(p);
	}
	return (uint16_t)((value>>1)&UINT16_MAX);
}

static void tulip_mdio_write(tulip_private*p,unsigned phy,unsigned reg,uint16_t value){
	uint32_t command=(0x5002U<<16)|((phy&0x1FU)<<23)|((reg&0x1FU)<<18)|value;
	for(unsigned i=0;i<33;i++){
		tulip_write32(p,TULIP_CSR9,TULIP_MDIO_DATA_WRITE);
		tulip_mdio_delay(p);
		tulip_write32(p,TULIP_CSR9,TULIP_MDIO_DATA_WRITE|TULIP_MDIO_SHIFT_CLK);
		tulip_mdio_delay(p);
	}
	for(int i=31;i>=0;i--){
		uint32_t data=command&(1U<<i)?TULIP_MDIO_DATA_WRITE:0;
		tulip_write32(p,TULIP_CSR9,data);
		tulip_mdio_delay(p);
		tulip_write32(p,TULIP_CSR9,data|TULIP_MDIO_SHIFT_CLK);
		tulip_mdio_delay(p);
	}
}

static bool tulip_mii_status_valid(uint16_t status){
	uint16_t capabilities=BMSR_ERCAP|BMSR_ANEGCAPABLE|BMSR_10HALF|BMSR_10FULL|BMSR_100HALF|BMSR_100FULL;
	return status!=0&&status!=UINT16_MAX&&(status&capabilities)!=0;
}

static bool tulip_find_mii(tulip_private*p){
	for(unsigned phy=0;phy<32;phy++){
		uint16_t status=tulip_mdio_read(p,phy,MII_BMSR);
		status|=tulip_mdio_read(p,phy,MII_BMSR);
		if(!tulip_mii_status_valid(status))continue;
		p->phy_address=(uint8_t)phy;
		return true;
	}
	return false;
}

static void tulip_decode_negotiated(uint16_t negotiated,uint32_t*speed,uint8_t*duplex){
	if(negotiated&(LPA_100FULL|LPA_100HALF)){
		*speed=100;
		*duplex=negotiated&LPA_100FULL?NETDEV_DUPLEX_FULL:NETDEV_DUPLEX_HALF;
	}else if(negotiated&(LPA_10FULL|LPA_10HALF)){
		*speed=10;
		*duplex=negotiated&LPA_10FULL?NETDEV_DUPLEX_FULL:NETDEV_DUPLEX_HALF;
	}else{
		*speed=NETDEV_SPEED_UNKNOWN;
		*duplex=NETDEV_DUPLEX_UNKNOWN;
	}
}

static bool tulip_read_mii_link(tulip_private*p,uint32_t*speed,uint8_t*duplex){
	uint16_t status=tulip_mdio_read(p,p->phy_address,MII_BMSR);
	uint16_t advertise,lpa;
	status|=tulip_mdio_read(p,p->phy_address,MII_BMSR);
	if(!tulip_mii_status_valid(status)||(status&BMSR_LSTATUS)==0){
		*speed=NETDEV_SPEED_UNKNOWN;
		*duplex=NETDEV_DUPLEX_UNKNOWN;
		return false;
	}
	advertise=tulip_mdio_read(p,p->phy_address,MII_ADVERTISE);
	lpa=tulip_mdio_read(p,p->phy_address,MII_LPA);
	tulip_decode_negotiated(advertise&lpa,speed,duplex);
	return true;
}

static bool tulip_read_sia_link(tulip_private*p,uint32_t*speed,uint8_t*duplex){
	uint32_t status=tulip_read32(p,TULIP_CSR12);
	uint16_t negotiated=(uint16_t)(status>>16)&TULIP_SIA_ADVERTISE;
	bool link;
	if((status&TULIP_SIA_NWAY_STATE)==TULIP_SIA_NWAY_COMPLETE&&negotiated){
		tulip_decode_negotiated(negotiated,speed,duplex);
		return true;
	}
	link=(status&(TULIP_SIA_LINK_100_FAIL|TULIP_SIA_LINK_10_FAIL))!=
		(TULIP_SIA_LINK_100_FAIL|TULIP_SIA_LINK_10_FAIL);
	if(!(status&TULIP_SIA_LINK_100_FAIL))*speed=100;
	else if(!(status&TULIP_SIA_LINK_10_FAIL))*speed=10;
	else *speed=NETDEV_SPEED_UNKNOWN;
	*duplex=link?NETDEV_DUPLEX_HALF:NETDEV_DUPLEX_UNKNOWN;
	return link;
}

static uint32_t tulip_media_mode(tulip_private*p,uint32_t speed,uint8_t duplex){
	uint32_t mode=p->has_mii?TULIP_MODE_MII:
		(speed==100?TULIP_MODE_SIA_100:TULIP_MODE_SIA_10);
	if(p->has_mii&&speed==10)mode|=TULIP_MODE_TX_THRESHOLD;
	if(duplex==NETDEV_DUPLEX_FULL)mode|=TULIP_MODE_FULL_DUPLEX;
	return mode;
}

static void tulip_start_sia_nway(tulip_private*p){
	uint32_t csr14=((TULIP_SIA_ADVERTISE&0x0780U)<<9)|((TULIP_SIA_ADVERTISE&0x0020U)<<1)|0xFFBFU;
	tulip_write32(p,TULIP_CSR13,1);
	usleep(100);
	tulip_write32(p,TULIP_CSR14,csr14);
	tulip_write32(p,TULIP_CSR15,8);
	tulip_write32(p,TULIP_CSR12,0x1301);
}

int tulip_media_init(tulip_private*p){
	uint16_t control;
	if(unlikely(!p))RET(EINVAL);
	p->has_mii=tulip_find_mii(p);
	if(p->has_mii){
		tulip_write32(p,TULIP_CSR13,0);
		tulip_write32(p,TULIP_CSR14,0);
		tulip_write32(p,TULIP_CSR15,8);
		control=tulip_mdio_read(p,p->phy_address,MII_BMCR);
		if(control!=UINT16_MAX&&!(control&BMCR_ANENABLE))
			tulip_mdio_write(p,p->phy_address,MII_BMCR,control|BMCR_ANENABLE|BMCR_ANRESTART);
	}else if(p->chip==TULIP_CHIP_DC21143)tulip_start_sia_nway(p);
	p->link_up=p->chip!=TULIP_CHIP_DC21143||
		(p->has_mii?tulip_read_mii_link(p,&p->link_speed,&p->link_duplex):
		 tulip_read_sia_link(p,&p->link_speed,&p->link_duplex));
	if(p->chip!=TULIP_CHIP_DC21143){
		p->link_speed=NETDEV_SPEED_UNKNOWN;
		p->link_duplex=NETDEV_DUPLEX_UNKNOWN;
	}
	p->media_mode=p->chip==TULIP_CHIP_DC21143?
		tulip_media_mode(p,p->link_speed,p->link_duplex):0;
	p->link_known=false;
	return 0;
}

void tulip_media_update(tulip_private*p){
	uint32_t speed=NETDEV_SPEED_UNKNOWN,mode;
	uint8_t duplex=NETDEV_DUPLEX_UNKNOWN;
	uintn_t flags;
	bool changed,link;
	if(unlikely(!p||!p->netdev))return;
	if(p->chip==TULIP_CHIP_DC21143)
		link=p->has_mii?tulip_read_mii_link(p,&speed,&duplex):tulip_read_sia_link(p,&speed,&duplex);
	else link=true;
	mode=p->chip==TULIP_CHIP_DC21143?tulip_media_mode(p,speed,duplex):0;
	flags=spinlock_lock_irqsave(&p->lock);
	if(!p->running){
		spinlock_unlock_irqrestore(&p->lock,flags);
		return;
	}
	changed=!p->link_known||p->link_up!=link||p->link_speed!=speed||p->link_duplex!=duplex;
	if(p->chip==TULIP_CHIP_DC21143&&p->media_mode!=mode){
		uint32_t control=tulip_read32(p,TULIP_CSR6);
		control&=~TULIP_MODE_MEDIA_MASK;
		p->media_mode=mode;
		tulip_write32(p,TULIP_CSR6,control|mode);
	}
	p->link_up=link;
	p->link_speed=speed;
	p->link_duplex=duplex;
	p->link_known=true;
	spinlock_unlock_irqrestore(&p->lock,flags);
	if(!changed)return;
	(void)netdev_set_link_settings(p->netdev,speed,duplex);
	(void)netdev_set_carrier(p->netdev,link);
	log_debug("%s: link %s",p->netdev->name,link?"up":"down");
}
