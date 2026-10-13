/*
 * Intel PCIe Gigabit Ethernet common hardware support.
 *
 * This is a compact AuxiliaryOS port of the hardware contract used by the
 * Linux e1000e driver.  It intentionally uses the common legacy descriptor
 * format, which is supported by every controller in the e1000e ID table.
 */

#define TAG "e1000e"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<linux/mii.h>
#include<kernel/net/ethernet.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/net/netdevice.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<platform.h>
#include"e1000e.h"
#include"e1000e_regs.h"

#define E1000E_M88_PHY_SPEC_CTRL 0x10U
#define E1000E_M88_PSCR_AUTO_X_MODE 0x0060U
#define E1000E_M88_PSCR_ASSERT_CRS_ON_TX 0x0800U

static const e1000e_info e1000e_families[]={
	[E1000E_82571]={"82571",E1000E_82571,0},
	[E1000E_82572]={"82572",E1000E_82572,0},
	[E1000E_82573]={"82573",E1000E_82573,0},
	/* Keep the compact driver on MSI until the shared MSI-X domain can route
	 * table notifications on every PCI host. */
	[E1000E_82574]={"82574",E1000E_82574,0},
	[E1000E_82583]={"82583",E1000E_82583,0},
	[E1000E_80003ES2LAN]={"80003ES2LAN",E1000E_80003ES2LAN,0},
	[E1000E_ICH8]={"ICH8",E1000E_ICH8,E1000E_INFO_INTEGRATED},
	[E1000E_ICH9]={"ICH9",E1000E_ICH9,E1000E_INFO_INTEGRATED},
	[E1000E_ICH10]={"ICH10",E1000E_ICH10,E1000E_INFO_INTEGRATED},
	[E1000E_PCH]={"PCH",E1000E_PCH,E1000E_INFO_INTEGRATED},
	[E1000E_PCH2]={"PCH2",E1000E_PCH2,E1000E_INFO_INTEGRATED},
	[E1000E_PCH_LPT]={"I217/I218",E1000E_PCH_LPT,E1000E_INFO_INTEGRATED},
	[E1000E_PCH_SPT]={"I219-SPT",E1000E_PCH_SPT,E1000E_INFO_INTEGRATED},
	[E1000E_PCH_CNP]={"I219-CNP",E1000E_PCH_CNP,E1000E_INFO_INTEGRATED},
	[E1000E_PCH_TGP]={"I219-TGP",E1000E_PCH_TGP,E1000E_INFO_INTEGRATED},
	[E1000E_PCH_ADP]={"I219-ADP/RPL",E1000E_PCH_ADP,E1000E_INFO_INTEGRATED},
	[E1000E_PCH_MTP]={"I219-MTP/LNP/ARL",E1000E_PCH_MTP,E1000E_INFO_INTEGRATED},
	[E1000E_PCH_PTP]={"I219-PTP/NVL",E1000E_PCH_PTP,E1000E_INFO_INTEGRATED},
};

static_assert(sizeof(e1000e_rx_desc)==16,"e1000e RX descriptor size");
static_assert(sizeof(e1000e_tx_desc)==16,"e1000e TX descriptor size");

const e1000e_info*e1000e_info_for_family(e1000e_mac_family family){
	if((unsigned)family>=ARRAYLEN(e1000e_families))return NULL;
	return &e1000e_families[family];
}

uint32_t e1000e_read(e1000e_priv*priv,unsigned reg){
	return mmio_read32(priv->hw_addr+reg);
}

void e1000e_write(e1000e_priv*priv,unsigned reg,uint32_t value){
	mmio_write32(priv->hw_addr+reg,value);
}

static void e1000e_delay_ms(unsigned delay){
	if(timer_is_initialized()){
		uint64_t deadline=timer_read_milliseconds()+delay;
		while(timer_read_milliseconds()<deadline)cpu_relax();
	}else{
		uint64_t spins=(uint64_t)delay*100000U;
		while(spins--)cpu_relax();
	}
}

