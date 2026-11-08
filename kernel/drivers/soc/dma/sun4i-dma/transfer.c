/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner A10 and suniv DMA descriptor preparation. */

#include "sun4i-dma.h"

sun4i_dma_chan*sun4i_channel(dma_chan*chan){
	return chan?(sun4i_dma_chan*)chan->private:NULL;
}

void sun4i_desc_append(sun4i_dma_desc**head,sun4i_dma_desc**tail,sun4i_dma_desc*desc){
	desc->next=NULL;
	if(*tail)(*tail)->next=desc;
	else *head=desc;
	*tail=desc;
}

sun4i_dma_desc*sun4i_desc_pop(sun4i_dma_desc**head,sun4i_dma_desc**tail){
	sun4i_dma_desc*desc=*head;
	if(desc){
		*head=desc->next;
		if(!*head)*tail=NULL;
		desc->next=NULL;
	}
	return desc;
}

void sun4i_free_list(sun4i_dma_desc*head,bool callbacks){
	while(head){
		sun4i_dma_desc*next=head->next;
		if(callbacks&&head->tx.callback)
			head->tx.callback(head->tx.callback_param);
		free(head);
		head=next;
	}
}

static sun4i_dma_desc*sun4i_alloc_desc(dma_chan*chan,unsigned count){
	sun4i_dma_desc*desc;
	size_t allocation;
	if(
		!chan||!count||count>SUN4I_MAX_SEGMENTS||
		((size_t)count>(SIZE_MAX-sizeof(*desc))/sizeof(desc->segments[0]))
	)return NULL;
	allocation=sizeof(*desc)+(size_t)count*sizeof(desc->segments[0]);
	if(unlikely(!(desc=zalloc(allocation))))return NULL;
	desc->tx.chan=chan;
	desc->count=count;
	return desc;
}

static bool sun4i_addr_valid(dma_addr_t address,size_t length){
	return length&&address<=UINT32_MAX&&length-1U<=UINT32_MAX-address;
}

static unsigned sun4i_width_code(dma_slave_buswidth width){
	switch(width){
		case DMA_SLAVE_BUSWIDTH_1_BYTE:return 0;
		case DMA_SLAVE_BUSWIDTH_2_BYTES:return 1;
		case DMA_SLAVE_BUSWIDTH_4_BYTES:return 2;
		default:return UINT_MAX;
	}
}

static unsigned sun4i_burst_code(const sun4i_dma_config*cfg,unsigned burst){
	if(burst==1)return 0;
	if(burst==4)return 1;
	if(burst==8&&cfg->max_burst>=8)return 2;
	return UINT_MAX;
}

static void sun4i_set_widths(const sun4i_dma_config*cfg,uint32_t*value,unsigned src,unsigned dst){
	if(cfg->suniv_widths)*value|=SUNIV_CFG_SRC_WIDTH(src)|SUNIV_CFG_DST_WIDTH(dst);
	else *value|=SUN4I_CFG_SRC_WIDTH(src)|SUN4I_CFG_DST_WIDTH(dst);
}

static uint32_t sun4i_transfer_cfg(
	const sun4i_dma_config*cfg,
	dma_slave_buswidth src_width,dma_slave_buswidth dst_width,
	unsigned src_burst,unsigned dst_burst
){
	unsigned sw=sun4i_width_code(src_width);
	unsigned dw=sun4i_width_code(dst_width);
	unsigned sb=sun4i_burst_code(cfg,src_burst);
	unsigned db=sun4i_burst_code(cfg,dst_burst);
	uint32_t value;
	if(sw==UINT_MAX||dw==UINT_MAX||sb==UINT_MAX||db==UINT_MAX)return 0;
	value=SUN4I_CFG_LOADING|SUN4I_CFG_REMAIN_COUNT|SUN4I_CFG_SRC_BURST(sb)|SUN4I_CFG_DST_BURST(db);
	sun4i_set_widths(cfg,&value,sw,dw);
	return value;
}

