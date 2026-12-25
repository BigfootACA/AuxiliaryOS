/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Device-tree IOMMU provider and domain core.
 */

#include"iommu-core.h"
#include<kernel/core/cmdline.h>
#include<kernel/core/initdata.h>
#include<kernel/core/of.h>
#include<kernel/mm/memory.h>

typedef struct parsed_iommu parsed_iommu;

struct parsed_iommu{
	iommu_provider*provider;
	iommu_fwspec spec;
	bool used;
};

typedef struct iommu_msi_page{
	iommu_domain*domain;
	uint64_t physical,iova;
	struct iommu_msi_page*next;
}iommu_msi_page;

static spinlock iommu_lock=spinlock_initiator;
static mutex iommu_lifecycle_lock=mutex_initiator("iommu-lifecycle");
static iommu_provider*iommu_providers;
static iommu_attachment*iommu_attachments;
static iommu_group*iommu_groups;
static iommu_msi_page*iommu_msi_pages;
static iommu_iova_claim*iommu_iova_claims;
static iommu_iova_reservation*iommu_reservations;

static int iommu_map_claimed(iommu_provider*provider,iommu_domain*domain,device*consumer,
	uint64_t iova,uint64_t physical,size_t size,unsigned prot){
	iommu_iova_claim claim;
	int r=iommu_mapping_claim(domain,consumer,iova,size,false,&claim);
	if(r)return r;
	r=provider->ops->map(domain,iova,physical,size,prot);
	iommu_mapping_release(&claim);
	return r;
}

int iommu_map_msi(device*consumer,uint64_t physical,uint64_t mask,uint64_t*address){
	iommu_attachment**items=NULL;
	iommu_msi_page*page;
	iommu_domain*domain;
	size_t count=0;
	uint64_t base=round_down(physical,PAGE_SIZE),offset=physical-base,iova,minimum=PAGE_SIZE;
	int r;
	if(!address)return EINVAL;
	*address=UINT64_MAX;
	if(!consumer){if(physical>mask)return ERANGE;*address=physical;return 0;}
	if((r=mutex_lock(&iommu_lifecycle_lock)))return r;
	if(__atomic_load_n(&consumer->dma_stopped,__ATOMIC_ACQUIRE)){r=ESHUTDOWN;goto out;}
	if(consumer->dma_mask)mask=MIN(mask,consumer->dma_mask);
	if((r=iommu_attachment_snapshot_get(consumer,&items,&count)))goto out;
	if(!count||(count==1&&items[0]->domain->dma_direct)){
		r=physical>mask?ERANGE:0;
		if(!r)*address=physical;
		goto put;
	}
	if(count!=1){r=ENOTSUP;goto put;}
	domain=items[0]->domain;
	for(page=iommu_msi_pages;page;page=page->next)
		if(page->domain==domain&&page->physical==base&&page->iova<=mask&&offset<=mask-page->iova){
			*address=page->iova+offset;
			r=0;
			goto put;
		}
	if(!(page=zalloc(sizeof(*page)))){r=ENOMEM;goto put;}
	for(;;){
		r=iommu_find_iova_domain(domain,minimum,mask,PAGE_SIZE,&iova);
		if(r)break;
		r=iommu_map_claimed(items[0]->provider,domain,consumer,iova,base,PAGE_SIZE,
			IOMMU_WRITE|IOMMU_NOEXEC|IOMMU_MMIO);
		if(r!=EBUSY&&r!=EEXIST)break;
		if(iova>UINT64_MAX-PAGE_SIZE){r=ENOSPC;break;}
		minimum=iova+PAGE_SIZE;
	}
	if(r){free(page);goto put;}
	if(items[0]->provider->ops->flush_all)items[0]->provider->ops->flush_all(domain);
	page->domain=domain,page->physical=base,page->iova=iova;
	page->next=iommu_msi_pages,iommu_msi_pages=page;
	*address=iova+offset;
put:
	iommu_attachment_snapshot_put(items,count);
out:
	mutex_unlock(&iommu_lifecycle_lock);
	return r;
}

static void release_msi_pages(iommu_domain*domain){
	iommu_msi_page**at;
	uintn_t flags=spinlock_lock_irqsave(&iommu_lock);
	bool shared=false;
	for(iommu_attachment*a=iommu_attachments;a;a=a->next)
		if(a->domain==domain){shared=true;break;}
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	if(shared)return;
	/* The provider drops the page table after its streams have detached. */
	for(at=&iommu_msi_pages;*at;){
		iommu_msi_page*page=*at;
		if(page->domain!=domain){at=&page->next;continue;}
		*at=page->next;
		free(page);
	}
}

static void publish_attachments(iommu_attachment*attachments){
	iommu_attachment*tail;
	uintn_t flags;
	if(!attachments)return;
	for(tail=attachments;tail->next;tail=tail->next);
	flags=spinlock_lock_irqsave(&iommu_lock);
	tail->next=iommu_attachments;
	iommu_attachments=attachments;
	spinlock_unlock_irqrestore(&iommu_lock,flags);
}

static iommu_provider*find_provider_locked(device*dev){
	iommu_provider*provider;
	for(provider=iommu_providers;provider;provider=provider->next)
		if(provider->registered&&provider->dev==dev)return provider;
	return NULL;
}

static bool pci_map_legacy(const fdt32_t*map,int count){
	fdt32_t phandle=map[1];
	if(count%4)return false;
	for(int offset=0;offset<count;offset+=4)
		if(map[offset+1]!=phandle||fdt32_to_cpu(map[offset+3])!=1)return false;
	return true;
}

int iommu_parse_pci_map(
	fdt tree,int node,uint32_t requester_id,int*provider_node,iommu_fwspec*spec
){
	const fdt32_t*map,*mask_prop;
	uint32_t mask=UINT32_MAX,id;
	iommu_fwspec matched_spec={0};
	bool matched=false,legacy=false;
	int matched_node=-1;
	int length,mask_len,cell_count;
	if(unlikely(!tree||node<0||!provider_node||!spec))return EINVAL;
	*provider_node=-1;
	memset(spec,0,sizeof(*spec));
	map=fdt_getprop(tree,node,"iommu-map",&length);
	if(!map)return ENOENT;
	if(length<=0||length%(int)sizeof(*map))return EINVAL;
	mask_prop=fdt_getprop(tree,node,"iommu-map-mask",&mask_len);
	if(mask_prop){
		if(mask_len!=(int)sizeof(*mask_prop))return EINVAL;
		mask=fdt32_to_cpu(*mask_prop);
	}
	id=requester_id&mask;
	cell_count=length/(int)sizeof(*map);
	for(int offset=0;offset<cell_count;){
		const fdt32_t*cells_prop;
		uint32_t base,phandle,count,delta;
		unsigned cells=1U;
		int target,target_len;
		if(cell_count-offset<2)return EINVAL;
		base=fdt32_to_cpu(map[offset]);
		phandle=fdt32_to_cpu(map[offset+1]);
		if(base&~mask)return EINVAL;
		if(of_find_node_offset_by_phandle(tree,phandle,&target)!=0)return ENODEV;
		cells_prop=fdt_getprop(tree,target,"#iommu-cells",&target_len);
		if(cells_prop){
			if(target_len!=(int)sizeof(*cells_prop))return EINVAL;
			cells=fdt32_to_cpu(*cells_prop);
		}
		if(!offset&&cells==2)legacy=pci_map_legacy(map,cell_count);
		if(legacy)cells=1;
		if(cells>OF_MAX_PHANDLE_ARGS)return E2BIG;
		if((unsigned)(cell_count-offset)<3U+cells)return EINVAL;
		count=fdt32_to_cpu(map[offset+2+cells]);
		if(!count)return EINVAL;
		if(base>UINT32_MAX-(count-1U))return EOVERFLOW;
		if(id>=base&&(delta=id-base)<count){
			if(cells>1U&&count>1U)return ENOTSUP;
			if(matched)return EINVAL;
			for(unsigned index=0;index<cells;index++)
				matched_spec.args[index]=fdt32_to_cpu(map[offset+2+index]);
			if(cells){
				if(matched_spec.args[0]>UINT32_MAX-delta)return EOVERFLOW;
				matched_spec.args[0]+=delta;
			}
			matched_spec.args_count=cells;
			matched_node=target;
			matched=true;
		}
		offset+=3+(int)cells;
	}
	if(!matched)return ENODEV;
	*provider_node=matched_node;
	*spec=matched_spec;
	return 0;
}

