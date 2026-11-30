/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "gunyah-vm"
#include"gunyah-private.h"
#include<kernel/mm/pinned.h>
#include<kernel/mm/page.h>
#include<kernel/mm/cache.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<kernel/virt/platform.h>
#include<arch/arm64/platform.h>
#include<libfdt.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

#define GH_CPUS 8U
#define GH_RESOURCES 64U
#define GH_CHUNKS 64U
#define GH_CHUNK_SIZE (PAGE_SIZE<<9)
#define GH_EXTENTS ((GH_RM_MAX_PAYLOAD-28)/16)
#define GH_MEM_LEND 0x51000012U

typedef struct gh_vm gh_vm;

typedef struct gh_resource{
	gh_vm*vm;
	unsigned type;
	unsigned label;
	uint64_t cap;
	gh_irq irq;
	bool mapped;
}gh_resource;

typedef struct gh_chunk{
	mm_pinned_region*pin;
	size_t size;
}gh_chunk;

typedef struct gh_extent{
	uint64_t address;
	size_t size;
	uint64_t owners;
	uint64_t original_owners;
	uint64_t confirmed_owners;
	unsigned state;
}gh_extent;

enum gh_extent_state{
	GH_EXTENT_CONFIRMED,
	GH_EXTENT_ASSIGNING,
	GH_EXTENT_UNKNOWN,
	GH_EXTENT_RESTORING,
};

typedef struct gh_cpu gh_cpu;

struct gh_vm{
	gh_host*host;
	gh_rm_vm record;
	uint16_t self_vmid;
	unsigned ipa_bits;
	gh_chunk chunks[GH_CHUNKS];
	unsigned chunk_count;
	gh_extent*extents;
	unsigned extent_count;
	size_t size;
	uint32_t parcel;
	bool parcel_tracked;
	bool parcel_accepted,parcel_released;
	bool accessible;
	bool lend;
	bool configured;
	bool init_attempted;
	bool started;
	bool default_entry;
	bool running;
	bool broken;
	bool quarantined;
	unsigned cpu_mask;
	spinlock cpu_lock;
	gh_cpu*cpus[GH_CPUS];
	unsigned resource_count;
	gh_resource resources[GH_RESOURCES];
};

struct gh_cpu{
	gh_vm*vm;
	unsigned id;
	bool stopped;
	bool pending;
	bool completed;
	unsigned size;
	uint64_t resume[3];
	completion ready;
};

static void wake_all(gh_vm*vm){
	uintn_t flags=spinlock_lock_irqsave(&vm->cpu_lock);
	for(unsigned i=0;i<GH_CPUS;i++)if(vm->cpus[i])complete_all(&vm->cpus[i]->ready);
	spinlock_unlock_irqrestore(&vm->cpu_lock,flags);
}

static void break_vm(gh_vm*vm){
	__atomic_store_n(&vm->broken,true,__ATOMIC_RELEASE);
	__atomic_store_n(&vm->running,false,__ATOMIC_RELEASE);
	wake_all(vm);
}

static bool unavailable(const gh_vm*vm){
	return __atomic_load_n(&vm->broken, __ATOMIC_ACQUIRE) ||
		__atomic_load_n(&vm->quarantined, __ATOMIC_ACQUIRE) ||
		vm->record.status == GH_VM_RESET_FAILED;
}

static void changed(gh_rm_vm*record){
	gh_vm*vm=record->owner;
	if(record->uncertain)break_vm(vm);
	if(record->status==GH_VM_RESET_FAILED){
		__atomic_store_n(&vm->quarantined,true,__ATOMIC_RELEASE);
		break_vm(vm);
	}
	if(record->status==GH_VM_INIT_FAILED||record->status==GH_VM_EXITED||
		record->status==GH_VM_RESET||record->status==GH_VM_RESET_FAILED){
		__atomic_store_n(&vm->running,false,__ATOMIC_RELEASE);
		wake_all(vm);
	}
}

static void memory_changed(gh_rm_vm*record,const gh_rm_memory_note*note){
	gh_vm*vm=record->owner;
	if(!vm->parcel_tracked||note->handle!=vm->parcel)return;
	if(note->id==GH_RM_MEM_ACCEPTED){
		vm->parcel_accepted=true;vm->parcel_released=false;
	}else if(note->id==GH_RM_MEM_RELEASED){
		vm->parcel_accepted=false;vm->parcel_released=true;
	}else return;
	log_debug("VM %u parcel 0x%x ledger accepted=%u released=%u",record->vmid,vm->parcel,
		vm->parcel_accepted,vm->parcel_released);
}

static void protocol_error(gh_vm*vm){
	gh_rm*rm=vm->host->rm;
	if(!mutex_lock_uninterruptible(&rm->lock)){
		rm->poisoned=true;
		vm->record.uncertain=true;
		mutex_unlock(&rm->lock);
	}
	break_vm(vm);
}

static int call(gh_vm*vm,uint32_t id,const void*request,size_t size,void*reply,size_t capacity,size_t*length){
	gh_rm*rm=vm->host->rm;
	if(!vm->record.allocated||!vm->record.vmid||vm->record.vmid==0xff||vm->record.vmid==vm->self_vmid)return EPERM;
	if (vm->record.status == GH_VM_RESET_FAILED)
		return EIO;
	int result=mutex_lock(&rm->lock);
	if(result)return result;
	if (unavailable(vm)) {
		mutex_unlock(&rm->lock);
		return EIO;
	}
	if(vm->record.status==GH_VM_INIT_FAILED&&id!=GH_RM_VM_RESET&&id!=GH_RM_MEM_RECLAIM){
		mutex_unlock(&rm->lock);
		return ENOEXEC;
	}
	result=gh_rm_call(rm,id,request,size,reply,capacity,length);
	if(rm->poisoned||result==ETIMEDOUT){
		vm->record.uncertain=true;
		break_vm(vm);
	}
	mutex_unlock(&rm->lock);
	return result;
}

