// SPDX-License-Identifier: GPL-2.0
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<platform.h>
#include"cqhci.h"
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/storage/mmc.h>
#include<kernel/soc/cpu.h>
#include<kernel/time/timer.h>

static uint32_t cqhci_le32(uint32_t value){
#if __BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
#else
	return value;
#endif
}

static uint64_t cqhci_le64(uint64_t value){
#if __BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap64(value);
#else
	return value;
#endif
}

static int cqhci_alloc(cqhci_host*h,size_t size,dma_addr_t*dma,void**out){
	if(h->ops->alloc){
		*out=h->ops->alloc(h,size,dma);
		return *out?0:ENOMEM;
	}
	*out=dma_alloc_coherent(h->dev,size,dma);
	return *out?0:ENOMEM;
}

static void cqhci_free(cqhci_host*h,size_t size,void*ptr,dma_addr_t dma){
	if(!ptr)return;
	if(h->ops->free)h->ops->free(h,size,ptr,dma);
	else dma_free_coherent(h->dev,size,ptr,dma);
}

static bool cqhci_reg_valid(cqhci_host*h,unsigned offset){
	return h->base&&offset<=h->length&&h->length-offset>=sizeof(uint32_t);
}

uint32_t cqhci_readl(cqhci_host*h,unsigned offset){
	if(h->ops->read)return h->ops->read(h,offset);
	if(!cqhci_reg_valid(h,offset)){
		dev_error(h->dev,"CQHCI read outside %#zx bytes: %#x",h->length,offset);
		return 0;
	}
	return mmio_read32(h->base+offset);
}

void cqhci_writel(cqhci_host*h,uint32_t value,unsigned offset){
	if(h->ops->write)return h->ops->write(h,offset,value);
	if(!cqhci_reg_valid(h,offset)){
		dev_error(h->dev,"CQHCI write outside %#zx bytes: %#x",h->length,offset);
		return;
	}
	mmio_write32(h->base+offset,value);
}

static size_t cqhci_trans_offset(cqhci_host*h,unsigned tag){
	return (size_t)h->trans_desc_len*h->max_segs*tag;
}

uint8_t*cqhci_task_desc(cqhci_host*h,unsigned tag){
	if(!h||!h->desc||tag>=h->num_slots)return NULL;
	return h->desc+(size_t)tag*h->slot_sz;
}

uint8_t*cqhci_trans_desc(cqhci_host*h,unsigned tag){
	if(!h||!h->trans||tag>=h->num_slots)return NULL;
	return h->trans+cqhci_trans_offset(h,tag);
}

dma_addr_t cqhci_trans_dma(cqhci_host*h,unsigned tag){
	return h?h->trans_dma+cqhci_trans_offset(h,tag):0;
}

static void cqhci_set_trans_desc(uint8_t*desc,dma_addr_t addr,size_t length,
				 bool end,bool dma64){
	uint32_t attr=CQHCI_VALID(1)|CQHCI_END(end)|CQHCI_INT(0)|CQHCI_ACT(4)|
		CQHCI_DAT_LENGTH(length);
	uint64_t *wide;
	uint32_t *narrow;
	memcpy(desc,&(uint32_t){cqhci_le32(attr)},sizeof(uint32_t));
	if(dma64){
		wide=(uint64_t*)(void*)(desc+4);
		wide[0]=cqhci_le64(addr);
	}else{
		narrow=(uint32_t*)(void*)(desc+4);
		narrow[0]=cqhci_le32((uint32_t)addr);
	}
}

