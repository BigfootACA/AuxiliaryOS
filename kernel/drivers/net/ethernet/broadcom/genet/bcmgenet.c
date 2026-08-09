/*
 * Broadcom GENET Ethernet controller.
 *
 * The register programming and ring layout follow Linux bcmgenet.  This port
 * uses the kernel's synchronous packet API, so coherent staging slots retain
 * TX packet ownership until the hardware consumer index advances.
 */

#define TAG "bcmgenet"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<net/if_arp.h>
#include<kernel/fdt.h>
#include<kernel/kernel.h>
#include<kernel/log.h>
#include<kernel/mmio.h>
#include<kernel/irq.h>
#include<kernel/of.h>
#include<kernel/driver.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/dma.h>
#include<kernel/netdevice.h>
#include<kernel/ethernet.h>
#include<kernel/driver/clock.h>
#include<platform.h>
#include "bcmgenet.h"

#define GENET_MAX_FRAME (1500U+14U+4U+6U+4U+8U)
#define GENET_MDIO_POLLS 100000U

static const bcmgenet_hw_params bcmgenet_hw_v1={
	.version=GENET_V1,.rdma_offset=0x2000,.tdma_offset=0x3000,
	.words_per_bd=2,.dma_ring_buf_size=0x0c,.dma_start_addr=0x10,
	.dma_end_addr=0x14,.dma_done_thresh=0x18,.dma_flow_period=0x1c,
	.dma_read_ptr=0x20,.dma_write_ptr=0x00,.dma_cons_index=0x04,
	.dma_prod_index=0x08,.dma_ctrl=0x00,.dma_burst=0x0c,.qtag_mask=0x1f,
};
static const bcmgenet_hw_params bcmgenet_hw_v2={
	.version=GENET_V2,.rdma_offset=0x3000,.tdma_offset=0x4000,
	.words_per_bd=2,.dma_ring_buf_size=0x0c,.dma_start_addr=0x10,
	.dma_end_addr=0x14,.dma_done_thresh=0x18,.dma_flow_period=0x1c,
	.dma_read_ptr=0x20,.dma_write_ptr=0x00,.dma_cons_index=0x04,
	.dma_prod_index=0x08,.dma_ctrl=0x04,.dma_burst=0x0c,.qtag_mask=0x1f,
};
static const bcmgenet_hw_params bcmgenet_hw_v3={
	.version=GENET_V3,.rdma_offset=0x10000,.tdma_offset=0x11000,
	.words_per_bd=2,.dma_ring_buf_size=0x0c,.dma_start_addr=0x10,
	.dma_end_addr=0x14,.dma_done_thresh=0x18,.dma_flow_period=0x1c,
	.dma_read_ptr=0x20,.dma_write_ptr=0x00,.dma_cons_index=0x04,
	.dma_prod_index=0x08,.dma_ctrl=0x04,.dma_burst=0x0c,.qtag_mask=0x3f,
};
static const bcmgenet_hw_params bcmgenet_hw_v4={
	.version=GENET_V4,.rdma_offset=0x2000,.tdma_offset=0x4000,
	.words_per_bd=3,.dma_ring_buf_size=0x10,.dma_start_addr=0x14,
	.dma_end_addr=0x1c,.dma_done_thresh=0x24,.dma_flow_period=0x28,
	.dma_read_ptr=0x2c,.dma_write_ptr=0x00,.dma_cons_index=0x08,
	.dma_prod_index=0x0c,.dma_ctrl=0x04,.dma_burst=0x0c,.qtag_mask=0x3f,
	.address_40bit=true,
};
static const bcmgenet_hw_params bcmgenet_hw_v5={
	.version=GENET_V5,.rdma_offset=0x2000,.tdma_offset=0x4000,
	.words_per_bd=3,.dma_ring_buf_size=0x10,.dma_start_addr=0x14,
	.dma_end_addr=0x1c,.dma_done_thresh=0x24,.dma_flow_period=0x28,
	.dma_read_ptr=0x2c,.dma_write_ptr=0x00,.dma_cons_index=0x08,
	.dma_prod_index=0x0c,.dma_ctrl=0x04,.dma_burst=0x0c,.qtag_mask=0x3f,
	.address_40bit=true,
};

static const bcmgenet_plat_data bcmgenet_v1_data={&bcmgenet_hw_v1,0x10};
static const bcmgenet_plat_data bcmgenet_v2_data={&bcmgenet_hw_v2,0x10};
static const bcmgenet_plat_data bcmgenet_v3_data={&bcmgenet_hw_v3,0x10};
static const bcmgenet_plat_data bcmgenet_v4_data={&bcmgenet_hw_v4,0x10};
static const bcmgenet_plat_data bcmgenet_v5_data={&bcmgenet_hw_v5,0x10};
static const bcmgenet_plat_data bcm2711_data={&bcmgenet_hw_v5,0x08};
static const bcmgenet_plat_data bcm7712_data={&bcmgenet_hw_v5,0x10};