static int vm_call(gh_vm*vm,uint32_t id){
	uint8_t request[4]={0};
	gh_put_le16(request,vm->record.vmid);
	return call(vm,id,request,sizeof(request),NULL,0,NULL);
}

static int set_status(gh_vm*vm,unsigned status){
	gh_rm*rm=vm->host->rm;
	int result=mutex_lock_uninterruptible(&rm->lock);
	if(result)return result;
	if(vm->record.status==GH_VM_RESET_FAILED)result=EIO;
	else if(vm->record.status==GH_VM_INIT_FAILED&&status!=GH_VM_LOAD)result=ENOEXEC;
	else if(vm->record.status==GH_VM_EXITED||(vm->record.status==GH_VM_RESET&&status!=GH_VM_LOAD))result=ESHUTDOWN;
	else{
		vm->record.status=status;
		if(status==GH_VM_RUNNING)__atomic_store_n(&vm->running,true,__ATOMIC_RELEASE);
	}
	mutex_unlock(&rm->lock);
	return result;
}

static int wait_status(gh_vm*vm,unsigned status){
	gh_rm*rm=vm->host->rm;
	int result=mutex_lock(&rm->lock);
	if(result)return result;
	uint64_t start=rm->io->now(rm->data);
	while(vm->record.status!=status){
		if(vm->record.status==GH_VM_RESET_FAILED){result=EIO;break;}
		if(status==GH_VM_READY&&vm->record.status==GH_VM_INIT_FAILED){result=ENOEXEC;break;}
		if(status==GH_VM_READY&&(vm->record.status==GH_VM_EXITED||vm->record.status==GH_VM_RESET)){
			result=ESHUTDOWN;
			break;
		}
		result=gh_rm_poll(rm);
		if(result&&result!=EAGAIN)break;
		if(vm->record.status==GH_VM_RESET_FAILED){result=EIO;break;}
		if(vm->record.status==status){result=0;break;}
		if(rm->io->now(rm->data)-start>=1000){result=ETIMEDOUT;break;}
		rm->io->yield(rm->data);
	}
	if(result&&result!=ENOEXEC&&result!=ESHUTDOWN&&
		vm->record.status!=GH_VM_RESET_FAILED){
		vm->record.uncertain=true;
		rm->poisoned=true;
		break_vm(vm);
	}
	mutex_unlock(&rm->lock);
	return result;
}

static void free_memory(gh_vm*vm){
	for(unsigned i=0;i<vm->chunk_count;i++)mm_pinned_unref(vm->chunks[i].pin);
	memzero(vm->chunks,sizeof(vm->chunks));
	vm->chunk_count=0;
	free(vm->extents);
	vm->extents=NULL;
	vm->extent_count=0;
	vm->size=0;
}

size_t gh_vm_owned_memory(void*backend){return ((gh_vm*)backend)->size;}

static int alloc_memory(void*backend,size_t size){
	gh_vm*vm=backend;
	if(unavailable(vm))return EIO;
	if(!vm->record.allocated)return ESHUTDOWN;
	if(vm->size||vm->configured||vm->parcel_tracked)return EBUSY;
	if(!size||(size&(PAGE_SIZE-1))||size>GH_CHUNK_SIZE*GH_CHUNKS)return EINVAL;
	vm->extents=zalloc(GH_EXTENTS*sizeof(*vm->extents));
	if(!vm->extents)return ENOMEM;
	while(vm->size<size){
		size_t bytes=MIN(size-vm->size,(size_t)GH_CHUNK_SIZE);
		mm_pinned_region*pin=mm_pinned_alloc_scattered(bytes/PAGE_SIZE);
		if(!pin){free_memory(vm);return errno?:ENOMEM;}
		vm->chunks[vm->chunk_count++]=(gh_chunk){.pin=pin,.size=bytes};
		for(size_t offset=0;offset<bytes;offset+=PAGE_SIZE){
			uint64_t address=mm_pinned_phys_at(pin,offset);
			gh_extent*last=vm->extent_count?&vm->extents[vm->extent_count-1]:NULL;
			if(last&&last->address+last->size==address)last->size+=PAGE_SIZE;
			else{
				if(vm->extent_count==GH_EXTENTS){free_memory(vm);return ENOSPC;}
				vm->extents[vm->extent_count++]=(gh_extent){.address=address,.size=PAGE_SIZE,
					.owners=vm->host->initial_owners,.original_owners=vm->host->initial_owners,
					.confirmed_owners=vm->host->initial_owners,.state=GH_EXTENT_CONFIRMED};
			}
		}
		vm->size+=bytes;
	}
	vm->accessible=true;
	log_debug("VM %u allocated %zu scattered order-0 pages in %u physical extents",vm->record.vmid,
		(size_t)(size/PAGE_SIZE),vm->extent_count);
	return 0;
}

