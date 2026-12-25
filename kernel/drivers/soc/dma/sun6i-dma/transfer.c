/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner A31 and later DMAengine provider. */

#include "sun6i-dma.h"

sun6i_dma_chan*sun6i_channel(dma_chan*chan){
	return chan?(sun6i_dma_chan*)chan->private:NULL;
}

void sun6i_desc_append(sun6i_dma_desc**head,sun6i_dma_desc**tail,sun6i_dma_desc*desc){
	desc->next=NULL;
	if(*tail)(*tail)->next=desc;
	else *head=desc;
	*tail=desc;
}

sun6i_dma_desc*sun6i_desc_pop(sun6i_dma_desc**head,sun6i_dma_desc**tail){
	sun6i_dma_desc*desc=*head;
	if(desc){
		*head=desc->next;
		if(!*head)*tail=NULL;
		desc->next=NULL;
	}
	return desc;
}

void sun6i_free_desc(sun6i_dma_desc*desc){
	sun6i_dma*d;
	if(!desc)return;
	d=desc->tx.chan?sun6i_channel(desc->tx.chan)->controller:NULL;
	if(desc->lli&&d)dma_free_coherent(d->dev,desc->lli_bytes,desc->lli,desc->lli_dma);
	free(desc);
}

void sun6i_free_list(sun6i_dma_desc*head){
	while(head){
		sun6i_dma_desc*next=head->next;
		sun6i_free_desc(head);
		head=next;
	}
}

void sun6i_retire_work(work_struct*work){
	sun6i_dma*d=container_of_work(work,sun6i_dma,retire_work);
	uintn_t flags=spinlock_lock_irqsave(&d->lock);
	sun6i_dma_desc*head=d->retired;
	d->retired=NULL;
	spinlock_unlock_irqrestore(&d->lock,flags);
	sun6i_free_list(head);
}

/* The link items may be a kernel mapping, which cannot be undone in an interrupt. */
void sun6i_retire_list(sun6i_dma*d,sun6i_dma_desc*head,bool callbacks){
	sun6i_dma_desc*tail=NULL;
	uintn_t flags;
	for(sun6i_dma_desc*desc=head;desc;desc=desc->next){
		if(callbacks&&desc->tx.callback)
			desc->tx.callback(desc->tx.callback_param);
		tail=desc;
	}
	if(!tail)return;
	flags=spinlock_lock_irqsave(&d->lock);
	tail->next=d->retired;
	d->retired=head;
	spinlock_unlock_irqrestore(&d->lock,flags);
	(void)queue_work(system_wq,&d->retire_work);
}

static bool sun6i_addr_valid(const sun6i_dma*d,dma_addr_t address,size_t length){
	dma_addr_t limit=d->cfg->high_addr?UINT64_C(0x3ffffffff):UINT32_MAX;
	return length&&address<=limit&&length-1U<=limit-address;
}

static sun6i_dma_desc*sun6i_alloc_desc(dma_chan*chan,unsigned count){
	sun6i_dma_chan*state=sun6i_channel(chan);
	sun6i_dma_desc*desc;
	size_t bytes;
	if(
		!state||!count||count>SUN6I_MAX_LLIS||
		((size_t)count>SIZE_MAX/sizeof(sun6i_dma_lli))
	)return NULL;
	bytes=(size_t)count*sizeof(sun6i_dma_lli);
	if(unlikely(!(desc=zalloc(sizeof(*desc)))))return NULL;
	desc->tx.chan=chan;
	desc->lli_count=count;
	desc->lli_bytes=bytes;
	desc->lli_dma=UINT64_MAX;
	desc->lli=dma_alloc_coherent(state->controller->dev,bytes,&desc->lli_dma);
	if(
		!desc->lli||desc->lli_dma>UINT32_MAX||
		bytes-1U>UINT32_MAX-desc->lli_dma||
		((uint32_t)desc->lli_dma&3U)
	){
		sun6i_free_desc(desc);
		return NULL;
	}
	memzero(desc->lli,bytes);
	for(unsigned i=0;i<count;i++){
		dma_addr_t lli_address=desc->lli_dma+(dma_addr_t)i*sizeof(*desc->lli);
		if((uint32_t)lli_address!=SUN6I_LLI_LAST)continue;
		sun6i_free_desc(desc);
		return NULL;
	}
	return desc;
}

static void sun6i_link_desc(sun6i_dma_desc*desc){
	for(unsigned i=0;i<desc->lli_count;i++){
		unsigned next=i+1U;
		if(next<desc->lli_count)desc->lli[i].next=(uint32_t)(desc->lli_dma+(dma_addr_t)next*sizeof(*desc->lli));
		else desc->lli[i].next=desc->cyclic?(uint32_t)desc->lli_dma:SUN6I_LLI_LAST;
	}
}