static void cqhci_setup_link(cqhci_host*h,unsigned tag){
	uint8_t*link=cqhci_task_desc(h,tag)+h->task_desc_len;
	dma_addr_t dma=cqhci_trans_dma(h,tag);
	memzero(link,h->link_desc_len);
	if(h->link_desc_len>8)link[8]=0;
	link[0]=CQHCI_VALID(1)|CQHCI_ACT(6)|CQHCI_END(0);
	if(h->dma64){
		uint64_t *addr=(uint64_t*)(void*)(link+4);
		addr[0]=cqhci_le64(dma);
	}else{
		uint32_t *addr=(uint32_t*)(void*)(link+4);
		addr[0]=cqhci_le32((uint32_t)dma);
	}
}

static const cqhci_ops cqhci_default_ops={0};

int cqhci_init(cqhci_host*h,device*dev,uint8_t*base,size_t length,
	       const cqhci_config*cfg,const cqhci_ops*ops){
	cqhci_config config;
	unsigned slots,max_segs;
	size_t bytes;
	int r;
	if(unlikely(!h||!dev||!base||!cfg))return EINVAL;
	memzero(h,sizeof(*h));
	config=*cfg;
	slots=config.slots?:CQHCI_MAX_SLOTS;
	max_segs=config.max_segs?:1U;
	if(slots>CQHCI_MAX_SLOTS||!config.depth||config.depth>31U||!max_segs)
		return EINVAL;
	h->dev=dev,h->base=base,h->length=length;
	h->num_slots=slots,h->qdepth=config.depth,h->max_segs=max_segs;
	h->dma64=config.dma64,h->short_trans_desc=config.short_trans_desc;
	h->ops=ops?:&cqhci_default_ops;
	h->caps=cqhci_readl(h,CQHCI_CAP);
	h->task_desc_len=h->caps&CQHCI_CAP_TASK_DESC_SZ_128?16U:8U;
	h->trans_desc_len=h->dma64?(h->short_trans_desc?12U:16U):8U;
	h->link_desc_len=h->dma64?16U:8U;
	h->slot_sz=h->task_desc_len+h->link_desc_len;
	bytes=(size_t)h->slot_sz*slots;
	r=cqhci_alloc(h,bytes,&h->desc_dma,(void**)&h->desc);
	if(r)return r;
	h->desc_size=bytes;
	h->trans_size=(size_t)h->trans_desc_len*max_segs*config.depth;
	r=cqhci_alloc(h,h->trans_size,&h->trans_dma,(void**)&h->trans);
	if(r){
		cqhci_free(h,h->desc_size,h->desc,h->desc_dma);
		memzero(h,sizeof(*h));
		return r;
	}
	memzero(h->desc,h->desc_size);
	memzero(h->trans,h->trans_size);
	cqhci_writel(h,(uint32_t)h->desc_dma,CQHCI_TDLBA);
	cqhci_writel(h,(uint32_t)(h->desc_dma>>32),CQHCI_TDLBAU);
	for(unsigned tag=0;tag<slots;tag++)cqhci_setup_link(h,tag);
	return 0;
}

void cqhci_release(cqhci_host*h){
	if(!h)return;
	if(h->enabled)cqhci_disable(h);
	cqhci_free(h,h->trans_size,h->trans,h->trans_dma);
	h->trans=NULL;
	cqhci_free(h,h->desc_size,h->desc,h->desc_dma);
	h->desc=NULL;
	h->trans_size=h->desc_size=0;
}