static int copy_memory(void*backend,size_t offset,void*data,size_t size,bool write){
	gh_vm*vm=backend;
	if(unavailable(vm))return EIO;
	if(!vm->accessible)return EACCES;
	if(offset>vm->size||size>vm->size-offset||(size&&!data))return EINVAL;
	for(unsigned i=0;size&&i<vm->chunk_count;i++){
		gh_chunk*chunk=&vm->chunks[i];
		if(offset>=chunk->size){offset-=chunk->size;continue;}
		size_t bytes=MIN(size,chunk->size-offset);
		uint8_t*p=(uint8_t*)mm_pinned_data(chunk->pin)+offset;
		if(write)memcpy(p,data,bytes);
		else memcpy(data,p,bytes);
		data=(uint8_t*)data+bytes;
		size-=bytes;
		offset=0;
	}
	return 0;
}

static int assign_extent(gh_vm*vm,uint64_t address,size_t size,uint64_t*owners,bool reclaim){
	gh_rm*rm=vm->host->rm;
	int result=mutex_lock_uninterruptible(&rm->lock);
	if(!result){
		if(unavailable(vm))result=EIO;
		else result=vm->host->ops->assign(vm->host->data,address,size,owners,
			vm->record.vmid,vm->lend,reclaim);
		mutex_unlock(&rm->lock);
	}
	return result;
}

static int assign(gh_vm*vm,bool reclaim){
	unsigned changed=0;
	for(unsigned i=0;i<vm->extent_count;i++){
		gh_extent*c=&vm->extents[i];
		if(reclaim&&c->state==GH_EXTENT_CONFIRMED&&c->confirmed_owners==c->original_owners)continue;
		if(c->state==GH_EXTENT_UNKNOWN||c->state==GH_EXTENT_ASSIGNING)return EIO;
		uint64_t owners=c->confirmed_owners;
		c->state=reclaim?GH_EXTENT_RESTORING:GH_EXTENT_ASSIGNING;
		int result=assign_extent(vm,c->address,c->size,&owners,reclaim);
		if(result){
			c->state=GH_EXTENT_UNKNOWN;
			log_error("VM %u SCM %s extent=%u size=0x%zx result=%d",vm->record.vmid,
				reclaim?"restore":"assign",i,c->size,result);
			if(!reclaim){
				while(changed){
					gh_extent*previous=&vm->extents[--changed];
					uint64_t restored=previous->confirmed_owners;
					previous->state=GH_EXTENT_RESTORING;
					int rollback=assign_extent(vm,previous->address,previous->size,
						&restored,true);
					if(rollback){previous->state=GH_EXTENT_UNKNOWN;break_vm(vm);return rollback;}
					previous->owners=previous->confirmed_owners=restored;
					previous->state=GH_EXTENT_CONFIRMED;
				}
			}
			break_vm(vm);return result;
		}
		c->owners=c->confirmed_owners=owners;c->state=GH_EXTENT_CONFIRMED;changed++;
	}
	if(reclaim)vm->accessible=true;
	log_info("SCM memory ownership %s: %u extents, %zu bytes",reclaim?"restored":"assigned",
		vm->extent_count,vm->size);
	return 0;
}

static int share_memory(gh_vm*vm,bool lend){
	unsigned entries=vm->extent_count,first=MIN(entries,512U);
	const gh_rm_codec*codec=vm->host->rm->codec?:&gh_rm_codec_common;
	gh_rm_region*regions=zalloc((size_t)entries*sizeof(*regions));
	uint8_t*request=zalloc(GH_RM_MAX_PAYLOAD);
	if(!request||!regions){free(request);free(regions);return ENOMEM;}
	vm->lend=lend;
	for(unsigned i=0;i<entries;i++)regions[i]=(gh_rm_region){.address=vm->extents[i].address,.size=vm->extents[i].size};
	gh_rm_acl acl[2]={{.vmid=vm->record.vmid,.perm=7}};
	unsigned acl_count=1;
	if(!lend)acl[acl_count++]=(gh_rm_acl){.vmid=vm->record.vmid,.perm=7};
	if(!lend)acl[0]=(gh_rm_acl){.vmid=vm->self_vmid,.perm=7};
	for(unsigned i=0;i<vm->chunk_count;i++)cache_wb_inv_data(mm_pinned_data(vm->chunks[i].pin),vm->chunks[i].size);
	log_info("RM parcel: %u entries, %zu bytes",entries,vm->size);
	for(unsigned i=0;i<entries;i++){
		unsigned count=0;
		for(unsigned j=0;j<i;j++)if(vm->extents[j].size==vm->extents[i].size)count++;
		if(count)continue;
		for(unsigned j=i;j<entries;j++)if(vm->extents[j].size==vm->extents[i].size)count++;
		log_debug("RM parcel entry size=0x%zx count=%u",vm->extents[i].size,count);
	}
	vm->accessible=!lend;
	int result=assign(vm,false);
	if(result){free(request);free(regions);return result;}
	uint8_t reply[4]={0};
	size_t length;
	result=codec->encode_parcel(lend,acl,acl_count,regions,first,entries>first,request,GH_RM_MAX_PAYLOAD,&length);
	if(!result)result=call(vm,lend?GH_MEM_LEND:GH_RM_MEM_SHARE,request,length,reply,sizeof(reply),&length);
	if(result){
		if(!__atomic_load_n(&vm->broken,__ATOMIC_ACQUIRE)){
			int restored=assign(vm,true);
			if(restored){free(request);free(regions);return restored;}
		}
		free(request);free(regions);
		return result;
	}
	if(length!=4||gh_get_le32(reply)==UINT32_MAX){free(request);free(regions);protocol_error(vm);return EPROTO;}
	vm->parcel=gh_get_le32(reply);
	vm->parcel_tracked=true;
	vm->parcel_accepted=vm->parcel_released=false;
	for(unsigned offset=first;offset<entries;offset+=512){
		unsigned count=MIN(entries-offset,512U);
		result=codec->encode_append(vm->parcel,regions+offset,count,offset+count==entries,
			request,GH_RM_MAX_PAYLOAD,&length);
		if(!result)result=call(vm,GH_RM_MEM_APPEND,request,length,NULL,0,NULL);
		if(result)break;
	}
	free(request);free(regions);
	if(result){
		vm->record.uncertain=true;break_vm(vm);
		return result;
	}
	return 0;
}

