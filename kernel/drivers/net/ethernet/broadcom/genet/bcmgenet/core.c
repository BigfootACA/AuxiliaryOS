/*
 * Broadcom GENET Ethernet controller.
 *
 * The register programming and ring layout follow Linux bcmgenet.  This port
 * uses the kernel's synchronous packet API, so coherent staging slots retain
 * TX packet ownership until the hardware consumer index advances.
 */

#include "bcmgenet-private.h"

uint32_t genet_read(bcmgenet_priv*p,uint32_t off){
	return mmio_read32(p->base+off);
}
void genet_write(bcmgenet_priv*p,uint32_t off,uint32_t val){
	mmio_write32(p->base+off,val);
}
uint32_t umac_read(bcmgenet_priv*p,uint32_t off){
	return genet_read(p,GENET_UMAC_OFF+off);
}
void umac_write(bcmgenet_priv*p,uint32_t off,uint32_t val){
	genet_write(p,GENET_UMAC_OFF+off,val);
}
uint32_t ext_read(bcmgenet_priv*p,uint32_t off){
	return genet_read(p,GENET_EXT_OFF+off);
}
void ext_write(bcmgenet_priv*p,uint32_t off,uint32_t val){
	genet_write(p,GENET_EXT_OFF+off,val);
}
uint32_t ring_base(bcmgenet_priv*p,bool tx){
	const bcmgenet_hw_params*h=p->pdata->hw;
	return (tx?h->tdma_offset:h->rdma_offset)+
		GENET_DESC_COUNT*h->words_per_bd*4U;
}
uint32_t ring_reg(bcmgenet_priv*p,bool tx,uint8_t off){
	return ring_base(p,tx)+GENET_RING_INDEX*DMA_RING_SIZE+off;
}
uint32_t dma_global(bcmgenet_priv*p,bool tx,uint8_t off){
	return ring_base(p,tx)+DMA_RINGS_SIZE+off;
}
uint8_t*descriptor(bcmgenet_priv*p,bool tx,unsigned index){
	const bcmgenet_hw_params*h=p->pdata->hw;
	return p->base+(tx?h->tdma_offset:h->rdma_offset)+
		index*h->words_per_bd*4U;
}

void descriptor_address(bcmgenet_priv*p,bool tx,unsigned index,dma_addr_t dma){
	uint8_t*d=descriptor(p,tx,index);
	mmio_write32(d+DMA_DESC_ADDRESS_LO,(uint32_t)dma);
	if(p->pdata->hw->words_per_bd==3)
		mmio_write32(d+DMA_DESC_ADDRESS_HI,(uint32_t)(dma>>32));
}