static unsigned sun6i_width_code(dma_slave_buswidth width){
	switch(width){
		case DMA_SLAVE_BUSWIDTH_1_BYTE:return 0;
		case DMA_SLAVE_BUSWIDTH_2_BYTES:return 1;
		case DMA_SLAVE_BUSWIDTH_4_BYTES:return 2;
		case DMA_SLAVE_BUSWIDTH_8_BYTES:return 3;
		default:return UINT_MAX;
	}
}

static unsigned sun6i_find_burst(uint32_t supported,unsigned requested){
	static const unsigned bursts[]={16U,8U,4U,1U};
	if(!requested)requested=1;
	for(unsigned i=0;i<ARRAY_SIZE(bursts);i++)
		if(bursts[i]<=requested&&(supported&BIT(bursts[i])))return bursts[i];
	return 0;
}

static unsigned sun6i_burst_code(unsigned burst){
	switch(burst){
		case 1:return 0;
		case 4:return 1;
		case 8:return 2;
		case 16:return 3;
		default:return UINT_MAX;
	}
}

static void sun6i_cfg_burst(const sun6i_dma_config*cfg,uint32_t*value,unsigned src,unsigned dst){
	if(cfg->h3_burst)*value|=SUN6I_CFG_SRC_BURST_H3(src)|SUN6I_CFG_DST_BURST_H3(dst);
	else *value|=SUN6I_CFG_SRC_BURST_A31(src)|SUN6I_CFG_DST_BURST_A31(dst);
}

static void sun6i_cfg_drq(const sun6i_dma_config*cfg,uint32_t*value,unsigned src,unsigned dst){
	if(cfg->h6_drq)*value|=SUN6I_CFG_SRC_DRQ_H6(src)|SUN6I_CFG_DST_DRQ_H6(dst);
	else *value|=SUN6I_CFG_SRC_DRQ_A31(src)|SUN6I_CFG_DST_DRQ_A31(dst);
}

static void sun6i_cfg_mode(const sun6i_dma_config*cfg,uint32_t*value,unsigned src,unsigned dst){
	if(cfg->h6_mode)*value|=SUN6I_CFG_SRC_MODE_H6(src)|SUN6I_CFG_DST_MODE_H6(dst);
	else *value|=SUN6I_CFG_SRC_MODE_A31(src)|SUN6I_CFG_DST_MODE_A31(dst);
}

static void sun6i_set_addresses(sun6i_dma*d,sun6i_dma_lli*lli,dma_addr_t src,dma_addr_t dst){
	lli->src=(uint32_t)src;
	lli->dst=(uint32_t)dst;
	if(d->cfg->high_addr)lli->para|=SUN6I_SRC_HIGH(src>>32)|SUN6I_DST_HIGH(dst>>32);
}

static int sun6i_slave_parameters(
	sun6i_dma_chan*state,
	dma_transfer_direction direction,dma_slave_config*config,
	dma_addr_t*peripheral,unsigned*memory_width,unsigned*peripheral_width,
	uint32_t*lli_cfg,unsigned*request
){
	sun6i_dma*d=state->controller;
	dma_slave_buswidth src_width,dst_width;
	unsigned src_burst,dst_burst,src_code,dst_code;
	uintn_t lock_flags=spinlock_lock_irqsave(&d->lock);
	*config=state->config;
	*request=state->chan->request!=UINT32_MAX?state->chan->request:state->config.slave_id;
	spinlock_unlock_irqrestore(&d->lock,lock_flags);
	if(
		*request>d->max_request||*request>d->cfg->max_drq||
		(config->direction!=DMA_TRANS_NONE&&config->direction!=direction)
	)return EINVAL;
	src_width=config->src_addr_width;
	dst_width=config->dst_addr_width;
	src_burst=config->src_maxburst;
	dst_burst=config->dst_maxburst;
	if(direction==DMA_MEM_TO_DEV){
		if(src_width==DMA_SLAVE_BUSWIDTH_UNDEFINED)
			src_width=DMA_SLAVE_BUSWIDTH_4_BYTES;
		if(dst_width==DMA_SLAVE_BUSWIDTH_UNDEFINED)return EINVAL;
		if(!src_burst)src_burst=8;
		*peripheral=config->dst_addr;
		*memory_width=(unsigned)src_width;
		*peripheral_width=(unsigned)dst_width;
	}else if(direction==DMA_DEV_TO_MEM){
		if(src_width==DMA_SLAVE_BUSWIDTH_UNDEFINED)return EINVAL;
		if(dst_width==DMA_SLAVE_BUSWIDTH_UNDEFINED)
			dst_width=DMA_SLAVE_BUSWIDTH_4_BYTES;
		if(!dst_burst)dst_burst=8;
		*peripheral=config->src_addr;
		*memory_width=(unsigned)dst_width;
		*peripheral_width=(unsigned)src_width;
	}else return EINVAL;
	if(
		!(d->cfg->src_widths&BIT(src_width))||
		!(d->cfg->dst_widths&BIT(dst_width))||
		(src_code=sun6i_width_code(src_width))==UINT_MAX||
		(dst_code=sun6i_width_code(dst_width))==UINT_MAX
	)return EINVAL;
	src_burst=sun6i_find_burst(d->cfg->src_bursts,src_burst);
	dst_burst=sun6i_find_burst(d->cfg->dst_bursts,dst_burst);
	if(!src_burst||!dst_burst)return EINVAL;
	src_burst=sun6i_burst_code(src_burst);
	dst_burst=sun6i_burst_code(dst_burst);
	*lli_cfg=SUN6I_CFG_SRC_WIDTH(src_code)|SUN6I_CFG_DST_WIDTH(dst_code);
	sun6i_cfg_burst(d->cfg,lli_cfg,src_burst,dst_burst);
	if(!sun6i_addr_valid(d,*peripheral,*peripheral_width)||(*peripheral&(*peripheral_width-1U)))return EINVAL;
	return 0;
}