static int parse_iommu_map(device*consumer,parsed_iommu**out,unsigned*out_count){
	iommu_fwspec spec;
	iommu_provider*provider;
	device*provider_dev;
	fdt tree;
	uintn_t flags;
	int node,provider_node,r;
	if(unlikely(!consumer||!out||!out_count))return EINVAL;
	*out=NULL;
	*out_count=0;
	if(!consumer->dma_requester_valid)return 0;
	tree=of_node_get_fdt(&consumer->of);
	node=consumer->of.node;
	if(!tree||node<0)return 0;
	r=iommu_parse_pci_map(
		tree,node,consumer->dma_requester_id,&provider_node,&spec
	);
	if(r==ENOENT)return 0;
	if(r)return r;
	provider_dev=device_find_by_node(tree,provider_node);
	if(!provider_dev||provider_dev->status!=DEVICE_STARTED)return EPROBE_DEFER;
	flags=spinlock_lock_irqsave(&iommu_lock);
	provider=find_provider_locked(provider_dev);
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	if(!provider)return EPROBE_DEFER;
	if(provider->iommu_cells!=spec.args_count&&
		!(provider->iommu_cells==2&&spec.args_count==1))return EINVAL;
	*out=zalloc(sizeof(**out));
	if(unlikely(!*out))return ENOMEM;
	(*out)->provider=provider;
	(*out)->spec=spec;
	*out_count=1;
	return 0;
}

int iommu_provider_register(iommu_provider*provider){
	iommu_provider*it;
	uintn_t flags;
	bool invalid;
	int r;
	invalid=!provider||!provider->dev||!provider->ops;
	if(!invalid)invalid=
		!provider->ops->domain_alloc||!provider->ops->domain_free||
		!provider->ops->attach_dev||!provider->ops->detach_dev||
		!provider->ops->map||!provider->ops->unmap||
		provider->iommu_cells>OF_MAX_PHANDLE_ARGS;
	if(unlikely(invalid))RET(EINVAL);
	if((r=mutex_lock(&iommu_lifecycle_lock))!=0)return r;
	flags=spinlock_lock_irqsave(&iommu_lock);
	for(it=iommu_providers;it;it=it->next)
		if(it==provider||it->dev==provider->dev)break;
	if(it){
		spinlock_unlock_irqrestore(&iommu_lock,flags);
		mutex_unlock(&iommu_lifecycle_lock);
		RET(EEXIST);
	}
	provider->next=iommu_providers;
	iommu_providers=provider;
	provider->registered=true;
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	mutex_unlock(&iommu_lifecycle_lock);
	/* PCI host enumeration may have preceded this provider. Retry endpoints
	 * whose requester-ID translation previously returned EPROBE_DEFER. */
	pci_retry_deferred_devices();
	return 0;
}

int iommu_provider_unregister(iommu_provider*provider){
	iommu_provider**at;
	iommu_attachment*attachment;
	uintn_t flags;
	int r;
	if(unlikely(!provider))RET(EINVAL);
	if((r=mutex_lock(&iommu_lifecycle_lock))!=0)return r;
	flags=spinlock_lock_irqsave(&iommu_lock);
	for(attachment=iommu_attachments;attachment;attachment=attachment->next)
		if(attachment->provider==provider)break;
	if(attachment){
		spinlock_unlock_irqrestore(&iommu_lock,flags);
		mutex_unlock(&iommu_lifecycle_lock);
		RET(EBUSY);
	}
	for(at=&iommu_providers;*at&&*at!=provider;at=&(*at)->next);
	if(!*at){
		spinlock_unlock_irqrestore(&iommu_lock,flags);
		mutex_unlock(&iommu_lifecycle_lock);
		RET(ENOENT);
	}
	*at=provider->next;
	provider->next=NULL;
	provider->registered=false;
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	mutex_unlock(&iommu_lifecycle_lock);
	return 0;
}

bool iommu_device_is_attached(device*consumer){
	iommu_attachment*attachment;
	uintn_t flags;
	bool found=false;
	if(!consumer)return false;
	flags=spinlock_lock_irqsave(&iommu_lock);
	for(attachment=iommu_attachments;attachment;attachment=attachment->next)if(attachment->consumer==consumer){
		found=true;
		break;
	}
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	return found;
}

bool iommu_previous_system(void){
	bool found=false;
	uintn_t flags=spinlock_lock_irqsave(&iommu_lock);
	for(iommu_provider*at=iommu_providers;at&&!found;at=at->next)found=at->previous_system;
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	return found;
}

static bool previous_left_running;

void iommu_previous_left_running(void){
	__atomic_store_n(&previous_left_running,true,__ATOMIC_RELEASE);
}

int iommu_drop_previous(void){
	int r;
	if(__atomic_load_n(&previous_left_running,__ATOMIC_ACQUIRE))return EIO;
	if((r=mutex_lock_uninterruptible(&iommu_lifecycle_lock))!=0)return r;
	for(unsigned pass=0;pass<2U&&!r;pass++)
		for(iommu_provider*at=iommu_providers;at&&!r;at=at->next)
			if((r=at->ops->drop_previous?at->ops->drop_previous(at,!pass):EOPNOTSUPP))
				dev_warn(at->dev,"%s what the previous system left: %s",pass?"could not let go of all":"keeps",strerror(r));
	mutex_unlock(&iommu_lifecycle_lock);
	return r;
}

device *iommu_device_provider(device *consumer)
{
	iommu_attachment *attachment;
	device *provider = NULL;
	uintn_t flags;

	if (!consumer)
		return NULL;
	flags = spinlock_lock_irqsave(&iommu_lock);
	for (attachment = iommu_attachments; attachment; attachment = attachment->next)
		if (attachment->consumer == consumer) {
			provider = attachment->provider ? attachment->provider->dev : NULL;
			break;
		}
	spinlock_unlock_irqrestore(&iommu_lock, flags);
	return provider;
}

int iommu_handoff_release(device*consumer){
	iommu_attachment**attachments=NULL;
	size_t count=0;
	int r;
	if(unlikely(!consumer))return EINVAL;
	if((r=iommu_attachment_snapshot_get(consumer,&attachments,&count))!=0)return r;
	for(size_t i=0;i<count&&!r;i++){
		const iommu_ops*ops=attachments[i]->provider->ops;
		r=ops->handoff_release?ops->handoff_release(attachments[i]->domain,consumer):ENOTSUP;
	}
	iommu_attachment_snapshot_put(attachments,count);
	return r;
}

int iommu_handoff_restore(device*consumer){
	iommu_attachment**attachments=NULL;
	size_t count=0;
	int r;
	if(unlikely(!consumer))return EINVAL;
	if((r=iommu_attachment_snapshot_get(consumer,&attachments,&count))!=0)return r;
	for(size_t i=0;i<count&&!r;i++){
		const iommu_ops*ops=attachments[i]->provider->ops;
		r=ops->handoff_restore?ops->handoff_restore(attachments[i]->domain,consumer):ENOTSUP;
	}
	iommu_attachment_snapshot_put(attachments,count);
	return r;
}

