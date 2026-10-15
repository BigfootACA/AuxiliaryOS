/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Synopsys GMAC 3.x and GMAC4 platform glue, based on Linux stmmac. */

#define TAG "dwmac"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<platform.h>
#include"stmmac.h"

/* GMAC 3.x MAC and DMA registers. */
#define GMAC3_CONFIG          0x0000
#define GMAC3_FRAME_FILTER    0x0004
#define GMAC3_MII_ADDR        0x0010
#define GMAC3_MII_DATA        0x0014
#define GMAC3_ADDR_HIGH       0x0040
#define GMAC3_ADDR_LOW        0x0044
#define GMAC3_CONFIG_PS       BIT(15)
#define GMAC3_CONFIG_FES      BIT(14)
#define GMAC3_CONFIG_DM       BIT(11)
#define GMAC3_CONFIG_TE       BIT(3)
#define GMAC3_CONFIG_RE       BIT(2)
#define GMAC_FILTER_PR        BIT(0)
#define GMAC_FILTER_PM        BIT(4)
#define GMAC_FILTER_PCF       BIT(7)
#define DMA3_BUS_MODE         0x1000
#define DMA3_TX_POLL          0x1004
#define DMA3_RX_POLL          0x1008
#define DMA3_RX_BASE          0x100c
#define DMA3_TX_BASE          0x1010
#define DMA3_STATUS           0x1014
#define DMA3_CONTROL          0x1018
#define DMA3_INT_ENABLE       0x101c
#define DMA3_BUS_RESET        BIT(0)
#define DMA3_BUS_PBL          (8U<<8)
#define DMA3_BUS_RPBL         (8U<<17)
#define DMA3_BUS_USP          BIT(23)
#define DMA3_BUS_AAL          BIT(25)
#define DMA3_CONTROL_SR       BIT(1)
#define DMA3_CONTROL_OSF      BIT(2)
#define DMA3_CONTROL_ST       BIT(13)
#define DMA3_CONTROL_FTF      BIT(20)
#define DMA3_CONTROL_TSF      BIT(21)
#define DMA3_CONTROL_RSF      BIT(25)
#define DMA3_STATUS_TI        BIT(0)
#define DMA3_STATUS_TU        BIT(2)
#define DMA3_STATUS_RI        BIT(6)
#define DMA3_STATUS_RU        BIT(7)
#define DMA3_STATUS_FBI       BIT(13)
#define DMA3_STATUS_AIS       BIT(15)
#define DMA3_STATUS_NIS       BIT(16)
#define DMA3_INT_MASK (DMA3_STATUS_TI|DMA3_STATUS_TU|DMA3_STATUS_RI|\
	DMA3_STATUS_RU|DMA3_STATUS_FBI|DMA3_STATUS_AIS|DMA3_STATUS_NIS)