void descriptor_status(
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

static int bcmgenet_mdio_clock_get(bcmgenet_priv*p){
	int r;
	if(!p||!p->clock)return 0;
	if((r=clk_prepare_enable(p->clock))!=0)return -r;
	return 0;
}

static void bcmgenet_mdio_clock_put(bcmgenet_priv*p){
	if(p&&p->clock)clk_disable_unprepare(p->clock);
}

static int bcmgenet_mdio_read(mii_bus*bus,int addr,int reg){
	bcmgenet_priv*p=bus?bus->private:NULL;
	uint32_t cmd;
	int r;
	if(!p)return -ENODEV;
	if((r=bcmgenet_mdio_clock_get(p))<0)return r;
	cmd=MDIO_START_BUSY|MDIO_RD|((uint32_t)addr<<MDIO_PMD_SHIFT)|
		((uint32_t)reg<<MDIO_REG_SHIFT);
	umac_write(p,UMAC_MDIO_CMD,cmd);
	if((r=bcmgenet_mdio_wait(p,&cmd))>=0)
		r=cmd&MDIO_READ_FAIL?-EIO:(int)(cmd&0xffffU);
	bcmgenet_mdio_clock_put(p);
	return r;
}

static int bcmgenet_mdio_write(mii_bus*bus,int addr,int reg,uint16_t value){
	bcmgenet_priv*p=bus?bus->private:NULL;
	uint32_t cmd;
	int r;
	if(!p)return -ENODEV;
	if((r=bcmgenet_mdio_clock_get(p))<0)return r;
	cmd=MDIO_START_BUSY|MDIO_WR|((uint32_t)addr<<MDIO_PMD_SHIFT)|
		((uint32_t)reg<<MDIO_REG_SHIFT)|value;
	umac_write(p,UMAC_MDIO_CMD,cmd);
	r=bcmgenet_mdio_wait(p,NULL);
	bcmgenet_mdio_clock_put(p);
	return r;
}

static int bcmgenet_find_mdio_node(bcmgenet_priv*p,of_node*out){
	fdt tree=of_node_get_fdt(&p->device->of);
	char compatible[32];
	int child;
	if(!tree||!out)return ENOENT;
	snprintf(compatible,sizeof(compatible),"brcm,genet-mdio-v%u",(unsigned)p->pdata->hw->version);
	fdt_for_each_subnode(child,tree,p->device->of.node){
		of_node node={.fdt=p->device->of.fdt,.node=child};
		if(of_is_enabled(&node)&&of_is_compatible(&node,compatible)){
			*out=node;
			return 0;
		}
	}
	return ENOENT;
}

int bcmgenet_mdio_register(bcmgenet_priv*p){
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

int bcmgenet_mdio_unregister(bcmgenet_priv*p){
	int r;
	if(!p->mdiobus)return 0;
	if(p->mdiobus->registered&&(r=mdiobus_unregister(p->mdiobus))!=0)return r;
	mdiobus_free(p->mdiobus);
	p->mdiobus=NULL;
	return 0;
}

int bcmgenet_alloc_buffers(bcmgenet_priv*p){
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
		if(!p->pdata->hw->address_40bit&&((p->rx[i].dma|p->tx[i].dma)>>32)){
			error=EOVERFLOW;
			goto fail;
		}
		if(p->pdata->hw->address_40bit&&((p->rx[i].dma|p->tx[i].dma)>>40)){
			error=EOVERFLOW;
			goto fail;
		}
	}
	p->buffers_allocated=true;
	return 0;
fail:
	for(unsigned j=0;j<=i&&j<GENET_DESC_COUNT;j++){
		if(p->rx[j].cpu)
			dma_free_coherent(p->device,GENET_RX_BUF_LEN,p->rx[j].cpu,p->rx[j].dma);
		if(p->tx[j].cpu)
			dma_free_coherent(p->device,GENET_TX_BUF_LEN,p->tx[j].cpu,p->tx[j].dma);
		p->rx[j]=(bcmgenet_buffer){0};
		p->tx[j]=(bcmgenet_buffer){0};
	}
	return error;
}

void bcmgenet_free_buffers(bcmgenet_priv*p){
	if(!p->buffers_allocated)return;
	for(unsigned i=0;i<GENET_DESC_COUNT;i++){
		dma_free_coherent(p->device,GENET_RX_BUF_LEN,p->rx[i].cpu,p->rx[i].dma);
		dma_free_coherent(p->device,GENET_TX_BUF_LEN,p->tx[i].cpu,p->tx[i].dma);
		p->rx[i]=(bcmgenet_buffer){0};
		p->tx[i]=(bcmgenet_buffer){0};
	}
	p->buffers_allocated=false;
}

void bcmgenet_intr_disable(bcmgenet_priv*p){
	genet_write(p,GENET_INTRL2_0_OFF+INTRL2_CPU_MASK_SET,UINT32_MAX);
	genet_write(p,GENET_INTRL2_0_OFF+INTRL2_CPU_CLEAR,UINT32_MAX);
	genet_write(p,GENET_INTRL2_1_OFF+INTRL2_CPU_MASK_SET,UINT32_MAX);
	genet_write(p,GENET_INTRL2_1_OFF+INTRL2_CPU_CLEAR,UINT32_MAX);
}

void bcmgenet_mac_address(bcmgenet_priv*p,const uint8_t mac[6]){
	umac_write(p,UMAC_MAC0,((uint32_t)mac[0]<<24)|((uint32_t)mac[1]<<16)|((uint32_t)mac[2]<<8)|mac[3]);
	umac_write(p,UMAC_MAC1,((uint32_t)mac[4]<<8)|mac[5]);
}

void bcmgenet_umac_init(bcmgenet_priv*p){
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

void bcmgenet_dma_disable(bcmgenet_priv*p){
	const bcmgenet_hw_params*h=p->pdata->hw;
	uint32_t mask=DMA_EN|BIT(GENET_RING_INDEX+DMA_RING_BUF_EN_SHIFT);
	uint32_t r=genet_read(p,dma_global(p,true,h->dma_ctrl));
	genet_write(p,dma_global(p,true,h->dma_ctrl),r&~mask);
	r=genet_read(p,dma_global(p,false,h->dma_ctrl));
	genet_write(p,dma_global(p,false,h->dma_ctrl),r&~mask);
}

void bcmgenet_dma_init(bcmgenet_priv*p){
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
	genet_write(p,ring_reg(p,false,h->dma_ring_buf_size),(GENET_DESC_COUNT<<DMA_RING_SIZE_SHIFT)|GENET_RX_BUF_LEN);
	genet_write(p,ring_reg(p,false,h->dma_flow_period),(5U<<DMA_XOFF_THRESHOLD_SHIFT)|16U);
	genet_write(p,ring_reg(p,false,h->dma_start_addr),0);
	genet_write(p,ring_reg(p,false,h->dma_read_ptr),0);
	genet_write(p,ring_reg(p,false,h->dma_write_ptr),0);
	genet_write(p,ring_reg(p,false,h->dma_end_addr),end);
	genet_write(p,ring_reg(p,true,h->dma_cons_index),0);
	genet_write(p,ring_reg(p,true,h->dma_prod_index),0);
	genet_write(p,ring_reg(p,true,h->dma_done_thresh),1);
	genet_write(p,ring_reg(p,true,h->dma_flow_period),0);
	genet_write(p,ring_reg(p,true,h->dma_ring_buf_size),(GENET_DESC_COUNT<<DMA_RING_SIZE_SHIFT)|GENET_TX_BUF_LEN);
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
	genet_write(p,dma_global(p,false,h->dma_ctrl),DMA_EN|BIT(GENET_RING_INDEX+DMA_RING_BUF_EN_SHIFT));
	genet_write(p,dma_global(p,true,h->dma_ctrl),DMA_EN|BIT(GENET_RING_INDEX+DMA_RING_BUF_EN_SHIFT));
}

void bcmgenet_tx_reclaim_locked(bcmgenet_priv*p){
	const bcmgenet_hw_params*h=p->pdata->hw;
	bool freed=false;
	uint16_t hw=(uint16_t)(genet_read(p,ring_reg(p,true,h->dma_cons_index))&
		DMA_RW_INDEX_MASK);
	while(p->tx_used&&p->tx_cons!=hw){
		descriptor_status(p,true,p->tx_cons%GENET_DESC_COUNT,0);
		p->tx_cons=(uint16_t)((p->tx_cons+1U)&DMA_RW_INDEX_MASK);
		p->tx_used--;
		freed=true;
	}
	if(freed)(void)netdev_tx_wake(p->netdev);
}

void bcmgenet_rx_process(bcmgenet_priv*p){
	const bcmgenet_hw_params*h=p->pdata->hw;
	uint16_t producer;
	unsigned budget=GENET_DESC_COUNT;
	producer=(uint16_t)(genet_read(p,ring_reg(p,false,h->dma_prod_index))&DMA_RW_INDEX_MASK);
	while(p->rx_cons!=producer&&budget--){
		unsigned index=p->rx_cons%GENET_DESC_COUNT;
		dma_sync_single_for_cpu(
			p->device,p->rx[index].dma,GENET_RX_BUF_LEN,DMA_FROM_DEVICE
		);
		uint32_t ls=*(volatile uint32_t*)p->rx[index].cpu;
		uint32_t flags=ls&0xffffU;
		size_t len=ls>>DMA_BUFLENGTH_SHIFT;
		size_t frame_len=len>=GENET_RX_OFFSET?len-GENET_RX_OFFSET:0;
		bool valid=frame_len>=ETH_HLEN&&frame_len<=p->netdev->mtu+ETH_HLEN&&len<=GENET_RX_BUF_LEN;
		valid=valid&&(flags&(DMA_SOP|DMA_EOP))==(DMA_SOP|DMA_EOP)&&!(flags&DMA_RX_ERRORS);
		if(valid){
			(void)ethernet_receive(
				p->netdev,p->rx[index].cpu+GENET_RX_OFFSET,
				frame_len
			);
		}else{
			uintn_t stat_flags=spinlock_lock_irqsave(&p->netdev->lock);
			p->netdev->stats.rx_errors++;
			spinlock_unlock_irqrestore(&p->netdev->lock,stat_flags);
		}
		memzero(p->rx[index].cpu,GENET_STATUS_LEN);
		dma_sync_single_for_device(
			p->device,p->rx[index].dma,GENET_RX_BUF_LEN,DMA_FROM_DEVICE
		);
		p->rx_cons=(uint16_t)((p->rx_cons+1U)&DMA_RW_INDEX_MASK);
		genet_write(p,ring_reg(p,false,h->dma_cons_index),p->rx_cons);
	}
}

void bcmgenet_wait_rx_idle(bcmgenet_priv*p){
	uintn_t flags=spinlock_lock_irqsave(&p->ring_lock);
	while(p->rx_active){
		int r=wait_queue_wait_guarded_irqsave(
			&p->event_wait,&p->ring_lock,&flags
		);
		if(r){
			spinlock_unlock_irqrestore(&p->ring_lock,flags);
			task_msleep(1);
			flags=spinlock_lock_irqsave(&p->ring_lock);
		}
	}
	spinlock_unlock_irqrestore(&p->ring_lock,flags);
}