const iommu_domain*iommu_device_domain(device*consumer){
	const iommu_domain*domain=NULL;
	uintn_t flags=spinlock_lock_irqsave(&iommu_lock);

	for(iommu_attachment*a=iommu_attachments;a;a=a->next)if(a->consumer==consumer){
		if(a->detaching||(domain&&domain!=a->domain)){domain=NULL;break;}
		domain=a->domain;
	}
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	return domain;
}

int iommu_device_aperture(device*consumer,uint64_t*start,uint64_t*end){
	const iommu_domain*domain=NULL;
	uintn_t flags;
	int r=ENODEV;
	if(!consumer||!start||!end)return EINVAL;
	flags=spinlock_lock_irqsave(&iommu_lock);
	for(iommu_attachment*a=iommu_attachments;a;a=a->next)if(a->consumer==consumer){
		if(a->detaching||(domain&&domain!=a->domain)){r=EBUSY;break;}
		domain=a->domain;
		*start=domain->aperture_start,*end=domain->aperture_end;
		r=0;
	}
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	return r;
}

int iommu_device_domain_pin(
	device*consumer,const iommu_domain**domain,iommu_domain_pin**out
){
	iommu_attachment*attachment=NULL,*found=NULL;
	iommu_domain_pin*pin;
	uintn_t flags;
	int r=0;
	if(!consumer||!domain||!out)return EINVAL;
	*domain=NULL;
	*out=NULL;
	if(!(pin=zalloc(sizeof(*pin))))return ENOMEM;
	flags=spinlock_lock_irqsave(&iommu_lock);
	for(attachment=iommu_attachments;attachment;attachment=attachment->next){
		if(attachment->consumer!=consumer)continue;
		if(found||attachment->detaching||attachment->rollback_failed||
			(found&&found->domain!=attachment->domain)){
			r=found?ENOTSUP:EBUSY;
			break;
		}
		found=attachment;
	}
	if(!r&&!found)r=ENODEV;
	if(!r&&found->active==UINT_MAX)r=EOVERFLOW;
	if(!r){
		found->active++;
		pin->attachment=found;
		*domain=found->domain;
		*out=pin;
	}
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	if(r)free(pin);
	return r;
}

void iommu_domain_pin_put(iommu_domain_pin*pin){
	uintn_t flags;
	if(!pin)return;
	flags=spinlock_lock_irqsave(&iommu_lock);
	WARN_ON(!pin->attachment->active);
	if(pin->attachment->active)pin->attachment->active--;
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	free(pin);
}

int iommu_mapping_guard_lock_attachment(iommu_attachment*attachment){
	int r;
	if(!attachment||!attachment->group)return EINVAL;
	if((r=mutex_lock_uninterruptible(&attachment->group->mapping_lock)))return r;
	if(attachment->provider->ops->recover&&
		(r=attachment->provider->ops->recover(attachment->domain))){
		mutex_unlock(&attachment->group->mapping_lock);
		return r;
	}
	return 0;
}

void iommu_mapping_guard_unlock_attachment(iommu_attachment*attachment){
	if(attachment&&attachment->group)mutex_unlock(&attachment->group->mapping_lock);
}

int iommu_mapping_guard_lock(iommu_domain_pin*pin){
	if(!pin)return EINVAL;
	return iommu_mapping_guard_lock_attachment(pin->attachment);
}

void iommu_mapping_guard_unlock(iommu_domain_pin*pin){
	if(pin)iommu_mapping_guard_unlock_attachment(pin->attachment);
}

int iommu_remap_guarded(iommu_domain_pin*pin,uint64_t iova,uint64_t paddr,
	size_t size,unsigned old_prot,unsigned new_prot){
	iommu_attachment*attachment=pin?pin->attachment:NULL;
	iommu_domain*domain=attachment?attachment->domain:NULL;
	if(!domain||!size||iova<domain->aperture_start||
		iova>domain->aperture_end||size-1>domain->aperture_end-iova)
		return ERANGE;
	if(!attachment->provider->ops->remap)return ENOTSUP;
	return attachment->provider->ops->remap(domain,iova,paddr,size,old_prot,new_prot);
}

int iommu_owned_get_guarded(iommu_domain_pin*pin,uint64_t iova,uint64_t paddr){
	return pin?iommu_owned_get(pin->attachment,iova,paddr):EINVAL;
}

bool iommu_device_dma_direct(device*consumer){
	iommu_attachment*attachment;
	uintn_t flags;
	bool direct=false,found=false;
	if(!consumer)return false;
	flags=spinlock_lock_irqsave(&iommu_lock);
	for(attachment=iommu_attachments;attachment;attachment=attachment->next)if(attachment->consumer==consumer){
		found=true;
		if(!attachment->domain->dma_direct){
			direct=false;
			break;
		}
		direct=true;
	}
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	return found&&direct;
}

static bool iommu_device_has_rollback_failure(device*consumer){
	iommu_attachment*attachment;
	uintn_t flags;
	bool found=false;
	flags=spinlock_lock_irqsave(&iommu_lock);
	for(attachment=iommu_attachments;attachment;attachment=attachment->next)
		if(attachment->consumer==consumer&&attachment->rollback_failed){
			found=true;
			break;
		}
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	return found;
}

static int parse_iommus(device*consumer,of_node*binding,parsed_iommu**out,unsigned*out_count){
	parsed_iommu*parsed;
	of_node sources[8];
	of_phandle_args args;
	device*provider_dev;
	iommu_provider*provider;
	uintn_t flags;
	unsigned source_count=1,used=0;
	bool present=false;
	int counts[ARRAY_SIZE(sources)],count=0,r;
	*out=NULL;
	*out_count=0;
	if(consumer->dma_requester_valid){
		r=parse_iommu_map(consumer,out,out_count);
		if(r||*out_count)return r;
	}
	sources[0]=*binding;
	if(binding->node==consumer->of.node&&of_node_get_fdt(binding)==of_node_get_fdt(&consumer->of)&&
		consumer->driver&&consumer->driver->iommu_sources){
		r=consumer->driver->iommu_sources(consumer,sources,ARRAY_SIZE(sources),&source_count);
		if(r)return r;
		if(!source_count||source_count>ARRAY_SIZE(sources))return EINVAL;
	}
	for(unsigned source=0;source<source_count;source++){
		counts[source]=0;
		if(of_count_u32(&sources[source],"iommus")<0)continue;
		present=true;
		counts[source]=of_count_phandle_with_args(&sources[source],"iommus","#iommu-cells");
		if(counts[source]<0)return -counts[source];
		if(counts[source]>INT_MAX-count)return EOVERFLOW;
		count+=counts[source];
	}
	if(!count)return present?EINVAL:0;
	if((size_t)count>SIZE_MAX/sizeof(*parsed))return EOVERFLOW;
	parsed=zalloc((size_t)count*sizeof(*parsed));
	if(unlikely(!parsed))return ENOMEM;
	for(unsigned source=0;source<source_count;source++)for(int i=0;i<counts[source];i++){
		r=of_parse_phandle_with_args(
			&sources[source],"iommus","#iommu-cells",i,&args
		);
		if(r)goto fail;
		provider_dev=device_find_by_node(
			of_node_get_fdt(&args.node),args.node.node
		);
		if(!provider_dev||provider_dev->status!=DEVICE_STARTED){
			device_defer_supplier(consumer,&args.node,"iommus");
			r=EPROBE_DEFER;
			goto fail;
		}
		flags=spinlock_lock_irqsave(&iommu_lock);
		provider=find_provider_locked(provider_dev);
		spinlock_unlock_irqrestore(&iommu_lock,flags);
		if(!provider){
			device_defer_supplier(consumer,&args.node,"iommus");
			r=EPROBE_DEFER;
			goto fail;
		}
		if((unsigned)args.args_count!=provider->iommu_cells){
			r=EINVAL;
			goto fail;
		}
		parsed[used].provider=provider;
		parsed[used].spec.args_count=(unsigned)args.args_count;
		memcpy(
			parsed[used].spec.args,
			args.args,
			(size_t)args.args_count*sizeof(args.args[0])
		);
		used++;
	}
	*out=parsed;
	assert(used==(unsigned)count);
	*out_count=used;
	return 0;
fail:
	free(parsed);
	return r;
}

