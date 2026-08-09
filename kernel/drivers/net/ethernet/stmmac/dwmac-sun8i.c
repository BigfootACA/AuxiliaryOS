/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner sun8i/sun50i EMAC glue, adapted from Linux dwmac-sun8i. */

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
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/irq.h>
#include<kernel/log.h>
#include<kernel/memory.h>
#include<kernel/regulator.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<platform.h>
#include"stmmac.h"

#define EMAC_BASIC_CTL0       0x00
#define EMAC_BASIC_CTL1       0x04
#define EMAC_INT_STA          0x08
#define EMAC_INT_EN           0x0c
#define EMAC_TX_CTL0          0x10
#define EMAC_TX_CTL1          0x14
#define EMAC_TX_FLOW_CTL      0x1c
#define EMAC_TX_DESC_LIST     0x20
#define EMAC_RX_CTL0          0x24
#define EMAC_RX_CTL1          0x28
#define EMAC_RX_DESC_LIST     0x34
#define EMAC_RX_FRM_FLT       0x38
#define EMAC_MDIO_CMD         0x48
#define EMAC_MDIO_DATA        0x4c
#define EMAC_MACADDR_HI(n)    (0x50+(n)*8)
#define EMAC_MACADDR_LO(n)    (0x54+(n)*8)

#define EMAC_CTL1_RESET       BIT(0)
#define EMAC_CTL1_BURST8      (8U<<24)
#define EMAC_DUPLEX_FULL      BIT(0)
#define EMAC_SPEED_MASK       (3U<<2)
#define EMAC_SPEED_100        (3U<<2)
#define EMAC_SPEED_10         (2U<<2)
#define EMAC_FRM_FLT_RXALL    BIT(0)
#define EMAC_FRM_FLT_CTL      BIT(13)
#define EMAC_FRM_FLT_MULTI    BIT(16)
#define EMAC_RX_MD            BIT(1)
#define EMAC_RX_DMA_EN        BIT(30)
#define EMAC_RX_DMA_START     BIT(31)
#define EMAC_TX_MD            BIT(1)
#define EMAC_TX_NEXT_FRM      BIT(2)
#define EMAC_TX_DMA_EN        BIT(30)
#define EMAC_TX_DMA_START     BIT(31)
#define EMAC_RX_ENABLE        BIT(31)
#define EMAC_RX_DO_CRC        BIT(27)
#define EMAC_TX_ENABLE        BIT(31)
#define EMAC_TX_INT           BIT(0)
#define EMAC_TX_DMA_STOP      BIT(1)
#define EMAC_TX_BUF_UA        BIT(2)
#define EMAC_TX_TIMEOUT       BIT(3)
#define EMAC_TX_UNDERFLOW     BIT(4)
#define EMAC_RX_INT           BIT(8)
#define EMAC_RX_BUF_UA        BIT(9)
#define EMAC_RX_DMA_STOP      BIT(10)
#define EMAC_RX_TIMEOUT       BIT(11)
#define EMAC_RX_OVERFLOW      BIT(12)
#define EMAC_RGMII_STA        BIT(16)
#define EMAC_INT_MASK (EMAC_TX_INT|EMAC_TX_DMA_STOP|EMAC_TX_BUF_UA|\
	EMAC_TX_TIMEOUT|EMAC_TX_UNDERFLOW|EMAC_RX_INT|EMAC_RX_BUF_UA|\
	EMAC_RX_DMA_STOP|EMAC_RX_TIMEOUT|EMAC_RX_OVERFLOW|EMAC_RGMII_STA)

#define H3_EPHY_ADDR_SHIFT    20
#define H3_EPHY_CLK_SEL       BIT(18)
#define H3_EPHY_LED_POL       BIT(17)
#define H3_EPHY_SHUTDOWN      BIT(16)
#define H3_EPHY_SELECT        BIT(15)
#define SYSCON_RMII_EN        BIT(13)
#define SYSCON_ETXDC_SHIFT    10
#define SYSCON_ERXDC_SHIFT    5
#define SYSCON_EPIT           BIT(2)
#define SYSCON_ETCS_MASK      3U
#define SYSCON_ETCS_EXT_GMII  1U
#define SYSCON_ETCS_INT_GMII  2U

#define SUN8I_MDIO_BUSY       BIT(0)
#define SUN8I_MDIO_WRITE      BIT(1)

typedef struct sun8i_variant{
	unsigned syscon_reg;
	unsigned rx_delay_max;
	unsigned tx_delay_max;
	bool internal_phy;
	bool mii;
	bool rmii;
	bool rgmii;
}sun8i_variant;

