/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Windows kernel errata for this platform, applied through winload.
 *
 * What Qualcomm's KernelErrataPatcherLib does from an ExitBootServices
 * hook: the caller of ExitBootServices is winload's
 * OslFwpKernelSetupPhase1. Winload's own ACTLR_EL1 accesses are removed,
 * and its call into OslArm64TransferToKernel is redirected to a copy of
 * efi_nt_errata_blob placed right before that function; the blob patches
 * every loaded kernel module and falls into it. See nt-errata.S.
 */

#define TAG "efi-errata"
#include"../execution-private.h"
#include"../../domain/domain-private.h"
#include"../../domain/memory-arena.h"
#include<kernel/mm/cache.h>

#define PE_DOS_SIGNATURE 0x5A4DU
#define PE_NT_SIGNATURE 0x00004550U
#define PE_NT_OFFSET 0x3CU
#define PE_SIZE_OF_IMAGE 0x50U
/* Words holding NumberOfSections and SizeOfOptionalHeader in their high halves. */
#define PE_FILE_SECTIONS 0x04U
#define PE_FILE_OPTIONAL 0x12U
#define PE_OPTIONAL_HEADER 0x18U
#define PE_SECTION_SIZE 40U
#define PE_SECTION_VIRTUAL_SIZE 8U
#define PE_SECTION_VIRTUAL_ADDRESS 12U
#define PE_SECTION_FLAGS 36U
#define PE_SECTION_EXECUTE UINT32_C(0x20000000)
/* How far below the call site winload's headers may be. */
#define WINLOAD_SEARCH (16U*1024U*1024U)
/* How far beyond the function the call into it may be. */
#define CALL_SEARCH 0x300000U
#define TEXT_START 0xC00U
#define INSN_MRS_ACTLR UINT32_C(0xD5381020)
#define INSN_MSR_ACTLR UINT32_C(0xD5181020)
#define INSN_MOVZ_ZERO UINT32_C(0xD2800000)
#define INSN_NOP UINT32_C(0xD503201F)

extern const uint8_t efi_nt_errata_blob[];
extern const uint8_t efi_nt_errata_blob_end[];

/* OslArm64TransferToKernel's offset from winload's .text by release, and the
 * instruction after the one call to it. */
static const struct{
	const char*release;
	uint32_t offset;
	uint32_t next;
}transfers[]={
	{"bromine",0x8D0,0x52800014},
	{"selenium",0x850,0xD2800002},
	{"germanium",0x480,0xD2800002},
	{"earlier",0x400,0xD2800002},
};

typedef struct winload{
	uint64_t base;
	uint64_t size;
	uint32_t nt;
	uint64_t arena;
	uint64_t arena_size;
	uint8_t*data;
}winload;

static void*at(const winload*image,uint64_t address,uint64_t size){
	if(address<image->arena||address-image->arena>image->arena_size||size>image->arena_size-(address-image->arena))return NULL;
	return image->data+(address-image->arena);
}

static bool read32(const winload*image,uint64_t address,uint32_t*value){
	const void*p=at(image,address,sizeof(*value));
	if(p)memcpy(value,p,sizeof(*value));
	return p!=NULL;
}

static void write32(const winload*image,uint64_t address,uint32_t value){
	void*p=at(image,address,sizeof(value));
	memcpy(p,&value,sizeof(value));
	cache_inv_ins(p,sizeof(value));
}

static bool locate(winload*image,uint64_t caller){
	uint32_t value,nt;
	for(uint64_t page=caller&~(uint64_t)(PAGE_SIZE-1);caller-page<WINLOAD_SEARCH&&page>=image->arena;page-=PAGE_SIZE){
		if(!read32(image,page,&value)||(value&0xffffU)!=PE_DOS_SIGNATURE)continue;
		if(!read32(image,page+PE_NT_OFFSET,&nt)||nt>PAGE_SIZE||!read32(image,page+nt,&value)||value!=PE_NT_SIGNATURE)continue;
		if(!read32(image,page+nt+PE_SIZE_OF_IMAGE,&value)||page+value<=caller||!at(image,page,value))continue;
		image->base=page,image->size=value,image->nt=nt;
		return true;
	}
	return false;
}

static unsigned patch_actlr_range(const winload*image,uint64_t start,uint64_t end){
	unsigned count=0;
	for(uint64_t address=start;address+sizeof(uint32_t)<=end;address+=sizeof(uint32_t)){
		uint32_t insn;
		if(!read32(image,address,&insn))break;
		if((insn&~UINT32_C(0x1f))==INSN_MRS_ACTLR)write32(image,address,INSN_MOVZ_ZERO|(insn&0x1f));
		else if((insn&~UINT32_C(0x1f))==INSN_MSR_ACTLR)write32(image,address,INSN_NOP);
		else continue;
		count++;
	}
	return count;
}