static int iommu_address_read(
	fdt tree,const fdt32_t**cursor,const fdt32_t*end,
	uint32_t*owner,uint64_t*address,uint64_t*size
){
	const fdt32_t*prop=*cursor,*next;
	of_node node={.fdt=&tree};

	if(prop>=end)return EINVAL;
	*owner=fdt32_to_cpu(*prop);
	node.node=fdt_node_offset_by_phandle(tree,*owner);
	if(node.node<0)return EINVAL;
	/* Each tuple uses its referenced owner's DMA parent. */
	next=of_translate_dma_region(&node,prop+1,end,address,size);
	if(!next||next>end)return EINVAL;
	*cursor=next;
	return 0;
}

static int iommu_address_invalid(device*consumer,of_node*region){
	const char*name=fdt_get_name(of_node_get_fdt(region),region->node,NULL);

	dev_error(consumer,"invalid iommu-addresses in %s",name?name:"<unknown>");
	return EINVAL;
}
/*
 * As Linux of_iommu_get_resv_regions(): a memory-region whose
 * iommu-addresses names this consumer at its own physical address is a
 * direct mapping, such as the scanout the firmware left running. It has to
 * be in the page table before the stream is switched to the domain.
 */
static int release_direct_regions(iommu_attachment*attachment){
	return iommu_owned_direct_put(attachment);
}

static int acquire_direct_region(iommu_attachment*attachment,uint64_t iova,
	uint64_t physical,size_t size){
	iommu_group*group=attachment->group;
	iommu_domain*domain=group->domain;
	if(!size||(iova|physical|size)%PAGE_SIZE||
		iova<domain->aperture_start||iova>domain->aperture_end||
		size-1>domain->aperture_end-iova||
		physical>UINT64_MAX-(size-1))return EINVAL;
	return iommu_owned_direct_get_range(attachment,iova,physical,size);
}

static int map_of_direct_regions(iommu_attachment*attachment){
	device*consumer=attachment->consumer;
	iommu_domain*domain=attachment->domain;
	of_phandle_args args;
	uint32_t self;
	fdt tree;
	int regions;
	if(domain->dma_direct)return 0;
	tree=of_node_get_fdt(&consumer->of);
	if(!tree||consumer->of.node<0)return 0;
	if(!(self=fdt_get_phandle(tree,consumer->of.node)))return 0;
	if((regions=of_count_u32(&consumer->of,"memory-region"))<=0)return 0;
	for(int index=0;index<regions;index++){
		const fdt32_t*prop,*end;
		uint64_t base,size;
		int len;
		fdt region;
		if(of_parse_phandle_with_fixed_args(&consumer->of,"memory-region",0,index,&args)!=0)continue;
		region=of_node_get_fdt(&args.node);
		if(!region||!(prop=fdt_getprop(region,args.node.node,"iommu-addresses",&len)))continue;
		/* A region without physical backing only reserves IOVA. */
		if(!of_get_reg(&args.node,0,&base,&size))continue;
		int claim=of_reserved_memory_claim(&args.node);
		if(claim)return claim;
		if(len<=0||len%(int)sizeof(*prop))return iommu_address_invalid(consumer,&args.node);
		end=prop+len/sizeof(*prop);
		while(prop<end){
			uint64_t iova,length;
			uint32_t owner;
			int r=iommu_address_read(region,&prop,end,
						 &owner,&iova,&length);
			if(r)return iommu_address_invalid(consumer,&args.node);
			if(owner!=self||!length)continue;
			if(iova!=base||length>size||(iova&(PAGE_SIZE-1))){
				dev_warn(consumer,"IOMMU region %#"FMT_H64"+%#"FMT_H64" is not a direct mapping, ignored",iova,length);
				continue;
			}
			if(length>UINT64_MAX-(PAGE_SIZE-1U))return EOVERFLOW;
			length=round_up(length,PAGE_SIZE);
			if(length>SIZE_MAX)return EOVERFLOW;
			r=acquire_direct_region(attachment,iova,iova,(size_t)length);
			if(r)return r;
			dev_debug(consumer,"IOMMU direct mapping %#"FMT_H64"+%#"FMT_H64,iova,length);
		}
	}
	return 0;
}

static int map_direct_regions(iommu_attachment*attachment){
	device*consumer=attachment->consumer;
	iommu_provider*provider=attachment->provider;
	iommu_domain*domain=attachment->domain;
	iommu_resv_region*regions=NULL;
	size_t count=0;
	int r=map_of_direct_regions(attachment);
	if(r||domain->dma_direct||!provider->ops->get_resv_regions)return r;
	r=provider->ops->get_resv_regions(consumer,&regions,&count);
	for(size_t i=0;!r&&i<count;i++){
		iommu_resv_region*p=&regions[i];
		if(!p->size||p->size%PAGE_SIZE||p->iova%PAGE_SIZE||p->physical%PAGE_SIZE||
			p->iova<domain->aperture_start||p->iova>domain->aperture_end||
			p->size-1>domain->aperture_end-p->iova||
			p->physical>UINT64_MAX-(p->size-1)){
			r=EINVAL;
			break;
		}
		r=acquire_direct_region(attachment,p->iova,p->physical,p->size);
	}
	free(regions);
	if(r)release_direct_regions(attachment);
	return r;
}

/*
 * Collects the consumer's own iommu-addresses before the attachment is
 * visible, so lookups under iommu_lock never walk the device tree. An
 * invalid entry ends the list, as it ended the walk.
 */
static int consumer_reserved_iova_load(device*consumer,iommu_attachment*attachment){
	of_phandle_args args;
	fdt tree=of_node_get_fdt(&consumer->of);
	uint32_t self;
	int regions;

	if(!tree||!(self=fdt_get_phandle(tree,consumer->of.node)))return 0;
	regions=of_count_u32(&consumer->of,"memory-region");
	for(int i=0;i<regions;i++){
		const fdt32_t*prop,*end;
		fdt region;
		int len;

		if(of_parse_phandle_with_fixed_args(&consumer->of,"memory-region",0,i,&args))
			continue;
		region=of_node_get_fdt(&args.node);
		if(!region||!(prop=fdt_getprop(region,args.node.node,"iommu-addresses",&len)))
			continue;
		if(len<=0||len%(int)sizeof(*prop))return iommu_address_invalid(consumer,&args.node);
		end=prop+len/sizeof(*prop);
		while(prop<end){
			uint64_t base,length,last;
			uint32_t owner;
			int r=iommu_address_read(region,&prop,end,
						 &owner,&base,&length);
			if(r)return iommu_address_invalid(consumer,&args.node);
			if(owner!=self||!length)continue;
			if(base>UINT64_MAX-(length-1))
				return iommu_address_invalid(consumer,&args.node);
			last=base+length-1;
			uint64_t(*grown)[2]=realloc(
				attachment->dt_reserved,
				(attachment->dt_reserved_count+1)*sizeof(*grown)
			);
			if(!grown)
				return ENOMEM;
			attachment->dt_reserved=grown;
			grown[attachment->dt_reserved_count][0]=base;
			grown[attachment->dt_reserved_count][1]=last;
			attachment->dt_reserved_count++;
		}
	}
	return 0;
}