static int e1000e_wait_clear(
	e1000e_priv*priv,unsigned reg,uint32_t mask,unsigned timeout_ms
){
	uint64_t deadline=timer_read_milliseconds()+timeout_ms;
	unsigned spins=10000000U;
	while(e1000e_read(priv,reg)&mask){
		if(timer_is_initialized()){
			if(timer_read_milliseconds()>=deadline)RET(ETIMEDOUT);
		}else if(!--spins)RET(ETIMEDOUT);
		cpu_relax();
	}
	return 0;
}

void e1000e_hw_stop(e1000e_priv*priv){
	uint32_t value;
	if(!priv||!priv->hw_addr)return;
	e1000e_write(priv,E1000E_IMC,UINT32_MAX);
	(void)e1000e_read(priv,E1000E_ICR);
	value=e1000e_read(priv,E1000E_RCTL)&~E1000E_RCTL_EN;
	e1000e_write(priv,E1000E_RCTL,value);
	value=e1000e_read(priv,E1000E_TCTL)&~E1000E_TCTL_EN;
	e1000e_write(priv,E1000E_TCTL,value);
	(void)e1000e_read(priv,E1000E_STATUS);
}

int e1000e_hw_reset(e1000e_priv*priv){
	uint32_t ctrl,ext;
	if(unlikely(!priv||!priv->hw_addr))RET(EINVAL);
	e1000e_hw_stop(priv);
	ctrl=e1000e_read(priv,E1000E_CTRL);
	e1000e_write(priv,E1000E_CTRL,ctrl|E1000E_CTRL_RST);
	(void)e1000e_read(priv,E1000E_STATUS);
	e1000e_delay_ms(20);
	CHKRET(e1000e_wait_clear(priv,E1000E_CTRL,E1000E_CTRL_RST,100));
	e1000e_write(priv,E1000E_IMC,UINT32_MAX);
	(void)e1000e_read(priv,E1000E_ICR);
	ext=e1000e_read(priv,E1000E_CTRL_EXT)|E1000E_CTRL_EXT_DRV_LOAD;
	e1000e_write(priv,E1000E_CTRL_EXT,ext);
	ctrl=e1000e_read(priv,E1000E_CTRL)|E1000E_CTRL_SLU;
	e1000e_write(priv,E1000E_CTRL,ctrl);
	(void)e1000e_read(priv,E1000E_STATUS);
	return 0;
}

static int e1000e_eerd_read(e1000e_priv*priv,uint16_t word,uint16_t*value){
	uint32_t eerd;
	if(unlikely(!value))RET(EINVAL);
	eerd=((uint32_t)word<<E1000E_EERD_ADDR_SHIFT)|E1000E_EERD_START;
	e1000e_write(priv,E1000E_EERD,eerd);
	for(unsigned i=0;i<100000U;i++){
		eerd=e1000e_read(priv,E1000E_EERD);
		if(eerd&E1000E_EERD_DONE){
			*value=(uint16_t)(eerd>>E1000E_EERD_DATA_SHIFT);
			return 0;
		}
		cpu_relax();
	}
	RET(ETIMEDOUT);
}

static int e1000e_read_nvm(e1000e_priv*priv,uint16_t words[E1000E_NVM_WORDS]){
	uint32_t sum=0;
	for(unsigned i=0;i<E1000E_NVM_WORDS;i++){
		CHKRET(e1000e_eerd_read(priv,(uint16_t)i,&words[i]));
		sum+=words[i];
	}
	if((uint16_t)sum!=E1000E_NVM_SUM||words[E1000E_NVM_CHECKSUM_REG]==UINT16_MAX)RET(EILSEQ);
	return 0;
}

static void e1000e_mac_from_rar(e1000e_priv*priv,uint8_t mac[6]){
	uint32_t low=e1000e_read(priv,E1000E_RAL);
	uint32_t high=e1000e_read(priv,E1000E_RAH);
	mac[0]=(uint8_t)low;
	mac[1]=(uint8_t)(low>>8);
	mac[2]=(uint8_t)(low>>16);
	mac[3]=(uint8_t)(low>>24);
	mac[4]=(uint8_t)high;
	mac[5]=(uint8_t)(high>>8);
}