/* GMAC4 MAC, MTL and channel zero registers. */
#define GMAC4_CONFIG          0x0000
#define GMAC4_PACKET_FILTER   0x0008
#define GMAC4_RXQ_CTRL0       0x00a0
#define GMAC4_MDIO_ADDR       0x0200
#define GMAC4_MDIO_DATA       0x0204
#define GMAC4_ADDR_HIGH       0x0300
#define GMAC4_ADDR_LOW        0x0304
#define GMAC4_CONFIG_PS       BIT(15)
#define GMAC4_CONFIG_FES      BIT(14)
#define GMAC4_CONFIG_DM       BIT(13)
#define GMAC4_CONFIG_TE       BIT(1)
#define GMAC4_CONFIG_RE       BIT(0)
#define GMAC4_FILTER_PR       BIT(0)
#define GMAC4_FILTER_PM       BIT(4)
#define GMAC4_FILTER_PCF      BIT(7)
#define GMAC4_MTL_TXQ0        0x0d00
#define GMAC4_MTL_RXQ0        0x0d30
#define GMAC4_MTL_TXQEN       BIT(3)
#define GMAC4_MTL_TSF         BIT(1)
#define GMAC4_MTL_RSF         BIT(5)
#define DMA4_MODE             0x1000
#define DMA4_SYSBUS           0x1004
#define DMA4_MODE_RESET       BIT(0)
#define DMA4_SYSBUS_AAL       BIT(12)
#define DMA4_CHAN_CONTROL     0x1100
#define DMA4_TX_CONTROL       0x1104
#define DMA4_RX_CONTROL       0x1108
#define DMA4_TX_BASE_HI       0x1110
#define DMA4_TX_BASE_LO       0x1114
#define DMA4_RX_BASE_HI       0x1118
#define DMA4_RX_BASE_LO       0x111c
#define DMA4_TX_TAIL          0x1120
#define DMA4_RX_TAIL          0x1128
#define DMA4_TX_RING_LEN      0x112c
#define DMA4_RX_RING_LEN      0x1130
#define DMA4_INT_ENABLE       0x1134
#define DMA4_STATUS           0x1160
#define DMA4_TX_PBL           (8U<<16)
#define DMA4_RX_PBL           (8U<<16)
#define DMA4_RX_BUFSIZE       (STMMAC_BUFFER_SIZE<<1)
#define DMA4_TX_OSP           BIT(4)
#define DMA4_TX_START         BIT(0)
#define DMA4_RX_START         BIT(0)
#define DMA4_STATUS_TI        BIT(0)
#define DMA4_STATUS_TBU       BIT(2)
#define DMA4_STATUS_RI        BIT(6)
#define DMA4_STATUS_RBU       BIT(7)
#define DMA4_STATUS_FBE       BIT(12)
#define DMA4_STATUS_AIS       BIT(14)
#define DMA4_STATUS_NIS       BIT(15)
#define DMA4_INT_MASK (DMA4_STATUS_TI|DMA4_STATUS_TBU|DMA4_STATUS_RI|\
	DMA4_STATUS_RBU|DMA4_STATUS_FBE|DMA4_STATUS_AIS|DMA4_STATUS_NIS)
#define DMA4_INT_ENABLE_400   (BIT(16)|BIT(15)|BIT(12)|BIT(8)|BIT(7)|BIT(6)|BIT(0))
#define DMA4_INT_ENABLE_410   (BIT(15)|BIT(14)|BIT(12)|BIT(8)|BIT(7)|BIT(6)|BIT(0))

#define MDIO_BUSY             BIT(0)
#define MDIO_WRITE            BIT(1)
#define MDIO4_WRITE           (1U<<2)
#define MDIO4_READ            (3U<<2)

static int dwmac_wait_clear(stmmac_priv*priv,unsigned reg,uint32_t mask){
	for(unsigned i=0;i<STMMAC_MDIO_TIMEOUT;i++){
		if(!(stmmac_read(priv,reg)&mask))return 0;
		cpu_relax();
	}
	return -ETIMEDOUT;
}

static unsigned dwmac_mdio_divider(stmmac_priv*priv){
	uint64_t rate=priv->clock?clk_get_rate(priv->clock):0;
	if(rate>=500000000)return 7;
	if(rate>=300000000)return 6;
	if(rate>=250000000)return 5;
	if(rate>=150000000)return 4;
	if(rate>=100000000)return 1;
	if(rate>=60000000)return 0;
	if(rate>=35000000)return 3;
	return 2;
}

static void dwmac_set_address(stmmac_priv*priv,unsigned high_reg,unsigned low_reg,const uint8_t mac[6]){
	uint32_t high=(uint32_t)mac[4]|((uint32_t)mac[5]<<8);
	uint32_t low=(uint32_t)mac[0]|((uint32_t)mac[1]<<8)|
		((uint32_t)mac[2]<<16)|((uint32_t)mac[3]<<24);
	stmmac_write(priv,high_reg,high);
	stmmac_write(priv,low_reg,low);
}

static int dwmac3_reset(stmmac_priv*priv){
	stmmac_write(priv,DMA3_BUS_MODE,DMA3_BUS_RESET);
	return dwmac_wait_clear(priv,DMA3_BUS_MODE,DMA3_BUS_RESET);
}