typedef struct sun8i_glue{
	const sun8i_variant*variant;
	uint8_t*syscon;
	uint32_t syscon_saved;
	clk*ephy_clock;
	reset_control*ephy_reset;
	regulator*phy_supply;
	device phy_consumer;
	uintn_t syscon_mapping;
	size_t syscon_mapping_size;
	bool internal_phy;
	bool supply_enabled;
}sun8i_glue;

static const sun8i_variant sun8i_h3={
	.syscon_reg=0x30,.rx_delay_max=31,.tx_delay_max=7,
	.internal_phy=true,.mii=true,.rmii=true,.rgmii=true,
};
static const sun8i_variant sun8i_v3s={
	.syscon_reg=0x30,.internal_phy=true,.mii=true,
};
static const sun8i_variant sun8i_a83t={
	.syscon_reg=0x30,.rx_delay_max=31,.tx_delay_max=7,.mii=true,.rgmii=true,
};
static const sun8i_variant sun8i_r40={
	.syscon_reg=0x164,.rx_delay_max=7,.mii=true,.rgmii=true,
};
static const sun8i_variant sun50i_a64={
	.syscon_reg=0x30,.rx_delay_max=31,.tx_delay_max=7,
	.mii=true,.rmii=true,.rgmii=true,
};
static const sun8i_variant sun50i_h6={
	.syscon_reg=0x30,.rx_delay_max=31,.tx_delay_max=7,
	.mii=true,.rmii=true,.rgmii=true,
};
static const sun8i_variant sun50i_h616_emac1={
	.syscon_reg=0x34,.rx_delay_max=31,.tx_delay_max=7,.rmii=true,
};

static int sun8i_wait_clear(stmmac_priv*priv,unsigned reg,uint32_t mask){
	/* This is deliberately iteration based: probe precedes timer startup. */
	for(unsigned i=0;i<1000000;i++){
		if(!(stmmac_read(priv,reg)&mask))return 0;
		cpu_relax();
	}
	return -ETIMEDOUT;
}

static unsigned sun8i_mdio_divider(stmmac_priv*priv){
	uint64_t rate=priv->clock?clk_get_rate(priv->clock):0;
	if(rate>160000000)return 3;
	if(rate>80000000)return 2;
	if(rate>40000000)return 1;
	return 0;
}

static int sun8i_reset(stmmac_priv*priv){
	uint32_t value=stmmac_read(priv,EMAC_BASIC_CTL1);
	stmmac_write(priv,EMAC_BASIC_CTL1,value|EMAC_CTL1_RESET);
	return sun8i_wait_clear(priv,EMAC_BASIC_CTL1,EMAC_CTL1_RESET);
}

static int sun8i_init(stmmac_priv*priv){
	if(priv->rx_desc_dma>UINT32_MAX||priv->tx_desc_dma>UINT32_MAX)return EOVERFLOW;
	stmmac_write(priv,EMAC_RX_CTL1,0);
	stmmac_write(priv,EMAC_TX_CTL1,0);
	stmmac_write(priv,EMAC_RX_DESC_LIST,(uint32_t)priv->rx_desc_dma);
	stmmac_write(priv,EMAC_TX_DESC_LIST,(uint32_t)priv->tx_desc_dma);
	stmmac_write(priv,EMAC_BASIC_CTL1,EMAC_CTL1_BURST8);
	stmmac_write(priv,EMAC_RX_CTL1,EMAC_RX_MD);
	stmmac_write(priv,EMAC_TX_CTL1,EMAC_TX_MD|EMAC_TX_NEXT_FRM);
	stmmac_write(priv,EMAC_INT_STA,0x01ffffffU);
	stmmac_write(priv,EMAC_INT_EN,EMAC_INT_MASK);
	return 0;
}

static void sun8i_start(stmmac_priv*priv){
	uint32_t value=stmmac_read(priv,EMAC_TX_CTL0);
	stmmac_write(priv,EMAC_TX_CTL0,value|EMAC_TX_ENABLE);
	value=stmmac_read(priv,EMAC_RX_CTL0);
	stmmac_write(priv,EMAC_RX_CTL0,value|EMAC_RX_ENABLE|EMAC_RX_DO_CRC);
	value=stmmac_read(priv,EMAC_TX_CTL1);
	stmmac_write(priv,EMAC_TX_CTL1,value|EMAC_TX_DMA_EN|EMAC_TX_DMA_START);
	value=stmmac_read(priv,EMAC_RX_CTL1);
	stmmac_write(priv,EMAC_RX_CTL1,value|EMAC_RX_DMA_EN|EMAC_RX_DMA_START);
}