void e1000e_write_mac(e1000e_priv*priv,const uint8_t mac[6]){
	uint32_t low,high;
	if(unlikely(!priv||!mac))return;
	low=(uint32_t)mac[0]|((uint32_t)mac[1]<<8)|
		((uint32_t)mac[2]<<16)|((uint32_t)mac[3]<<24);
	high=(uint32_t)mac[4]|((uint32_t)mac[5]<<8)|E1000E_RAH_AV;
	e1000e_write(priv,E1000E_RAL,low);
	e1000e_write(priv,E1000E_RAH,high);
}

int e1000e_read_mac(e1000e_priv*priv,uint8_t mac[6]){
	uint16_t nvm[E1000E_NVM_WORDS];
	uint8_t rar[6],nvm_mac[6];
	int nvm_status;
	if(unlikely(!priv||!mac))RET(EINVAL);
	e1000e_mac_from_rar(priv,rar);
	nvm_status=e1000e_read_nvm(priv,nvm);
	priv->nvm_valid=nvm_status==0;
	if(!nvm_status){
		for(unsigned i=0;i<3;i++){
			nvm_mac[i*2]=(uint8_t)nvm[i];
			nvm_mac[i*2+1]=(uint8_t)(nvm[i]>>8);
		}
		if(PCI_FUNC(priv->pdev->devfn)&&nvm_mac[5]!=0xffU)nvm_mac[5]++;
	}else memzero(nvm_mac,sizeof(nvm_mac));
	if(ethernet_address_valid(rar))memcpy(mac,rar,6);
	else if(ethernet_address_valid(nvm_mac))memcpy(mac,nvm_mac,6);
	else return nvm_status?:EADDRNOTAVAIL;
	e1000e_write_mac(priv,mac);
	return 0;
}

static int e1000e_mdic_wait(e1000e_priv*priv,uint32_t*value){
	for(unsigned i=0;i<100000U;i++){
		uint32_t mdic=e1000e_read(priv,E1000E_MDIC);
		if(mdic&E1000E_MDIC_READY){
			if(mdic&E1000E_MDIC_ERROR)RET(EIO);
			if(value)*value=mdic;
			return 0;
		}
		cpu_relax();
	}
	RET(ETIMEDOUT);
}

static int e1000e_mdio_read(
	e1000e_priv*priv,uint8_t phy,uint8_t reg,uint16_t*value
){
	uint32_t mdic;
	if(unlikely(!value||phy>31||reg>31))RET(EINVAL);
	mdic=((uint32_t)phy<<E1000E_MDIC_PHY_SHIFT)|
		((uint32_t)reg<<E1000E_MDIC_REG_SHIFT)|E1000E_MDIC_OP_READ;
	e1000e_write(priv,E1000E_MDIC,mdic);
	CHKRET(e1000e_mdic_wait(priv,&mdic));
	if(((mdic>>E1000E_MDIC_REG_SHIFT)&31U)!=reg)RET(EIO);
	*value=(uint16_t)mdic;
	return 0;
}

static int e1000e_mdio_write(
	e1000e_priv*priv,uint8_t phy,uint8_t reg,uint16_t value
){
	uint32_t mdic;
	if(unlikely(phy>31||reg>31))RET(EINVAL);
	mdic=value|((uint32_t)phy<<E1000E_MDIC_PHY_SHIFT)|
		((uint32_t)reg<<E1000E_MDIC_REG_SHIFT)|E1000E_MDIC_OP_WRITE;
	e1000e_write(priv,E1000E_MDIC,mdic);
	return e1000e_mdic_wait(priv,NULL);
}

