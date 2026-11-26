/* SPDX-License-Identifier: GPL-2.0-or-later */
#include"snps-hdmirx.h"

static spinlock hdmirx_registry_lock=spinlock_initiator;
static uint32_t hdmirx_indices;

/* hdmi-4k-300mhz EDID from the Linux mainline driver. */
const uint8_t hdmirx_default_edid[256]={
	0x00,0xff,0xff,0xff,0xff,0xff,0xff,0x00,
	0x31,0xd8,0x34,0x12,0x00,0x00,0x00,0x00,
	0x22,0x1a,0x01,0x03,0x80,0x60,0x36,0x78,
	0x0f,0xee,0x91,0xa3,0x54,0x4c,0x99,0x26,
	0x0f,0x50,0x54,0x2f,0xcf,0x00,0x31,0x59,
	0x45,0x59,0x81,0x80,0x81,0x40,0x90,0x40,
	0x95,0x00,0xa9,0x40,0xb3,0x00,0x04,0x74,
	0x00,0x30,0xf2,0x70,0x5a,0x80,0xb0,0x58,
	0x8a,0x00,0xc0,0x1c,0x32,0x00,0x00,0x1e,
	0x00,0x00,0x00,0xfd,0x00,0x18,0x55,0x18,
	0x87,0x1e,0x00,0x0a,0x20,0x20,0x20,0x20,
	0x20,0x20,0x00,0x00,0x00,0xfc,0x00,0x68,
	0x64,0x6d,0x69,0x2d,0x34,0x6b,0x2d,0x33,
	0x30,0x30,0x0a,0x20,0x00,0x00,0x00,0x10,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x01,0xc5,
	0x02,0x03,0x40,0xf1,0x4f,0x5f,0x5e,0x5d,
	0x10,0x1f,0x04,0x13,0x22,0x21,0x20,0x05,
	0x14,0x02,0x11,0x01,0x23,0x09,0x07,0x07,
	0x83,0x01,0x00,0x00,0x6d,0x03,0x0c,0x00,
	0x10,0x00,0x00,0x3c,0x21,0x00,0x60,0x01,
	0x02,0x03,0x67,0xd8,0x5d,0xc4,0x01,0x00,
	0x00,0x00,0xe2,0x00,0xca,0xe3,0x05,0x00,
	0x00,0xe3,0x06,0x01,0x00,0xe2,0x0d,0x5f,
	0xa3,0x66,0x00,0xa0,0xf0,0x70,0x1f,0x80,
	0x30,0x20,0x35,0x00,0xc0,0x1c,0x32,0x00,
	0x00,0x1e,0x1a,0x36,0x80,0xa0,0x70,0x38,
	0x1f,0x40,0x30,0x20,0x35,0x00,0xc0,0x1c,
	0x32,0x00,0x00,0x1a,0x1a,0x1d,0x00,0x80,
	0x51,0xd0,0x1c,0x20,0x40,0x80,0x35,0x00,
	0xc0,0x1c,0x32,0x00,0x00,0x1c,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xa1,
};

_Static_assert(sizeof(hdmirx_default_edid)==256,"default EDID must contain two blocks");

uint32_t hdmirx_read(snps_hdmirx*rx,unsigned reg){
	uintn_t flags;
	uint32_t value;
	if(unlikely(!rx||reg>rx->regs_size-4U))return 0;
	flags=spinlock_lock_irqsave(&rx->reg_lock);
	value=mmio_read32(rx->regs+reg);
	spinlock_unlock_irqrestore(&rx->reg_lock,flags);
	return value;
}

void hdmirx_write(snps_hdmirx*rx,unsigned reg,uint32_t value){
	uintn_t flags;
	if(unlikely(!rx||reg>rx->regs_size-4U))return;
	flags=spinlock_lock_irqsave(&rx->reg_lock);
	mmio_write32(rx->regs+reg,value);
	spinlock_unlock_irqrestore(&rx->reg_lock,flags);
}