static size_t sun4i_segment_limit(bool dedicated){
	return dedicated?SUN4I_DDMA_MAX_BYTES:SUN4I_NDMA_MAX_BYTES;
}

static int sun4i_slave_parameters(
	sun4i_dma_chan*state,
	dma_transfer_direction direction,dma_slave_config*config,
	dma_addr_t*peripheral,unsigned*memory_width,unsigned*peripheral_width,
	unsigned*endpoint,bool*dedicated,uint32_t*base_cfg
){
	sun4i_dma*d=state->controller;
	dma_slave_buswidth src_width;
	dma_slave_buswidth dst_width;
	unsigned src_burst;
	unsigned dst_burst;
	unsigned alignment;
	uintn_t flags=spinlock_lock_irqsave(&d->lock);
	*config=state->config,*dedicated=state->dedicated;
	*endpoint=state->translated?state->endpoint:state->config.slave_id;
	spinlock_unlock_irqrestore(&d->lock,flags);
	if(
		(config->direction!=DMA_TRANS_NONE&&config->direction!=direction)||
		(*dedicated&&*endpoint>=d->cfg->ddma_limit)||
		(!*dedicated&&*endpoint>=d->cfg->ndma_limit)
	)return EINVAL;
	src_width=config->src_addr_width;
	dst_width=config->dst_addr_width;
	src_burst=config->src_maxburst;
	dst_burst=config->dst_maxburst;
	if(direction==DMA_MEM_TO_DEV){
		if(dst_width==DMA_SLAVE_BUSWIDTH_UNDEFINED||!dst_burst)return EINVAL;
		if(src_width==DMA_SLAVE_BUSWIDTH_UNDEFINED)src_width=dst_width;
		if(!src_burst)src_burst=dst_burst;
		*peripheral=config->dst_addr,*memory_width=(unsigned)src_width;
		*peripheral_width=(unsigned)dst_width;
	}else if(direction==DMA_DEV_TO_MEM){
		if(src_width==DMA_SLAVE_BUSWIDTH_UNDEFINED||!src_burst)return EINVAL;
		if(dst_width==DMA_SLAVE_BUSWIDTH_UNDEFINED)dst_width=src_width;
		if(!dst_burst)dst_burst=src_burst;
		*peripheral=config->src_addr,*memory_width=(unsigned)dst_width;
		*peripheral_width=(unsigned)src_width;
	}else return EINVAL;
	*base_cfg=sun4i_transfer_cfg(d->cfg,src_width,dst_width,src_burst,dst_burst);
	alignment=direction==DMA_MEM_TO_DEV?(unsigned)dst_width:(unsigned)src_width;
	if(!*base_cfg||!sun4i_addr_valid(*peripheral,alignment)||(*peripheral&(alignment-1U)))return EINVAL;
	return 0;
}

static uint32_t sun4i_endpoint_cfg(sun4i_dma*d,bool dedicated,unsigned endpoint,dma_transfer_direction direction){
	unsigned ram=dedicated?d->cfg->ddma_sdram:d->cfg->ndma_sdram;
	if(direction==DMA_MEM_TO_DEV)
		return SUN4I_CFG_SRC_DRQ(ram)|SUN4I_CFG_SRC_MODE(SUN4I_MODE_LINEAR)|SUN4I_CFG_DST_DRQ(endpoint)|SUN4I_CFG_DST_MODE(SUN4I_MODE_IO);
	return SUN4I_CFG_SRC_DRQ(endpoint)|SUN4I_CFG_SRC_MODE(SUN4I_MODE_IO)|SUN4I_CFG_DST_DRQ(ram)|SUN4I_CFG_DST_MODE(SUN4I_MODE_LINEAR);
}

int sun4i_alloc_chan(dma_chan*chan){
	sun4i_dma_chan*state=sun4i_channel(chan);
	sun4i_dma*d;
	uintn_t flags;
	bool available;
	if(!state||!(d=state->controller))return ENODEV;
	flags=spinlock_lock_irqsave(&d->lock);
	available=!d->removing;
	spinlock_unlock_irqrestore(&d->lock,flags);
	return available?0:ENODEV;
}