static inline uint32_t genet_read(bcmgenet_priv*p,uint32_t off){
	return mmio_read32(p->base+off);
}
static inline void genet_write(bcmgenet_priv*p,uint32_t off,uint32_t val){
	mmio_write32(p->base+off,val);
}
static inline uint32_t umac_read(bcmgenet_priv*p,uint32_t off){
	return genet_read(p,GENET_UMAC_OFF+off);
}
static inline void umac_write(bcmgenet_priv*p,uint32_t off,uint32_t val){
	genet_write(p,GENET_UMAC_OFF+off,val);
}
static inline uint32_t ext_read(bcmgenet_priv*p,uint32_t off){
	return genet_read(p,GENET_EXT_OFF+off);
}
static inline void ext_write(bcmgenet_priv*p,uint32_t off,uint32_t val){
	genet_write(p,GENET_EXT_OFF+off,val);
}
static inline uint32_t ring_base(bcmgenet_priv*p,bool tx){
	const bcmgenet_hw_params*h=p->pdata->hw;
	return (tx?h->tdma_offset:h->rdma_offset)+
		GENET_DESC_COUNT*h->words_per_bd*4U;
}
static inline uint32_t ring_reg(bcmgenet_priv*p,bool tx,uint8_t off){
	return ring_base(p,tx)+GENET_RING_INDEX*DMA_RING_SIZE+off;
}
static inline uint32_t dma_global(bcmgenet_priv*p,bool tx,uint8_t off){
	return ring_base(p,tx)+DMA_RINGS_SIZE+off;
}
static inline uint8_t*descriptor(bcmgenet_priv*p,bool tx,unsigned index){
	const bcmgenet_hw_params*h=p->pdata->hw;
	return p->base+(tx?h->tdma_offset:h->rdma_offset)+
		index*h->words_per_bd*4U;
}

static void descriptor_address(bcmgenet_priv*p,bool tx,unsigned index,dma_addr_t dma){
	uint8_t*d=descriptor(p,tx,index);
	mmio_write32(d+DMA_DESC_ADDRESS_LO,(uint32_t)dma);
	if(p->pdata->hw->words_per_bd==3)
		mmio_write32(d+DMA_DESC_ADDRESS_HI,(uint32_t)(dma>>32));
}

static void descriptor_status(
	bcmgenet_priv*p,bool tx,unsigned index,uint32_t status
){
	mmio_write32(descriptor(p,tx,index)+DMA_DESC_LENGTH_STATUS,status);
}

static int bcmgenet_mdio_wait(bcmgenet_priv*p,uint32_t*value){
	for(unsigned i=0;i<GENET_MDIO_POLLS;i++){
		uint32_t v=umac_read(p,UMAC_MDIO_CMD);
		if(!(v&MDIO_START_BUSY)){
			if(value)*value=v;
			return 0;
		}
		cpu_relax();
	}
	return -ETIMEDOUT;
}

static int bcmgenet_mdio_read(mii_bus*bus,int addr,int reg){
	bcmgenet_priv*p=bus?bus->private:NULL;
	uint32_t cmd;
	int r;
	if(!p)return -ENODEV;
	cmd=MDIO_START_BUSY|MDIO_RD|((uint32_t)addr<<MDIO_PMD_SHIFT)|
		((uint32_t)reg<<MDIO_REG_SHIFT);
	umac_write(p,UMAC_MDIO_CMD,cmd);
	if((r=bcmgenet_mdio_wait(p,&cmd))<0)return r;
	return cmd&MDIO_READ_FAIL?-EIO:(int)(cmd&0xffffU);
}

static int bcmgenet_mdio_write(mii_bus*bus,int addr,int reg,uint16_t value){
	bcmgenet_priv*p=bus?bus->private:NULL;
	uint32_t cmd;
	if(!p)return -ENODEV;
	cmd=MDIO_START_BUSY|MDIO_WR|((uint32_t)addr<<MDIO_PMD_SHIFT)|
		((uint32_t)reg<<MDIO_REG_SHIFT)|value;
	umac_write(p,UMAC_MDIO_CMD,cmd);
	return bcmgenet_mdio_wait(p,NULL);
}

static int bcmgenet_find_mdio_node(bcmgenet_priv*p,of_node*out){
	fdt tree=of_node_get_fdt(&p->device->of);
	char compatible[32];
	int child;
	if(!tree||!out)return ENOENT;
	snprintf(compatible,sizeof(compatible),"brcm,genet-mdio-v%u",
		(unsigned)p->pdata->hw->version);
	fdt_for_each_subnode(child,tree,p->device->of.node){
		of_node node={.fdt=p->device->of.fdt,.node=child};
		if(of_is_enabled(&node)&&of_is_compatible(&node,compatible)){
			*out=node;
			return 0;
		}
	}
	return ENOENT;
}

