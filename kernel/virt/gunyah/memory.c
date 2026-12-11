/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"memory.h"
#include<kernel/mm/cache.h>
#include<kernel/mm/page.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

typedef enum gh_mem_owner{
	GH_MEM_HOST,
	GH_MEM_ASSIGNED,
	GH_MEM_UNKNOWN,
}gh_mem_owner;

typedef struct gh_mem_extent{
	uint64_t owners;
	gh_mem_owner state;
}gh_mem_extent;

typedef struct gh_mem_parcel{
	gh_rm_parcel rm;
	uint64_t ipa,size;
	unsigned first,count;
	bool accepted_note,released_note;
}gh_mem_parcel;

struct gh_mem_ledger{
	gh_host*host;
	gh_rm_vm*vm;
	uint64_t generation,initial_owners;
	gh_mem_parcel parcels[1+GH_MEM_MAX_PAYLOAD_PARCELS];
	gh_rm_region*regions;
	gh_mem_extent*extents;
	gh_mem_span*spans;
	void*scratch;
	unsigned parcel_count,extent_count,ref_count,boot_refs,accepted;
	size_t bytes,accepted_pages;
	int first_error,cleanup_error;
	bool append,share_attempted,published,accepting,closing,quarantined;
};

static int window_size(const gh_mem_window*window,size_t limit,uint64_t ipa_limit,size_t*out){
	if(!window||!window->spans||!window->count||(window->ipa&(PAGE_SIZE-1)))return EINVAL;
	if(window->count>limit/PAGE_SIZE)return E2BIG;
	size_t total=0;
	for(unsigned i=0;i<window->count;i++){
		const gh_mem_span*span=&window->spans[i];
		size_t backing=mm_pinned_size(span->pin);
		if(!span->size||((span->offset|span->size)&(PAGE_SIZE-1))||
			span->offset>backing||span->size>backing-span->offset)return EINVAL;
		if(span->size>limit-total)return E2BIG;
		total+=span->size;
	}
	if(window->ipa>=ipa_limit||total>ipa_limit-window->ipa)return EINVAL;
	*out=total;
	return 0;
}

static int add_window(gh_mem_ledger*ledger,const gh_mem_window*window,const gh_mem_limits*limits,bool boot){
	gh_mem_parcel*parcel=NULL;
	uint64_t ipa=window->ipa;
	for(unsigned i=0;i<window->count;i++){
		const gh_mem_span*span=&window->spans[i];
		for(size_t offset=0;offset<span->size;offset+=PAGE_SIZE,ipa+=PAGE_SIZE){
			uint64_t pa=mm_pinned_phys_at(span->pin,span->offset+offset);
			if((pa&(PAGE_SIZE-1))||pa>UINT64_MAX-PAGE_SIZE)return EINVAL;
			gh_rm_region*last=parcel&&parcel->count?&ledger->regions[ledger->extent_count-1]:NULL;
			bool merge=last&&last->address+last->size==pa;
			if(!parcel||(!boot&&(parcel->size==limits->parcel_bytes||
				(!merge&&parcel->count==limits->parcel_extents)))){
				if(ledger->parcel_count==1+limits->payload_parcels)return E2BIG;
				parcel=&ledger->parcels[ledger->parcel_count++];
				parcel->ipa=ipa;
				parcel->first=ledger->extent_count;
				merge=false;
			}
			if(merge)last->size+=PAGE_SIZE;
			else{
				if(ledger->extent_count==limits->total_extents)return E2BIG;
				unsigned index=ledger->extent_count++;
				ledger->regions[index]=(gh_rm_region){pa,PAGE_SIZE};
				ledger->extents[index].owners=ledger->initial_owners;
				parcel->count++;
			}
			parcel->size+=PAGE_SIZE;
		}
	}
	return 0;
}

static int validate_regions(const gh_mem_ledger*ledger){
	for(unsigned i=0;i<ledger->extent_count;i++){
		const gh_rm_region*a=&ledger->regions[i];
		for(unsigned j=0;j<i;j++){
			const gh_rm_region*b=&ledger->regions[j];
			if(a->address<b->address+b->size&&b->address<a->address+a->size)return EINVAL;
		}
	}
	return 0;
}