int cqhci_enable(cqhci_host*h,bool dcmd){
	uint32_t cfg;
	int r;
	if(unlikely(!h||!h->desc))return EINVAL;
	if(h->enabled)return 0;
	cfg=cqhci_readl(h,CQHCI_CFG)&~(CQHCI_CFG_ENABLE|CQHCI_CFG_TASK_DESC_SZ|CQHCI_CFG_DCMD);
	if(h->task_desc_len==16)cfg|=CQHCI_CFG_TASK_DESC_SZ;
	if(dcmd)cfg|=CQHCI_CFG_DCMD;
	cqhci_writel(h,cfg,CQHCI_CFG);
	cqhci_writel(h,(uint32_t)h->desc_dma,CQHCI_TDLBA);
	cqhci_writel(h,(uint32_t)(h->desc_dma>>32),CQHCI_TDLBAU);
	cqhci_writel(h,CQHCI_IS_MASK,CQHCI_ISTE);
	cqhci_writel(h,CQHCI_IS_MASK,CQHCI_ISGE);
	cqhci_writel(h,cfg|CQHCI_CFG_ENABLE,CQHCI_CFG);
	mem_barrier();
	h->halted=!!(cqhci_readl(h,CQHCI_CTL)&CQHCI_CTL_HALT);
	h->enabled=true;
	h->recovery_halt=false;
	if(h->ops->host_enable&&(r=h->ops->host_enable(h))){
		cqhci_writel(h,cfg&~CQHCI_CFG_ENABLE,CQHCI_CFG);
		h->enabled=false;
		return r;
	}
	return 0;
}

void cqhci_disable(cqhci_host*h){
	uint32_t cfg;
	if(!h||!h->enabled)return;
	if(h->ops->host_disable)h->ops->host_disable(h,false);
	cqhci_writel(h,0,CQHCI_ISTE);
	cqhci_writel(h,0,CQHCI_ISGE);
	cfg=cqhci_readl(h,CQHCI_CFG);
	cqhci_writel(h,cfg&~CQHCI_CFG_ENABLE,CQHCI_CFG);
	mem_barrier();
	h->enabled=false;
	h->qcnt=0;
}

int cqhci_tag_alloc(cqhci_host*h,void*cookie,unsigned*tag){
	if(unlikely(!h||!tag))return EINVAL;
	for(unsigned index=0;index<h->num_slots;index++){
		if(index==CQHCI_DCMD_SLOT)continue;
		if(h->slot[index].flags&CQHCI_SLOT_ALLOCATED)continue;
		h->slot[index].flags=CQHCI_SLOT_ALLOCATED;
		h->slot[index].cookie=cookie;
		*tag=index;
		return 0;
	}
	return EBUSY;
}

void cqhci_tag_free(cqhci_host*h,unsigned tag){
	if(!h||tag>=h->num_slots)return;
	h->slot[tag].flags=0;
	h->slot[tag].cookie=NULL;
}

static bool cqhci_range_ok(cqhci_host*h,dma_addr_t addr,size_t length){
	uint64_t end;
	if(!length||length>0x10000U)return false;
	if(addr>UINT64_MAX-(length-1U))return false;
	end=addr+length-1U;
	if(!h->dma64&&end>UINT32_MAX)return false;
	return true;
}

int cqhci_prepare_transfer(cqhci_host*h,unsigned tag,
			   const cqhci_segment*segs,unsigned count,
			   uint32_t blocks,uint32_t block_addr,
			   bool write,bool interrupt){
	uint8_t*task;
	uint64_t desc0;
	if(unlikely(!h||!h->desc||!segs))return EINVAL;
	if(tag>=h->num_slots||tag==CQHCI_DCMD_SLOT)return EINVAL;
	if(!(h->slot[tag].flags&CQHCI_SLOT_ALLOCATED))return EINVAL;
	if(!count||count>h->max_segs||!blocks)return EINVAL;
	for(unsigned i=0;i<count;i++)
		if(!cqhci_range_ok(h,segs[i].addr,segs[i].length))return EOVERFLOW;
	task=cqhci_task_desc(h,tag);
	memzero(task,h->task_desc_len);
	desc0=CQHCI_VALID(1)|CQHCI_END(1)|CQHCI_INT(interrupt)|CQHCI_ACT(5)|
		CQHCI_DATA_DIR(write)|CQHCI_BLK_COUNT(blocks)|
		CQHCI_BLK_ADDR(block_addr);
	memcpy(task,&(uint64_t){cqhci_le64(desc0)},sizeof(uint64_t));
	if(h->task_desc_len==16)memzero(task+8,8);
	for(unsigned i=0;i<count;i++){
		uint8_t*desc=cqhci_trans_desc(h,tag)+(size_t)i*h->trans_desc_len;
		cqhci_set_trans_desc(desc,segs[i].addr,segs[i].length,i+1U==count,h->dma64);
	}
	mem_barrier();
	return 0;
}