static int return_parcel(gh_vm*vm){
	if(vm->parcel_tracked){
		uint8_t request[8]={0};
		gh_put_le32(request,vm->parcel);
		int result=call(vm,GH_RM_MEM_RECLAIM,request,sizeof(request),NULL,0,NULL);
		if(result)return result;
		vm->parcel_tracked=false;
		vm->parcel_accepted=vm->parcel_released=false;
		result=assign(vm,true);
		if(result)return result;
		log_info("RM memory parcel reclaimed");
	}
	return 0;
}

static int reclaim_memory(void*backend){
	gh_vm*vm=backend;
	if(unavailable(vm))return EIO;
	if(vm->configured||__atomic_load_n(&vm->running,__ATOMIC_ACQUIRE))return EBUSY;
	int result=return_parcel(vm);
	if(result)return result;
	size_t released=vm->size;
	free_memory(vm);
	if(released)log_info("dedicated guest memory released: %zu bytes",released);
	return 0;
}

static bool wake_irq(unsigned irq,void*data){
	(void)irq;
	gh_resource*r=data;
	uintn_t flags=spinlock_lock_irqsave(&r->vm->cpu_lock);
	gh_cpu*cpu=r->label<GH_CPUS?r->vm->cpus[r->label]:NULL;
	if(cpu)complete(&cpu->ready);
	spinlock_unlock_irqrestore(&r->vm->cpu_lock,flags);
	return true;
}

static int clear_resources(gh_vm*vm){
	for(unsigned i=0;i<vm->resource_count;i++){
		gh_resource*r=&vm->resources[i];
		if(!r->mapped)continue;
		int result=vm->host->ops->irq_release(vm->host->data,&r->irq,wake_irq,r);
		if(result){break_vm(vm);return result;}
		r->mapped=false;
	}
	__atomic_store_n(&vm->resource_count,0,__ATOMIC_RELEASE);
	return 0;
}

static int resources(gh_vm*vm){
	uint8_t request[4]={0};
	uint8_t*reply=zalloc(4+44*GH_RESOURCES);
	if(!reply)return ENOMEM;
	gh_put_le16(request,vm->record.vmid);
	size_t length;
	int result=call(vm,GH_RM_VM_RESOURCES,request,sizeof(request),reply,4+44*GH_RESOURCES,&length);
	if(result)goto done;
	unsigned count=gh_get_le32(reply),cpus=0;
	uint64_t space=UINT64_MAX;
	bool extents=false;
	if(length<4||count>GH_RESOURCES||length!=4+(size_t)count*44){result=EPROTO;goto bad;}
	for(unsigned i=0;i<count;i++){
		uint8_t*p=reply+4+i*44;
		unsigned type=p[0],label=gh_get_le32(p+8);
		uint64_t cap=gh_get_le64(p+12);
		uint32_t virq=gh_get_le32(p+24);
		if(p[1]||!cap||cap==UINT64_MAX||(type>4&&type!=9&&type!=10)){result=EPROTO;goto bad;}
		for(unsigned j=0;j<i;j++)if(gh_get_le64(reply+4+j*44+12)==cap){result=EPROTO;goto bad;}
		if(type==4){
			if(label>=GH_CPUS||(cpus&BIT(label))||virq<32||
				(virq>1019&&virq<4096)||virq>=5120){result=EPROTO;goto bad;}
			for(unsigned j=0;j<i;j++)if(gh_get_le32(reply+4+j*44+24)==virq){result=EPROTO;goto bad;}
			cpus|=BIT(label);
		}
		if(type==10&&label==0){if(space!=UINT64_MAX){result=EPROTO;goto bad;}space=cap;}
		if(type==9)extents=true;
	}
	uintn_t flags=spinlock_lock_irqsave(&vm->cpu_lock);
	bool missing=vm->cpu_mask&~cpus;
	spinlock_unlock_irqrestore(&vm->cpu_lock,flags);
	if(!(cpus&1)||missing){result=EPROTO;goto bad;}
	for(unsigned i=0;i<count;i++){
		uint8_t*p=reply+4+i*44;
		unsigned type=p[0],label=gh_get_le32(p+8);
		uint64_t cap=gh_get_le64(p+12);
		uint32_t virq=gh_get_le32(p+24);
		log_debug("VM %u resource type=%u label=%u cap=0x%llx virq=%u",
			vm->record.vmid,type,label,(unsigned long long)cap,virq);
		gh_resource*r=&vm->resources[i];
		*r=(gh_resource){.vm=vm,.type=type,.label=label,.cap=cap};
		__atomic_store_n(&vm->resource_count,i+1,__ATOMIC_RELEASE);
	}
	if(extents){
		log_error("VM %u returned paged extents for a dedicated parcel",vm->record.vmid);
		result=ENOTSUP;
		break_vm(vm);
		goto done;
	}
	for(unsigned i=0;i<count;i++){
		gh_resource*r=&vm->resources[i];
		if(r->type==4){
			uint32_t virq=gh_get_le32(reply+4+i*44+24);
			result=vm->host->ops->irq_create(vm->host->data,virq,wake_irq,r,&r->irq);
			if(result)log_error("VM %u vCPU %u wake hwirq %u setup result=%d",vm->record.vmid,
				r->label,virq,result);
			else log_debug("VM %u vCPU %u wake hwirq %u setup result=0",vm->record.vmid,
				r->label,virq);
			if(result){if(result==EOWNERDEAD)break_vm(vm);goto done;}
			r->mapped=true;
		}
	}
	goto done;
bad:
	protocol_error(vm);
done:
	free(reply);
	return result;
}