static void free_ledger(gh_mem_ledger*ledger){
	for(unsigned i=0;i<ledger->ref_count;i++)mm_pinned_unref(ledger->spans[i].pin);
	free(ledger->scratch);
	free(ledger->spans);
	free(ledger->extents);
	free(ledger->regions);
	free(ledger);
}

int gh_mem_prepare(
	gh_host*host,uint64_t generation,unsigned ipa_bits,const gh_mem_window*boot,
	const gh_mem_window*payload,const gh_mem_limits*limits,gh_mem_ledger**out
){
	if(!out||*out||!host||!host->rm||!host->ops||!host->ops->assign||!host->initial_owners||
		!generation||ipa_bits<12||ipa_bits>63)return EINVAL;
	if(!limits)return ENOTSUP;
	if(!limits->payload_bytes||limits->payload_bytes>GH_MEM_MAX_PAYLOAD_BYTES||
		!limits->parcel_bytes||limits->parcel_bytes>16U*1024*1024||
		(limits->parcel_bytes&(PAGE_SIZE-1))||!limits->parcel_extents||limits->parcel_extents>256||
		!limits->total_extents||limits->total_extents>GH_MEM_MAX_EXTENTS||
		!limits->payload_parcels||limits->payload_parcels>GH_MEM_MAX_PAYLOAD_PARCELS)return EINVAL;
	size_t boot_size,payload_size;
	uint64_t limit=UINT64_C(1)<<ipa_bits;
	int result=window_size(boot,GH_MEM_MAX_BOOT_BYTES,limit,&boot_size);
	if(result)return result;
	result=window_size(payload,limits->payload_bytes,limit,&payload_size);
	if(result)return result;
	if(boot->ipa<payload->ipa+payload_size&&payload->ipa<boot->ipa+boot_size)return EINVAL;
	gh_mem_ledger*ledger=zalloc(sizeof(*ledger));
	if(!ledger)return ENOMEM;
	ledger->regions=calloc(limits->total_extents,sizeof(*ledger->regions));
	ledger->extents=calloc(limits->total_extents,sizeof(*ledger->extents));
	ledger->spans=calloc(boot->count+payload->count,sizeof(*ledger->spans));
	ledger->scratch=malloc(GH_RM_MAX_PAYLOAD);
	if(!ledger->regions||!ledger->extents||!ledger->spans||!ledger->scratch){
		free_ledger(ledger);
		return ENOMEM;
	}
	ledger->host=host;
	ledger->generation=generation;
	ledger->initial_owners=host->initial_owners;
	ledger->append=limits->append;
	ledger->bytes=boot_size+payload_size;
	result=add_window(ledger,boot,limits,true);
	if(!result&&!limits->append&&ledger->parcels[0].count>GH_RM_REGIONS_PER_CALL)result=ENOTSUP;
	if(!result)result=add_window(ledger,payload,limits,false);
	if(!result)result=validate_regions(ledger);
	if(result){
		free_ledger(ledger);
		return result;
	}
	gh_rm*rm=host->rm;
	result=mutex_lock(&rm->lock);
	if(result){
		free_ledger(ledger);
		return result;
	}
	if(rm->poisoned)result=EIO;
	else if(rm->eager_memory)result=ENOSPC;
	else if(!rm->codec||!rm->self_vmid||rm->self_vmid==UINT16_MAX)result=ENODEV;
	else{
		rm->eager_memory=ledger;
		__atomic_add_fetch(&host->refs,1,__ATOMIC_RELAXED);
		ledger->boot_refs=boot->count;
		const gh_mem_window*windows[]={boot,payload};
		for(unsigned w=0;w<ARRAY_SIZE(windows);w++)for(unsigned i=0;i<windows[w]->count;i++){
			const gh_mem_span*span=&windows[w]->spans[i];
			ledger->spans[ledger->ref_count]=*span;
			mm_pinned_ref(span->pin);
			ledger->ref_count++;
		}
		*out=ledger;
	}
	mutex_unlock(&rm->lock);
	if(result)free_ledger(ledger);
	return result;
}