static int dwmac3_init(stmmac_priv*priv){
	if (priv->rx_desc_hw > UINT32_MAX || priv->tx_desc_hw > UINT32_MAX)
		return EOVERFLOW;
	stmmac_write(priv,DMA3_BUS_MODE,DMA3_BUS_PBL|DMA3_BUS_RPBL|DMA3_BUS_USP|DMA3_BUS_AAL);
	stmmac_write(priv, DMA3_RX_BASE, (uint32_t)priv->rx_desc_hw);
	stmmac_write(priv, DMA3_TX_BASE, (uint32_t)priv->tx_desc_hw);
	stmmac_write(priv,DMA3_STATUS,UINT32_MAX);
	stmmac_write(
		priv,DMA3_CONTROL,
		DMA3_CONTROL_OSF|DMA3_CONTROL_TSF|DMA3_CONTROL_RSF|DMA3_CONTROL_FTF
	);
	stmmac_write(priv,DMA3_INT_ENABLE,DMA3_INT_MASK);
	return 0;
}

static void dwmac3_start(stmmac_priv*priv){
	uint32_t value=stmmac_read(priv,GMAC3_CONFIG);
	stmmac_write(priv,GMAC3_CONFIG,value|GMAC3_CONFIG_TE|GMAC3_CONFIG_RE);
	value=stmmac_read(priv,DMA3_CONTROL);
	stmmac_write(priv,DMA3_CONTROL,value|DMA3_CONTROL_ST|DMA3_CONTROL_SR);
	stmmac_write(priv,DMA3_RX_POLL,0);
}

static void dwmac3_stop(stmmac_priv*priv){
	uint32_t value;
	stmmac_write(priv,DMA3_INT_ENABLE,0);
	value=stmmac_read(priv,DMA3_CONTROL);
	stmmac_write(priv,DMA3_CONTROL,value&~(DMA3_CONTROL_ST|DMA3_CONTROL_SR));
	value=stmmac_read(priv,GMAC3_CONFIG);
	stmmac_write(priv,GMAC3_CONFIG,value&~(GMAC3_CONFIG_TE|GMAC3_CONFIG_RE));
	stmmac_write(priv,DMA3_STATUS,UINT32_MAX);
}

static void dwmac3_kick_tx(stmmac_priv*priv,dma_addr_t tail){
	(void)tail;
	stmmac_write(priv,DMA3_TX_POLL,0);
}

static void dwmac3_kick_rx(stmmac_priv*priv,dma_addr_t tail){
	(void)tail;
	stmmac_write(priv,DMA3_RX_POLL,0);
}

static uint32_t dwmac3_irq(stmmac_priv*priv){
	uint32_t raw=stmmac_read(priv,DMA3_STATUS),result=0;
	uint32_t status=raw&DMA3_INT_MASK;
	if(!status)return 0;
	stmmac_write(priv,DMA3_STATUS,status);
	if(status&(DMA3_STATUS_RI|DMA3_STATUS_RU))result|=STMMAC_IRQ_RX;
	if(status&(DMA3_STATUS_TI|DMA3_STATUS_TU))result|=STMMAC_IRQ_TX;
	if(status&DMA3_STATUS_FBI)result|=STMMAC_IRQ_FATAL;
	return result;
}

static void dwmac3_set_mac(stmmac_priv*priv,const uint8_t mac[6]){
	dwmac_set_address(priv,GMAC3_ADDR_HIGH,GMAC3_ADDR_LOW,mac);
}

static void dwmac3_set_filter(stmmac_priv*priv,uint32_t flags){
	uint32_t value=GMAC_FILTER_PCF;
	if(flags&NETDEV_F_PROMISC)value|=GMAC_FILTER_PR;
	if(flags&NETDEV_F_ALLMULTI)value|=GMAC_FILTER_PM;
	stmmac_write(priv,GMAC3_FRAME_FILTER,value);
}

static void dwmac3_set_link(stmmac_priv*priv,int speed,int duplex){
	uint32_t value=stmmac_read(priv,GMAC3_CONFIG);
	value&=~(GMAC3_CONFIG_PS|GMAC3_CONFIG_FES|GMAC3_CONFIG_DM);
	if(speed!=SPEED_1000)value|=GMAC3_CONFIG_PS;
	if(speed==SPEED_100)value|=GMAC3_CONFIG_FES;
	if(duplex==DUPLEX_FULL)value|=GMAC3_CONFIG_DM;
	stmmac_write(priv,GMAC3_CONFIG,value);
}

