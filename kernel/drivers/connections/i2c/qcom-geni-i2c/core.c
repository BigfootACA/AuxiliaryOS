/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm GENI I2C controller, adapted from Linux i2c-qcom-geni.c.
 */

#include "geni-i2c-private.h"
#include<kernel/core/of.h>

static const geni_i2c_clock geni_i2c_19p2mhz[]={
	{100000U,7U,10U,12U,26U},
	{400000U,2U,5U,11U,22U},
	{1000000U,1U,2U,8U,18U},
};

static const geni_i2c_clock geni_i2c_32mhz[]={
	{100000U,12U,9U,10U,26U},
	{400000U,4U,3U,9U,19U},
	{1000000U,2U,3U,5U,15U},
};

const geni_i2c_desc geni_i2c_standard={.default_bus_hz=100000U};
const geni_i2c_desc geni_i2c_downstream={.default_bus_hz=400000U};
const geni_i2c_desc geni_i2c_master_hub={
	.default_bus_hz=100000U,
	.master_hub=true,
	.no_internal_dma=true,
	.fallback_tx_depth=16U,
};
const geni_i2c_desc geni_i2c_downstream_hub={
	.default_bus_hz=400000U,
	.master_hub=true,
	.no_internal_dma=true,
	.fallback_tx_depth=16U,
};

uint32_t geni_i2c_read(geni_i2c*d,unsigned reg){
	return mmio_read32(d->se.base+reg);
}

static inline void geni_i2c_write(geni_i2c*d,unsigned reg,uint32_t value){
	mmio_write32(d->se.base+reg,value);
}

bool geni_i2c_has_property(geni_i2c*d,const char*name){
	fdt tree=of_node_get_fdt(&d->dev->of);
	return tree&&fdt_getprop(tree,d->dev->of.node,name,NULL)!=NULL;
}

int geni_i2c_alias_id(of_node*node){
	fdt tree=of_node_get_fdt(node);
	char target[512];
	int aliases,property;
	if(
		!tree||of_node_full_name(node,target,sizeof(target))<0||
		(aliases=of_path_offset(tree,"/aliases"))<0
	)return -1;
	for(
		property=fdt_first_property_offset(tree,aliases);property>=0;
		property=fdt_next_property_offset(tree,property)
	){
		const char*name=NULL;
		const char*value;
		int length,id=0;
		value=fdt_getprop_by_offset(tree,property,&name,&length);
		if(
			!value||!name||length<=0||strncmp(name,"i2c",3)||
			strcmp(value,target)||!name[3]
		)continue;
		for(size_t i=3;name[i];i++){
			if(name[i]<'0'||name[i]>'9'){
				id=-1;
				break;
			}
			id=id*10+(name[i]-'0');
		}
		if(id>=0)return id;
	}
	return -1;
}

int geni_i2c_timing_lookup(uint64_t source,uint32_t bus_hz,const geni_i2c_clock**timing){
	const geni_i2c_clock*table;
	if(!timing||!bus_hz)return EINVAL;
	/* Like Linux geni_i2c_clk_map_idx(): only a 32 MHz source uses its own table. */
	table=source==32000000U?geni_i2c_32mhz:geni_i2c_19p2mhz;
	for(unsigned i=0;i<ARRAYLEN(geni_i2c_19p2mhz);i++)if(table[i].bus_hz==bus_hz){
		*timing=&table[i];
		return 0;
	}
	return EINVAL;
}

int geni_i2c_select_timing(geni_i2c*d){
	uint32_t bus_hz;
	uint32_t configured=0;
	uint64_t source;
	int r;
	if(unlikely(!d||!d->desc||!(bus_hz=d->desc->default_bus_hz)))return EINVAL;
	r=of_read_u32(&d->dev->of,"clock-frequency",&configured);
	if(r==-FDT_ERR_NOTFOUND)r=of_read_u32(&d->dev->of,"qcom,clk-freq-out",&configured);
	if(r&&r!=-FDT_ERR_NOTFOUND)return EINVAL;
	if(!r)bus_hz=configured;
	if(!bus_hz)return EINVAL;
	/* A DFS source cannot be set; SE_GENI_CLK_SEL picks its level, as in Linux. */
	r = clk_set_rate(d->se.clock, 19200000U);
	if (r && r != ENOTSUP) {
		if (r != EPROBE_DEFER)
			dev_warn(d->dev, "set serial engine clock to 19.2 MHz failed: %s", strerror(r));
		return r;
	}
	source=clk_get_rate(d->se.clock);
	if(!source)return EPROBE_DEFER;
	return geni_i2c_timing_lookup(source,bus_hz,&d->timing);
}