static int bcmgenet_mdio_register(bcmgenet_priv*p){
	mii_bus*bus;
	of_node node;
	if(!(bus=mdiobus_alloc()))return ENOMEM;
	bus->parent=p->device;
	bus->private=p;
	bus->read=bcmgenet_mdio_read;
	bus->write=bcmgenet_mdio_write;
	strlcpy(bus->name,"Broadcom GENET UniMAC MDIO",sizeof(bus->name));
	snprintf(bus->id,sizeof(bus->id),"%s-mdio",p->device->id);
	if(bcmgenet_find_mdio_node(p,&node)==0)bus->of_node=node;
	p->mdiobus=bus;
	if(mdiobus_register(bus)!=0){
		int r=errno?:EIO;
		p->mdiobus=NULL;
		mdiobus_free(bus);
		return r;
	}
	return 0;
}

static void bcmgenet_mdio_unregister(bcmgenet_priv*p){
	if(!p->mdiobus)return;
	(void)mdiobus_unregister(p->mdiobus);
	mdiobus_free(p->mdiobus);
	p->mdiobus=NULL;
}

static int bcmgenet_alloc_buffers(bcmgenet_priv*p){
	unsigned i;
	int error=ENOMEM;
	for(i=0;i<GENET_DESC_COUNT;i++){
		p->rx[i].cpu=dma_alloc_coherent(
			p->device,GENET_RX_BUF_LEN,&p->rx[i].dma
		);
		p->tx[i].cpu=dma_alloc_coherent(
			p->device,GENET_TX_BUF_LEN,&p->tx[i].dma
		);
		if(!p->rx[i].cpu||!p->tx[i].cpu)goto fail;
		if(!p->pdata->hw->address_40bit&&
		   ((p->rx[i].dma|p->tx[i].dma)>>32)){error=EOVERFLOW;goto fail;}
		if(p->pdata->hw->address_40bit&&
		   ((p->rx[i].dma|p->tx[i].dma)>>40)){error=EOVERFLOW;goto fail;}
	}
	p->buffers_allocated=true;
	return 0;
fail:
	for(unsigned j=0;j<=i&&j<GENET_DESC_COUNT;j++){
		if(p->rx[j].cpu)dma_free_coherent(p->device,GENET_RX_BUF_LEN,
			p->rx[j].cpu,p->rx[j].dma);
		if(p->tx[j].cpu)dma_free_coherent(p->device,GENET_TX_BUF_LEN,
			p->tx[j].cpu,p->tx[j].dma);
		p->rx[j]=(bcmgenet_buffer){0};
		p->tx[j]=(bcmgenet_buffer){0};
	}
	return error;
}

static void bcmgenet_free_buffers(bcmgenet_priv*p){
	if(!p->buffers_allocated)return;
	for(unsigned i=0;i<GENET_DESC_COUNT;i++){
		dma_free_coherent(p->device,GENET_RX_BUF_LEN,p->rx[i].cpu,p->rx[i].dma);
		dma_free_coherent(p->device,GENET_TX_BUF_LEN,p->tx[i].cpu,p->tx[i].dma);
		p->rx[i]=(bcmgenet_buffer){0};
		p->tx[i]=(bcmgenet_buffer){0};
	}
	p->buffers_allocated=false;
}

static void bcmgenet_intr_disable(bcmgenet_priv*p){
	genet_write(p,GENET_INTRL2_0_OFF+INTRL2_CPU_MASK_SET,UINT32_MAX);
	genet_write(p,GENET_INTRL2_0_OFF+INTRL2_CPU_CLEAR,UINT32_MAX);
	genet_write(p,GENET_INTRL2_1_OFF+INTRL2_CPU_MASK_SET,UINT32_MAX);
	genet_write(p,GENET_INTRL2_1_OFF+INTRL2_CPU_CLEAR,UINT32_MAX);
}

static void bcmgenet_mac_address(bcmgenet_priv*p,const uint8_t mac[6]){
	umac_write(p,UMAC_MAC0,((uint32_t)mac[0]<<24)|((uint32_t)mac[1]<<16)|
		((uint32_t)mac[2]<<8)|mac[3]);
	umac_write(p,UMAC_MAC1,((uint32_t)mac[4]<<8)|mac[5]);
}