int sun6i_alloc_chan(dma_chan*chan){
	sun6i_dma_chan*state=sun6i_channel(chan);
	sun6i_dma*d;
	uintn_t flags;
	bool available;
	if(!state||!(d=state->controller))return ENODEV;
	flags=spinlock_lock_irqsave(&d->lock);
	available=!d->removing;
	spinlock_unlock_irqrestore(&d->lock,flags);
	return available?0:ENODEV;
}

dma_async_tx_descriptor*sun6i_prep_memcpy(dma_chan*chan,dma_addr_t dst,dma_addr_t src,size_t length,unsigned flags){
	sun6i_dma_chan*state=sun6i_channel(chan);
	sun6i_dma*d;
	sun6i_dma_desc*desc;
	unsigned count,width,width_code,burst;
	size_t left;
	if(!state||!(d=state->controller)||!sun6i_addr_valid(d,src,length)||!sun6i_addr_valid(d,dst,length))return NULL;
	if((src|dst|length)&1U)width=1;
	else if((src|dst|length)&3U)width=2;
	else width=4;
	count=(unsigned)(length/SUN6I_LLI_MAX_BYTES+(length%SUN6I_LLI_MAX_BYTES!=0));
	if(!count||count>SUN6I_MAX_LLIS||(desc=sun6i_alloc_desc(chan,count))==NULL)return NULL;
	desc->total=length;
	desc->flags=flags;
	width_code=sun6i_width_code((dma_slave_buswidth)width);
	burst=sun6i_burst_code(sun6i_find_burst(d->cfg->src_bursts,8));
	left=length;
	for(unsigned i=0;i<count;i++){
		size_t amount=MIN(left,(size_t)SUN6I_LLI_MAX_BYTES);
		uint32_t cfg=SUN6I_CFG_SRC_WIDTH(width_code)|SUN6I_CFG_DST_WIDTH(width_code);
		sun6i_cfg_burst(d->cfg,&cfg,burst,burst);
		sun6i_cfg_drq(d->cfg,&cfg,SUN6I_DRQ_SDRAM,SUN6I_DRQ_SDRAM);
		sun6i_cfg_mode(d->cfg,&cfg,SUN6I_MODE_LINEAR,SUN6I_MODE_LINEAR);
		desc->lli[i].cfg=cfg;
		desc->lli[i].len=(uint32_t)amount;
		desc->lli[i].para=SUN6I_LLI_WAIT;
		sun6i_set_addresses(d,&desc->lli[i],src,dst);
		src+=amount,dst+=amount,left-=amount;
	}
	sun6i_link_desc(desc);
	return &desc->tx;
}