static void geni_i2c_abort(geni_i2c*d);

void geni_i2c_program_timing(geni_i2c*d){
	const geni_i2c_clock*t=d->timing;
	geni_i2c_write(d,SE_GENI_CLK_SEL,0);
	geni_i2c_write(
		d,GENI_SER_M_CLK_CFG,
		((uint32_t)t->divider<<CLK_DIV_SHFT)|SER_CLK_EN
	);
	geni_i2c_write(
		d,SE_I2C_SCL_COUNTERS,
		((uint32_t)t->high<<GENI_I2C_HIGH_SHIFT)|
		((uint32_t)t->low<<GENI_I2C_LOW_SHIFT)|t->cycle
	);
}

int geni_i2c_status_error(uint32_t status,uint32_t gp_length,bool read){
	if(status&M_GP_IRQ_4_EN)return EAGAIN;
	/* Mainline reports an address NACK only when no byte was transferred. */
	if(status&M_GP_IRQ_1_EN){
		if(!gp_length)return ENXIO;
		return read?0:EIO;
	}
	if(status&M_GP_IRQ_3_EN)return EPROTO;
	if(
		status&(M_GP_IRQ_0_EN|M_GP_IRQ_2_EN|M_GP_IRQ_5_EN|
		M_CMD_OVERRUN_EN|M_ILLEGAL_CMD_EN|M_CMD_FAILURE_EN|
		M_RX_FIFO_RD_ERR_EN|M_RX_FIFO_WR_ERR_EN|
		M_TX_FIFO_RD_ERR_EN|M_TX_FIFO_WR_ERR_EN)
	)return EIO;
	return 0;
}

uint32_t geni_i2c_msg_params(const i2c_msg*msg,bool last){
	uint32_t params=((uint32_t)msg->addr<<GENI_I2C_SLV_ADDR_SHIFT)&
		GENI_I2C_SLV_ADDR_MASK;
	if(!last)params|=GENI_I2C_STOP_STRETCH;
	if(msg->flags&I2C_M_IGNORE_NAK)params|=GENI_I2C_IGNORE_ADDR_NACK;
	return params;
}

uint32_t geni_i2c_msg_opcode(const i2c_msg*msg){
	if(!msg->len)return GENI_I2C_ADDR_ONLY;
	return msg->flags&I2C_M_RD?GENI_I2C_READ:GENI_I2C_WRITE;
}

static void geni_i2c_fill_tx_locked(geni_i2c*d){
	i2c_msg*msg=d->current;
	for(
		unsigned word=0;msg&&word<d->tx_watermark&&d->tx_position<msg->len;
		word++
	){
		uint32_t value=0;
		for(
			unsigned byte=0;byte<GENI_I2C_FIFO_WORD_BYTES&&d->tx_position<msg->len;
			byte++
		)
			value|=(uint32_t)msg->buf[d->tx_position++]<<(byte*8U);
		geni_i2c_write(d,SE_GENI_TX_FIFOn,value);
	}
	if(!msg||d->tx_position>=msg->len)
		geni_i2c_write(d,SE_GENI_TX_WATERMARK_REG,0);
}

static void geni_i2c_drain_rx_locked(geni_i2c*d,uint32_t fifo_status){
	i2c_msg*msg=d->current;
	unsigned words=(unsigned)(fifo_status&RX_FIFO_WC_MSK);
	words=MIN(words,256U);
	for(unsigned word=0;word<words;word++){
		uint32_t value=geni_i2c_read(d,SE_GENI_RX_FIFOn);
		for(unsigned byte=0;byte<GENI_I2C_FIFO_WORD_BYTES;byte++){
			if(msg&&d->rx_position<msg->len)
				msg->buf[d->rx_position++]=(uint8_t)(value>>(byte*8U));
		}
	}
}