static void sun8i_stop(stmmac_priv*priv){
	uint32_t value;
	stmmac_write(priv,EMAC_INT_EN,0);
	value=stmmac_read(priv,EMAC_TX_CTL1);
	stmmac_write(priv,EMAC_TX_CTL1,value&~EMAC_TX_DMA_EN);
	value=stmmac_read(priv,EMAC_RX_CTL1);
	stmmac_write(priv,EMAC_RX_CTL1,value&~EMAC_RX_DMA_EN);
	value=stmmac_read(priv,EMAC_TX_CTL0);
	stmmac_write(priv,EMAC_TX_CTL0,value&~EMAC_TX_ENABLE);
	value=stmmac_read(priv,EMAC_RX_CTL0);
	stmmac_write(priv,EMAC_RX_CTL0,value&~EMAC_RX_ENABLE);
	stmmac_write(priv,EMAC_INT_STA,0x01ffffffU);
}

static void sun8i_kick_tx(stmmac_priv*priv,dma_addr_t tail){
	uint32_t value=stmmac_read(priv,EMAC_TX_CTL1);
	(void)tail;
	stmmac_write(priv,EMAC_TX_CTL1,value|EMAC_TX_DMA_EN|EMAC_TX_DMA_START);
}

static void sun8i_kick_rx(stmmac_priv*priv,dma_addr_t tail){
	uint32_t value=stmmac_read(priv,EMAC_RX_CTL1);
	(void)tail;
	stmmac_write(priv,EMAC_RX_CTL1,value|EMAC_RX_DMA_EN|EMAC_RX_DMA_START);
}

static uint32_t sun8i_irq(stmmac_priv*priv){
	uint32_t status=stmmac_read(priv,EMAC_INT_STA)&EMAC_INT_MASK,result=0;
	if(!status)return 0;
	stmmac_write(priv,EMAC_INT_STA,status);
	if(status&(EMAC_RX_INT|EMAC_RX_BUF_UA))result|=STMMAC_IRQ_RX;
	if(status&(EMAC_TX_INT|EMAC_TX_BUF_UA))result|=STMMAC_IRQ_TX;
	if(status&(EMAC_TX_DMA_STOP|EMAC_TX_TIMEOUT|EMAC_TX_UNDERFLOW|
		EMAC_RX_DMA_STOP|EMAC_RX_TIMEOUT|EMAC_RX_OVERFLOW))
		result|=STMMAC_IRQ_FATAL;
	return result;
}

static void sun8i_set_mac(stmmac_priv*priv,const uint8_t mac[6]){
	uint32_t high=(uint32_t)mac[4]|((uint32_t)mac[5]<<8);
	uint32_t low=(uint32_t)mac[0]|((uint32_t)mac[1]<<8)|
		((uint32_t)mac[2]<<16)|((uint32_t)mac[3]<<24);
	stmmac_write(priv,EMAC_MACADDR_HI(0),high);
	stmmac_write(priv,EMAC_MACADDR_LO(0),low);
}

static void sun8i_set_filter(stmmac_priv*priv,uint32_t flags){
	uint32_t value=EMAC_FRM_FLT_CTL;
	if(flags&NETDEV_F_PROMISC)value=EMAC_FRM_FLT_RXALL;
	else if(flags&NETDEV_F_ALLMULTI)value|=EMAC_FRM_FLT_MULTI;
	stmmac_write(priv,EMAC_RX_FRM_FLT,value);
}

static void sun8i_set_link(stmmac_priv*priv,int speed,int duplex){
	uint32_t value=stmmac_read(priv,EMAC_BASIC_CTL0);
	value&=~(EMAC_SPEED_MASK|EMAC_DUPLEX_FULL);
	if(speed==SPEED_100)value|=EMAC_SPEED_100;
	else if(speed==SPEED_10)value|=EMAC_SPEED_10;
	if(duplex==DUPLEX_FULL)value|=EMAC_DUPLEX_FULL;
	stmmac_write(priv,EMAC_BASIC_CTL0,value);
}

static int sun8i_mdio_read(stmmac_priv*priv,int addr,int reg){
	uint32_t command;
	int r;
	if((r=sun8i_wait_clear(priv,EMAC_MDIO_CMD,SUN8I_MDIO_BUSY))<0)return r;
	command=((uint32_t)(addr&31)<<12)|((uint32_t)(reg&31)<<4)|
		(sun8i_mdio_divider(priv)<<20)|SUN8I_MDIO_BUSY;
	stmmac_write(priv,EMAC_MDIO_CMD,command);
	if((r=sun8i_wait_clear(priv,EMAC_MDIO_CMD,SUN8I_MDIO_BUSY))<0)return r;
	return (int)(stmmac_read(priv,EMAC_MDIO_DATA)&0xffffU);
}