static int consumer_reserved_iova_visit(
	const iommu_attachment*attachment,dma_iova_visitor visit,void*context
){
	for(size_t i=0;i<attachment->dt_reserved_count;i++){
		int r=visit(context,attachment->dt_reserved[i][0],attachment->dt_reserved[i][1]);
		if(r)
			return r;
	}
	return attachment->dt_reserved_error;
}

typedef struct iommu_reservation_commit{
	iommu_attachment*attachment;
	iommu_iova_reservation*region;
	bool inserted;
}iommu_reservation_commit;

static int iommu_reservation_insert(void*context){
	iommu_reservation_commit*commit=context;
	iommu_attachment*attachment=commit->attachment;
	iommu_iova_reservation*region=commit->region;
	uintn_t flags;
	flags=spinlock_lock_irqsave(&iommu_lock);
	for(iommu_iova_claim*c=iommu_iova_claims;c;c=c->next)
		if(c->domain==attachment->domain&&c->start<=region->end&&region->start<=c->end){
			spinlock_unlock_irqrestore(&iommu_lock,flags);
			return EBUSY;
		}
	for(iommu_iova_reservation*r=iommu_reservations;r;r=r->global_next){
		if(r->owner->domain!=attachment->domain||r->start>region->end||region->start>r->end)continue;
		if(r->owner!=attachment||r->pending){
			spinlock_unlock_irqrestore(&iommu_lock,flags);
			return EBUSY;
		}
		if(region->start>=r->start&&region->end<=r->end){
			spinlock_unlock_irqrestore(&iommu_lock,flags);
			return 0;
		}
	}
	region->owner=attachment;
	region->next=attachment->reserved;
	attachment->reserved=region;
	region->global_next=iommu_reservations;
	iommu_reservations=region;
	commit->inserted=true;
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	return 0;
}

int iommu_attachment_reserve_iova(iommu_attachment*attachment,uint64_t start,uint64_t end){
	iommu_reservation_commit commit={.attachment=attachment};
	iommu_iova_reservation**at;
	uintn_t flags;
	int r;
	if(!(commit.region=malloc(sizeof(*commit.region))))return ENOMEM;
	*commit.region=(iommu_iova_reservation){.start=start,.end=end,.pending=true};
	r=dma_iommu_reserve_range(attachment->domain,start,end-start+1,
		iommu_reservation_insert,&commit);
	if(!r){
		for(uint64_t address=start;;address+=PAGE_SIZE){
			if(attachment->provider->ops->iova_to_phys(attachment->domain,address)!=UINT64_MAX){
				r=EBUSY;break;
			}
			if(end-address<PAGE_SIZE)break;
		}
		if(commit.inserted){
			flags=spinlock_lock_irqsave(&iommu_lock);
			if(r){
				for(at=&attachment->reserved;*at&&*at!=commit.region;at=&(*at)->next);
				if(*at)*at=commit.region->next;
				for(at=&iommu_reservations;*at&&*at!=commit.region;at=&(*at)->global_next);
				if(*at)*at=commit.region->global_next;
			}else commit.region->pending=false;
			spinlock_unlock_irqrestore(&iommu_lock,flags);
		}
	}
	if(!commit.inserted||r)free(commit.region);
	return r;
}

int iommu_attachment_unreserve_iova(iommu_attachment*attachment,uint64_t start,uint64_t end){
	iommu_iova_reservation**at;
	iommu_iova_reservation*region=NULL;
	uintn_t flags=spinlock_lock_irqsave(&iommu_lock);
	for(at=&attachment->reserved;*at;at=&(*at)->next)
		if((*at)->start==start&&(*at)->end==end&&!(*at)->pending){
			region=*at;
			*at=region->next;
			break;
		}
	if(region){
		for(at=&iommu_reservations;*at&&*at!=region;at=&(*at)->global_next);
		if(*at)*at=region->global_next;
	}
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	if(!region)return ENOENT;
	free(region);
	return 0;
}

int iommu_mapping_claim(iommu_domain*domain,device*consumer,uint64_t start,size_t size,
	bool allow_owner,iommu_iova_claim*claim){
	uintn_t flags;
	uint64_t end;
	if(!domain||!claim||!size||start>UINT64_MAX-(size-1U))return EINVAL;
	end=start+size-1U;
	flags=spinlock_lock_irqsave(&iommu_lock);
	for(iommu_iova_reservation*r=iommu_reservations;r;r=r->global_next)
		if(r->owner->domain==domain&&r->start<=end&&start<=r->end&&
			(r->pending||!allow_owner||r->owner->consumer!=consumer)){
			spinlock_unlock_irqrestore(&iommu_lock,flags);
			return EBUSY;
		}
	*claim=(iommu_iova_claim){.domain=domain,.start=start,.end=end,.next=iommu_iova_claims};
	iommu_iova_claims=claim;
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	return 0;
}

void iommu_mapping_release(iommu_iova_claim*claim){
	iommu_iova_claim**at;
	uintn_t flags=spinlock_lock_irqsave(&iommu_lock);
	for(at=&iommu_iova_claims;*at&&*at!=claim;at=&(*at)->next);
	if(*at)*at=claim->next;
	spinlock_unlock_irqrestore(&iommu_lock,flags);
}

static int iommu_reserved_iova_visit(
	const iommu_domain*domain,dma_iova_visitor visit,void*context,
	iommu_attachment*pinned
){
	uintn_t flags;
	bool pinned_listed=false;
	int r=0;

	flags=spinlock_lock_irqsave(&iommu_lock);
	for(iommu_iova_reservation*region=iommu_reservations;region;region=region->global_next){
		if(region->owner->domain!=domain)continue;
		if((r=visit(context,region->start,region->end)))break;
	}
	for(iommu_attachment*a=iommu_attachments;a;a=a->next){
		if(r)break;
		if(a==pinned)pinned_listed=true;
		if(a->domain!=domain)continue;
		r=consumer_reserved_iova_visit(a,visit,context);
		if(r)break;
	}
	if(!r&&pinned&&!pinned_listed&&pinned->domain==domain)
		r=consumer_reserved_iova_visit(pinned,visit,context);
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	return r;
}

struct iova_skip{
	uint64_t start,end,*next;
};

static int iommu_iova_skip(void*context,uint64_t start,uint64_t end){
	struct iova_skip*skip=context;
	if(start>skip->end||end<skip->start)return 0;
	if(end==UINT64_MAX)return ENOSPC;
	*skip->next=MAX(*skip->next,end+1U);
	return 0;
}

int iommu_reserved_iova_next(const iommu_domain*domain,uint64_t start,size_t size,uint64_t*next){
	struct iova_skip skip;
	if(!domain||!size||!next||start>UINT64_MAX-(size-1U))return EINVAL;
	skip=(struct iova_skip){.start=start,.end=start+size-1U,.next=next};
	*next=start;
	return iommu_reserved_iova_visit(domain,iommu_iova_skip,&skip,NULL);
}

int iommu_reserved_iova_next_pinned(
	const iommu_domain*domain,iommu_domain_pin*pin,
	uint64_t start,size_t size,uint64_t*next
){
	struct iova_skip skip={.start=start,.end=0,.next=next};
	iommu_attachment*attachment;
	if(!domain||!pin||!pin->attachment||!size||!next||
		start>UINT64_MAX-(size-1U))return EINVAL;
	attachment=pin->attachment;
	if(attachment->domain!=domain)return EINVAL;
	skip.end=start+size-1U;
	*next=start;
	return iommu_reserved_iova_visit(domain,iommu_iova_skip,&skip,attachment);
}

