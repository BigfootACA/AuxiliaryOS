// SPDX-License-Identifier: GPL-2.0-only
#define TAG "qcom-iommu-domain"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include"qcom-iommu.h"
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/soc/qcom/scm.h>
#include<platform.h>

#define QCOM_IOMMU_TCR_T0SZ_32 32U
#define QCOM_IOMMU_TTBR_ASID_SHIFT 48U

static int qcom_iommu_lock(qcom_iommu_hw*hw){
	int r;
	do r=mutex_lock(&hw->lock);while(r==EINTR);
	return r;
}

int qcom_iommu_context_registers(
	const arm_lpae_pgtable*table,unsigned asid,qcom_iommu_s1_regs*regs
){
	if(!table||!table->root||!regs||asid>=QCOM_IOMMU_MAX_ASID||
		table->format!=ARM_LPAE_FORMAT_ARM_32_LPAE_S1||
		table->iova_bits!=32U||table->pa_mask>UINT64_C(0xffffffffff))return EINVAL;
	*regs=(qcom_iommu_s1_regs){
		.ttbr0=(table->root->dma&ARM_LPAE_ADDR_MASK)|
			((uint64_t)asid<<QCOM_IOMMU_TTBR_ASID_SHIFT),
		.mair=ARM_LPAE_MAIR_ARM32,
		.tcr=QCOM_IOMMU_TCR_T0SZ_32|QCOM_IOMMU_TCR_EPD1|
			QCOM_IOMMU_TCR_SH_OUTER|QCOM_IOMMU_TCR_EAE,
		.tcr2=QCOM_IOMMU_TCR2_SEP_UPSTREAM|QCOM_IOMMU_TCR2_PASIZE_40,
		.sctlr=QCOM_IOMMU_SCTLR_S1_ASIDPNE|QCOM_IOMMU_SCTLR_CFCFG|
			QCOM_IOMMU_SCTLR_CFIE|QCOM_IOMMU_SCTLR_CFRE|
			QCOM_IOMMU_SCTLR_AFE|QCOM_IOMMU_SCTLR_TRE|
			QCOM_IOMMU_SCTLR_M,
	};
	return 0;
}

int qcom_iommu_tlb_sync_context(qcom_iommu_ctx*ctx){
	if(!ctx||!ctx->base||ctx->size<QCOM_IOMMU_CTX_TLBSTATUS+sizeof(uint32_t))
		return EINVAL;
	mmio_write32(ctx->base+QCOM_IOMMU_CTX_TLBSYNC,0);
	for(unsigned i=0;i<QCOM_IOMMU_TLB_SYNC_POLLS;i++){
		if(!(mmio_read32(ctx->base+QCOM_IOMMU_CTX_TLBSTATUS)&
			QCOM_IOMMU_TLB_ACTIVE))return 0;
		cpu_relax();
	}
	return ETIMEDOUT;
}

static int qcom_iommu_invalidate_context(qcom_iommu_ctx*ctx){
	mmio_write32(ctx->base+QCOM_IOMMU_CTX_TLBIASID,ctx->asid);
	mem_barrier();
	return qcom_iommu_tlb_sync_context(ctx);
}

int qcom_iommu_context_program(qcom_iommu_ctx*ctx,const arm_lpae_pgtable*table){
	qcom_iommu_s1_regs regs;
	int r;
	if(!ctx||!ctx->base||ctx->size<QCOM_IOMMU_CTX_TLBSTATUS+sizeof(uint32_t))
		return EINVAL;
	if((r=qcom_iommu_context_registers(table,ctx->asid,&regs))!=0)return r;
	mmio_write32(ctx->base+QCOM_IOMMU_CTX_SCTLR,0);
	mmio_write32(ctx->base+QCOM_IOMMU_CTX_FAR,0);
	mmio_write32(ctx->base+QCOM_IOMMU_CTX_FSR,QCOM_IOMMU_FSR_FAULT);
	mmio_write64(ctx->base+QCOM_IOMMU_CTX_TTBR0,regs.ttbr0);
	mmio_write64(ctx->base+QCOM_IOMMU_CTX_TTBR1,0);
	mmio_write32(ctx->base+QCOM_IOMMU_CTX_TCR2,regs.tcr2);
	mmio_write32(ctx->base+QCOM_IOMMU_CTX_TCR,regs.tcr);
	mmio_write32(ctx->base+QCOM_IOMMU_CTX_MAIR0,(uint32_t)regs.mair);
	mmio_write32(ctx->base+QCOM_IOMMU_CTX_MAIR1,(uint32_t)(regs.mair>>32));
	if((r=qcom_iommu_invalidate_context(ctx))!=0)return r;
	mmio_write32(ctx->base+QCOM_IOMMU_CTX_SCTLR,regs.sctlr);
	mem_barrier();
	return 0;
}