static int sun8i_mdio_write(stmmac_priv*priv,int addr,int reg,uint16_t data){
	uint32_t command;
	int r;
	if((r=sun8i_wait_clear(priv,EMAC_MDIO_CMD,SUN8I_MDIO_BUSY))<0)return r;
	stmmac_write(priv,EMAC_MDIO_DATA,data);
	command=((uint32_t)(addr&31)<<12)|((uint32_t)(reg&31)<<4)|
		(sun8i_mdio_divider(priv)<<20)|SUN8I_MDIO_WRITE|SUN8I_MDIO_BUSY;
	stmmac_write(priv,EMAC_MDIO_CMD,command);
	return sun8i_wait_clear(priv,EMAC_MDIO_CMD,SUN8I_MDIO_BUSY);
}

const stmmac_hw_ops stmmac_sun8i_ops={
	.name="Allwinner sun8i EMAC",.reset=sun8i_reset,.init=sun8i_init,
	.start=sun8i_start,.stop=sun8i_stop,.kick_tx=sun8i_kick_tx,
	.kick_rx=sun8i_kick_rx,.irq_status=sun8i_irq,.set_mac=sun8i_set_mac,
	.set_filter=sun8i_set_filter,.set_link=sun8i_set_link,
	.mdio_read=sun8i_mdio_read,.mdio_write=sun8i_mdio_write,
};

static bool sun8i_property_present(of_node*node,const char*name){
	fdt tree=of_node_get_fdt(node);
	int length;
	return tree&&fdt_getprop(tree,node->node,name,&length)!=NULL;
}