static int validate_boot(gh_vm*vm,const virt_boot*boot){
	if(!vm->size||!vm->accessible||vm->configured||vm->parcel_tracked)return EBUSY;
	if((boot->address&(PAGE_SIZE-1))||boot->address>UINT64_MAX-vm->size||
		boot->address>=(UINT64_C(1)<<vm->ipa_bits)||vm->size>(UINT64_C(1)<<vm->ipa_bits)-boot->address||
		boot->entry<boot->address||boot->entry-boot->address>=vm->size||boot->entry&3||
		boot->dtb_offset>vm->size||boot->dtb_size>vm->size-boot->dtb_offset||
		boot->dtb_size<sizeof(struct fdt_header)||boot->dtb_size>2*1024*1024)return EINVAL;
	void*tree=malloc(boot->dtb_size);
	if(!tree)return ENOMEM;
	int result=copy_memory(vm,boot->dtb_offset,tree,boot->dtb_size,false);
	if(!result&&fdt_check_full(tree,boot->dtb_size))result=EINVAL;
	if(!result){
		int node=fdt_path_offset(tree,"/gunyah-vm-config/vcpus"),length;
		const char*affinity=node<0?NULL:fdt_getprop(tree,node,"affinity",&length);
		if(!affinity||length!=6||memcmp(affinity,"proxy",6))result=ENOTSUP;
		uint64_t base,size;
		node=fdt_path_offset(tree,"/gunyah-vm-config/memory");
		if(node<0||fdt_getprop_u64(tree,node,"base-address",0,&base)||base!=boot->address||
			fdt_getprop_u64(tree,node,"size-max",0,&size)||size!=vm->size)result=EINVAL;
		node=fdt_path_offset(tree,"/gunyah-vm-config");
		vm->default_entry=node>=0&&!fdt_getprop(tree,node,"kernel-entry-offset",NULL)&&
			!fdt_getprop(tree,node,"kernel-entry-segment",NULL);
	}
	free(tree);
	return result;
}

static int boot_vm(void*backend,const virt_boot*boot){
	gh_vm*vm=backend;
	if(unavailable(vm))return EIO;
	if(!vm->record.allocated)return ESHUTDOWN;
	int result=validate_boot(vm,boot);
	if(result)return result;
	result=set_status(vm,GH_VM_LOAD);
	if(result)return result;
	result=share_memory(vm,boot->lend);
	if(result)return result;
	uint8_t request[40]={0};
	size_t request_size=0;
	const gh_rm_codec*codec=vm->host->rm->codec?:&gh_rm_codec_common;
	result=codec->encode_config(vm->record.vmid,0,vm->parcel,0,0,
		boot->dtb_offset,boot->dtb_size,request,sizeof(request),&request_size);
	if(result)return result;
	log_info("VM %u CONFIG auth=0 parcel=0x%x image=0/0 dt=0x%llx/0x%llx",vm->record.vmid,vm->parcel,
		(unsigned long long)boot->dtb_offset,(unsigned long long)boot->dtb_size);
	result=call(vm,GH_RM_VM_CONFIG,request,request_size,NULL,0,NULL);
	if(result)return result;
	vm->configured=true;
	/* A refused INIT still requires RESET before final teardown. */
	vm->init_attempted=true;
	result=vm_call(vm,GH_RM_VM_INIT);
	if(!result)result=wait_status(vm,GH_VM_READY);
	if(result)return result;
	result=resources(vm);
	if(result)return result;
	uint8_t context[16]={0};
	gh_put_le16(context,vm->record.vmid);
	context[2]=1;
	gh_put_le64(context+8,boot->entry);
	result=call(vm,GH_RM_VM_BOOT_CONTEXT,context,sizeof(context),NULL,0,NULL);
	if(result==ENOTSUP&&boot->entry==boot->address&&vm->default_entry)result=0;
	else if(!result){
		context[2]=0;
		gh_put_le64(context+8,boot->address+boot->dtb_offset);
		result=call(vm,GH_RM_VM_BOOT_CONTEXT,context,sizeof(context),NULL,0,NULL);
	}
	if(result)return result;
	result=wait_status(vm,GH_VM_READY);
	if(result)return result;
	result=vm_call(vm,GH_RM_VM_START);
	if(!result){
		vm->started=true;
		vm->parcel_accepted=true;
		result=set_status(vm,GH_VM_RUNNING);
		if(result==ESHUTDOWN&&vm->record.status==GH_VM_EXITED)result=0;
	}
	return result;
}