static void bcmgenet_umac_init(bcmgenet_priv*p){
	uint32_t r;
	if(p->pdata->hw->version==GENET_V1)
		genet_write(p,GENET_RBUF_OFF+RBUF_FLUSH_CTRL_V1,0);
	else genet_write(p,GENET_SYS_OFF+SYS_RBUF_FLUSH_CTRL,0);
	umac_write(p,UMAC_CMD,CMD_SW_RESET);
	usleep(2);
	umac_write(p,UMAC_CMD,0);
	umac_write(p,UMAC_MIB_CTRL,MIB_RESET_RX|MIB_RESET_TX|MIB_RESET_RUNT);
	umac_write(p,UMAC_MIB_CTRL,0);
	umac_write(p,UMAC_MAX_FRAME_LEN,GENET_MAX_FRAME);
	if(p->pdata->hw->version==GENET_V1)
		genet_write(p,GENET_RBUF_OFF+TBUF_CTRL_V1,TBUF_64B_EN);
	else{
		r=genet_read(p,0x600U+TBUF_CTRL);
		genet_write(p,0x600U+TBUF_CTRL,r|TBUF_64B_EN);
	}
	r=genet_read(p,GENET_RBUF_OFF+RBUF_CTRL);
	genet_write(p,GENET_RBUF_OFF+RBUF_CTRL,r|RBUF_ALIGN_2B|RBUF_64B_EN);
	r=genet_read(p,GENET_RBUF_OFF+RBUF_CHK_CTRL);
	genet_write(p,GENET_RBUF_OFF+RBUF_CHK_CTRL,r|RBUF_L3_PARSE_DIS);
	if(p->pdata->hw->version>=GENET_V3)
		genet_write(p,GENET_RBUF_OFF+RBUF_TBUF_SIZE_CTRL,1);
	bcmgenet_mac_address(p,p->netdev->dev_addr);
	if(p->netdev->flags&(NETDEV_F_PROMISC|NETDEV_F_ALLMULTI))
		umac_write(p,UMAC_CMD,umac_read(p,UMAC_CMD)|CMD_PROMISC);
	bcmgenet_intr_disable(p);
}

static void bcmgenet_dma_disable(bcmgenet_priv*p){
	const bcmgenet_hw_params*h=p->pdata->hw;
	uint32_t mask=DMA_EN|BIT(GENET_RING_INDEX+DMA_RING_BUF_EN_SHIFT);
	uint32_t r=genet_read(p,dma_global(p,true,h->dma_ctrl));
	genet_write(p,dma_global(p,true,h->dma_ctrl),r&~mask);
	r=genet_read(p,dma_global(p,false,h->dma_ctrl));
	genet_write(p,dma_global(p,false,h->dma_ctrl),r&~mask);
}

static void bcmgenet_dma_init(bcmgenet_priv*p){
	const bcmgenet_hw_params*h=p->pdata->hw;
	uint32_t end=GENET_DESC_COUNT*h->words_per_bd-1U;
	bcmgenet_dma_disable(p);
	p->rx_cons=p->tx_prod=p->tx_cons=p->tx_used=0;
	for(unsigned i=0;i<GENET_DESC_COUNT;i++){
		memzero(p->rx[i].cpu,GENET_RX_BUF_LEN);
		memzero(p->tx[i].cpu,GENET_TX_BUF_LEN);
		descriptor_address(p,false,i,p->rx[i].dma);
		descriptor_status(p,false,i,0);
		descriptor_address(p,true,i,p->tx[i].dma);
		descriptor_status(p,true,i,0);
		dma_sync_single_for_device(
			p->device,p->rx[i].dma,GENET_RX_BUF_LEN,DMA_FROM_DEVICE
		);
		dma_sync_single_for_device(
			p->device,p->tx[i].dma,GENET_TX_BUF_LEN,DMA_TO_DEVICE
		);
	}
	genet_write(p,ring_reg(p,false,h->dma_prod_index),0);
	genet_write(p,ring_reg(p,false,h->dma_cons_index),0);
	genet_write(p,ring_reg(p,false,h->dma_ring_buf_size),
		(GENET_DESC_COUNT<<DMA_RING_SIZE_SHIFT)|GENET_RX_BUF_LEN);
	genet_write(p,ring_reg(p,false,h->dma_flow_period),(5U<<DMA_XOFF_THRESHOLD_SHIFT)|16U);
	genet_write(p,ring_reg(p,false,h->dma_start_addr),0);
	genet_write(p,ring_reg(p,false,h->dma_read_ptr),0);
	genet_write(p,ring_reg(p,false,h->dma_write_ptr),0);
	genet_write(p,ring_reg(p,false,h->dma_end_addr),end);
	genet_write(p,ring_reg(p,true,h->dma_cons_index),0);
	genet_write(p,ring_reg(p,true,h->dma_prod_index),0);
	genet_write(p,ring_reg(p,true,h->dma_done_thresh),1);
	genet_write(p,ring_reg(p,true,h->dma_flow_period),0);
	genet_write(p,ring_reg(p,true,h->dma_ring_buf_size),
		(GENET_DESC_COUNT<<DMA_RING_SIZE_SHIFT)|GENET_TX_BUF_LEN);
	genet_write(p,ring_reg(p,true,h->dma_start_addr),0);
	genet_write(p,ring_reg(p,true,h->dma_read_ptr),0);
	genet_write(p,ring_reg(p,true,h->dma_write_ptr),0);
	genet_write(p,ring_reg(p,true,h->dma_end_addr),end);
	if(h->version!=GENET_V1){
		genet_write(p,dma_global(p,false,DMA_RING_CFG),BIT(GENET_RING_INDEX));
		genet_write(p,dma_global(p,true,DMA_RING_CFG),BIT(GENET_RING_INDEX));
	}
	genet_write(p,dma_global(p,false,h->dma_burst),p->pdata->dma_burst);
	genet_write(p,dma_global(p,true,h->dma_burst),p->pdata->dma_burst);
	genet_write(p,dma_global(p,false,h->dma_ctrl),
		DMA_EN|BIT(GENET_RING_INDEX+DMA_RING_BUF_EN_SHIFT));
	genet_write(p,dma_global(p,true,h->dma_ctrl),
		DMA_EN|BIT(GENET_RING_INDEX+DMA_RING_BUF_EN_SHIFT));
}