/*
 * The crypto fields live in bits 64-127, so the task descriptor must be the
 * 128-bit form. SDHCI only carries a 32-bit DUN; a wider one must not be
 * silently truncated.
 */
int cqhci_set_crypto_desc(cqhci_host*h,unsigned tag,
			  const mmc_crypto_ctx*ctx){
	uint8_t*task;
	uint64_t upper;
	uint64_t dun;
	if(unlikely(!h||tag>=h->num_slots||!ctx))return EINVAL;
	if(!ctx->valid)return 0;
	if(h->task_desc_len!=16U)return ENOTSUP;
	if(ctx->dun_bytes>sizeof(uint32_t))return EOVERFLOW;
	dun=ctx->dun[0];
	if(dun>UINT32_MAX)return EOVERFLOW;
	task=cqhci_task_desc(h,tag);
	upper=cqhci_le64(CQHCI_CRYPTO_ENABLE|
			 CQHCI_CRYPTO_KEYSLOT(ctx->slot_index)|
			 CQHCI_CRYPTO_DUN(dun));
	memcpy(task+8,&upper,sizeof(upper));
	mem_barrier();
	return 0;
}

void cqhci_set_busy(cqhci_host*h,bool busy){
	if(h)h->busy=busy;
}

int cqhci_submit(cqhci_host*h,unsigned tag){
	if(unlikely(!h||!h->enabled))return EINVAL;
	if(tag>=h->num_slots)return EINVAL;
	if(!(h->slot[tag].flags&CQHCI_SLOT_ALLOCATED))return EINVAL;
	if(h->busy||h->halted||h->recovery_halt)return EBUSY;
	h->qcnt++;
	mem_barrier();
	cqhci_writel(h,BIT(tag),CQHCI_TDBR);
	return 0;
}

int cqhci_complete(cqhci_host*h,unsigned tag){
	if(unlikely(!h||tag>=h->num_slots))return EINVAL;
	if(!(h->slot[tag].flags&CQHCI_SLOT_ALLOCATED))return EINVAL;
	if(h->slot[tag].flags&CQHCI_SLOT_COMPLETED)return EALREADY;
	h->slot[tag].flags|=CQHCI_SLOT_COMPLETED;
	if(h->qcnt)h->qcnt--;
	return 0;
}

bool cqhci_halted(cqhci_host*h){
	if(unlikely(!h))return false;
	return (cqhci_readl(h,CQHCI_CTL)&CQHCI_CTL_HALT)&&
		(cqhci_readl(h,CQHCI_IS)&CQHCI_IS_HAC);
}

int cqhci_halt(cqhci_host*h,unsigned timeout_ms){
	uint64_t deadline;
	uint32_t ctl;
	if(unlikely(!h))return EINVAL;
	if(cqhci_halted(h)){
		h->halted=true;
		return 0;
	}
	ctl=cqhci_readl(h,CQHCI_CTL);
	cqhci_writel(h,ctl|CQHCI_CTL_HALT,CQHCI_CTL);
	deadline=timer_read_milliseconds()+(timeout_ms?:1U);
	while(!cqhci_halted(h)){
		if(timer_read_milliseconds()>=deadline){
			h->halted=false;
			h->recovery_halt=true;
			return ETIMEDOUT;
		}
		cpu_relax();
	}
	h->halted=true;
	return 0;
}