static int halt_vm(void*backend){
	gh_vm*vm=backend;
	if(unavailable(vm))return EIO;
	if(!vm->started)return 0;
	uint8_t request[8]={0};
	gh_put_le16(request,vm->record.vmid);
	request[2]=1;
	gh_put_le32(request+4,3);
	int result=0;
	if(__atomic_load_n(&vm->running,__ATOMIC_ACQUIRE))result=call(vm,GH_RM_VM_STOP,request,sizeof(request),NULL,0,NULL);
	if(!result)result=wait_status(vm,GH_VM_EXITED);
	if(!result)__atomic_store_n(&vm->running,false,__ATOMIC_RELEASE);
	return result;
}

static int reset_vm(void*backend){
	gh_vm*vm=backend;
	if(unavailable(vm))return EIO;
	if(__atomic_load_n(&vm->running,__ATOMIC_ACQUIRE))return EBUSY;
	if(vm->configured){
		int result=0;
		if(vm->init_attempted){
			result=vm_call(vm,GH_RM_VM_RESET);
			if(!result)result=wait_status(vm,GH_VM_RESET);
			if(!result)vm->init_attempted=false;
		}
		if(result)return result;
		result=return_parcel(vm);
		if(result)return result;
		result=clear_resources(vm);
		if(result)return result;
		vm->configured=false;
		vm->init_attempted=false;
		vm->started=false;
	}
	uintn_t flags=spinlock_lock_irqsave(&vm->cpu_lock);
	for(unsigned i=0;i<GH_CPUS;i++)if(vm->cpus[i]){
		gh_cpu*cpu=vm->cpus[i];
		__atomic_store_n(&cpu->stopped,false,__ATOMIC_RELEASE);
		cpu->pending=cpu->completed=false;
		memzero(cpu->resume,sizeof(cpu->resume));
		completion_reinit(&cpu->ready);
	}
	spinlock_unlock_irqrestore(&vm->cpu_lock,flags);
	return 0;
}

int gh_vm_create_host(gh_host*host,unsigned ipa_bits,void**backend){
	if(!host||!backend||!host->initial_owners||!host->ops||!host->ops->assign||!host->ops->run||!host->ops->bell||
		!host->ops->irq_create||!host->ops->irq_release||ipa_bits<32||ipa_bits>48)return EINVAL;
	gh_vm*vm=zalloc(sizeof(*vm));
	if(!vm)return ENOMEM;
	vm->host=host;
	vm->ipa_bits=ipa_bits;
	spinlock_init(&vm->cpu_lock);
	host->rm->codec=host->legacy?&gh_rm_codec_legacy:&gh_rm_codec_common;
	__atomic_add_fetch(&host->refs,1,__ATOMIC_RELAXED);
	uint16_t self;
	int result=gh_rm_query_vmid(host->rm,&self);
	if(!result)vm->self_vmid=self;
	if(!result)result=gh_rm_vm_alloc(host->rm,&vm->record);
	if(result){
		if(vm->record.uncertain){break_vm(vm);return result;}
		gh_host_put(host);
		free(vm);
		return result;
	}
	mutex_lock_uninterruptible(&host->rm->lock);
	vm->record.owner=vm;
	vm->record.changed=changed;
	vm->record.memory_changed=memory_changed;
	if(vm->record.status<=1)vm->record.status=5;
	if(host->rm->poisoned||vm->record.uncertain){vm->record.uncertain=true;break_vm(vm);result=EIO;}
	mutex_unlock(&host->rm->lock);
	if(result)return result;
	*backend=vm;
	return 0;
}

static int shutdown_vm(void*backend){
	gh_vm*vm=backend;
	__atomic_store_n(&vm->quarantined,false,__ATOMIC_RELEASE);
	int result=halt_vm(vm);
	if(!result)result=reset_vm(vm);
	if(!result)result=reclaim_memory(vm);
	if(!result&&vm->record.allocated){
		unsigned id=vm->record.vmid;
		result=gh_rm_vm_dealloc(&vm->record);
		if(!result)log_info("VM %u deallocated",id);
	}
	if(result){
		__atomic_store_n(&vm->running,false,__ATOMIC_RELEASE);
		__atomic_store_n(&vm->quarantined,true,__ATOMIC_RELEASE);
		wake_all(vm);
		log_error("VM teardown quarantined: %s",strerror(result));
	}
	return result;
}

static int destroy_vm(void*backend){
	gh_vm*vm=backend;
	int result=shutdown_vm(vm);
	if(result)return result;
	gh_host_put(vm->host);
	free(vm);
	return 0;
}

static gh_resource*vcpu_resource(gh_cpu*cpu){
	for(unsigned i=0;i<cpu->vm->resource_count;i++){
		gh_resource*r=&cpu->vm->resources[i];
		if(r->type==4&&r->label==cpu->id)return r;
	}
	return NULL;
}

static int create_cpu(void*backend,unsigned id,void**out){
	gh_vm*vm=backend;
	if(unavailable(vm))return EIO;
	if(id>=GH_CPUS)return EINVAL;
	gh_cpu*cpu=zalloc(sizeof(*cpu));
	if(!cpu)return ENOMEM;
	cpu->vm=vm;
	cpu->id=id;
	completion_init(&cpu->ready,"gunyah-vcpu");
	if(vm->configured&&!vcpu_resource(cpu)){free(cpu);return ENODEV;}
	uintn_t flags=spinlock_lock_irqsave(&vm->cpu_lock);
	if(vm->cpu_mask&BIT(id)){
		spinlock_unlock_irqrestore(&vm->cpu_lock,flags);
		free(cpu);
		return EBUSY;
	}
	vm->cpu_mask|=BIT(id);
	vm->cpus[id]=cpu;
	spinlock_unlock_irqrestore(&vm->cpu_lock,flags);
	*out=cpu;
	return 0;
}