static void bcmgenet_tx_reclaim_locked(bcmgenet_priv*p){
	const bcmgenet_hw_params*h=p->pdata->hw;
	uint16_t hw=(uint16_t)(genet_read(p,ring_reg(p,true,h->dma_cons_index))&
		DMA_RW_INDEX_MASK);
	while(p->tx_used&&p->tx_cons!=hw){
		descriptor_status(p,true,p->tx_cons%GENET_DESC_COUNT,0);
		p->tx_cons=(uint16_t)((p->tx_cons+1U)&DMA_RW_INDEX_MASK);
		p->tx_used--;
	}
}

static void bcmgenet_rx_process(bcmgenet_priv*p){
	const bcmgenet_hw_params*h=p->pdata->hw;
	uint16_t producer=(uint16_t)(genet_read(
		p,ring_reg(p,false,h->dma_prod_index))&DMA_RW_INDEX_MASK);
	unsigned budget=GENET_DESC_COUNT;
	while(p->rx_cons!=producer&&budget--){
		unsigned index=p->rx_cons%GENET_DESC_COUNT;
		dma_sync_single_for_cpu(
			p->device,p->rx[index].dma,GENET_RX_BUF_LEN,DMA_FROM_DEVICE
		);
		uint32_t ls=*(volatile uint32_t*)p->rx[index].cpu;
		uint32_t flags=ls&0xffffU;
		size_t len=ls>>DMA_BUFLENGTH_SHIFT;
		if(len>=GENET_RX_OFFSET&&len<=GENET_RX_BUF_LEN&&
		   (flags&(DMA_SOP|DMA_EOP))==(DMA_SOP|DMA_EOP)&&
		   !(flags&DMA_RX_ERRORS)){
			(void)ethernet_receive(
				p->netdev,p->rx[index].cpu+GENET_RX_OFFSET,
				len-GENET_RX_OFFSET
			);
		}else{
			spinlock_lock(&p->netdev->lock);
			p->netdev->stats.rx_errors++;
			spinlock_unlock(&p->netdev->lock);
		}
		memzero(p->rx[index].cpu,GENET_STATUS_LEN);
		dma_sync_single_for_device(
			p->device,p->rx[index].dma,GENET_RX_BUF_LEN,DMA_FROM_DEVICE
		);
		p->rx_cons=(uint16_t)((p->rx_cons+1U)&DMA_RW_INDEX_MASK);
		genet_write(p,ring_reg(p,false,h->dma_cons_index),p->rx_cons);
	}
}

static bool bcmgenet_irq0(unsigned irq,void*arg){
	bcmgenet_priv*p=arg;
	uint32_t status;
	(void)irq;
	if(!p||!p->running)return false;
	status=genet_read(p,GENET_INTRL2_0_OFF+INTRL2_CPU_STAT)&
		~genet_read(p,GENET_INTRL2_0_OFF+INTRL2_CPU_MASK_STATUS);
	if(!status)return false;
	genet_write(p,GENET_INTRL2_0_OFF+INTRL2_CPU_CLEAR,status);
	return true;
}

static bool bcmgenet_irq1(unsigned irq,void*arg){
	bcmgenet_priv*p=arg;
	uint32_t status;
	(void)irq;
	if(!p||!p->running)return false;
	status=genet_read(p,GENET_INTRL2_1_OFF+INTRL2_CPU_STAT)&
		~genet_read(p,GENET_INTRL2_1_OFF+INTRL2_CPU_MASK_STATUS);
	if(!status)return false;
	genet_write(p,GENET_INTRL2_1_OFF+INTRL2_CPU_CLEAR,status);
	if(status&UMAC_IRQ1_TX_RING0){
		spinlock_lock(&p->ring_lock);
		bcmgenet_tx_reclaim_locked(p);
		spinlock_unlock(&p->ring_lock);
	}
	if(status&UMAC_IRQ1_RX_RING0)bcmgenet_rx_process(p);
	return true;
}