/* Winload's own ACTLR_EL1 accesses, in its executable sections only. */
static unsigned patch_actlr(const winload*image){
	uint32_t header,optional;
	unsigned count=0;
	if(!read32(image,image->base+image->nt+PE_FILE_SECTIONS,&header)||!read32(image,image->base+image->nt+PE_FILE_OPTIONAL,&optional))return 0;
	uint64_t table=image->base+image->nt+PE_OPTIONAL_HEADER+(optional>>16);
	for(unsigned i=0;i<(header>>16);i++){
		uint32_t size,address,flags;
		uint64_t section=table+i*PE_SECTION_SIZE;
		if(!read32(image,section+PE_SECTION_VIRTUAL_SIZE,&size)||!read32(image,section+PE_SECTION_VIRTUAL_ADDRESS,&address)||
			!read32(image,section+PE_SECTION_FLAGS,&flags))break;
		if(!(flags&PE_SECTION_EXECUTE)||address>=image->size)continue;
		count+=patch_actlr_range(image,image->base+address,image->base+MIN((uint64_t)address+size,image->size));
	}
	return count;
}

static uint32_t branch_link(uint64_t from,uint64_t to){
	return UINT32_C(0x94000000)|((uint32_t)((int64_t)(to-from)/4)&UINT32_C(0x3FFFFFF));
}

static const char*redirect_transfer(const winload*image){
	size_t blob=(size_t)(efi_nt_errata_blob_end-efi_nt_errata_blob);
	for(size_t i=0;i<ARRAY_SIZE(transfers);i++){
		uint64_t function=image->base+TEXT_START+transfers[i].offset;
		uint64_t end=MIN(function+CALL_SEARCH,image->base+image->size-sizeof(uint32_t));
		for(uint64_t call=function;call<end;call+=sizeof(uint32_t)){
			uint32_t insn,next;
			if(!read32(image,call,&insn)||insn!=branch_link(call,function))continue;
			if(!read32(image,call+sizeof(insn),&next)||next!=transfers[i].next)continue;
			uint64_t copy=function-blob;
			void*target=at(image,copy,blob);
			if(copy<image->base||!target)return NULL;
			memcpy(target,efi_nt_errata_blob,blob);
			cache_inv_ins(target,blob);
			write32(image,call,branch_link(call,copy));
			return transfers[i].release;
		}
	}
	return NULL;
}

void efi_nt_errata_patch(efi_execution*image,uint64_t caller){
	efi_domain*domain=image->domain;
	if(image->nt_errata)return;
	image->nt_errata=true;
	efi_arena_view view;
	mutex_lock_uninterruptible(&domain->lock);
	/* The loader image is one allocation, inside one arena. */
	if(!efi_arena_find_locked(domain,caller,&view)){
		mutex_unlock(&domain->lock);
		log_warn("Runtime %llu: ExitBootServices caller %#llx is outside Runtime memory",
			(unsigned long long)domain->id,(unsigned long long)caller);
		return;
	}
	winload loader={
		.arena=mm_pinned_phys(view.memory),
		.arena_size=mm_pinned_size(view.memory),
		.data=mm_pinned_data(view.memory),
	};
	if(!locate(&loader,caller)){
		mutex_unlock(&domain->lock);
		log_warn("Runtime %llu: no loader image below ExitBootServices caller %#llx",
			(unsigned long long)domain->id,(unsigned long long)caller);
		return;
	}
	/* Only a loader with the Windows transfer is touched at all. */
	const char*release=redirect_transfer(&loader);
	unsigned actlr=release?patch_actlr(&loader):0;
	/* Derived views of these pages, such as patched shadows, are stale. */
	efi_domain_memory_reused_locked(domain,loader.base,loader.size/PAGE_SIZE);
	mutex_unlock(&domain->lock);
	if(release)log_info("Runtime %llu: kernel errata patched (%s loader)",(unsigned long long)domain->id,release);
	else log_warn("Runtime %llu: kernel errata not patched: unknown loader transfer layout",(unsigned long long)domain->id);
	log_verb("Runtime %llu: loader at %#llx, %u ACTLR_EL1 accesses patched",
		(unsigned long long)domain->id,(unsigned long long)loader.base,actlr);
}