static void destroy_cpu(void*backend){
	gh_cpu*cpu=backend;
	uintn_t flags=spinlock_lock_irqsave(&cpu->vm->cpu_lock);
	cpu->vm->cpu_mask&=~BIT(cpu->id);
	cpu->vm->cpus[cpu->id]=NULL;
	spinlock_unlock_irqrestore(&cpu->vm->cpu_lock,flags);
	free(cpu);
}

static int complete_mmio(void*backend,uint64_t data,bool fault){
	gh_cpu*cpu=backend;
	uintn_t flags=spinlock_lock_irqsave(&cpu->vm->cpu_lock);
	int result=0;
	if(__atomic_load_n(&cpu->stopped,__ATOMIC_ACQUIRE)||!__atomic_load_n(&cpu->vm->running,__ATOMIC_ACQUIRE))result=ESHUTDOWN;
	else if(!cpu->pending||cpu->completed)result=EINVAL;
	else if(cpu->size<8&&data>=(UINT64_C(1)<<(cpu->size*8)))result=EINVAL;
	else{
		cpu->resume[0]=data;
		cpu->resume[1]=fault?2:0;
		cpu->completed=true;
	}
	spinlock_unlock_irqrestore(&cpu->vm->cpu_lock,flags);
	return result;
}

static int run_cpu(void*backend,unsigned budget,virt_exit*exit){
	gh_cpu*cpu=backend;
	gh_vm*vm=cpu->vm;
	if(budget)return ENOTSUP;
	if(unavailable(vm))return EIO;
	if(__atomic_load_n(&cpu->stopped,__ATOMIC_ACQUIRE)){exit->reason=VIRT_EXIT_CANCELLED;return 0;}
	if(!__atomic_load_n(&vm->running,__ATOMIC_ACQUIRE)){exit->reason=VIRT_EXIT_SHUTDOWN;return 0;}
	if(cpu->pending&&!cpu->completed)return EBUSY;
	gh_resource*r=vcpu_resource(cpu);
	if(!r)return ENODEV;
	gh_run_reply reply={0};
	int result=vm->host->ops->run(vm->host->data,r->cap,cpu->resume,&reply);
	if(!unavailable(vm)&&!__atomic_load_n(&vm->running,__ATOMIC_ACQUIRE)&&vm->record.status==GH_VM_EXITED){
		exit->reason=VIRT_EXIT_SHUTDOWN;
		return 0;
	}
	if(result==EAGAIN){exit->reason=VIRT_EXIT_INTERRUPT;return 0;}
	if(result)return result;
	cpu->pending=cpu->completed=false;
	memzero(cpu->resume,sizeof(cpu->resume));
	switch(reply.state){
		case 0:exit->reason=VIRT_EXIT_INTERRUPT;break;
		case 1:case 2:
			result=wait_for_completion_timeout(&cpu->ready,100);
			if(result&&result!=ETIMEDOUT)return result;
			exit->reason=VIRT_EXIT_WFI;
			break;
		case 3:exit->reason=VIRT_EXIT_INTERRUPT;break;
		case 4:case 5:{
			if (vm->host->legacy || !(vm->host->ops_mask & GH_ABI_MMIO))
				return ENOTSUP;
			uint64_t size=reply.data[1];
			if((size!=1&&size!=2&&size!=4&&size!=8)||reply.data[0]>UINT64_MAX-size){break_vm(vm);return EPROTO;}
			cpu->pending=true;
			cpu->size=size;
			exit->reason=VIRT_EXIT_MMIO_DATA;
			exit->mmio.address=reply.data[0];
			exit->mmio.data=reply.state==5?(size==8?reply.data[2]:reply.data[2]&((UINT64_C(1)<<(size*8))-1)):0;
			exit->mmio.size=size;
			exit->mmio.write=reply.state==5;
			break;
		}
		case 7:exit->reason=VIRT_EXIT_FAULT;break;
		case 0x100:
			__atomic_store_n(&vm->running,false,__ATOMIC_RELEASE);
			exit->reason=VIRT_EXIT_SHUTDOWN;
			break;
		default:break_vm(vm);return EPROTO;
	}
	return 0;
}

static void stop_cpu(void*backend){
	gh_cpu*cpu=backend;
	__atomic_store_n(&cpu->stopped,true,__ATOMIC_RELEASE);
	complete_all(&cpu->ready);
}

static int doorbell(void*backend,unsigned label,uint64_t flags){
	gh_vm*vm=backend;
	if(!vm->host->doorbells)return ENOTSUP;
	if(unavailable(vm))return EIO;
	if(!__atomic_load_n(&vm->running,__ATOMIC_ACQUIRE))return ESHUTDOWN;
	for(unsigned i=0;i<vm->resource_count;i++){
		gh_resource*r=&vm->resources[i];
		if(r->type==0&&r->label==label)return vm->host->ops->bell(vm->host->data,r->cap,flags);
	}
	return ENOENT;
}

/*
 * The RM owns the guest's address space, so this provider has no static
 * GIC, MMIO or RAM window of its own to promise: the caller describes
 * them in the DTB it boots. Only the ownership models and boot formats
 * below are guaranteed, and device types stay empty until RM resource
 * discovery can confirm a window.
 */
