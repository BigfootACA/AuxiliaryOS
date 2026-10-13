/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Broadcom BCM2711 STB PCIe controller and spread-spectrum setup.
 */

#include "brcmstb-pcie.h"

static void brcmstb_update_register(brcmstb_pcie*pcie,unsigned offset,uint32_t clear,uint32_t set){
	uint32_t value=mmio_read32(pcie->base+offset);
	value=(value&~clear)|set;
	mmio_write32(pcie->base+offset,value);
}

static uint32_t brcmstb_mdio_packet(unsigned port,unsigned reg,bool read){
	return ((port<<16)&MDIO_PORT_MASK)|((port>>4)?MDIO_PORT_EXT_MASK:0)|(reg&MDIO_REGAD_MASK)|(read?MDIO_CMD_READ:0);
}

static int brcmstb_mdio_read(brcmstb_pcie*pcie,unsigned port,unsigned reg,uint32_t*out){
	uint32_t value=0;
	mmio_write32(pcie->base+PCIE_RC_DL_MDIO_ADDR,brcmstb_mdio_packet(port,reg,true));
	(void)mmio_read32(pcie->base+PCIE_RC_DL_MDIO_ADDR);
	for(unsigned i=0;i<10;i++){
		value=mmio_read32(pcie->base+PCIE_RC_DL_MDIO_RD_DATA);
		if(value&MDIO_DATA_DONE){
			*out=value&MDIO_DATA_MASK;
			return 0;
		}
		usleep(10);
	}
	return ETIMEDOUT;
}

static int brcmstb_mdio_write(brcmstb_pcie*pcie,unsigned port,unsigned reg,uint16_t data){
	mmio_write32(pcie->base+PCIE_RC_DL_MDIO_ADDR,brcmstb_mdio_packet(port,reg,false));
	(void)mmio_read32(pcie->base+PCIE_RC_DL_MDIO_ADDR);
	mmio_write32(pcie->base+PCIE_RC_DL_MDIO_WR_DATA,MDIO_DATA_DONE|data);
	for(unsigned i=0;i<10;i++){
		if(!(mmio_read32(pcie->base+PCIE_RC_DL_MDIO_WR_DATA)&MDIO_DATA_DONE))return 0;
		usleep(10);
	}
	return ETIMEDOUT;
}

static int brcmstb_enable_ssc(brcmstb_pcie*pcie){
	uint32_t value;
	int r;
	if((r=brcmstb_mdio_write(pcie,0,SSC_SET_ADDR,SSC_REGS_ADDR))!=0)return r;
	if((r=brcmstb_mdio_read(pcie,0,SSC_CONTROL,&value))!=0)return r;
	value|=SSC_CONTROL_OVERRIDE_EN|SSC_CONTROL_OVERRIDE_VAL;
	if((r=brcmstb_mdio_write(pcie,0,SSC_CONTROL,(uint16_t)value))!=0)return r;
	usleep(1000);
	if((r=brcmstb_mdio_read(pcie,0,SSC_STATUS,&value))!=0)return r;
	return (value&(SSC_STATUS_ENABLE|SSC_STATUS_PLL_LOCK))==(SSC_STATUS_ENABLE|SSC_STATUS_PLL_LOCK)?0:EIO;
}

int brcmstb_setup_controller(brcmstb_pcie*pcie){
	uint32_t value;
	int r;
	brcmstb_update_register(
		pcie,PCIE_RGR1_SW_INIT_1,
		PCIE_SW_INIT_GENERIC|PCIE_SW_INIT_PERST,PCIE_SW_INIT_GENERIC|PCIE_SW_INIT_PERST
	);
	usleep(100);
	brcmstb_update_register(pcie,PCIE_RGR1_SW_INIT_1,PCIE_SW_INIT_GENERIC,0);
	brcmstb_update_register(pcie,PCIE_MISC_HARD_DEBUG,PCIE_HARD_DEBUG_SERDES_IDDQ,0);
	usleep(100);
	value=mmio_read32(pcie->base+PCIE_MISC_MISC_CTRL);
	value&=~PCIE_MISC_CTRL_MAX_BURST_SIZE;
	value|=PCIE_MISC_CTRL_RCB_64B_MODE|PCIE_MISC_CTRL_RCB_MPS_MODE|PCIE_MISC_CTRL_SCB_ACCESS_EN|PCIE_MISC_CTRL_CFG_READ_UR_MODE;
	mmio_write32(pcie->base+PCIE_MISC_MISC_CTRL,value);
	if((r=brcmstb_program_inbound_window(pcie))!=0)return r;
	if(!(mmio_read32(pcie->base+PCIE_MISC_PCIE_STATUS)&PCIE_STATUS_PCIE_PORT))return EINVAL;
	if((r=brcmstb_program_outbound_windows(pcie))!=0)return r;
	value=mmio_read32(pcie->base+PCIE_RC_CFG_VENDOR_SPECIFIC_REG1);
	value&=~0xcU;
	mmio_write32(pcie->base+PCIE_RC_CFG_VENDOR_SPECIFIC_REG1,value);
	value=mmio_read32(pcie->base+PCIE_RC_CFG_PRIV1_ID_VAL3);
	value=(value&~0x00ffffffU)|PCIE_CLASS_BRIDGE;
	mmio_write32(pcie->base+PCIE_RC_CFG_PRIV1_ID_VAL3,value);
	return 0;
}

int brcmstb_start_link(brcmstb_pcie*pcie){
	brcmstb_update_register(pcie,PCIE_RGR1_SW_INIT_1,PCIE_SW_INIT_PERST,0);
	msleep(100);
	for(unsigned waited=0;waited<100;waited+=5){
		if(brcmstb_link_up(pcie))goto linked;
		msleep(5);
	}
	return ENODEV;
linked:
	if(pcie->enable_ssc&&brcmstb_enable_ssc(pcie)!=0)
		dev_warn(pcie->host.dev,"failed to enable spread-spectrum clocking");
	return 0;
}

void brcmstb_stop_controller(brcmstb_pcie*pcie){
	if(!pcie||!pcie->base||!pcie->controller_enabled)return;
	brcmstb_update_register(pcie,PCIE_RGR1_SW_INIT_1,PCIE_SW_INIT_PERST,PCIE_SW_INIT_PERST);
	brcmstb_update_register(pcie,PCIE_MISC_HARD_DEBUG,PCIE_HARD_DEBUG_SERDES_IDDQ,PCIE_HARD_DEBUG_SERDES_IDDQ);
	brcmstb_update_register(pcie,PCIE_RGR1_SW_INIT_1,PCIE_SW_INIT_GENERIC,PCIE_SW_INIT_GENERIC);
	pcie->controller_enabled=false;
}