static int sun8i_get_phy_node(stmmac_priv*priv,of_node*out,unsigned*address,
	bool*internal){
	uint32_t phandle,reg=0,parent_reg=UINT32_MAX;
	fdt tree=of_node_get_fdt(&priv->dev->of);
	int parent;
	if(of_read_u32(&priv->dev->of,"phy-handle",&phandle)<0||
	   of_find_node_by_phandle(&priv->dev->of,phandle,out)!=0)return ENOENT;
	(void)of_read_u32(out,"reg",&reg);
	parent=tree?fdt_parent_offset(tree,out->node):-1;
	if(parent>=0){
		of_node parent_node={.fdt=out->fdt,.node=parent};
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
	if(of_read_u32(&priv->dev->of,"syscon",&phandle)<0||
	   of_find_node_by_phandle(&priv->dev->of,phandle,&node)!=0)return ENODEV;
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
	if(!glue->ephy_reset&&errno){r=errno;goto fail_clock;}
	if(glue->ephy_reset&&(r=reset_control_reset(glue->ephy_reset))!=0)
		goto fail_reset;
	return 0;
fail_reset:
	reset_control_put(glue->ephy_reset),glue->ephy_reset=NULL;
fail_clock:
	if(glue->ephy_clock)clk_disable_unprepare(glue->ephy_clock);
	clk_put(glue->ephy_clock),glue->ephy_clock=NULL;
	return r;
}

static void sun8i_cleanup(stmmac_priv*priv){
	sun8i_glue*glue=priv?priv->glue:NULL;
	if(!glue)return;
	if(glue->syscon)mmio_write32(glue->syscon,glue->syscon_saved);
	if(glue->ephy_reset)(void)reset_control_assert(glue->ephy_reset);
	reset_control_put(glue->ephy_reset);
	if(glue->ephy_clock)clk_disable_unprepare(glue->ephy_clock);
	clk_put(glue->ephy_clock);
	if(glue->supply_enabled)(void)regulator_disable(glue->phy_supply);
	regulator_put(glue->phy_supply);
	if(glue->syscon_mapping)
		(void)mm_unmap_virt(glue->syscon_mapping,glue->syscon_mapping_size);
	free(glue);
	priv->glue=NULL;
}

static int sun8i_setup(stmmac_priv*priv){
	const sun8i_variant*variant=priv->glue;
	sun8i_glue*glue;
	of_node phy_node;
	char*mode_name;
	phy_interface_t mode;
	uint32_t value=0,delay;
	unsigned phy_addr=0;
	bool internal=false;
	int r;
	if(unlikely(!variant||!(glue=zalloc(sizeof(*glue)))))return ENOMEM;
	glue->variant=variant,priv->glue=glue;
	glue->phy_supply=regulator_get_optional(priv->dev,"phy");
	if(!glue->phy_supply&&errno!=ENODEV){r=errno;goto fail;}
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
			if(!variant->mii){r=EINVAL;goto fail;}
			break;
		case PHY_INTERFACE_MODE_RMII:
			if(!variant->rmii){r=EINVAL;goto fail;}
			value|=SYSCON_RMII_EN|SYSCON_ETCS_EXT_GMII;
			break;
		case PHY_INTERFACE_MODE_RGMII:
		case PHY_INTERFACE_MODE_RGMII_ID:
		case PHY_INTERFACE_MODE_RGMII_RXID:
		case PHY_INTERFACE_MODE_RGMII_TXID:
			if(!variant->rgmii){r=EINVAL;goto fail;}
			value|=SYSCON_EPIT|SYSCON_ETCS_INT_GMII;
			break;
		default:r=EINVAL;goto fail;
	}
	if(of_read_u32(&priv->dev->of,"allwinner,tx-delay-ps",&delay)>=0){
		if(delay%100||delay/100>variant->tx_delay_max){r=EINVAL;goto fail;}
		value|=(delay/100)<<SYSCON_ETXDC_SHIFT;
	}
	if(of_read_u32(&priv->dev->of,"allwinner,rx-delay-ps",&delay)>=0){
		if(delay%100||delay/100>variant->rx_delay_max){r=EINVAL;goto fail;}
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
	sun8i_cleanup(priv);
	return r;
}

static const stmmac_platform_data sun8i_h3_platform={
	.ops=&stmmac_sun8i_ops,.setup=sun8i_setup,.cleanup=sun8i_cleanup,
	.private=(void*)&sun8i_h3,
};
static const stmmac_platform_data sun8i_v3s_platform={
	.ops=&stmmac_sun8i_ops,.setup=sun8i_setup,.cleanup=sun8i_cleanup,
	.private=(void*)&sun8i_v3s,
};
static const stmmac_platform_data sun8i_a83t_platform={
	.ops=&stmmac_sun8i_ops,.setup=sun8i_setup,.cleanup=sun8i_cleanup,
	.private=(void*)&sun8i_a83t,
};
static const stmmac_platform_data sun8i_r40_platform={
	.ops=&stmmac_sun8i_ops,.setup=sun8i_setup,.cleanup=sun8i_cleanup,
	.private=(void*)&sun8i_r40,
};
static const stmmac_platform_data sun50i_a64_platform={
	.ops=&stmmac_sun8i_ops,.setup=sun8i_setup,.cleanup=sun8i_cleanup,
	.private=(void*)&sun50i_a64,
};
static const stmmac_platform_data sun50i_h6_platform={
	.ops=&stmmac_sun8i_ops,.setup=sun8i_setup,.cleanup=sun8i_cleanup,
	.private=(void*)&sun50i_h6,
};
static const stmmac_platform_data sun50i_h616_emac1_platform={
	.ops=&stmmac_sun8i_ops,.setup=sun8i_setup,.cleanup=sun8i_cleanup,
	.private=(void*)&sun50i_h616_emac1,
};

static of_match sun8i_dwmac_of_match[]={
	{"allwinner,sun8i-h3-emac",&sun8i_h3_platform},
	{"allwinner,sun8i-v3s-emac",&sun8i_v3s_platform},
	{"allwinner,sun8i-a83t-emac",&sun8i_a83t_platform},
	{"allwinner,sun8i-r40-gmac",&sun8i_r40_platform},
	{"allwinner,sun50i-a64-emac",&sun50i_a64_platform},
	{"allwinner,sun50i-h6-emac",&sun50i_h6_platform},
	{"allwinner,sun50i-h616-emac1",&sun50i_h616_emac1_platform},
	{NULL,NULL},
};

static int sun8i_dwmac_probe(device*dev){
	const stmmac_platform_data*plat=dev&&dev->of.match?
		dev->of.match->data:NULL;
	return stmmac_probe(dev,plat);
}

static driver sun8i_dwmac_driver={
	.id="dwmac-sun8i",.name="Allwinner sun8i DesignWare Ethernet MAC",
	.type=DRIVER_NET,.data_size=sizeof(stmmac_priv),.probe=sun8i_dwmac_probe,
	.of=sun8i_dwmac_of_match,
	.features={.mmio=true,.translatable=true,.irq=true},
};

REGISTER_DRIVER(sun8i_dwmac_driver);