int iommu_reserved_iova_overlap(const iommu_domain*domain,uint64_t start,size_t size,
	uint64_t*reserved_start,uint64_t*reserved_end,char*owner_id,size_t owner_size){
	uintn_t flags;
	uint64_t end;
	int r=ENOENT;

	if(!domain||!size||!reserved_start||!reserved_end||!owner_id||!owner_size||
		start>UINT64_MAX-(size-1U))return EINVAL;
	end=start+size-1U;
	owner_id[0]=0;
	flags=spinlock_lock_irqsave(&iommu_lock);
	for(iommu_iova_reservation*region=iommu_reservations;region;region=region->global_next)
		if(region->owner&&region->owner->domain==domain&&
			region->start<=end&&start<=region->end){
			const char*name=region->owner->consumer?
				region->owner->consumer->id:"unknown";
			size_t length=MIN(strlen(name),owner_size-1U);
			*reserved_start=region->start;
			*reserved_end=region->end;
			memcpy(owner_id,name,length);
			owner_id[length]=0;
			r=0;
			goto out;
		}
	for(iommu_attachment*a=iommu_attachments;a;a=a->next){
		if(a->domain!=domain)continue;
		for(size_t i=0;i<a->dt_reserved_count;i++){
			uint64_t region_start=a->dt_reserved[i][0];
			uint64_t region_end=a->dt_reserved[i][1];
			if(region_start>end||region_end<start)continue;
			const char*name=a->consumer?a->consumer->id:"unknown";
			size_t length=MIN(strlen(name),owner_size-1U);
			*reserved_start=region_start;
			*reserved_end=region_end;
			memcpy(owner_id,name,length);
			owner_id[length]=0;
			r=0;
			goto out;
		}
	}
out:
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	return r;
}

bool iommu_reserved_iova_warn_once(device*consumer){
	uintn_t flags;
	bool report=false;
	if (!consumer)
		return false;
	flags=spinlock_lock_irqsave(&iommu_lock);
	report = !consumer->dma_iova_reserved_warned;
	consumer->dma_iova_reserved_warned = true;
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	return report;
}

static bool iommu_dma_stats;

REGISTER_CMDLINE(iommu_dma_stats){
	.key="iommu_dma_stats=",.type=cmd_cb_bool,.target.boolean=&iommu_dma_stats,
	.val_len=sizeof(iommu_dma_stats),
};

struct iova_range{
	uint64_t start,end;
};

struct iova_sample{
	struct iova_range*ranges;
	size_t count,capacity;
};

static int iommu_iova_collect(void*context,uint64_t start,uint64_t end){
	struct iova_sample*sample=context;
	if(sample->count<sample->capacity)
		sample->ranges[sample->count]=(struct iova_range){start,end};
	sample->count++;
	return 0;
}

static void iommu_iova_sift(struct iova_range*ranges,size_t root,size_t count){
	struct iova_range range=ranges[root];
	while(root<count/2U){
		size_t child=root*2U+1U;
		if(child+1U<count&&ranges[child].start<ranges[child+1U].start)child++;
		if(range.start>=ranges[child].start)break;
		ranges[root]=ranges[child];
		root=child;
	}
	ranges[root]=range;
}

static void iommu_iova_sort(struct iova_range*ranges,size_t count){
	for(size_t i=count/2U;i;i--)iommu_iova_sift(ranges,i-1U,count);
	while(count>1U){
		struct iova_range first=ranges[0];
		ranges[0]=ranges[--count];
		ranges[count]=first;
		iommu_iova_sift(ranges,0,count);
	}
}

static uint64_t iommu_iova_largest_gap(struct iova_sample*sample,uint64_t start,uint64_t end){
	uint64_t largest=0;
	if(start>end||start>UINT64_MAX-(PAGE_SIZE-1U))return 0;
	start=round_up(start,PAGE_SIZE);
	iommu_iova_sort(sample->ranges,sample->count);
	for(size_t i=0;i<sample->count;i++){
		struct iova_range*p=&sample->ranges[i];
		uint64_t first=round_down(p->start,PAGE_SIZE);
		if(first>end)break;
		if(first>start)largest=MAX(largest,first-start);
		if(p->end>=end||p->end>UINT64_MAX-PAGE_SIZE)return largest;
		start=MAX(start,round_down(p->end,PAGE_SIZE)+PAGE_SIZE);
	}
	if(start<=end)largest=MAX(largest,round_down(end-start+1U,PAGE_SIZE));
	return largest;
}

static void iommu_dma_report(iommu_attachment*a,struct iova_sample*sample){
	iommu_domain*domain=a->domain;
	device*dev=a->consumer;
	uint64_t pages=0,largest;
	uint64_t limit=dev->coherent_dma_mask?:UINT64_MAX;
	int r;

	if(domain->dma_direct||a->rollback_failed)return;
	for(unsigned retry=0;retry<3;retry++){
		sample->count=0;
		r=iommu_reserved_iova_visit(domain,iommu_iova_collect,sample,NULL);
		if(r)break;
		dma_iommu_visit_iova(domain,dev,iommu_iova_collect,sample,&pages);
		if(sample->count<=sample->capacity){
			largest=iommu_iova_largest_gap(sample,MAX(domain->aperture_start,PAGE_SIZE),
				MIN(domain->aperture_end,limit));
			dev_debug(dev,"IOMMU DMA domain=%p iova_bytes=%"FMT_U64" page_mappings=%"FMT_U64
				 " largest_dma_gap=%"FMT_U64,domain,pages*PAGE_SIZE,pages,largest);
			return;
		}
		if(sample->count>SIZE_MAX/sizeof(*sample->ranges))break;
		struct iova_range*ranges=realloc(sample->ranges,sample->count*sizeof(*ranges));
		if(!ranges)break;
		sample->ranges=ranges;
		sample->capacity=sample->count;
	}
	dev_debug(dev,"IOMMU DMA domain=%p statistics unavailable",domain);
}

static int iommu_dma_stats_worker(void*arg){
	struct iova_sample sample={0};
	(void)arg;
	for(;;){
		task_msleep(30000);
		if(mutex_lock(&iommu_lifecycle_lock))continue;
		for(iommu_attachment*a=iommu_attachments;a;a=a->next)
			iommu_dma_report(a,&sample);
		mutex_unlock(&iommu_lifecycle_lock);
	}
	return 0;
}

static void iommu_dma_stats_init(void){
	task*worker;
	if(!iommu_dma_stats)return;
	worker=task_create_kernel("iommu-dma-stats",iommu_dma_stats_worker,NULL);
	if(worker&&task_start(worker)){
		task_free(worker);
		worker=NULL;
	}
	if(!worker)log_warn("IOMMU DMA statistics worker could not start");
}
REGISTER_TASK_INIT(iommu_dma_stats_init);

static int dma_geometry(of_node*binding,iommu_domain*domain){
	fdt tree=of_node_get_fdt(binding);
	const fdt32_t*property;
	uint64_t start=UINT64_MAX,end=0;
	int node=binding->node,length;
	if(!tree||domain->dma_direct)return 0;
	property=fdt_getprop(tree,node,"qcom,iommu-group",&length);
	if(property){
		if(length!=4)return EINVAL;
		if(of_find_node_offset_by_phandle(tree,fdt32_to_cpu(*property),&node))return EINVAL;
	}else if(length!=-FDT_ERR_NOTFOUND)return EINVAL;
	property=fdt_getprop(tree,node,"qcom,iommu-geometry",&length);
	if(!property)return length==-FDT_ERR_NOTFOUND?0:EINVAL;
	if(length<=0||length%8)return EINVAL;
	for(int offset=0;offset<length/4;offset+=2){
		uint64_t base=fdt32_to_cpu(property[offset]),size=fdt32_to_cpu(property[offset+1]);
		if(!size)return EINVAL;
		start=MIN(start,base),end=MAX(end,base+size-1);
	}
	start=MAX(start,domain->aperture_start),end=MIN(end,domain->aperture_end);
	if(start>end)return ERANGE;
	domain->aperture_start=start,domain->aperture_end=end;
	return 0;
}