int sun4i_config(dma_chan*chan,const dma_slave_config*config){
	sun4i_dma_chan*state=sun4i_channel(chan);
	uintn_t flags;
	if(!state||!config)return EINVAL;
	if(
		config->direction!=DMA_TRANS_NONE&&
		config->direction!=DMA_MEM_TO_DEV&&
		config->direction!=DMA_DEV_TO_MEM
	)return EINVAL;
	flags=spinlock_lock_irqsave(&state->controller->lock);
	state->config=*config;
	state->configured=true;
	spinlock_unlock_irqrestore(&state->controller->lock,flags);
	return 0;
}

dma_async_tx_descriptor*sun4i_prep_memcpy(dma_chan*chan,dma_addr_t dst,dma_addr_t src,size_t length,unsigned flags){
	sun4i_dma_chan*state=sun4i_channel(chan);
	sun4i_dma*d;
	sun4i_dma_desc*desc;
	bool dedicated;
	unsigned width;
	unsigned count;
	unsigned ram;
	size_t limit;
	size_t left;
	uint32_t cfg;
	uintn_t lock_flags;
	if(!state||!(d=state->controller)||!sun4i_addr_valid(src,length)||!sun4i_addr_valid(dst,length))return NULL;
	lock_flags=spinlock_lock_irqsave(&d->lock);
	dedicated=state->dedicated;
	spinlock_unlock_irqrestore(&d->lock,lock_flags);
	limit=sun4i_segment_limit(dedicated);
	if(length/limit+(length%limit!=0)>SUN4I_MAX_SEGMENTS)return NULL;
	count=(unsigned)(length/limit+(length%limit!=0));
	if((src|dst|length)&1U)width=1;
	else if((src|dst|length)&3U)width=2;
	else width=4;
	cfg=sun4i_transfer_cfg(d->cfg,(dma_slave_buswidth)width,(dma_slave_buswidth)width,d->cfg->max_burst,d->cfg->max_burst);
	if(!cfg||(desc=sun4i_alloc_desc(chan,count))==NULL)return NULL;
	desc->total=length;
	desc->flags=flags;
	ram=dedicated?d->cfg->ddma_sdram:d->cfg->ndma_sdram;
	cfg|=SUN4I_CFG_SRC_DRQ(ram)|SUN4I_CFG_DST_DRQ(ram);
	left=length;
	for(unsigned i=0;i<count;i++){
		size_t amount=MIN(left,limit);
		desc->segments[i]=(sun4i_dma_segment){
			.src=src,
			.dst=dst,
			.length=amount,
			.cfg=cfg,
		};
		src+=amount,dst+=amount,left-=amount;
	}
	return &desc->tx;
}