void hdmirx_update(snps_hdmirx*rx,unsigned reg,uint32_t mask,uint32_t value){
	uintn_t flags;
	uint32_t current;
	if(unlikely(!rx||reg>rx->regs_size-4U))return;
	flags=spinlock_lock_irqsave(&rx->reg_lock);
	current=mmio_read32(rx->regs+reg);
	mmio_write32(rx->regs+reg,(current&~mask)|(value&mask));
	spinlock_unlock_irqrestore(&rx->reg_lock,flags);
}

/* Status must be sampled before writing the corresponding clear register. */
void hdmirx_clear_interrupt(snps_hdmirx*rx,unsigned clear,uint32_t bits){
	(void)hdmirx_read(rx,clear-8U);
	hdmirx_write(rx,clear,bits);
}

bool hdmirx_of_bool(device*dev,const char*property){
	fdt tree=dev?of_node_get_fdt(&dev->of):NULL;
	return tree&&fdt_getprop(tree,dev->of.node,property,NULL)!=NULL;
}

int hdmirx_irq_by_name(snps_hdmirx*rx,const char*name,unsigned slot){
	fdt tree=of_node_get_fdt(&rx->dev->of);
	int index;
	if(unlikely(slot>=HDMIRX_IRQ_COUNT||!tree))return EINVAL;
	index=fdt_stringlist_search(tree,rx->dev->of.node,"interrupt-names",name);
	if(index<0)return ENOENT;
	return of_irq_get(&rx->dev->of,index,&rx->irqs[slot],&rx->irq_types[slot]);
}

int hdmirx_reserve_index(unsigned*index){
	uintn_t flags;
	if(unlikely(!index))return EINVAL;
	flags=spinlock_lock_irqsave(&hdmirx_registry_lock);
	for(unsigned i=0;i<HDMIRX_MAX_DEVICES;i++)if(!(hdmirx_indices&BIT(i))){
		hdmirx_indices|=BIT(i);
		*index=i;
		spinlock_unlock_irqrestore(&hdmirx_registry_lock,flags);
		return 0;
	}
	spinlock_unlock_irqrestore(&hdmirx_registry_lock,flags);
	return ENOSPC;
}

void hdmirx_release_index(unsigned index){
	uintn_t flags=spinlock_lock_irqsave(&hdmirx_registry_lock);
	if(index<HDMIRX_MAX_DEVICES)hdmirx_indices&=~BIT(index);
	spinlock_unlock_irqrestore(&hdmirx_registry_lock,flags);
}

int hdmirx_get_resources(snps_hdmirx*rx){
	static const char*const clock_names[]={
		"aclk","audio","cr_para","pclk","ref","hclk_s_hdmirx","hclk_vo1",
	};
	static const char*const reset_names[]={"axi","apb","ref","biu"};
	int r;
	for(size_t i=0;i<ARRAY_SIZE(clock_names);i++){
		rx->clocks[i]=clk_get(rx->dev,clock_names[i]);
		if(!rx->clocks[i])return errno?:EPROBE_DEFER;
	}
	for(size_t i=0;i<ARRAY_SIZE(reset_names);i++){
		rx->resets[i]=reset_control_get(rx->dev,reset_names[i]);
		if(!rx->resets[i])return errno?:EPROBE_DEFER;
	}
	rx->grf=syscon_regmap_lookup_by_phandle(rx->dev,"rockchip,grf");
	if(!rx->grf)return errno?:EPROBE_DEFER;
	rx->vo1_grf=syscon_regmap_lookup_by_phandle(rx->dev,"rockchip,vo1-grf");
	if(!rx->vo1_grf)return errno?:EPROBE_DEFER;
	errno=0;
	rx->hpd_gpio=gpiod_get(rx->dev,"hpd",0);
	if(!rx->hpd_gpio)return errno?:EPROBE_DEFER;
	if((r=gpiod_request(rx->hpd_gpio,"snps-hdmirx-hpd"))!=0)return r;
	return gpiod_direction_input(rx->hpd_gpio);
}