static void bcmgenet_adjust_link(net_device*dev,phy_device*phydev){
	bcmgenet_priv*p=dev?*(bcmgenet_priv**)netdev_priv(dev):NULL;
	uint32_t cmd,oob,speed;
	if(!p||!phydev)return;
	cmd=umac_read(p,UMAC_CMD);
	cmd&=~((CMD_SPEED_MASK<<CMD_SPEED_SHIFT)|CMD_HD_EN|
		CMD_RX_PAUSE_IGNORE|CMD_TX_PAUSE_IGNORE);
	if(phydev->speed==SPEED_1000)speed=CMD_SPEED_1000;
	else if(phydev->speed==SPEED_100)speed=CMD_SPEED_100;
	else speed=CMD_SPEED_10;
	cmd|=speed<<CMD_SPEED_SHIFT;
	if(phydev->duplex!=DUPLEX_FULL)cmd|=CMD_HD_EN|
		CMD_RX_PAUSE_IGNORE|CMD_TX_PAUSE_IGNORE;
	else{
		if(!phydev->pause)cmd|=CMD_RX_PAUSE_IGNORE;
		if(!phydev->pause&&!phydev->asym_pause)cmd|=CMD_TX_PAUSE_IGNORE;
	}
	umac_write(p,UMAC_CMD,cmd);
	oob=ext_read(p,EXT_RGMII_OOB_CTRL);
	if(phydev->link)oob|=RGMII_LINK;
	else oob&=~RGMII_LINK;
	ext_write(p,EXT_RGMII_OOB_CTRL,oob);
	(void)netdev_set_carrier(dev,phydev->link);
}

static int bcmgenet_config_interface(bcmgenet_priv*p){
	phy_interface_t mode=p->phydev->interface;
	uint32_t port,oob=ext_read(p,EXT_RGMII_OOB_CTRL);
	switch(mode){
		case PHY_INTERFACE_MODE_INTERNAL:
			port=p->pdata->hw->version==GENET_V4?
				PORT_MODE_INT_GPHY:PORT_MODE_INT_EPHY;
			break;
		case PHY_INTERFACE_MODE_MII: port=PORT_MODE_EXT_EPHY;break;
		case PHY_INTERFACE_MODE_REVMII: port=PORT_MODE_EXT_RVMII_25;break;
		case PHY_INTERFACE_MODE_RGMII:
			oob|=ID_MODE_DIS;
			port=PORT_MODE_EXT_GPHY;
			break;
		case PHY_INTERFACE_MODE_RGMII_ID:
		case PHY_INTERFACE_MODE_RGMII_RXID:
		case PHY_INTERFACE_MODE_RGMII_TXID:
			port=PORT_MODE_EXT_GPHY;
			break;
		default:return EINVAL;
	}
	genet_write(p,GENET_SYS_OFF+SYS_PORT_CTRL,port);
	if(mode!=PHY_INTERFACE_MODE_INTERNAL){
		oob&=~OOB_DISABLE;
		oob&=~ID_MODE_DIS;
		if(mode==PHY_INTERFACE_MODE_RGMII)oob|=ID_MODE_DIS;
		if(p->pdata->hw->version<=GENET_V3)oob|=RGMII_MODE_EN_V123;
		else oob|=RGMII_MODE_EN;
	}
	ext_write(p,EXT_RGMII_OOB_CTRL,oob);
	return 0;
}

static int bcmgenet_open(net_device*dev){
	bcmgenet_priv*p=*(bcmgenet_priv**)netdev_priv(dev);
	uint32_t cmd;
	int r;
	if(!p||p->running)return p?0:EINVAL;
	if(p->clock&&(r=clk_prepare_enable(p->clock))!=0)return r;
	bcmgenet_umac_init(p);
	bcmgenet_dma_init(p);
	if((r=irq_register(p->irq0,bcmgenet_irq0,p,"bcmgenet-0"))!=0)goto fail_dma;
	p->irq0_registered=true;
	if((r=irq_set_type(p->irq0,p->irq0_type))!=0)goto fail_irq0;
	if((r=irq_register(p->irq1,bcmgenet_irq1,p,"bcmgenet-rings"))!=0)goto fail_irq0;
	p->irq1_registered=true;
	if((r=irq_set_type(p->irq1,p->irq1_type))!=0)goto fail_irq1;
	p->running=true;
	genet_write(p,GENET_INTRL2_1_OFF+INTRL2_CPU_MASK_CLEAR,
		UMAC_IRQ1_RX_RING0|UMAC_IRQ1_TX_RING0);
	genet_write(p,GENET_INTRL2_0_OFF+INTRL2_CPU_MASK_CLEAR,
		UMAC_IRQ_LINK_UP|UMAC_IRQ_LINK_DOWN|UMAC_IRQ_MDIO_DONE|UMAC_IRQ_MDIO_ERROR);
	irq_enable(p->irq0);
	irq_enable(p->irq1);
	cmd=umac_read(p,UMAC_CMD)|CMD_TX_EN|CMD_RX_EN;
	umac_write(p,UMAC_CMD,cmd);
	if((r=phy_start(p->phydev))!=0)goto fail_running;
	return 0;
fail_running:
	p->running=false;
	umac_write(p,UMAC_CMD,umac_read(p,UMAC_CMD)&~(CMD_TX_EN|CMD_RX_EN));
	bcmgenet_intr_disable(p);
	irq_disable(p->irq1);irq_disable(p->irq0);
fail_irq1:
	irq_unregister_handler(p->irq1,bcmgenet_irq1,p);
	p->irq1_registered=false;
fail_irq0:
	irq_unregister_handler(p->irq0,bcmgenet_irq0,p);
	p->irq0_registered=false;
fail_dma:
	bcmgenet_dma_disable(p);
	if(p->clock)clk_disable_unprepare(p->clock);
	return r;
}