static int qcom_iommu_restore_context(qcom_iommu_ctx*ctx){
	qcom_iommu_hw*hw=ctx->hw;
	int r;
	if(!ctx->needs_secure_setup)return 0;
	if(ctx->secure_init)return 0;
	if(hw->restore_sec_cfg)
		r=hw->restore_sec_cfg(hw->restore_sec_cfg_arg,hw->secure_id,ctx->asid);
	else r=qcom_scm_restore_sec_cfg(hw->secure_id,ctx->asid);
	if(!r)ctx->secure_init=true;
	return r;
}

static qcom_iommu_attachment*qcom_iommu_find_attachment(
	qcom_iommu_domain*domain,device*consumer,qcom_iommu_attachment***link
){
	qcom_iommu_attachment**at;
	for(at=&domain->attachments;*at;at=&(*at)->next)
		if((*at)->consumer==consumer){
			if(link)*link=at;
			return *at;
		}
	return NULL;
}

static int qcom_iommu_domain_sync_locked(qcom_iommu_domain*domain){
	qcom_iommu_hw*hw=domain->hw;
	int r;
	for(unsigned i=0;i<QCOM_IOMMU_MAX_ASID;i++){
		qcom_iommu_ctx*ctx=hw->contexts[i];
		if(!ctx||ctx->domain!=&domain->core||!ctx->references||ctx->secured_context)
			continue;
		if((r=qcom_iommu_invalidate_context(ctx))!=0)return r;
	}
	return 0;
}

static iommu_domain*qcom_iommu_domain_alloc(
	iommu_provider*provider,device*consumer,const iommu_fwspec*specs,unsigned int count
){
	qcom_iommu_hw*hw=provider?provider->private:NULL;
	qcom_iommu_domain*domain;
	int r;
	(void)specs;(void)count;
	if(!hw||!hw->dev||!consumer||!hw->contexts_ready){errno=EPROBE_DEFER;return NULL;}
	if(!(domain=zalloc(sizeof(*domain)))){errno=ENOMEM;return NULL;}
	domain->hw=hw;
	domain->core.private=domain;
	domain->core.aperture_start=0;
	domain->core.aperture_end=UINT32_MAX;
	if((r=arm_lpae_pgtable_init_format(
		&domain->table,hw->dev,32U,UINT64_C(0xffffffffff),
		ARM_LPAE_FORMAT_ARM_32_LPAE_S1
	))!=0){
		free(domain);
		errno=r;
		return NULL;
	}
	domain->table_ready=true;
	return &domain->core;
}

static void qcom_iommu_domain_free(iommu_domain*core){
	qcom_iommu_domain*domain=core?core->private:NULL;
	qcom_iommu_hw*hw;
	if(!domain||!(hw=domain->hw)||qcom_iommu_lock(hw))return;
	if(domain->attachments||domain->unmap_done){
		mutex_unlock(&hw->lock);
		return;
	}
	for(unsigned i=0;i<QCOM_IOMMU_MAX_ASID;i++)
		if(hw->contexts[i]&&hw->contexts[i]->domain==core&&
			hw->contexts[i]->references){
			mutex_unlock(&hw->lock);
			return;
		}
	domain->table_ready=false;
	mutex_unlock(&hw->lock);
	arm_lpae_pgtable_destroy(&domain->table);
	free(domain);
}