static const char*const gunyah_memory_models[]={"host","shared","lent"};
static const char*const gunyah_boot_formats[]={"image","raw"};
static virt_platform gunyah_platform={
	.architecture="arm64",
	.provider="gunyah",
	.max_vcpus=GH_CPUS,
	.min_ipa_bits=32,
	.max_ipa_bits=48,
	.max_memory_size=GH_CHUNK_SIZE*GH_CHUNKS,
	.run_model="proxy",
	.page_size=PAGE_SIZE,
	.allocation_alignment=PAGE_SIZE<<9,
	.image_alignment=PAGE_SIZE<<9,
	.dtb_capacity=1ULL<<20,
	.ram_base_min=0x40000000,
	.ram_base_max=0x1000000000ULL-GH_CHUNK_SIZE*GH_CHUNKS,
	.ram_base_default=0x40000000,
	.ram_alignment=PAGE_SIZE<<9,
	.shared_alignment=PAGE_SIZE<<9,
	.shared_min_size=PAGE_SIZE<<9,
	.shared_max_size=GH_CHUNK_SIZE*GH_CHUNKS,
	.strict_shared_dma=true,
	.max_devices=64,
	.gic={.version=0},
	.spi_first=32,.spi_count=224,
	.psci_conduit="hvc",
	.timer_ppis={29,30,27,26},
	.timer_flags={4,4,4,4},
	.memory_models=gunyah_memory_models,.memory_models_count=3,
	.default_memory_model="host",
	.boot_formats=gunyah_boot_formats,.boot_formats_count=2,
};
REGISTER_VIRT_PLATFORM(gunyah,gunyah_platform);

static int probe_kind(virt_engine_kind kind,virt_engine_info*info){
	gh_host*host=gh_host_get(kind);
	if(!host)return ENODEV;
	uint64_t counter=arm_read_cntfrq();
	gunyah_platform.counter_hz=counter?counter:1;
	*info=(virt_engine_info){.platform=&gunyah_platform,.architecture=VIRT_ARCH_ARM64,.run_model=VIRT_RUN_PROXY,
		.capabilities=VIRT_CAP_IMAGE_BOOT|VIRT_CAP_DEDICATED_MEMORY|
			((host->ops_mask&GH_ABI_BELL)?VIRT_CAP_DOORBELL:0)|
			((host->ops_mask&GH_ABI_SHARE)?VIRT_CAP_MEMORY_SHARE:0)|
			((host->ops_mask&GH_ABI_LEND)?VIRT_CAP_MEMORY_LEND:0)|
			((host->ops_mask&GH_ABI_MMIO)?VIRT_CAP_MMIO_COMPLETION:0),
		.max_vcpus=GH_CPUS,.min_ipa_bits=32,.max_ipa_bits=48,.max_memory_size=GH_CHUNK_SIZE*GH_CHUNKS};
	gh_host_put(host);
	return 0;
}

static int probe_any(virt_engine_info*info){return probe_kind(VIRT_ENGINE_AUTO,info);}
static int probe_modern(virt_engine_info*info){return probe_kind(VIRT_ENGINE_GUNYAH_UPSTREAM,info);}
static int probe_legacy(virt_engine_info*info){return probe_kind(VIRT_ENGINE_GUNYAH_DOWNSTREAM,info);}

static int create_kind(virt_engine_kind kind,virt_memory_view*memory,void**out){
	gh_host*host=gh_host_get(kind);
	if(!host)return ENODEV;
	int result=gh_vm_create_host(host,virt_memory_view_ipa_bits(memory),out);
	gh_host_put(host);
	return result;
}

static int create_any(virt_memory_view*memory,void**out){return create_kind(VIRT_ENGINE_AUTO,memory,out);}
static int create_modern(virt_memory_view*memory,void**out){return create_kind(VIRT_ENGINE_GUNYAH_UPSTREAM,memory,out);}
static int create_legacy(virt_memory_view*memory,void**out){return create_kind(VIRT_ENGINE_GUNYAH_DOWNSTREAM,memory,out);}

#define GH_OPS(_probe,_create) { \
	.probe=_probe,.create_vm=_create,.destroy_vm=destroy_vm,.create_vcpu=create_cpu,.destroy_vcpu=destroy_cpu, \
	.run=run_cpu,.stop=stop_cpu,.alloc_memory=alloc_memory,.copy_memory=copy_memory,.boot=boot_vm, \
	.halt_vm=halt_vm,.reset_vm=reset_vm,.reclaim_memory=reclaim_memory,.complete_mmio=complete_mmio,.doorbell=doorbell,.shutdown_vm=shutdown_vm, \
}

const virt_engine_ops gh_engine_ops=GH_OPS(probe_any,create_any);
static const virt_engine_ops modern_ops=GH_OPS(probe_modern,create_modern);
static const virt_engine_ops legacy_ops=GH_OPS(probe_legacy,create_legacy);
static const virt_engine modern_engine={.name="gunyah",.kind=VIRT_ENGINE_GUNYAH_UPSTREAM,.priority=60,.ops=&modern_ops};
static const virt_engine legacy_engine={.name="gunyah-legacy",.kind=VIRT_ENGINE_GUNYAH_DOWNSTREAM,.priority=60,.ops=&legacy_ops};
REGISTER_VIRT_ENGINE(modern_engine);
REGISTER_VIRT_ENGINE(legacy_engine);