int hdmirx_power_up(snps_hdmirx*rx){
	int r;
	for(size_t i=0;i<HDMIRX_CLOCK_COUNT;i++){
		if((r=clk_prepare_enable(rx->clocks[i]))!=0){
			while(i--)clk_disable_unprepare(rx->clocks[i]);
			return r;
		}
	}
	rx->clocks_enabled=true;
	for(size_t i=0;i<HDMIRX_RESET_COUNT;i++)
		if((r=reset_control_assert(rx->resets[i]))!=0)return r;
	usleep(150);
	for(size_t i=0;i<HDMIRX_RESET_COUNT;i++)
		if((r=reset_control_deassert(rx->resets[i]))!=0){
			while(i--)reset_control_assert(rx->resets[i]);
			return r;
		}
	usleep(150);
	return 0;
}

void hdmirx_put_resources(snps_hdmirx*rx){
	if(!rx)return;
	for(size_t i=HDMIRX_RESET_COUNT;i;i--)if(rx->resets[i-1U]){
		(void)reset_control_assert(rx->resets[i-1U]);
		reset_control_put(rx->resets[i-1U]);
		rx->resets[i-1U]=NULL;
	}
	if(rx->clocks_enabled){
		for(size_t i=HDMIRX_CLOCK_COUNT;i;i--)
			clk_disable_unprepare(rx->clocks[i-1U]);
		rx->clocks_enabled=false;
	}
	for(size_t i=0;i<HDMIRX_CLOCK_COUNT;i++)if(rx->clocks[i]){
		clk_put(rx->clocks[i]);
		rx->clocks[i]=NULL;
	}
	if(rx->hpd_gpio){
		gpiod_put(rx->hpd_gpio);
		rx->hpd_gpio=NULL;
	}
}

static int hdmirx_wait_bit(snps_hdmirx*rx,unsigned reg,uint32_t mask,uint32_t expected,bool grf,unsigned timeout_ms){
	uint32_t value=0;
	int r;
	for(unsigned i=0;i<timeout_ms;i++){
		if(grf){
			if((r=regmap_read(rx->grf,reg,&value))!=0)return r;
		}else value=hdmirx_read(rx,reg);
		if((value&mask)==expected)return 0;
		usleep(1000);
	}
	return ETIMEDOUT;
}

int hdmirx_phy_read(snps_hdmirx*rx,uint32_t phy_reg,uint32_t*value){
	uint32_t status;
	int r;
	if(unlikely(!value))return EINVAL;
	completion_reinit(&rx->cr_read_done);
	hdmirx_clear_interrupt(rx,MAINUNIT_2_INT_CLEAR,UINT32_MAX);
	hdmirx_update(rx,MAINUNIT_2_INT_MASK_N,PHYCREG_CR_READ_DONE,PHYCREG_CR_READ_DONE);
	hdmirx_write(rx,PHYCREG_CONFIG1,phy_reg);
	hdmirx_write(rx,PHYCREG_CONTROL,PHYCREG_CR_PARA_READ_P);
	if((r=wait_for_completion_timeout(&rx->cr_read_done,20))!=0){
		hdmirx_update(rx,MAINUNIT_2_INT_MASK_N,PHYCREG_CR_READ_DONE,0);
		return r;
	}
	status=hdmirx_read(rx,PHYCREG_STATUS);
	if(!(status&PHYCREG_CR_PARA_DATAVALID))return EIO;
	*value=FIELD_GET(PHYCREG_CR_PARA_RD_DATA_MASK,status);
	return 0;
}

static int hdmirx_phy_write(snps_hdmirx*rx,uint32_t phy_reg,uint32_t value){
	int r;
	completion_reinit(&rx->cr_write_done);
	hdmirx_clear_interrupt(rx,MAINUNIT_2_INT_CLEAR,UINT32_MAX);
	hdmirx_update(rx,MAINUNIT_2_INT_MASK_N,PHYCREG_CR_WRITE_DONE,PHYCREG_CR_WRITE_DONE);
	hdmirx_write(rx,PHYCREG_CONFIG1,phy_reg);
	hdmirx_write(rx,PHYCREG_CONFIG2,value);
	hdmirx_write(rx,PHYCREG_CONTROL,PHYCREG_CR_PARA_WRITE_P);
	if((r=wait_for_completion_timeout(&rx->cr_write_done,20))!=0){
		hdmirx_update(rx,MAINUNIT_2_INT_MASK_N,PHYCREG_CR_WRITE_DONE,0);
		return r;
	}
	return 0;
}