static int bcmgenet_stop(net_device*dev){
	bcmgenet_priv*p=*(bcmgenet_priv**)netdev_priv(dev);
	if(!p||!p->running)return 0;
	(void)phy_stop(p->phydev);
	p->running=false;
	umac_write(p,UMAC_CMD,umac_read(p,UMAC_CMD)&~(CMD_RX_EN|CMD_TX_EN));
	bcmgenet_intr_disable(p);
	irq_disable(p->irq1);irq_disable(p->irq0);
	bcmgenet_dma_disable(p);
	if(p->irq1_registered)irq_unregister_handler(p->irq1,bcmgenet_irq1,p);
	if(p->irq0_registered)irq_unregister_handler(p->irq0,bcmgenet_irq0,p);
	p->irq1_registered=p->irq0_registered=false;
	(void)netdev_set_carrier(dev,false);
	if(p->clock)clk_disable_unprepare(p->clock);
	return 0;
}

static int bcmgenet_start_xmit(net_device*dev,const void*packet,size_t length){
	bcmgenet_priv*p=*(bcmgenet_priv**)netdev_priv(dev);
	const bcmgenet_hw_params*h;
	unsigned index;
	uint32_t status;
	if(!p||!p->running||!packet||length<14||length>dev->mtu+14U)
		RET(EINVAL);
	if(length+GENET_STATUS_LEN>GENET_TX_BUF_LEN)RET(EMSGSIZE);
	h=p->pdata->hw;
	spinlock_lock(&p->ring_lock);
	bcmgenet_tx_reclaim_locked(p);
	if(p->tx_used>=GENET_DESC_COUNT-1U){
		spinlock_unlock(&p->ring_lock);
		RET(ENOSPC);
	}
	index=p->tx_prod%GENET_DESC_COUNT;
	memzero(p->tx[index].cpu,GENET_STATUS_LEN);
	memcpy(p->tx[index].cpu+GENET_STATUS_LEN,packet,length);
	dma_sync_single_for_device(
		p->device,p->tx[index].dma,GENET_STATUS_LEN+length,DMA_TO_DEVICE
	);
	status=(uint32_t)(length+GENET_STATUS_LEN)<<DMA_BUFLENGTH_SHIFT;
	status|=DMA_SOP|DMA_EOP|DMA_TX_APPEND_CRC|
		((uint32_t)h->qtag_mask<<7);
	descriptor_status(p,true,index,status);
	p->tx_prod=(uint16_t)((p->tx_prod+1U)&DMA_RW_INDEX_MASK);
	p->tx_used++;
	genet_write(p,ring_reg(p,true,h->dma_prod_index),p->tx_prod);
	spinlock_unlock(&p->ring_lock);
	return 0;
}

static int bcmgenet_set_mtu(net_device*dev,uint32_t mtu){
	bcmgenet_priv*p=*(bcmgenet_priv**)netdev_priv(dev);
	if(!p||mtu<68||mtu>1500)RET(EINVAL);
	if(p->running)umac_write(p,UMAC_MAX_FRAME_LEN,mtu+38U);
	return 0;
}

static int bcmgenet_set_mac(net_device*dev,const void*address,size_t length){
	bcmgenet_priv*p=*(bcmgenet_priv**)netdev_priv(dev);
	if(!p||length!=6||!ethernet_address_valid(address))RET(EINVAL);
	if(p->running)bcmgenet_mac_address(p,address);
	return 0;
}

static int bcmgenet_set_rx_mode(net_device*dev,uint32_t flags){
	bcmgenet_priv*p=*(bcmgenet_priv**)netdev_priv(dev);
	uint32_t cmd;
	if(!p)return EINVAL;
	cmd=umac_read(p,UMAC_CMD);
	if(flags&(NETDEV_F_PROMISC|NETDEV_F_ALLMULTI))cmd|=CMD_PROMISC;
	else cmd&=~CMD_PROMISC;
	umac_write(p,UMAC_CMD,cmd);
	return 0;
}

static const net_device_ops bcmgenet_netdev_ops={
	.open=bcmgenet_open,.stop=bcmgenet_stop,.start_xmit=bcmgenet_start_xmit,
	.set_mtu=bcmgenet_set_mtu,.set_mac_address=bcmgenet_set_mac,
	.set_rx_mode=bcmgenet_set_rx_mode,
};