/* The lifecycle mutex serializes membership and default-domain references. */
static int alias_group(device*consumer,iommu_provider*provider,
	const iommu_fwspec*specs,unsigned count,iommu_group**group){
	device*owner=NULL;
	*group=NULL;
	if(!consumer->dma_requester_valid)return 0;
	for(iommu_attachment*a=iommu_attachments;a;a=a->next){
		bool alias=false;
		if(a->provider!=provider||!a->consumer->dma_requester_valid)continue;
		for(unsigned i=0;i<count&&!alias;i++)for(unsigned j=0;j<a->spec_count;j++){
			const iommu_fwspec*x=&specs[i],*y=&a->specs[j];
			if(provider->ops->streams_overlap)
				alias=provider->ops->streams_overlap(provider,x,y);
			else alias=x->args_count==y->args_count&&
				!memcmp(x->args,y->args,x->args_count*sizeof(*x->args));
			if(alias)break;
		}
		if(!alias)continue;
		if(a->rollback_failed||a->detaching||(*group&&*group!=a->group))return EBUSY;
		/* Do not inherit an identity policy from a different DMA owner. */
		if(a->domain->dma_direct)return ENOTSUP;
		*group=a->group;
		owner=a->consumer;
	}
	if(owner)dev_dbg(consumer,"IOMMU stream alias shares default domain with %s",owner->id);
	return 0;
}

static void group_put(iommu_group*group){
	iommu_group**at;
	if(--group->refs)return;
	assert(iommu_owned_empty(group));
	for(at=&iommu_groups;*at!=group;at=&(*at)->next);
	*at=group->next;
	release_msi_pages(group->domain);
	/* Providers may return one refcounted domain for separate allocations. */
	for(unsigned i=0;i<group->allocations;i++)
		group->domain->provider->ops->domain_free(group->domain);
	kvfree(group->table);
	free(group);
}

static int attach_provider_group(
	device*consumer,of_node*binding,parsed_iommu*parsed,unsigned count,unsigned first,
	iommu_attachment**attached
){
	iommu_attachment*attachment;
	iommu_provider*provider=parsed[first].provider;
	iommu_domain*domain;
	iommu_group*group=NULL,*allocated=NULL;
	unsigned i,n=0;
	int attach_error,cleanup,r;
	for(i=first;i<count;i++)if(parsed[i].provider==provider)n++;
	attachment=zalloc(sizeof(*attachment));
	if(unlikely(!attachment))return ENOMEM;
	attachment->specs=zalloc((size_t)n*sizeof(*attachment->specs));
	if(unlikely(!attachment->specs)){
		free(attachment);
		return ENOMEM;
	}
	n=0;
	for(i=first;i<count;i++)if(parsed[i].provider==provider){
		attachment->specs[n++]=parsed[i].spec;
		parsed[i].used=true;
	}
	r=consumer_reserved_iova_load(consumer,attachment);
	if(r==ENOMEM)
		goto fail;
	attachment->dt_reserved_error=r;
	if((r=alias_group(consumer,provider,attachment->specs,n,&group)))goto fail;
	if(group){
		iommu_domain geometry=*group->domain;
		if((r=dma_geometry(binding,&geometry)))goto fail;
		if(geometry.aperture_start!=group->domain->aperture_start||
			geometry.aperture_end!=group->domain->aperture_end){r=EBUSY;goto fail;}
		if(group->refs==UINT_MAX){r=EOVERFLOW;goto fail;}
		domain=group->domain;
		group->refs++;
	}else{
		if(!(allocated=zalloc(sizeof(*allocated)))){r=ENOMEM;goto fail;}
		domain=provider->ops->domain_alloc(provider,consumer,attachment->specs,n);
		if(!domain){free(allocated);r=errno?:ENOMEM;goto fail;}
		domain->provider=provider;
		if(!domain->aperture_end)domain->aperture_end=UINT64_MAX;
		for(group=iommu_groups;group&&group->domain!=domain;group=group->next);
		if(group){
			iommu_domain geometry=*domain;
			free(allocated);
			if(group->refs==UINT_MAX||group->allocations==UINT_MAX){
				provider->ops->domain_free(domain);r=EOVERFLOW;goto fail;
			}
			r=dma_geometry(binding,&geometry);
			if(!r&&(geometry.aperture_start!=domain->aperture_start||
				geometry.aperture_end!=domain->aperture_end))r=EBUSY;
			if(r){provider->ops->domain_free(domain);goto fail;}
		}else{
			group=allocated;
			mutex_init(&group->ownership_lock,"iommu-ownership");
			mutex_init(&group->mapping_lock,"iommu-mapping");
			group->domain=domain;
			group->next=iommu_groups,iommu_groups=group;
		}
		group->refs++,group->allocations++;
		if(group->refs==1&&(r=dma_geometry(binding,domain))){group_put(group);goto fail;}
	}
	attachment->group=group;
	attachment->consumer=consumer;
	attachment->provider=provider;
	attachment->domain=domain;
	attachment->spec_count=n;
	attachment->streams_detached=true;
	if((r=map_direct_regions(attachment)))goto fail_direct;
	attachment->streams_detached=false;
	r=provider->ops->attach_dev(domain,consumer,attachment->specs,n);
	if(!r&&provider->ops->flush_all)provider->ops->flush_all(domain);
	if(r){
		attach_error=r;
		cleanup=provider->ops->detach_dev(domain,consumer);
		if(cleanup&&cleanup!=ENOENT){
			attachment->consumer=consumer;
			attachment->provider=provider;
			attachment->domain=domain;
			attachment->spec_count=n;
			attachment->rollback_failed=true;
			attachment->next=*attached;
			*attached=attachment;
			return cleanup;
		}
		attachment->streams_detached=true;
		r=attach_error;
		goto fail_direct;
	}
	attachment->streams_detached=false;
	attachment->next=*attached;
	*attached=attachment;
	return 0;
fail_direct:
	cleanup=release_direct_regions(attachment);
	if(cleanup){
		attachment->rollback_failed=true;
		attachment->next=*attached;
		*attached=attachment;
		return cleanup;
	}
	group_put(group);
fail:
	free(attachment->dt_reserved);
	free(attachment->specs);
	free(attachment);
	return r;
}

static int release_attachment(iommu_attachment*attachment){
	iommu_iova_reservation*reserved,**at;
	uintn_t flags;
	int r;
	if(unlikely(!attachment))return EINVAL;
	if((r=release_direct_regions(attachment)))return r;
	if((r=iommu_owned_release_all(attachment)))return r;
	/* Retire every direct and normal translation, including its TLB
	 * invalidation, before detaching the streams.  Detached streams must never
	 * outlive a translated page table, and the provider rejects detach while
	 * an unmap transaction is still retained. */
	if(!attachment->streams_detached){
		r=attachment->provider->ops->detach_dev(
			attachment->domain,attachment->consumer
		);
		if(r)return r;
		attachment->streams_detached=true;
	}
	flags=spinlock_lock_irqsave(&iommu_lock);
	reserved=attachment->reserved;
	for(iommu_iova_reservation*region=reserved;region;region=region->next){
		for(at=&iommu_reservations;*at&&*at!=region;at=&(*at)->global_next);
		if(*at)*at=region->global_next;
	}
	attachment->reserved=NULL;
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	while(reserved){
		iommu_iova_reservation*region=reserved;
		reserved=region->next;
		free(region);
	}
	group_put(attachment->group);
	free(attachment->dt_reserved);
	free(attachment->specs);
	free(attachment);
	return 0;
}