static int dwmac3_mdio_read(stmmac_priv*priv,int addr,int reg){
	uint32_t command;
	int r;
	if((r=dwmac_wait_clear(priv,GMAC3_MII_ADDR,MDIO_BUSY))<0)return r;
	command=((uint32_t)(addr&31)<<11)|((uint32_t)(reg&31)<<6)|
		(dwmac_mdio_divider(priv)<<2)|MDIO_BUSY;
	stmmac_write(priv,GMAC3_MII_ADDR,command);
	if((r=dwmac_wait_clear(priv,GMAC3_MII_ADDR,MDIO_BUSY))<0)return r;
	return (int)(stmmac_read(priv,GMAC3_MII_DATA)&0xffffU);
}

static int dwmac3_mdio_write(stmmac_priv*priv,int addr,int reg,uint16_t value){
	uint32_t command;
	int r;
	if((r=dwmac_wait_clear(priv,GMAC3_MII_ADDR,MDIO_BUSY))<0)return r;
	stmmac_write(priv,GMAC3_MII_DATA,value);
	command=((uint32_t)(addr&31)<<11)|((uint32_t)(reg&31)<<6)|
		(dwmac_mdio_divider(priv)<<2)|MDIO_WRITE|MDIO_BUSY;
	stmmac_write(priv,GMAC3_MII_ADDR,command);
	return dwmac_wait_clear(priv,GMAC3_MII_ADDR,MDIO_BUSY);
}

const stmmac_hw_ops stmmac_dwmac1000_ops = {
	.name = "Synopsys DWMAC 3.x",
	.min_mmio_size = 0x1020,
	.reset = dwmac3_reset,
	.init = dwmac3_init,
	.start = dwmac3_start,
	.stop = dwmac3_stop,
	.kick_tx = dwmac3_kick_tx,
	.kick_rx = dwmac3_kick_rx,
	.irq_status = dwmac3_irq,
	.set_mac = dwmac3_set_mac,
	.set_filter = dwmac3_set_filter,
	.set_link = dwmac3_set_link,
	.mdio_read = dwmac3_mdio_read,
	.mdio_write = dwmac3_mdio_write,
};

static int dwmac4_reset(stmmac_priv*priv){
	stmmac_write(priv,DMA4_MODE,DMA4_MODE_RESET);
	return dwmac_wait_clear(priv,DMA4_MODE,DMA4_MODE_RESET);
}

static int dwmac4_init(stmmac_priv*priv){
	uint32_t value;
	stmmac_write(priv,DMA4_SYSBUS,DMA4_SYSBUS_AAL);
	stmmac_write(priv, DMA4_TX_BASE_HI, (uint32_t)(priv->tx_desc_hw >> 32));
	stmmac_write(priv, DMA4_TX_BASE_LO, (uint32_t)priv->tx_desc_hw);
	stmmac_write(priv, DMA4_RX_BASE_HI, (uint32_t)(priv->rx_desc_hw >> 32));
	stmmac_write(priv, DMA4_RX_BASE_LO, (uint32_t)priv->rx_desc_hw);
	stmmac_write(priv,DMA4_TX_RING_LEN,STMMAC_TX_RING_SIZE-1);
	stmmac_write(priv,DMA4_RX_RING_LEN,STMMAC_RX_RING_SIZE-1);
	stmmac_write(priv,DMA4_TX_CONTROL,DMA4_TX_PBL|DMA4_TX_OSP);
	stmmac_write(priv,DMA4_RX_CONTROL,DMA4_RX_PBL|DMA4_RX_BUFSIZE);
	value=stmmac_read(priv,GMAC4_MTL_TXQ0);
	stmmac_write(priv,GMAC4_MTL_TXQ0,value|GMAC4_MTL_TXQEN|GMAC4_MTL_TSF);
	value=stmmac_read(priv,GMAC4_MTL_RXQ0);
	stmmac_write(priv,GMAC4_MTL_RXQ0,value|GMAC4_MTL_RSF);
	value=stmmac_read(priv,GMAC4_RXQ_CTRL0);
	stmmac_write(priv,GMAC4_RXQ_CTRL0,(value&~3U)|2U);
	stmmac_write(priv,DMA4_STATUS,UINT32_MAX);
	stmmac_write(
		priv,DMA4_INT_ENABLE,
		(stmmac_read(priv,0x110)&0xffU)>=0x41?DMA4_INT_ENABLE_410:DMA4_INT_ENABLE_400
	);
	stmmac_write(priv, DMA4_RX_TAIL,
		     (uint32_t)(priv->rx_desc_hw +
				STMMAC_RX_RING_SIZE * sizeof(stmmac_desc)));
	return 0;
}