static int qcom_iommu_attach(
	iommu_domain*core,device*consumer,const iommu_fwspec*specs,unsigned count
){
	qcom_iommu_domain*domain=core?core->private:NULL;
	qcom_iommu_attachment*attachment;
	qcom_iommu_hw*hw;
	bool linked=false;
	int r;
	if(!domain||!(hw=domain->hw)||!consumer||!specs||!count)return EINVAL;
	if((size_t)count>SIZE_MAX/sizeof(*attachment->contexts))return EOVERFLOW;
	if(!(attachment=zalloc(sizeof(*attachment))))return ENOMEM;
	if(!(attachment->contexts=zalloc((size_t)count*sizeof(*attachment->contexts)))){
		free(attachment);
		return ENOMEM;
	}
	attachment->consumer=consumer;
	attachment->count=count;
	if((r=qcom_iommu_lock(hw))!=0)goto fail;
	if(core->provider&&core->provider!=&hw->provider){r=EINVAL;goto out;}
	if(qcom_iommu_find_attachment(domain,consumer,NULL)){r=EEXIST;goto out;}
	for(unsigned i=0;i<count;i++){
		qcom_iommu_ctx*ctx;
		uint32_t asid;
		if(specs[i].args_count!=1U){r=EINVAL;goto out;}
		asid=specs[i].args[0];
		if(asid>=QCOM_IOMMU_MAX_ASID){r=ERANGE;goto out;}
		if(!(ctx=hw->contexts[asid])){r=ENOENT;goto out;}
		for(unsigned j=0;j<i;j++)if(specs[j].args[0]==asid){r=EEXIST;goto out;}
		if(ctx->domain&&ctx->domain!=core){r=EBUSY;goto out;}
		if(ctx->references==UINT_MAX){r=EOVERFLOW;goto out;}
	}
	attachment->next=domain->attachments;
	domain->attachments=attachment;
	linked=true;
	r=0;
	for(unsigned i=0;i<count;i++){
		qcom_iommu_ctx*ctx=hw->contexts[specs[i].args[0]];
		if(ctx->domain==core){
			ctx->references++;
			attachment->contexts[i]=ctx;
			continue;
		}
		if((r=qcom_iommu_restore_context(ctx))!=0)goto out;
		ctx->domain=core;
		ctx->references=1;
		attachment->contexts[i]=ctx;
		if(!ctx->secured_context&&
			(r=qcom_iommu_context_program(ctx,&domain->table))!=0)goto out;
	}
	out:
	mutex_unlock(&hw->lock);
	if(!r)return 0;
	if(!linked){
		free(attachment->contexts);
		free(attachment);
	}
	/* The IOMMU core calls detach after a failed attach to retire touched banks. */
	return r;
	fail:
	free(attachment->contexts);
	free(attachment);
	return r;
}

static int qcom_iommu_detach(iommu_domain*core,device*consumer){
	qcom_iommu_domain*domain=core?core->private:NULL;
	qcom_iommu_attachment**link,*attachment;
	qcom_iommu_hw*hw;
	int r;
	if(!domain||!(hw=domain->hw)||!consumer)return EINVAL;
	if((r=qcom_iommu_lock(hw))!=0)return r;
	if(domain->unmap_done){r=EBUSY;goto out;}
	if(!(attachment=qcom_iommu_find_attachment(domain,consumer,&link))){r=ENOENT;goto out;}
	for(unsigned i=0;i<attachment->count;i++){
		qcom_iommu_ctx*ctx=attachment->contexts[i];
		if(!ctx)continue;
		if(ctx->domain!=core||!ctx->references){r=EUCLEAN;goto out;}
		if(ctx->references==1U&&!ctx->secured_context){
			mmio_write32(ctx->base+QCOM_IOMMU_CTX_SCTLR,0);
			if((r=qcom_iommu_invalidate_context(ctx))!=0)goto out;
		}
		ctx->references--;
		if(!ctx->references)ctx->domain=NULL;
		attachment->contexts[i]=NULL;
	}
	*link=attachment->next;
	free(attachment->contexts);
	free(attachment);
	r=0;
	out:
	mutex_unlock(&hw->lock);
	return r;
}

static int qcom_iommu_map(
	iommu_domain*core,uint64_t iova,uint64_t physical,size_t size,unsigned prot
){
	qcom_iommu_domain*domain=core?core->private:NULL;
	qcom_iommu_hw*hw;
	int r;
	if(!domain||!(hw=domain->hw)||!domain->table_ready)return EINVAL;
	if((r=qcom_iommu_lock(hw))!=0)return r;
	if(domain->unmap_done)r=EBUSY;
	else r=arm_lpae_map(&domain->table,iova,physical,size,prot|IOMMU_PAGE_ONLY);
	mutex_unlock(&hw->lock);
	return r;
}