static int assign_extent(gh_mem_ledger*ledger,unsigned i,bool lend,bool reclaim){
	const gh_rm_region*region=&ledger->regions[i];
	gh_mem_extent*extent=&ledger->extents[i];
	uint64_t owners=extent->owners,host=ledger->initial_owners;
	int result=ledger->host->ops->assign(ledger->host->data,region->address,region->size,&owners,ledger->vm->vmid,lend,reclaim);
	if(!result){
		if(reclaim){
			if(owners!=host)result=EPROTO;
		}else if(!(owners&~host)||(owners&host)!=(lend?0:host))result=EPROTO;
	}
	if(result){
		extent->state=GH_MEM_UNKNOWN;
		ledger->quarantined=true;
		return result;
	}
	extent->owners=owners;
	extent->state=reclaim?GH_MEM_HOST:GH_MEM_ASSIGNED;
	return 0;
}

static int restore(gh_mem_ledger*ledger,unsigned parcel_index,unsigned count){
	gh_mem_parcel*parcel=&ledger->parcels[parcel_index];
	int first=0;
	while(count){
		unsigned i=parcel->first+--count;
		int result=0;
		if(ledger->extents[i].state==GH_MEM_ASSIGNED)result=assign_extent(ledger,i,parcel_index==0,true);
		else if(ledger->extents[i].state==GH_MEM_UNKNOWN)result=EIO;
		if(result&&!first)first=result;
	}
	if(first&&!ledger->cleanup_error)ledger->cleanup_error=first;
	return first;
}

static void sync_spans(const gh_mem_ledger*ledger,unsigned first,unsigned end){
	for(unsigned i=first;i<end;i++){
		const gh_mem_span*span=&ledger->spans[i];
		cache_wb_inv_data((uint8_t*)mm_pinned_data(span->pin)+span->offset,span->size);
	}
}

static int transfer(gh_mem_ledger*ledger,unsigned index){
	gh_rm_vm*vm=ledger->vm;
	gh_rm*rm=vm->rm;
	gh_mem_parcel*parcel=&ledger->parcels[index];
	bool lend=index==0;
	gh_rm_acl acl[]={{rm->self_vmid,7},{vm->vmid,7}};
	unsigned assigned=0;
	int result=0;
	for(;assigned<parcel->count;assigned++){
		result=assign_extent(ledger,parcel->first+assigned,lend,false);
		if(result)break;
	}
	if(!result&&vm->status==GH_VM_RESET_FAILED)result=EIO;
	if(!result){
		gh_rm_parcel_spec spec={
			.acl=lend?acl+1:acl,
			.acl_count=lend?1:2,
			.regions=ledger->regions+parcel->first,
			.region_count=parcel->count,
			.label=index,
			.lend=lend,
			.allow_append=ledger->append,
		};
		gh_rm_outcome outcome;
		result=gh_rm_parcel_transfer(rm,&parcel->rm,&spec,ledger->scratch,GH_RM_MAX_PAYLOAD,&outcome);
	}
	if(!result)for(unsigned i=0;i<index;i++)if(ledger->parcels[i].rm.handle==parcel->rm.handle){
		parcel->rm.state=GH_RM_PARCEL_UNCERTAIN;
		rm->poisoned=true;
		result=EPROTO;
		break;
	}
	if(!result)return 0;
	if(!ledger->first_error)ledger->first_error=result;
	if(parcel->rm.state==GH_RM_PARCEL_LOCAL)restore(ledger,index,assigned);
	if(parcel->rm.state==GH_RM_PARCEL_UNCERTAIN)ledger->quarantined=true;
	return result;
}

static int bind_vm(gh_mem_ledger*ledger,gh_rm_vm*vm){
	gh_rm*rm=ledger->host->rm;
	if(vm->rm!=rm||!vm->allocated||vm->eager_memory||ledger->vm||vm->uncertain||
		!vm->vmid||vm->vmid==0xff||vm->vmid==UINT16_MAX||vm->vmid==rm->self_vmid||
		(vm->status>1&&vm->status!=GH_VM_LOAD))return EINVAL;
	for(gh_rm_vm*registered=rm->vms;registered;registered=registered->next){
		if(registered==vm)goto found;
	}
	return EINVAL;
found:
	/* The wire has no generation field and this channel has no reuse fence. */
	for(unsigned i=0;i<rm->eager_vmid_count;i++)if(rm->eager_vmids[i]==vm->vmid)return ESTALE;
	if(rm->eager_vmid_count==ARRAY_SIZE(rm->eager_vmids))return ENOSPC;
	rm->eager_vmids[rm->eager_vmid_count++]=vm->vmid;
	vm->eager_memory=ledger;
	ledger->vm=vm;
	return 0;
}