static void bcmgenet_read_mac(bcmgenet_priv*p,uint8_t mac[6]){
	fdt tree=of_node_get_fdt(&p->device->of);
	const uint8_t*prop=NULL;
	int len=0;
	uint32_t a,b;
	if(tree)prop=fdt_getprop(tree,p->device->of.node,"local-mac-address",&len);
	if((!prop||len!=6)&&tree)
		prop=fdt_getprop(tree,p->device->of.node,"mac-address",&len);
	if(prop&&len==6)memcpy(mac,prop,6);
	else{
		a=umac_read(p,UMAC_MAC0);b=umac_read(p,UMAC_MAC1);
		mac[0]=(uint8_t)(a>>24);mac[1]=(uint8_t)(a>>16);
		mac[2]=(uint8_t)(a>>8);mac[3]=(uint8_t)a;
		mac[4]=(uint8_t)(b>>8);mac[5]=(uint8_t)b;
	}
	if(!ethernet_address_valid(mac)){
		uint64_t seed=p->device->res?p->device->res->real:(uintptr_t)p;
		mac[0]=0x02;mac[1]=0x42;mac[2]=(uint8_t)(seed>>24);
		mac[3]=(uint8_t)(seed>>16);mac[4]=(uint8_t)(seed>>8);mac[5]=(uint8_t)seed;
	}
}

static int bcmgenet_probe(device*device){
	bcmgenet_priv*p;
	net_device*netdev=NULL;
	uint8_t mac[6];
	uint64_t required;
	int r;
	if(!device||!(p=device->data)||!device->res||!device->of.match||
	   !device->of.match->data)RET(EINVAL);
	p->device=device;
	p->pdata=device->of.match->data;
	p->base=(uint8_t*)(uintptr_t)device->res->base;
	spinlock_init(&p->ring_lock);
	required=p->pdata->hw->tdma_offset+
		GENET_DESC_COUNT*p->pdata->hw->words_per_bd*4U+DMA_RINGS_SIZE+0x100U;
	if(device->res->length<required)RET(EINVAL);
	if((r=of_irq_get(&device->of,0,&p->irq0,&p->irq0_type))!=0)return r;
	if((r=of_irq_get(&device->of,1,&p->irq1,&p->irq1_type))!=0)return r;
	p->clock=clk_get_optional(device,"enet");
	if(!p->clock&&errno)return errno;
	if(p->clock&&(r=clk_prepare_enable(p->clock))!=0)goto fail_clock;
	if((r=bcmgenet_alloc_buffers(p))!=0)goto fail_enabled;
	if((r=bcmgenet_mdio_register(p))!=0)goto fail_buffers;
	if(!(netdev=netdev_alloc(sizeof(bcmgenet_priv*),"eth%d",&bcmgenet_netdev_ops))){
		r=ENOMEM;goto fail_mdio;
	}
	*(bcmgenet_priv**)netdev_priv(netdev)=p;
	netdev->parent=device;
	netdev->type=ARPHRD_ETHER;
	netdev->flags=NETDEV_F_BROADCAST|NETDEV_F_MULTICAST;
	netdev->mtu=1500;
	p->netdev=netdev;
	bcmgenet_read_mac(p,mac);
	if((r=netdev_set_address(netdev,mac,sizeof(mac)))!=0)goto fail_netdev;
	if(!(p->phydev=of_phy_connect(device,netdev,p->mdiobus,bcmgenet_adjust_link))){
		r=ENODEV;goto fail_netdev;
	}
	if((r=bcmgenet_config_interface(p))!=0)goto fail_netdev;
	if((r=netdev_register(netdev))!=0)goto fail_netdev;
	(void)netdev_set_carrier(netdev,false);
	if(p->clock)clk_disable_unprepare(p->clock);
	dev_info(device,"GENET v%u %s at 0x%"FMT_HN" irq %u/%u",
		(unsigned)p->pdata->hw->version,netdev->name,(uintn_t)p->base,
		p->irq0,p->irq1);
	return 0;
fail_netdev:
	if(p->phydev){
		phy_disconnect(p->phydev);
		phy_device_put(p->phydev);
	}
	p->phydev=NULL;
	p->netdev=NULL;
	netdev_put(netdev);
fail_mdio:
	bcmgenet_mdio_unregister(p);
fail_buffers:
	bcmgenet_free_buffers(p);
fail_enabled:
	if(p->clock)clk_disable_unprepare(p->clock);
fail_clock:
	clk_put(p->clock);p->clock=NULL;
	return r;
}

static of_match bcmgenet_of_match[]={
	{.compatible="brcm,genet-v1",.data=&bcmgenet_v1_data},
	{.compatible="brcm,genet-v2",.data=&bcmgenet_v2_data},
	{.compatible="brcm,genet-v3",.data=&bcmgenet_v3_data},
	{.compatible="brcm,genet-v4",.data=&bcmgenet_v4_data},
	{.compatible="brcm,genet-v5",.data=&bcmgenet_v5_data},
	{.compatible="brcm,bcm2711-genet-v5",.data=&bcm2711_data},
	{.compatible="brcm,bcm7712-genet-v5",.data=&bcm7712_data},
	{NULL,NULL},
};

static driver bcmgenet_driver={
	.id="bcmgenet",.name="Broadcom GENET Ethernet controller",
	.type=DRIVER_NET,.data_size=sizeof(bcmgenet_priv),.probe=bcmgenet_probe,
	.of=bcmgenet_of_match,
	.features={.mmio=true,.translatable=true,.irq=true},
};
INITDATA(driver_bcmgenet_driver,INITDATA_DRIVER,&bcmgenet_driver);