static size_t qcom_iommu_unmap(iommu_domain*core,uint64_t iova,size_t size){
	qcom_iommu_domain*domain=core?core->private:NULL;
	qcom_iommu_hw*hw;
	uint64_t start=iova;
	size_t done=0,retained=0,requested=size;
	bool original_retry=false;
	int r;
	if(!domain||!(hw=domain->hw)||!domain->table_ready)return 0;
	if(qcom_iommu_lock(hw))return 0;
	if(domain->unmap_done){
		start=domain->unmap_iova;
		requested=domain->unmap_size;
		retained=domain->unmap_done;
		original_retry=iova==start&&size==requested;
		if(!original_retry&&(iova<start||iova-start!=retained||
			requested<retained||size!=requested-retained))
			goto out;
	}
	if(retained){
		/* Retired ranges must reach the TLB before further progress. */
		if((r=qcom_iommu_domain_sync_locked(domain))!=0){
			dev_err(hw->dev,"context TLB sync failed: %s",strerror(r));
			goto out;
		}
		domain->unmap_iova=0;
		domain->unmap_size=0;
		domain->unmap_done=0;
		if(original_retry){
			done=retained;
			if(done==requested)goto complete;
			iova=start+done;
			size=requested-done;
		}
	}
	{
		size_t progress=arm_lpae_unmap(&domain->table,iova,size);
		if(!progress)goto complete;
		done+=progress;
		domain->unmap_iova=original_retry?start:iova;
		domain->unmap_size=original_retry?requested:size;
		domain->unmap_done=done;
	}
	if((r=qcom_iommu_domain_sync_locked(domain))!=0){
		dev_err(hw->dev,"context TLB sync failed: %s",strerror(r));
		done=0;
		goto out;
	}
	done=domain->unmap_done;
	domain->unmap_iova=0;
	domain->unmap_size=0;
	domain->unmap_done=0;
complete:
	mutex_unlock(&hw->lock);
	return done;
	out:
	mutex_unlock(&hw->lock);
	return 0;
}

static uint64_t qcom_iommu_iova_to_phys(iommu_domain*core,uint64_t iova){
	qcom_iommu_domain*domain=core?core->private:NULL;
	uint64_t physical=UINT64_MAX;
	if(!domain||!domain->hw||!domain->table_ready||qcom_iommu_lock(domain->hw))
		return physical;
	physical=arm_lpae_iova_to_phys(&domain->table,iova);
	mutex_unlock(&domain->hw->lock);
	return physical;
}

static int qcom_iommu_mapping_matches(iommu_domain*core,uint64_t iova,uint64_t paddr,size_t size,unsigned prot){
	qcom_iommu_domain*domain=core?core->private:NULL;
	int r;
	if(!domain||!domain->hw||!domain->table_ready)return ENOENT;
	if((r=qcom_iommu_lock(domain->hw)))return r;
	r=arm_lpae_mapping_matches(&domain->table,iova,paddr,size,prot);
	mutex_unlock(&domain->hw->lock);
	return r;
}

static size_t qcom_iommu_unmapped_span(iommu_domain*core,uint64_t iova,size_t max_size){
	qcom_iommu_domain*domain=core?core->private:NULL;
	size_t span=0;
	if(!domain||!domain->hw||!domain->table_ready||qcom_iommu_lock(domain->hw))
		return 0;
	span=arm_lpae_unmapped_span(&domain->table,iova,max_size);
	mutex_unlock(&domain->hw->lock);
	return span;
}

static void qcom_iommu_flush_all(iommu_domain*core){
	qcom_iommu_domain*domain=core?core->private:NULL;
	int r;
	if(!domain||!domain->hw||qcom_iommu_lock(domain->hw))return;
	r=qcom_iommu_domain_sync_locked(domain);
	if(r)dev_err(domain->hw->dev,"context TLB sync failed: %s",strerror(r));
	mutex_unlock(&domain->hw->lock);
}

const iommu_ops qcom_iommu_ops={
	.domain_alloc=qcom_iommu_domain_alloc,
	.domain_free=qcom_iommu_domain_free,
	.attach_dev=qcom_iommu_attach,
	.detach_dev=qcom_iommu_detach,
	.map=qcom_iommu_map,
	.unmap=qcom_iommu_unmap,
	.iova_to_phys=qcom_iommu_iova_to_phys,
	.mapping_matches=qcom_iommu_mapping_matches,
	.unmapped_span=qcom_iommu_unmapped_span,
	.flush_all=qcom_iommu_flush_all,
};