int gh_mem_lend_boot(gh_mem_ledger*ledger,gh_rm_vm*vm,uint32_t*handle){
	if(!ledger||!vm||!handle)return EINVAL;
	*handle=GH_RM_INVALID_HANDLE;
	gh_rm*rm=ledger->host->rm;
	int result=mutex_lock(&rm->lock);
	if(result)return result;
	if(rm->poisoned||ledger->closing)result=EIO;
	else if(!(result=bind_vm(ledger,vm))){
		sync_spans(ledger,0,ledger->boot_refs);
		result=transfer(ledger,0);
		if(!result)*handle=ledger->parcels[0].rm.handle;
	}
	mutex_unlock(&rm->lock);
	return result;
}

int gh_mem_publish(gh_mem_ledger*ledger,uint64_t generation,unsigned*count){
	if(!ledger||!count)return EINVAL;
	*count=0;
	gh_rm*rm=ledger->host->rm;
	int result=mutex_lock(&rm->lock);
	if(result)return result;
	if(generation!=ledger->generation)result=ESTALE;
	else if(rm->poisoned||ledger->closing||ledger->quarantined)result=EIO;
	else if(!ledger->vm||ledger->vm->status!=GH_VM_RUNNING||ledger->parcels[0].rm.state!=GH_RM_PARCEL_LIVE)result=EBUSY;
	else if(ledger->share_attempted)result=EALREADY;
	else{
		ledger->share_attempted=true;
		sync_spans(ledger,ledger->boot_refs,ledger->ref_count);
		for(unsigned i=1;i<ledger->parcel_count;i++){
			result=transfer(ledger,i);
			if(result||ledger->vm->status!=GH_VM_RUNNING){
				if(!result)result=ESHUTDOWN;
				if(!ledger->first_error)ledger->first_error=result;
				break;
			}
		}
		if(!result){
			ledger->published=true;
			*count=ledger->parcel_count-1;
		}
	}
	mutex_unlock(&rm->lock);
	return result;
}

static int accept_check(const gh_mem_ledger*ledger,uint64_t generation,unsigned index){
	if(generation!=ledger->generation)return ESTALE;
	if(!ledger->published||ledger->closing||ledger->host->rm->poisoned||
		ledger->vm->status!=GH_VM_RUNNING)return EBUSY;
	if(index>=ledger->parcel_count-1||index!=ledger->accepted)return EPROTO;
	return 0;
}

int gh_mem_accept_begin(gh_mem_ledger*ledger,uint64_t generation,unsigned index,gh_mem_desc*out){
	if(!ledger||!out)return EINVAL;
	gh_rm*rm=ledger->host->rm;
	int result=mutex_lock(&rm->lock);
	if(result)return result;
	result=accept_check(ledger,generation,index);
	if(!result){
		const gh_mem_parcel*parcel=&ledger->parcels[index+1];
		*out=(gh_mem_desc){parcel->ipa,parcel->size,parcel->rm.handle};
		ledger->accepting=true;
	}
	mutex_unlock(&rm->lock);
	return result;
}

int gh_mem_mark_accepted(gh_mem_ledger*ledger,uint64_t generation,unsigned index,uint32_t handle){
	if(!ledger)return EINVAL;
	gh_rm*rm=ledger->host->rm;
	int result=mutex_lock(&rm->lock);
	if(result)return result;
	result=accept_check(ledger,generation,index);
	if(!result){
		const gh_mem_parcel*parcel=&ledger->parcels[index+1];
		if(!ledger->accepting||handle!=parcel->rm.handle)result=EPROTO;
		else{
			ledger->accepted++;
			ledger->accepted_pages+=parcel->size/PAGE_SIZE;
			ledger->accepting=false;
		}
	}
	mutex_unlock(&rm->lock);
	return result;
}