static int release_attachment_list(iommu_attachment*attachments,iommu_attachment**failed){
	int first_error=0;
	while(attachments){
		iommu_attachment*next=attachments->next;
		int r;
		attachments->next=NULL;
		if((r=release_attachment(attachments))!=0){
			attachments->next=*failed;
			*failed=attachments;
			if(!first_error)first_error=r;
		}
		attachments=next;
	}
	return first_error;
}

int iommu_attach_device_from_node(device*consumer,const of_node*node){
	parsed_iommu*parsed;
	iommu_attachment*attached=NULL,*failed=NULL,*it,*tail;
	uintn_t flags;
	unsigned count=0,i;
	int cleanup,r;
	if(unlikely(!consumer||!node))return EINVAL;
	of_node binding=*node;
	if((r=mutex_lock(&iommu_lifecycle_lock))!=0)return r;
	if(iommu_device_is_attached(consumer)){
		r=iommu_device_has_rollback_failure(consumer)?EBUSY:0;
		mutex_unlock(&iommu_lifecycle_lock);
		return r;
	}
	if((r=parse_iommus(consumer,&binding,&parsed,&count))!=0){
		mutex_unlock(&iommu_lifecycle_lock);
		return r;
	}
	if(!count){
		mutex_unlock(&iommu_lifecycle_lock);
		return 0;
	}
	for(i=0;i<count;i++){
		if(parsed[i].used)continue;
		r=attach_provider_group(
			consumer,
			&binding,
			parsed,
			count,
			i,
			&attached
		);
		if(r)goto fail;
	}
	/* Publish every provider domain in one list update.  A mapper cannot see a
	 * partially attached multi-provider consumer. */
	for(tail=attached;tail&&tail->next;tail=tail->next);
	flags=spinlock_lock_irqsave(&iommu_lock);
	if(tail)tail->next=iommu_attachments;
	if(attached)iommu_attachments=attached;
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	free(parsed);
	mutex_unlock(&iommu_lifecycle_lock);
	return 0;
fail:
	free(parsed);
	cleanup=release_attachment_list(attached,&failed);
	for(it=failed;it;it=it->next)it->rollback_failed=true;
	publish_attachments(failed);
	mutex_unlock(&iommu_lifecycle_lock);
	return cleanup?:r;
}

int iommu_firmware_translates(device*consumer,bool*translates){
	parsed_iommu*parsed;
	unsigned count=0;
	int r;
	if(unlikely(!consumer||!translates))return EINVAL;
	*translates=false;
	if((r=mutex_lock(&iommu_lifecycle_lock))!=0)return r;
	of_node binding=consumer->of;
	if((r=parse_iommus(consumer,&binding,&parsed,&count))!=0)goto out;
	for(unsigned i=0;!r&&i<count;i++){
		iommu_provider*provider=parsed[i].provider;
		iommu_fwspec*specs;
		unsigned n=0;
		bool group=false;
		if(parsed[i].used||!provider->ops->firmware_translates)continue;
		specs=zalloc((size_t)count*sizeof(*specs));
		if(unlikely(!specs)){r=ENOMEM;break;}
		for(unsigned j=i;j<count;j++)if(parsed[j].provider==provider){
			specs[n++]=parsed[j].spec;
			parsed[j].used=true;
		}
		r=provider->ops->firmware_translates(provider,specs,n,&group);
		free(specs);
		if(!r&&group)*translates=true;
	}
	free(parsed);
out:
	mutex_unlock(&iommu_lifecycle_lock);
	return r;
}

int iommu_attach_device(device*consumer){
	if(!consumer)return EINVAL;
	return iommu_attach_device_from_node(consumer,&consumer->of);
}

int iommu_detach_device(device*consumer){
	iommu_attachment**at,*attachment,*detached=NULL,*failed=NULL,*tail=NULL;
	uintn_t flags;
	bool busy=false;
	int r;
	if(unlikely(!consumer))return EINVAL;
	if((r=mutex_lock_uninterruptible(&iommu_lifecycle_lock))!=0)return r;
	if(dma_device_has_mappings(consumer)){
		mutex_unlock(&iommu_lifecycle_lock);
		return EBUSY;
	}
	flags=spinlock_lock_irqsave(&iommu_lock);
	for(at=&iommu_attachments;*at;)if((*at)->consumer==consumer){
		attachment=*at;
		*at=attachment->next;
		attachment->detaching=true;
		attachment->next=detached;
		detached=attachment;
	}else at=&(*at)->next;
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	for(attachment=detached;attachment&&!busy;attachment=attachment->next){
		for(;;){
			unsigned active;
			flags=spinlock_lock_irqsave(&iommu_lock);
			active=attachment->active;
			spinlock_unlock_irqrestore(&iommu_lock,flags);
			if(!active)break;
			/* A mapping may keep its pin until it is unmapped: waiting for it
			 * here would not end. */
			if((busy=dma_device_has_mappings(consumer)))break;
			task_yield();
		}
	}
	/* A mapper may have entered after the first ownership check but before the
	 * attachment was unpublished.  Keep the domains intact if it committed a
	 * tracked DMA object while detach was draining its callback references. */
	if(busy||dma_device_has_mappings(consumer)){
		flags=spinlock_lock_irqsave(&iommu_lock);
		for(attachment=detached;attachment;attachment=attachment->next){
			attachment->detaching=false;
			tail=attachment;
		}
		if(tail)tail->next=iommu_attachments;
		if(detached)iommu_attachments=detached;
		spinlock_unlock_irqrestore(&iommu_lock,flags);
		mutex_unlock(&iommu_lifecycle_lock);
		return EBUSY;
	}
	r=release_attachment_list(detached,&failed);
	for(attachment=failed;attachment;attachment=attachment->next)attachment->detaching=false;
	publish_attachments(failed);
	mutex_unlock(&iommu_lifecycle_lock);
	return r;
}

int iommu_attachment_snapshot_get(device*consumer,iommu_attachment***out,size_t*out_count){
	iommu_attachment**items=NULL,*attachment;
	size_t capacity=0,count,i;
	uintn_t flags;
	if(unlikely(!consumer||!out||!out_count))return EINVAL;
	*out=NULL;
	*out_count=0;
	for(;;){
		flags=spinlock_lock_irqsave(&iommu_lock);
		count=0;
		for(attachment=iommu_attachments;attachment;attachment=attachment->next)if(attachment->consumer==consumer){
			if(attachment->rollback_failed){
				spinlock_unlock_irqrestore(&iommu_lock,flags);
				free(items);
				return EBUSY;
			}
			count++;
		}
		if(count<=capacity){
			i=0;
			for(attachment=iommu_attachments;attachment;attachment=attachment->next){
				if(attachment->consumer!=consumer)continue;
				if(unlikely(attachment->active==UINT_MAX)){
					while(i)items[--i]->active--;
					spinlock_unlock_irqrestore(&iommu_lock,flags);
					free(items);
					return EOVERFLOW;
				}
				attachment->active++;
				items[i++]=attachment;
			}
			spinlock_unlock_irqrestore(&iommu_lock,flags);
			*out=items;
			*out_count=i;
			return 0;
		}
		spinlock_unlock_irqrestore(&iommu_lock,flags);
		if(count>SIZE_MAX/sizeof(*items)){
			free(items);
			return EOVERFLOW;
		}
		free(items);
		items=zalloc(count*sizeof(*items));
		if(unlikely(!items))return ENOMEM;
		capacity=count;
	}
}

void iommu_attachment_snapshot_put(iommu_attachment**items,size_t count){
	uintn_t flags;
	if(!items)return;
	flags=spinlock_lock_irqsave(&iommu_lock);
	for(size_t i=0;i<count;i++){
		WARN_ON(!items[i]->active);
		if(items[i]->active)items[i]->active--;
	}
	spinlock_unlock_irqrestore(&iommu_lock,flags);
	free(items);
}