int cqhci_unhalt(cqhci_host*h){
	uint64_t deadline;
	uint32_t ctl;
	if(unlikely(!h))return EINVAL;
	ctl=cqhci_readl(h,CQHCI_CTL)&~CQHCI_CTL_HALT;
	cqhci_writel(h,ctl,CQHCI_CTL);
	deadline=timer_read_milliseconds()+100U;
	while(cqhci_readl(h,CQHCI_CTL)&CQHCI_CTL_HALT){
		if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		cpu_relax();
	}
	h->halted=false;
	h->recovery_halt=false;
	return 0;
}

static bool cqhci_tasks_cleared(cqhci_host*h){
	return !(cqhci_readl(h,CQHCI_CTL)&CQHCI_CTL_CLEAR_ALL_TASKS);
}

int cqhci_clear_tasks(cqhci_host*h,unsigned timeout_ms){
	uint64_t deadline;
	uint32_t ctl;
	if(unlikely(!h))return EINVAL;
	ctl=cqhci_readl(h,CQHCI_CTL)|CQHCI_CTL_CLEAR_ALL_TASKS;
	cqhci_writel(h,ctl,CQHCI_CTL);
	deadline=timer_read_milliseconds()+(timeout_ms?:1U);
	while(!cqhci_tasks_cleared(h)){
		if(timer_read_milliseconds()>=deadline)return ETIMEDOUT;
		cpu_relax();
	}
	return 0;
}

int cqhci_irq(cqhci_host*h,bool cmd_error,bool data_error){
	uint32_t status,tcn;
	unsigned completed=0;
	if(unlikely(!h||!h->enabled))return EINVAL;
	status=cqhci_readl(h,CQHCI_IS);
	cqhci_writel(h,status,CQHCI_IS);
	if((status&(CQHCI_IS_RED|CQHCI_IS_GCE|CQHCI_IS_ICCE))||
	   cmd_error||data_error){
		h->recovery_halt=true;
		return -EIO;
	}
	if(!(status&CQHCI_IS_TCC))return 0;
	tcn=cqhci_readl(h,CQHCI_TCN);
	cqhci_writel(h,tcn,CQHCI_TCN);
	for(unsigned tag=0;tag<h->num_slots;tag++){
		if(!(tcn&BIT(tag)))continue;
		if(!(h->slot[tag].flags&CQHCI_SLOT_ALLOCATED))continue;
		if(cqhci_complete(h,tag))continue;
		completed++;
	}
	return (int)completed;
}

/*
 * Stop DMA, drop every queued task and leave the controller halted. Slot
 * ownership is retained so the caller can fail and release each request;
 * a halt timeout returns without touching them.
 */
int cqhci_recover(cqhci_host*h,unsigned halt_timeout_ms,
		  unsigned clear_timeout_ms){
	uint32_t cfg;
	int r;
	if(unlikely(!h||!h->enabled))return EINVAL;
	h->recovery_halt=true;
	if((r=cqhci_halt(h,halt_timeout_ms)))return r;
	if(h->ops->host_disable)h->ops->host_disable(h,true);
	if((r=cqhci_clear_tasks(h,clear_timeout_ms)))return r;
	cfg=cqhci_readl(h,CQHCI_CFG)&~CQHCI_CFG_ENABLE;
	cqhci_writel(h,cfg,CQHCI_CFG);
	cqhci_writel(h,cfg|CQHCI_CFG_ENABLE,CQHCI_CFG);
	if((r=cqhci_halt(h,halt_timeout_ms)))return r;
	for(unsigned tag=0;tag<h->num_slots;tag++)
		if(h->slot[tag].flags&CQHCI_SLOT_ALLOCATED)
			h->slot[tag].flags|=CQHCI_SLOT_COMPLETED;
	h->qcnt=0;
	h->recovery_halt=false;
	cqhci_writel(h,CQHCI_IS_HAC|CQHCI_IS_TCL,CQHCI_IS);
	return 0;
}

unsigned cqhci_legacy_desc_len(const cqhci_host*h){
	if(!h)return 0;
	return h->dma64?16U:8U;
}