void gh_mem_notify(gh_mem_ledger*ledger,const gh_rm_memory_note*note){
	if(note->vmid!=ledger->vm->vmid)return;
	for(unsigned i=1;i<ledger->parcel_count;i++){
		gh_mem_parcel*parcel=&ledger->parcels[i];
		if(parcel->rm.state!=GH_RM_PARCEL_LIVE||parcel->rm.handle!=note->handle)continue;
		if(note->id==GH_RM_MEM_ACCEPTED)parcel->accepted_note=true;
		else if(note->id==GH_RM_MEM_RELEASED)parcel->released_note=true;
		break;
	}
}

int gh_mem_snapshot(gh_mem_ledger*ledger,gh_mem_status*out){
	if(!ledger||!out)return EINVAL;
	gh_rm*rm=ledger->host->rm;
	int result=mutex_lock(&rm->lock);
	if(result)return result;
	*out=(gh_mem_status){
		.pinned_bytes=ledger->bytes,
		.accepted_pages=ledger->accepted_pages,
		.parcels=ledger->parcel_count,
		.extents=ledger->extent_count,
		.refs=ledger->ref_count,
		.first_error=ledger->first_error,
		.cleanup_error=ledger->cleanup_error,
		.published=ledger->published&&!ledger->closing,
		.quarantined=ledger->quarantined,
	};
	for(unsigned i=0;i<ledger->extent_count;i++){
		if(ledger->extents[i].state==GH_MEM_ASSIGNED)out->assigned_extents++;
		if(ledger->extents[i].state==GH_MEM_UNKNOWN)out->unknown_extents++;
	}
	for(unsigned i=0;i<ledger->parcel_count;i++){
		const gh_mem_parcel*parcel=&ledger->parcels[i];
		if(parcel->rm.state==GH_RM_PARCEL_UNCERTAIN)out->uncertain_parcels++;
		if(parcel->rm.state==GH_RM_PARCEL_RECLAIMED)out->reclaimed_parcels++;
		out->confirmed_regions+=parcel->rm.confirmed_regions;
		out->accepted_notes+=parcel->accepted_note;
		out->released_notes+=parcel->released_note;
	}
	mutex_unlock(&rm->lock);
	return 0;
}

int gh_mem_reclaim(gh_mem_ledger**owner,bool quiesced){
	if(!owner)return EINVAL;
	gh_mem_ledger*ledger=*owner;
	if(!ledger)return 0;
	gh_host*host=ledger->host;
	gh_rm*rm=host->rm;
	int result=mutex_lock(&rm->lock);
	if(result)return result;
	gh_rm_vm*vm=ledger->vm;
	if(vm&&(!quiesced||(vm->status!=GH_VM_RESET&&
		(ledger->share_attempted||(vm->status>1&&vm->status!=GH_VM_LOAD))))){
		result=EBUSY;
		goto done;
	}
	ledger->closing=true;
	for(unsigned n=ledger->parcel_count;n>0;n--){
		gh_mem_parcel*parcel=&ledger->parcels[n-1];
		gh_rm_outcome outcome;
		result=gh_rm_parcel_reclaim(rm,&parcel->rm,true,&outcome);
		if(result)goto failed;
		result=restore(ledger,n-1,parcel->count);
		if(result)goto failed;
		bool restored=true;
		for(unsigned i=parcel->first;i<parcel->first+parcel->count;i++)
			if(ledger->extents[i].state!=GH_MEM_HOST||ledger->extents[i].owners!=ledger->initial_owners)restored=false;
		if(!gh_rm_parcel_can_release(&parcel->rm,restored)){
			result=EIO;
			goto failed;
		}
	}
	if(vm)vm->eager_memory=NULL;
	rm->eager_memory=NULL;
	*owner=NULL;
	free_ledger(ledger);
	goto done;
failed:
	if(!ledger->cleanup_error)ledger->cleanup_error=result;
	ledger->quarantined=true;
done:
	mutex_unlock(&rm->lock);
	if(!result)gh_host_put(host);
	return result;
}