static void dwmac4_start(stmmac_priv*priv){
	uint32_t value=stmmac_read(priv,GMAC4_CONFIG);
	stmmac_write(priv,GMAC4_CONFIG,value|GMAC4_CONFIG_TE|GMAC4_CONFIG_RE);
	value=stmmac_read(priv,DMA4_TX_CONTROL);
	stmmac_write(priv,DMA4_TX_CONTROL,value|DMA4_TX_START);
	value=stmmac_read(priv,DMA4_RX_CONTROL);
	stmmac_write(priv,DMA4_RX_CONTROL,value|DMA4_RX_START);
}

static void dwmac4_stop(stmmac_priv*priv){
	uint32_t value;
	stmmac_write(priv,DMA4_INT_ENABLE,0);
	value=stmmac_read(priv,DMA4_TX_CONTROL);
	stmmac_write(priv,DMA4_TX_CONTROL,value&~DMA4_TX_START);
	value=stmmac_read(priv,DMA4_RX_CONTROL);
	stmmac_write(priv,DMA4_RX_CONTROL,value&~DMA4_RX_START);
	value=stmmac_read(priv,GMAC4_CONFIG);
	stmmac_write(priv,GMAC4_CONFIG,value&~(GMAC4_CONFIG_TE|GMAC4_CONFIG_RE));
	stmmac_write(priv,DMA4_STATUS,UINT32_MAX);
}

static void dwmac4_kick_tx(stmmac_priv*priv,dma_addr_t tail){
	stmmac_write(priv,DMA4_TX_TAIL,(uint32_t)tail);
}

static void dwmac4_kick_rx(stmmac_priv*priv,dma_addr_t tail){
	stmmac_write(priv,DMA4_RX_TAIL,(uint32_t)tail);
}

static uint32_t dwmac4_irq(stmmac_priv*priv){
	uint32_t raw=stmmac_read(priv,DMA4_STATUS),result=0;
	uint32_t status=raw&DMA4_INT_MASK;
	if(!status)return 0;
	stmmac_write(priv,DMA4_STATUS,status);
	if(status&(DMA4_STATUS_RI|DMA4_STATUS_RBU))result|=STMMAC_IRQ_RX;
	if(status&(DMA4_STATUS_TI|DMA4_STATUS_TBU))result|=STMMAC_IRQ_TX;
	if(status&DMA4_STATUS_FBE)result|=STMMAC_IRQ_FATAL;
	return result;
}

static void dwmac4_set_mac(stmmac_priv*priv,const uint8_t mac[6]){
	dwmac_set_address(priv,GMAC4_ADDR_HIGH,GMAC4_ADDR_LOW,mac);
}

static void dwmac4_set_filter(stmmac_priv*priv,uint32_t flags){
	uint32_t value=GMAC4_FILTER_PCF;
	if(flags&NETDEV_F_PROMISC)value|=GMAC4_FILTER_PR;
	if(flags&NETDEV_F_ALLMULTI)value|=GMAC4_FILTER_PM;
	stmmac_write(priv,GMAC4_PACKET_FILTER,value);
}

static void dwmac4_set_link(stmmac_priv*priv,int speed,int duplex){
	uint32_t value=stmmac_read(priv,GMAC4_CONFIG);
	value&=~(GMAC4_CONFIG_PS|GMAC4_CONFIG_FES|GMAC4_CONFIG_DM);
	if(speed!=SPEED_1000)value|=GMAC4_CONFIG_PS;
	if(speed==SPEED_100)value|=GMAC4_CONFIG_FES;
	if(duplex==DUPLEX_FULL)value|=GMAC4_CONFIG_DM;
	stmmac_write(priv,GMAC4_CONFIG,value);
}