void hdmirx_tmds_ratio_config(snps_hdmirx*rx){
	bool ratio=!!(hdmirx_read(rx,SCDC_REGBANK_STATUS1)&SCDC_TMDSBITCLKRATIO);
	uintn_t flags;
	hdmirx_update(rx,PHY_CONFIG,TMDS_CLOCK_RATIO,ratio?TMDS_CLOCK_RATIO:0);
	flags=spinlock_lock_irqsave(&rx->state_lock);
	rx->tmds_clk_ratio=ratio;
	spinlock_unlock_irqrestore(&rx->state_lock,flags);
}

int hdmirx_phy_config(snps_hdmirx*rx){
	static const uint8_t ana_sequence[]={2,3,2,2,3,2,0,1,0,0};
	static const struct{
		uint32_t reg;
		uint32_t value;
	}cdr[]={
		{HDMIPCS_CDR_SETTING_3,CDR_SETTING_BOUNDARY_3_DEFAULT},
		{HDMIPCS_CDR_SETTING_4,CDR_SETTING_BOUNDARY_4_DEFAULT},
		{HDMIPCS_CDR_SETTING_5,CDR_SETTING_BOUNDARY_5_DEFAULT},
		{HDMIPCS_CDR_SETTING_6,CDR_SETTING_BOUNDARY_6_DEFAULT},
		{HDMIPCS_CDR_SETTING_7,CDR_SETTING_BOUNDARY_7_DEFAULT},
	};
	int r;
	hdmirx_clear_interrupt(rx,SCDC_INT_CLEAR,UINT32_MAX);
	hdmirx_update(rx,SCDC_INT_MASK_N,SCDCTMDSCCFG_CHG,SCDCTMDSCCFG_CHG);
	hdmirx_update(rx,PHY_CONFIG,REFFREQ_SEL_MASK,FIELD_PREP(REFFREQ_SEL_MASK,0));
	hdmirx_update(rx,PHY_CONFIG,RXDATA_WIDTH,RXDATA_WIDTH);
	hdmirx_update(rx,PHY_CONFIG,PHY_RESET,PHY_RESET);
	usleep(100);
	hdmirx_update(rx,PHY_CONFIG,PHY_RESET,0);
	usleep(100);
	hdmirx_write(rx,PHYCREG_CONFIG0,3);
	if((r=hdmirx_wait_bit(rx,SYS_GRF_SOC_STATUS1,HDMIRXPHY_SRAM_INIT_DONE,HDMIRXPHY_SRAM_INIT_DONE,true,10))!=0)
		return r;
	if((r=regmap_write(rx->grf,SYS_GRF_SOC_CON1,(HDMIRXPHY_SRAM_EXT_LD_DONE<<16)|HDMIRXPHY_SRAM_EXT_LD_DONE))!=0)
		return r;
	for(size_t i=0;i<ARRAY_SIZE(ana_sequence);i++)
		if((r=hdmirx_phy_write(rx,SUP_DIG_ANA_CREGS_SUP_ANA_NC,ana_sequence[i]))!=0)return r;
	for(size_t i=0;i<ARRAY_SIZE(cdr);i++)
		if((r=hdmirx_phy_write(rx,cdr[i].reg,cdr[i].value))!=0)return r;
	hdmirx_update(rx,PHY_CONFIG,PHY_PDDQ,0);
	if((r=hdmirx_wait_bit(rx,PHY_STATUS,PDDQ_ACK,0,false,10))!=0)return r;
	hdmirx_update(rx,PHY_CONFIG,HDMI_DISABLE,0);
	if((r=hdmirx_wait_bit(rx,PHY_STATUS,HDMI_DISABLE_ACK,0,false,50))!=0)
		return r;
	hdmirx_tmds_ratio_config(rx);
	return 0;
}