int sun6i_config(dma_chan*chan,const dma_slave_config*config){
	sun6i_dma_chan*state=sun6i_channel(chan);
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

dma_async_tx_descriptor*sun6i_prep_slave_sg(dma_chan*chan,const dma_sg*sg,unsigned sg_count,dma_transfer_direction direction,unsigned flags){
	sun6i_dma_chan*state=sun6i_channel(chan);
	sun6i_dma*d;
	dma_slave_config config;
	sun6i_dma_desc*desc;
	dma_addr_t peripheral;
	uint32_t lli_cfg;
	unsigned count=0,at=0,request,memory_width,peripheral_width;
	size_t total=0;
	if(
		!state||!(d=state->controller)||!sg_count||
		sun6i_slave_parameters(state,direction,&config,&peripheral,&memory_width,&peripheral_width,&lli_cfg,&request)!=0
	)return NULL;
	for(unsigned i=0;i<sg_count;i++){
		size_t pieces=sg[i].len/SUN6I_LLI_MAX_BYTES+
			(sg[i].len%SUN6I_LLI_MAX_BYTES!=0);
		if(
			!sun6i_addr_valid(d,sg[i].addr,sg[i].len)||
			(sg[i].addr&(memory_width-1U))||
			(sg[i].len&(MAX(memory_width,peripheral_width)-1U))||
			pieces>UINT_MAX-count||count+pieces>SUN6I_MAX_LLIS||sg[i].len>SIZE_MAX-total
		)return NULL;
		count+=(unsigned)pieces,total+=sg[i].len;
	}
	if(!count||(desc=sun6i_alloc_desc(chan,count))==NULL)return NULL;
	desc->total=total;
	desc->flags=flags;
	for(unsigned i=0;i<sg_count;i++){
		dma_addr_t address=sg[i].addr;
		size_t left=sg[i].len;
		while(left){
			size_t amount=MIN(left,(size_t)SUN6I_LLI_MAX_BYTES);
			uint32_t cfg=lli_cfg;
			sun6i_cfg_drq(d->cfg,&cfg,direction==DMA_MEM_TO_DEV?SUN6I_DRQ_SDRAM:request,direction==DMA_MEM_TO_DEV?request:SUN6I_DRQ_SDRAM);
			sun6i_cfg_mode(
				d->cfg,
				&cfg,
				direction==DMA_MEM_TO_DEV?SUN6I_MODE_LINEAR:SUN6I_MODE_IO,
				direction==DMA_MEM_TO_DEV?SUN6I_MODE_IO:SUN6I_MODE_LINEAR
			);
			desc->lli[at].cfg=cfg;
			desc->lli[at].len=(uint32_t)amount;
			desc->lli[at].para=SUN6I_LLI_WAIT;
			sun6i_set_addresses(d,&desc->lli[at],direction==DMA_MEM_TO_DEV?address:peripheral,direction==DMA_MEM_TO_DEV?peripheral:address);
			address+=amount,left-=amount,at++;
		}
	}
	sun6i_link_desc(desc);
	return &desc->tx;
}

dma_async_tx_descriptor*sun6i_prep_cyclic(
	dma_chan*chan,dma_addr_t buffer,size_t length,size_t period,
	dma_transfer_direction direction,unsigned flags
){
	sun6i_dma_chan*state=sun6i_channel(chan);
	sun6i_dma*d;
	dma_slave_config config;
	sun6i_dma_desc*desc;
	dma_addr_t peripheral;
	uint32_t lli_cfg;
	unsigned count,request,memory_width,peripheral_width;
	if(
		!state||!(d=state->controller)||!period||period>SUN6I_LLI_MAX_BYTES||
		length%period||!sun6i_addr_valid(d,buffer,length)||
		sun6i_slave_parameters(state,direction,&config,&peripheral,&memory_width,&peripheral_width,&lli_cfg,&request)!=0||
		(buffer&(memory_width-1U))||(period&(MAX(memory_width,peripheral_width)-1U))
	)return NULL;
	if(length/period>UINT_MAX||length/period>SUN6I_MAX_LLIS)return NULL;
	count=(unsigned)(length/period);
	if(!count||(desc=sun6i_alloc_desc(chan,count))==NULL)return NULL;
	desc->total=length;
	desc->period=period;
	desc->flags=flags;
	desc->cyclic=true;
	for(unsigned i=0;i<count;i++){
		uint32_t cfg=lli_cfg;
		dma_addr_t address=buffer+(dma_addr_t)i*period;
		sun6i_cfg_drq(d->cfg,&cfg,direction==DMA_MEM_TO_DEV?SUN6I_DRQ_SDRAM:request,direction==DMA_MEM_TO_DEV?request:SUN6I_DRQ_SDRAM);
		sun6i_cfg_mode(d->cfg,&cfg,direction==DMA_MEM_TO_DEV?SUN6I_MODE_LINEAR:SUN6I_MODE_IO,direction==DMA_MEM_TO_DEV?SUN6I_MODE_IO:SUN6I_MODE_LINEAR);
		desc->lli[i].cfg=cfg;
		desc->lli[i].len=(uint32_t)period;
		desc->lli[i].para=SUN6I_LLI_WAIT;
		sun6i_set_addresses(d,&desc->lli[i],direction==DMA_MEM_TO_DEV?address:peripheral,direction==DMA_MEM_TO_DEV?peripheral:address);
	}
	sun6i_link_desc(desc);
	return &desc->tx;
}

int sun6i_free_descriptor(dma_async_tx_descriptor*tx){
	if(!tx||!tx->chan)return EINVAL;
	if(tx->cookie)return EBUSY;
	sun6i_free_desc((sun6i_dma_desc*)tx);
	return 0;
}