static bool geni_i2c_service_locked(geni_i2c*d,bool*wake){
	uint32_t master=geni_i2c_read(d,SE_GENI_M_IRQ_STATUS);
	uint32_t dma_tx=geni_i2c_read(d,SE_DMA_TX_IRQ_STAT);
	uint32_t dma_rx=geni_i2c_read(d,SE_DMA_RX_IRQ_STAT);
	uint32_t fifo=geni_i2c_read(d,SE_GENI_RX_FIFO_STATUS);
	bool handled=master||dma_tx||dma_rx;
	int error;
	*wake=false;
	if(!handled)return false;
	if(d->busy){
		if((error=geni_i2c_status_error(
			master,geni_i2c_read(d,SE_GENI_M_GP_LENGTH),
			d->current&&(d->current->flags&I2C_M_RD)
		))!=0&&!d->error)
			d->error=error;
		if(d->active_mode==GENI_SE_FIFO&&d->current){
			if(
				(d->current->flags&I2C_M_RD)&&
				(master&(M_RX_FIFO_WATERMARK_EN|M_RX_FIFO_LAST_EN))
			)
				geni_i2c_drain_rx_locked(d,fifo);
			if(!(d->current->flags&I2C_M_RD)&&(master&M_TX_FIFO_WATERMARK_EN))
				geni_i2c_fill_tx_locked(d);
		}else if(d->active_mode==GENI_SE_DMA){
			if((dma_tx&TX_SBE)||(dma_rx&(RX_SBE|RX_DMA_PARITY_ERR))){
				if(!d->error)d->error=EIO;
			}
		}
		if(master&M_CMD_ABORT_EN){
			if(!d->error)d->error=ETIMEDOUT;
			d->busy=false,*wake=true;
		}else if(d->active_mode==GENI_SE_DMA){
			bool done=d->dma_read?(dma_rx&RX_DMA_DONE):(dma_tx&TX_DMA_DONE);
			if(done)d->busy=false,*wake=true;
		}else if(master&M_CMD_DONE_EN){
			size_t transferred=d->current&&d->current->flags&I2C_M_RD?d->rx_position:d->tx_position;
			if(d->current&&transferred!=d->current->len&&!d->error)
				d->error=EIO;
			d->busy=false,*wake=true;
		}
	}
	if(master)geni_i2c_write(d,SE_GENI_M_IRQ_CLEAR,master);
	if(dma_tx)geni_i2c_write(d,SE_DMA_TX_IRQ_CLR,dma_tx);
	if(dma_rx)geni_i2c_write(d,SE_DMA_RX_IRQ_CLR,dma_rx);
	return true;
}

bool geni_i2c_irq_handler(unsigned irq,void*arg){
	geni_i2c*d=arg;
	uintn_t flags;
	bool handled,wake;
	(void)irq;
	if(!d||!d->se.base)return false;
	flags=spinlock_lock_irqsave(&d->state_lock);
	handled=geni_i2c_service_locked(d,&wake);
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	if(wake)complete(&d->complete);
	return handled;
}

void geni_i2c_disarm_irq(geni_i2c*d){
	uintn_t flags;
	if(!d||!d->irq_armed)return;
	irq_disable(d->irq);
	flags=spinlock_lock_irqsave(&d->state_lock);
	d->irq_armed=false;
	spinlock_unlock_irqrestore(&d->state_lock,flags);
}

static bool geni_i2c_can_irq(geni_i2c*d){
	int r;
	if(!d->irq_claimed||!irq_is_ready()||!sched_can_block())return false;
	if(!d->irq_armed){
		if(d->irq_type!=IRQ_TYPE_NONE&&(r=irq_set_type(d->irq,d->irq_type))!=0){
			if(!d->poll_warned)dev_warn(d->dev,"set IRQ %u type %u failed: %s, polling",d->irq,(unsigned)d->irq_type,strerror(r));
			d->poll_warned=true;
			return false;
		}
		irq_enable(d->irq),d->irq_armed=true;
	}
	return true;
}