dma_async_tx_descriptor*sun4i_prep_slave_sg(
	dma_chan*chan,
	const dma_sg*sg,unsigned sg_count,dma_transfer_direction direction,
	unsigned flags
){
	sun4i_dma_chan*state=sun4i_channel(chan);
	sun4i_dma*d;
	dma_slave_config config;
	sun4i_dma_desc*desc;
	dma_addr_t peripheral;
	bool dedicated;
	unsigned endpoint;
	unsigned memory_width;
	unsigned peripheral_width;
	unsigned count=0;
	unsigned at=0;
	size_t limit;
	size_t total=0;
	uint32_t cfg;
	if(
		!state||!(d=state->controller)||!sg_count||
		sun4i_slave_parameters(state,direction,&config,&peripheral,&memory_width,&peripheral_width,&endpoint,&dedicated,&cfg)!=0
	)return NULL;
	limit=sun4i_segment_limit(dedicated);
	for(unsigned i=0;i<sg_count;i++){
		size_t pieces=sg[i].len/limit+(sg[i].len%limit!=0);
		if(
			!sun4i_addr_valid(sg[i].addr,sg[i].len)||
			(sg[i].addr&(memory_width-1U))||
			(sg[i].len&(MAX(memory_width,peripheral_width)-1U))||
			pieces>UINT_MAX-count||count+pieces>SUN4I_MAX_SEGMENTS||
			sg[i].len>SIZE_MAX-total
		)return NULL;
		count+=(unsigned)pieces,total+=sg[i].len;
	}
	if(!count||(desc=sun4i_alloc_desc(chan,count))==NULL)return NULL;
	desc->total=total;
	desc->flags=flags;
	cfg|=sun4i_endpoint_cfg(d,dedicated,endpoint,direction);
	for(unsigned i=0;i<sg_count;i++){
		dma_addr_t address=sg[i].addr;
		size_t left=sg[i].len;
		while(left){
			size_t amount=MIN(left,limit);
			desc->segments[at]=(sun4i_dma_segment){
				.src=direction==DMA_MEM_TO_DEV?address:peripheral,
				.dst=direction==DMA_MEM_TO_DEV?peripheral:address,
				.length=amount,
				.cfg=cfg,
				.para=dedicated?SUN4I_DDMA_MAGIC_PARA:0,
			};
			address+=amount,left-=amount,at++;
		}
	}
	return &desc->tx;
}

dma_async_tx_descriptor*sun4i_prep_cyclic(
	dma_chan*chan,
	dma_addr_t buffer,size_t length,size_t period,
	dma_transfer_direction direction,unsigned flags
){
	sun4i_dma_chan*state=sun4i_channel(chan);
	sun4i_dma*d;
	dma_slave_config config;
	sun4i_dma_desc*desc;
	dma_addr_t peripheral;
	dma_addr_t address;
	bool dedicated;
	unsigned endpoint;
	unsigned memory_width;
	unsigned peripheral_width;
	unsigned count;
	unsigned at=0;
	unsigned periods;
	size_t limit;
	size_t pieces;
	uint32_t cfg;
	if(
		!state||!(d=state->controller)||!period||length%period||
		!sun4i_addr_valid(buffer,length)||
		sun4i_slave_parameters(state,direction,&config,&peripheral,&memory_width,&peripheral_width,&endpoint,&dedicated,&cfg)!=0||
		(buffer&(memory_width-1U))||(period&(MAX(memory_width,peripheral_width)-1U))
	)return NULL;
	limit=sun4i_segment_limit(dedicated);
	periods=(unsigned)(length/period);
	if((size_t)periods!=length/period)return NULL;
	pieces=period/limit+(period%limit!=0);
	if(!pieces||pieces>SUN4I_MAX_SEGMENTS||periods>SUN4I_MAX_SEGMENTS/pieces)return NULL;
	count=(unsigned)(pieces*periods);
	if(!count||(desc=sun4i_alloc_desc(chan,count))==NULL)return NULL;
	desc->total=length;
	desc->period=period;
	desc->flags=flags;
	desc->cyclic=true;
	cfg|=sun4i_endpoint_cfg(d,dedicated,endpoint,direction);
	address=buffer;
	for(unsigned p=0;p<periods;p++){
		size_t left=period;
		while(left){
			size_t amount=MIN(left,limit);
			desc->segments[at]=(sun4i_dma_segment){
				.src=direction==DMA_MEM_TO_DEV?address:peripheral,
				.dst=direction==DMA_MEM_TO_DEV?peripheral:address,
				.length=amount,
				.cfg=cfg,
				.para=dedicated?SUN4I_DDMA_MAGIC_PARA:0,
				.period_end=amount==left,
			};
			address+=amount,left-=amount,at++;
		}
	}
	return &desc->tx;
}

int sun4i_free_descriptor(dma_async_tx_descriptor*tx){
	if(!tx||!tx->chan)return EINVAL;
	if(tx->cookie)return EBUSY;
	free(tx);
	return 0;
}