int e1000e_phy_restart(e1000e_priv*priv){
	uint16_t id,bmcr;
	uint32_t ctrl;
	bool link=false;
	int r=ENODEV;
	if(unlikely(!priv))RET(EINVAL);
	if(priv->quirks&E1000E_INFO_SERDES){
		e1000e_write(priv,E1000E_TXCW,E1000E_TXCW_ANE|E1000E_TXCW_FD|E1000E_TXCW_PAUSE);
		(void)e1000e_read(priv,E1000E_STATUS);
		return 0;
	}
	for(uint8_t phy=0;phy<8;phy++){
		if(e1000e_mdio_read(priv,phy,MII_PHYSID1,&id)!=0||!id||id==UINT16_MAX)continue;
		priv->phy_addr=phy;
		r=0;
		break;
	}
	if(r)return r;
	CHKRET(e1000e_mdio_read(priv,priv->phy_addr,MII_BMCR,&bmcr));
	bmcr&=~(BMCR_ISOLATE|BMCR_PDOWN);
	/* 82574 uses the Marvell/Broadcom-compatible copper PHY.  The
	 * controller's Linux setup programs its MDI-X/CRS mode before changing
	 * advertisement; without this vendor register QEMU's PHY model leaves
	 * the link down after a BMCR restart. */
	uint16_t phy_ctrl;
	CHKRET(e1000e_mdio_read(priv,priv->phy_addr,E1000E_M88_PHY_SPEC_CTRL,&phy_ctrl));
	phy_ctrl&=~E1000E_M88_PSCR_AUTO_X_MODE;
	phy_ctrl|=E1000E_M88_PSCR_AUTO_X_MODE|E1000E_M88_PSCR_ASSERT_CRS_ON_TX;
	CHKRET(e1000e_mdio_write(priv,priv->phy_addr,E1000E_M88_PHY_SPEC_CTRL,phy_ctrl));
	CHKRET(e1000e_mdio_write(
		priv,priv->phy_addr,MII_ADVERTISE,
		ADVERTISE_CSMA|ADVERTISE_ALL|ADVERTISE_PAUSE_CAP|ADVERTISE_PAUSE_ASYM
	));
	CHKRET(e1000e_mdio_write(
		priv,priv->phy_addr,MII_CTRL1000,ADVERTISE_1000FULL
	));
	bmcr|=BMCR_ANENABLE|BMCR_ANRESTART;
	CHKRET(e1000e_mdio_write(priv,priv->phy_addr,MII_BMCR,bmcr));
	/* A PHY restart can clear the MAC's forced-link state while the
	 * controller is still expected to advertise the active copper link.
	 * Linux re-enters the media-specific setup path here; keep the common
	 * MAC-side part explicit for the compact PHY implementation. */
	ctrl=e1000e_read(priv,E1000E_CTRL);
	ctrl|=E1000E_CTRL_SLU|E1000E_CTRL_FD;
	ctrl&=~(E1000E_CTRL_FRCSPD|E1000E_CTRL_FRCDPX);
	e1000e_write(priv,E1000E_CTRL,ctrl);
	(void)e1000e_read(priv,E1000E_STATUS);
	/* Some 82574 implementations report completed auto-negotiation while
	 * leaving the MAC link down until the forced-speed path is applied.  Give
	 * normal negotiation a short opportunity, then use the same standard
	 * fallback as Linux's force_speed_duplex_setup(). */
	for(unsigned i=0;i<10;i++){
		if(e1000e_read(priv,E1000E_STATUS)&E1000E_STATUS_LU){
			link=true;
			break;
		}
		task_msleep(10);
	}
	if(!link){
		bmcr&=~(BMCR_ANENABLE|BMCR_ANRESTART|BMCR_SPEED100);
		bmcr|=BMCR_SPEED1000|BMCR_FULLDPLX;
		CHKRET(e1000e_mdio_write(priv,priv->phy_addr,MII_BMCR,bmcr));
		ctrl=e1000e_read(priv,E1000E_CTRL);
		ctrl&=~(E1000E_CTRL_ASDE|E1000E_CTRL_SPEED_MASK);
		ctrl|=E1000E_CTRL_SLU|E1000E_CTRL_FD|E1000E_CTRL_SPEED_1000|
			E1000E_CTRL_FRCSPD|E1000E_CTRL_FRCDPX;
		e1000e_write(priv,E1000E_CTRL,ctrl);
		(void)e1000e_read(priv,E1000E_STATUS);
	}
	return 0;
}

void e1000e_update_link(e1000e_priv*priv){
	uint32_t status;
	if(unlikely(!priv||!priv->netdev))return;
	status=e1000e_read(priv,E1000E_STATUS);
	(void)netdev_set_carrier(priv->netdev,(status&E1000E_STATUS_LU)!=0);
}