static int dwmac4_mdio_read(stmmac_priv*priv,int addr,int reg){
	uint32_t command;
	int r;
	if((r=dwmac_wait_clear(priv,GMAC4_MDIO_ADDR,MDIO_BUSY))<0)return r;
	command=((uint32_t)(addr&31)<<21)|((uint32_t)(reg&31)<<16)|
		(dwmac_mdio_divider(priv)<<8)|MDIO4_READ|MDIO_BUSY;
	stmmac_write(priv,GMAC4_MDIO_ADDR,command);
	if((r=dwmac_wait_clear(priv,GMAC4_MDIO_ADDR,MDIO_BUSY))<0)return r;
	return (int)(stmmac_read(priv,GMAC4_MDIO_DATA)&0xffffU);
}

static int dwmac4_mdio_write(stmmac_priv*priv,int addr,int reg,uint16_t value){
	uint32_t command;
	int r;
	if((r=dwmac_wait_clear(priv,GMAC4_MDIO_ADDR,MDIO_BUSY))<0)return r;
	stmmac_write(priv,GMAC4_MDIO_DATA,value);
	command=((uint32_t)(addr&31)<<21)|((uint32_t)(reg&31)<<16)|
		(dwmac_mdio_divider(priv)<<8)|MDIO4_WRITE|MDIO_BUSY;
	stmmac_write(priv,GMAC4_MDIO_ADDR,command);
	return dwmac_wait_clear(priv,GMAC4_MDIO_ADDR,MDIO_BUSY);
}

const stmmac_hw_ops stmmac_dwmac4_ops = {
	.name = "Synopsys DWMAC4",
	.min_mmio_size = 0x1164,
	.tail_32bit = true,
	.descriptor_v4 = true,
	.dma_64bit = true,
	.reset = dwmac4_reset,
	.init = dwmac4_init,
	.start = dwmac4_start,
	.stop = dwmac4_stop,
	.kick_tx = dwmac4_kick_tx,
	.kick_rx = dwmac4_kick_rx,
	.irq_status = dwmac4_irq,
	.set_mac = dwmac4_set_mac,
	.set_filter = dwmac4_set_filter,
	.set_link = dwmac4_set_link,
	.mdio_read = dwmac4_mdio_read,
	.mdio_write = dwmac4_mdio_write,
};

static const stmmac_platform_data dwmac3_platform={.ops=&stmmac_dwmac1000_ops};
static const stmmac_platform_data dwmac4_platform={.ops=&stmmac_dwmac4_ops};

static of_match dwmac_generic_of_match[]={
	{"st,spear600-gmac",&dwmac3_platform},
	{"snps,dwmac-3.40a",&dwmac3_platform},
	{"snps,dwmac-3.50a",&dwmac3_platform},
	{"snps,dwmac-3.610",&dwmac3_platform},
	{"snps,dwmac-3.70a",&dwmac3_platform},
	{"snps,dwmac-3.710",&dwmac3_platform},
	{"snps,dwmac-3.72a",&dwmac3_platform},
	{"snps,dwmac-4.00",&dwmac4_platform},
	{"snps,dwmac-4.10a",&dwmac4_platform},
	{"snps,dwmac-4.20a",&dwmac4_platform},
	{"snps,dwmac-5.00a",&dwmac4_platform},
	{"snps,dwmac-5.10a",&dwmac4_platform},
	{"snps,dwmac-5.20",&dwmac4_platform},
	{"snps,dwmac-5.30a",&dwmac4_platform},
	{"snps,dwmac-5.40a",&dwmac4_platform},
	{"snps,dwmac",&dwmac3_platform},
	{NULL,NULL},
};

static int dwmac_generic_probe(device*dev){
	const stmmac_platform_data*plat=dev&&dev->of.match?
		dev->of.match->data:NULL;
	return stmmac_probe(dev,plat);
}

static driver dwmac_generic_driver={
	.id="stmmac",
	.name="Synopsys DesignWare Ethernet MAC",
	.type=DRIVER_NET,
	.data_size=sizeof(stmmac_priv),
	.probe=dwmac_generic_probe,
	.remove=stmmac_remove,
	.of=dwmac_generic_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(dwmac_generic_driver);