static int geni_i2c_wait_poll(geni_i2c*d,unsigned timeout_ms){
	uint64_t deadline=timer_is_initialized()?
		timer_read_milliseconds()+timeout_ms:0;
	unsigned spins=GENI_I2C_POLL_SPINS;
	while(__atomic_load_n(&d->busy,__ATOMIC_ACQUIRE)){
		(void)geni_i2c_irq_handler(0,d);
		if(deadline){
			if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		}else if(!--spins)return ETIMEDOUT;
		cpu_relax();
	}
	return 0;
}

static void geni_i2c_cancel(geni_i2c*d){
	uintn_t flags;
	uint64_t deadline=timer_is_initialized()?
		timer_read_milliseconds()+100U:0;
	unsigned spins=400000U;
	bool cancelled=false;
	geni_i2c_disarm_irq(d);
	flags=spinlock_lock_irqsave(&d->state_lock);
	if(!d->busy){
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		return;
	}
	geni_i2c_write(d,SE_GENI_TX_WATERMARK_REG,0);
	geni_se_cancel_m_cmd(&d->se);
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	while(true){
		uint32_t status=geni_i2c_read(d,SE_GENI_M_IRQ_STATUS);
		if(status&M_CMD_CANCEL_EN){
			geni_i2c_write(d,SE_GENI_M_IRQ_CLEAR,status);
			cancelled=true;
			break;
		}
		if(
			(deadline&&timer_read_milliseconds()>=deadline)||
			(!deadline&&!--spins)
		)break;
		cpu_relax();
	}
	if(cancelled){
		flags=spinlock_lock_irqsave(&d->state_lock);
		d->busy=false;
		spinlock_unlock_irqrestore(&d->state_lock,flags);
	}else geni_i2c_abort(d);
}

static void geni_i2c_abort(geni_i2c*d){
	uintn_t flags;
	bool wake;
	uint64_t deadline=timer_is_initialized()?
		timer_read_milliseconds()+100U:0;
	unsigned spins=400000U;
	geni_i2c_disarm_irq(d);
	flags=spinlock_lock_irqsave(&d->state_lock);
	(void)geni_i2c_service_locked(d,&wake);
	if(!d->busy){
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		return;
	}
	geni_i2c_write(d,SE_GENI_TX_WATERMARK_REG,0);
	geni_se_abort_m_cmd(&d->se);
	spinlock_unlock_irqrestore(&d->state_lock,flags);
	while(true){
		uint32_t status=geni_i2c_read(d,SE_GENI_M_IRQ_STATUS);
		if(status&M_CMD_ABORT_EN){
			geni_i2c_write(d,SE_GENI_M_IRQ_CLEAR,status);
			break;
		}
		if(
			(deadline&&timer_read_milliseconds()>=deadline)||
			(!deadline&&!--spins)
		)break;
		cpu_relax();
	}
	geni_i2c_write(d,GENI_FORCE_DEFAULT_REG,FORCE_DEFAULT);
	flags=spinlock_lock_irqsave(&d->state_lock);
	d->busy=false;
	spinlock_unlock_irqrestore(&d->state_lock,flags);
}

static void geni_i2c_reset_dma(geni_i2c*d,bool read){
	unsigned status_reg=read?SE_DMA_RX_IRQ_STAT:SE_DMA_TX_IRQ_STAT;
	unsigned clear_reg=read?SE_DMA_RX_IRQ_CLR:SE_DMA_TX_IRQ_CLR;
	uint32_t done=read?RX_RESET_DONE:TX_RESET_DONE;
	uint64_t deadline=timer_is_initialized()?
		timer_read_milliseconds()+100U:0;
	unsigned spins=400000U;
	geni_i2c_disarm_irq(d);
	geni_i2c_write(d,read?SE_DMA_RX_FSM_RST:SE_DMA_TX_FSM_RST,1);
	while(true){
		uint32_t status=geni_i2c_read(d,status_reg);
		if(status&done){
			geni_i2c_write(d,clear_reg,status);
			break;
		}
		if(
			(deadline&&timer_read_milliseconds()>=deadline)||
			(!deadline&&!--spins)
		)break;
		cpu_relax();
	}
}

