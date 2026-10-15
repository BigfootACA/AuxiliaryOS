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
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/power/regulator.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<platform.h>
#include"../stmmac.h"
#include"sun8i.h"

const sun8i_variant sun8i_h3={
	.syscon_reg=0x30,
	.rx_delay_max=31,
	.tx_delay_max=7,
	.internal_phy=true,
	.mii=true,
	.rmii=true,
	.rgmii=true,
};
const sun8i_variant sun8i_v3s={
	.syscon_reg=0x30,
	.internal_phy=true,
	.mii=true,
};
const sun8i_variant sun8i_a83t={
	.syscon_reg=0x30,
	.rx_delay_max=31,
	.tx_delay_max=7,
	.mii=true,
	.rgmii=true,
};
const sun8i_variant sun8i_r40={
	.syscon_reg=0x164,
	.rx_delay_max=7,
	.mii=true,
	.rgmii=true,
};
const sun8i_variant sun50i_a64={
	.syscon_reg=0x30,
	.rx_delay_max=31,
	.tx_delay_max=7,
	.mii=true,
	.rmii=true,
	.rgmii=true,
};
const sun8i_variant sun50i_h6={
	.syscon_reg=0x30,
	.rx_delay_max=31,
	.tx_delay_max=7,
	.mii=true,
	.rmii=true,
	.rgmii=true,
};
const sun8i_variant sun50i_h616_emac1={
	.syscon_reg=0x34,
	.rx_delay_max=31,
	.tx_delay_max=7,
	.rmii=true,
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
	if (priv->rx_desc_hw > UINT32_MAX || priv->tx_desc_hw > UINT32_MAX)
		return EOVERFLOW;
	stmmac_write(priv,EMAC_RX_CTL1,0);
	stmmac_write(priv,EMAC_TX_CTL1,0);
	stmmac_write(priv, EMAC_RX_DESC_LIST, (uint32_t)priv->rx_desc_hw);
	stmmac_write(priv, EMAC_TX_DESC_LIST, (uint32_t)priv->tx_desc_hw);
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

const stmmac_hw_ops stmmac_sun8i_ops = {
	.name = "Allwinner sun8i EMAC",
	.min_mmio_size = 0x100,
	.reset = sun8i_reset,
	.init = sun8i_init,
	.start = sun8i_start,
	.stop = sun8i_stop,
	.kick_tx = sun8i_kick_tx,
	.kick_rx = sun8i_kick_rx,
	.irq_status = sun8i_irq,
	.set_mac = sun8i_set_mac,
	.set_filter = sun8i_set_filter,
	.set_link = sun8i_set_link,
	.mdio_read = sun8i_mdio_read,
	.mdio_write = sun8i_mdio_write,
};