device*geni_i2c_dma_device(geni_i2c*d){
	if(d->gpi_mode&&(!d->tx_channel||!d->tx_channel->device||
		!d->tx_channel->device->dev))return NULL;
	/* The SE accesses I2C data through its wrapper stream. */
	return geni_se_dma_device(&d->se);
}

static int geni_i2c_prepare_message(geni_i2c*d,i2c_msg*msg,bool last){
	dma_addr_t address=UINT64_MAX;
	uint32_t params=geni_i2c_msg_params(msg,last);
	geni_se_xfer_mode mode=GENI_SE_FIFO;
	bool read=msg->flags&I2C_M_RD;
	uint32_t opcode;
	int r;
	if(!d->desc->no_internal_dma&&msg->len>=GENI_I2C_DMA_MIN){
		address=dma_map_single(
			geni_i2c_dma_device(d),msg->buf,msg->len,
			read?DMA_FROM_DEVICE:DMA_TO_DEVICE
		);
		if(address!=UINT64_MAX)mode=GENI_SE_DMA;
	}
	if((r=geni_se_select_mode(&d->se,mode))!=0){
		if(address!=UINT64_MAX)dma_unmap_single(
			geni_i2c_dma_device(d),address,msg->len,
			read?DMA_FROM_DEVICE:DMA_TO_DEVICE
		);
		return r;
	}
	d->current=msg,d->tx_position=d->rx_position=0,d->error=0;
	d->active_mode=mode,d->dma_address=address,d->dma_mapped=address!=UINT64_MAX;
	d->dma_read=read,d->busy=true;
	geni_i2c_write(d,read?SE_I2C_RX_TRANS_LEN:SE_I2C_TX_TRANS_LEN,msg->len);
	opcode=geni_i2c_msg_opcode(msg);
	geni_se_setup_m_cmd(&d->se,opcode,params);
	if(mode==GENI_SE_DMA){
		if(read)geni_se_rx_init_dma(&d->se,address,msg->len);
		else geni_se_tx_init_dma(&d->se,address,msg->len);
	}else if(!read&&msg->len){
		geni_i2c_write(d,SE_GENI_TX_WATERMARK_REG,1);
	}else geni_i2c_write(d,SE_GENI_TX_WATERMARK_REG,0);
	mem_barrier();
	return 0;
}

static void geni_i2c_finish_message(geni_i2c*d,int result){
	if(d->dma_mapped){
		/* An address NACK transfers no data, so its FSM needs no reset. */
		if(result&&result!=ENXIO)geni_i2c_reset_dma(d,d->dma_read);
		dma_unmap_single(
			geni_i2c_dma_device(d),d->dma_address,d->current->len,
			d->dma_read?DMA_FROM_DEVICE:DMA_TO_DEVICE
		);
	}
	d->dma_mapped=false,d->dma_address=UINT64_MAX,d->current=NULL;
}

int geni_i2c_fifo_xfer(geni_i2c*d,i2c_msg*msgs,int count,int*done){
	uintn_t flags;
	bool use_irq=geni_i2c_can_irq(d);
	int r=0;
	for(int i=0;i<count;i++){
		completion_reinit(&d->complete);
		r=geni_i2c_prepare_message(d,&msgs[i],i+1==count);
		if(r)return r;
		if(use_irq){
			do{
				r=wait_for_completion_timeout(
					&d->complete,
					d->adapter.timeout_ms?:GENI_I2C_TIMEOUT_MS
				);
			}while(r==EINTR);
		}else r=geni_i2c_wait_poll(d,d->adapter.timeout_ms?:GENI_I2C_TIMEOUT_MS);
		flags=spinlock_lock_irqsave(&d->state_lock);
		if(r&&d->busy){
			if(!d->error)d->error=r;
			spinlock_unlock_irqrestore(&d->state_lock,flags);
			geni_i2c_cancel(d);
			flags=spinlock_lock_irqsave(&d->state_lock);
		}
		if(d->error)r=d->error;
		spinlock_unlock_irqrestore(&d->state_lock,flags);
		geni_i2c_finish_message(d,r);
		if(r)return r;
		*done=i+1;
	}
	return 0;
}
