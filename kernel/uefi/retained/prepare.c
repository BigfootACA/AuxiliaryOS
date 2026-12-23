/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"retained-private.h"
#include"../execution/service-time.h"
#include<kernel/firmware/efi-variable.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/pinned-range.h>
#include<kernel/mm/cache.h>
#include<kernel/mm/page.h>
#include<kernel/mm/memory.h>
#include<kernel/mm/fault.h>
#include<kernel/core/log.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

extern const uint8_t efi_retained_blob_start[],efi_retained_blob_end[];

static const efi_retained_image_header*image_header(void){
	const efi_retained_image_header*header=(const void*)efi_retained_blob_start;
	size_t bytes=efi_retained_blob_end-efi_retained_blob_start;
	if(
		bytes<sizeof(*header)||header->signature!=EFI_RETAINED_IMAGE_SIGNATURE||header->bytes!=bytes||
		header->methods!=EFI_RETAINED_METHOD_COUNT||bytes>65536||bytes%PAGE_SIZE||header->code_bytes%PAGE_SIZE||
		header->code_bytes>bytes||header->wrappers<sizeof(*header)||header->wrappers>header->code_bytes||
		EFI_RETAINED_METHOD_COUNT*EFI_RETAINED_WRAPPER_SIZE>header->code_bytes-header->wrappers||
		EFI_RETAINED_CODE_VECTORS_OFFSET+EFI_RETAINED_PAGE_SIZE>header->code_bytes||
		header->dispatch_state!=header->code_bytes||header->dispatch_state>bytes-EFI_RETAINED_DISPATCH_STATE_BYTES||
		header->dispatcher>=header->code_bytes||(header->dispatcher&3)
	)return NULL;
	return header;
}

void efi_retained_fault_sync(efi_retained_runtime*runtime){
	if(!runtime||!runtime->image||!runtime->state)return;
	uint8_t*page=(uint8_t*)mm_pinned_data(runtime->image)+EFI_RETAINED_CODE_VECTORS_OFFSET;
	*(uint64_t*)(page+EFI_RETAINED_VECTOR_RESET_OFFSET)=runtime->state->fault.reset;
	*(uint64_t*)(page+EFI_RETAINED_VECTOR_COLD_RESET_OFFSET)=runtime->state->fault.cold_reset;
	*(uint64_t*)(page+EFI_RETAINED_VECTOR_PARK_OFFSET)=runtime->state->fault.park;
	cache_wb_data(page,EFI_RETAINED_PAGE_SIZE);
}

static mm_pinned_region*retained_alloc_order(unsigned order){
	if(order>=MAX_ORDER)EPRET(EINVAL);
	mm_pinned_region*region=mm_pinned_alloc(order);
	if(region)return region;
	size_t pages=UL(1)<<order;
	mm_page_range_request request={
		.pages=pages,
		.minimum=VIRT_USER_START,
		.maximum=VIRT_USER_END-1,
		.alignment_pages=pages,
		.policy=MM_PAGE_RANGE_FIRST,
	};
	return mm_pinned_alloc_range_compact_any(&request);
}

efi_retained_runtime*efi_retained_create_range(uintn_t minimum,uintn_t maximum){
	const efi_retained_image_header*header=image_header();
	if(!header)EPRET(ENOEXEC);
	if(minimum<VIRT_USER_START||maximum>=VIRT_USER_END||minimum>maximum)EPRET(EINVAL);
	efi_retained_runtime*runtime=zalloc(sizeof(*runtime));
	if(!runtime){
		log_warn("EFI retained Runtime allocation failed: runtime descriptor");
		return NULL;
	}
	size_t data_pages=round_up(sizeof(efi_retained_state)+PAGE_SIZE,PAGE_SIZE)/PAGE_SIZE;
	mm_page_range_request data_request={
		.pages=data_pages,
		.minimum=minimum,
		.maximum=maximum,
		.alignment_pages=1,
		.policy=MM_PAGE_RANGE_FIRST,
	};
	runtime->data=mm_pinned_alloc_range_compact_any(&data_request);
	if(!runtime->data){
		int error=errno;
		log_warn("EFI retained Runtime allocation failed: data pages %zu, compact error %d, free %zu/%zu",
			data_pages,error,mm_page_free_count(),mm_page_total_count());
		goto fail;
	}
	unsigned image_order=0;
	while(image_order<MAX_ORDER&&((size_t)PAGE_SIZE<<image_order)<header->bytes)image_order++;
	if(image_order<MAX_ORDER)runtime->image=retained_alloc_order(image_order);
	if(runtime->image){
		runtime->code=mm_pinned_slice(runtime->image,0,header->code_bytes);
		runtime->dispatch=mm_pinned_slice(
			runtime->image,header->code_bytes,mm_pinned_size(runtime->image)-header->code_bytes
		);
	}
#if defined(CONFIG_SELFTEST)
	runtime->thunks=retained_alloc_order(0);
#endif
	if(!runtime->image||!runtime->code||!runtime->dispatch){
		log_warn("EFI retained Runtime allocation failed: image order %u, image=%u code=%u dispatch=%u",
			image_order,runtime->image!=NULL,runtime->code!=NULL,runtime->dispatch!=NULL);
		goto fail;
	}
#if defined(CONFIG_SELFTEST)
	if(!runtime->thunks){
		log_warn("EFI retained Runtime allocation failed: test thunk page");
		goto fail;
	}
#endif
	for(size_t i=0;i<EFI_RETAINED_VARIABLE_BLOCK_COUNT;i++)
		if(!(runtime->variable_blocks[i]=retained_alloc_order(EFI_RETAINED_VARIABLE_BLOCK_ORDER))){
			log_warn("EFI retained Runtime allocation failed: variable block %zu of %u",
				i,EFI_RETAINED_VARIABLE_BLOCK_COUNT);
			goto fail;
		}
	runtime->state=mm_pinned_data(runtime->data);
	runtime->state->physical=mm_pinned_phys(runtime->data);
	runtime->state->code=mm_pinned_phys(runtime->code);
	runtime->state->code_bytes=mm_pinned_size(runtime->code);
	runtime->state->dispatch=mm_pinned_phys(runtime->dispatch);
	runtime->state->dispatch_bytes=mm_pinned_size(runtime->dispatch);
	runtime->state->dispatch_state=mm_pinned_phys(runtime->image)+header->dispatch_state;
	runtime->state->wrappers=mm_pinned_phys(runtime->code)+header->wrappers;
	runtime->state->stub_stride=16;
	runtime->state->stub_runtime_offset=0;
	for(size_t i=0;i<EFI_RETAINED_VARIABLE_PAGE_COUNT;i++){
		size_t block=i/EFI_RETAINED_VARIABLE_BLOCK_PAGES;
		size_t page=i%EFI_RETAINED_VARIABLE_BLOCK_PAGES;
		runtime->state->variable_pages[i]=mm_pinned_phys(runtime->variable_blocks[block])+page*PAGE_SIZE;
		runtime->variable_kernel_pages[i]=(uintn_t)mm_pinned_data(runtime->variable_blocks[block])+page*PAGE_SIZE;
	}
	runtime->dispatcher=header->dispatcher;
	memcpy(mm_pinned_data(runtime->image),efi_retained_blob_start,header->bytes);
	uint64_t*vector_state=(void*)(mm_pinned_data(runtime->image)+EFI_RETAINED_CODE_VECTORS_OFFSET+
		EFI_RETAINED_VECTOR_STATE_OFFSET);
	*vector_state=mm_pinned_phys(runtime->data);
	uint64_t*dispatch_state=(void*)(mm_pinned_data(runtime->image)+header->dispatch_state);
	*dispatch_state=mm_pinned_phys(runtime->data);
	cache_wb_data(mm_pinned_data(runtime->image),mm_pinned_size(runtime->image));
#if defined(CONFIG_SELFTEST)
	cache_wb_data(mm_pinned_data(runtime->thunks),mm_pinned_size(runtime->thunks));
#endif
	memory_map_flags flags={.num=MEM_FLAG_ROX};
	runtime->code_alias=vmap_phys(mm_pinned_phys(runtime->code),mm_pinned_size(runtime->code),MEM_KERNEL,flags);
	if(!runtime->code_alias)goto fail;
	cache_inv_ins(runtime->code_alias,mm_pinned_size(runtime->code));
	return runtime;
fail:
	efi_retained_destroy(runtime);
	EPRET(ENOMEM);
}

efi_retained_runtime*efi_retained_create(void){
	return efi_retained_create_range(VIRT_USER_START,VIRT_USER_END-1);
}

void efi_retained_destroy(efi_retained_runtime*runtime){
	if(!runtime)return;
	if(runtime->code_alias)vfree(runtime->code_alias);
	for(size_t i=0;i<EFI_RETAINED_VARIABLE_BLOCK_COUNT;i++)mm_pinned_unref(runtime->variable_blocks[i]);
	mm_pinned_unref(runtime->data);
#if defined(CONFIG_SELFTEST)
	mm_pinned_unref(runtime->thunks);
#endif
	mm_pinned_unref(runtime->dispatch);
	mm_pinned_unref(runtime->code);
	mm_pinned_unref(runtime->image);
	free(runtime);
}

static void snapshot_variable_write(efi_retained_runtime*runtime,size_t offset,const void*source,size_t bytes){
	const uint8_t*input=source;
	while(bytes){
		size_t index=offset/EFI_RETAINED_PAGE_SIZE;
		size_t page_offset=offset%EFI_RETAINED_PAGE_SIZE;
		size_t count=MIN(bytes,EFI_RETAINED_PAGE_SIZE-page_offset);
		size_t block=index/EFI_RETAINED_VARIABLE_BLOCK_PAGES;
		size_t page=index%EFI_RETAINED_VARIABLE_BLOCK_PAGES;
		memcpy((uint8_t*)mm_pinned_data(runtime->variable_blocks[block])+page*PAGE_SIZE+page_offset,input,count);
		offset+=count;
		input+=count;
		bytes-=count;
	}
}

static void snapshot_variable_read(efi_retained_runtime*runtime,void*destination,size_t offset,size_t bytes){
	uint8_t*output=destination;
	while(bytes){
		size_t index=offset/EFI_RETAINED_PAGE_SIZE;
		size_t page_offset=offset%EFI_RETAINED_PAGE_SIZE;
		size_t count=MIN(bytes,EFI_RETAINED_PAGE_SIZE-page_offset);
		memcpy(output,(void*)(runtime->variable_kernel_pages[index]+page_offset),count);
		offset+=count;
		output+=count;
		bytes-=count;
	}
}

static void snapshot_variable_flush(efi_retained_runtime*runtime,size_t offset,size_t bytes){
	while(bytes){
		size_t index=offset/EFI_RETAINED_PAGE_SIZE;
		size_t page_offset=offset%EFI_RETAINED_PAGE_SIZE;
		size_t count=MIN(bytes,EFI_RETAINED_PAGE_SIZE-page_offset);
		cache_wb_data((void*)(runtime->variable_kernel_pages[index]+page_offset),count);
		offset+=count;
		bytes-=count;
	}
}

static efi_status snapshot_variable(const efi_variable_item*item,void*context){
	efi_retained_runtime*runtime=context;
	efi_retained_state*state=runtime->state;
	size_t name=0;
	while(name<EFI_RETAINED_NAME_CHARACTERS&&item->name[name])name++;
	if(name==EFI_RETAINED_NAME_CHARACTERS||item->len>EFI_RETAINED_VARIABLE_MAX)return EFI_DEVICE_ERROR;
	size_t name_size=(name+1)*sizeof(char16);
	size_t bytes=round_up(sizeof(efi_retained_variable)+name_size+item->len,sizeof(uint64_t));
	if(state->variable_bytes>EFI_RETAINED_VARIABLE_BYTES||bytes>EFI_RETAINED_VARIABLE_BYTES-state->variable_bytes)return EFI_OUT_OF_RESOURCES;
	efi_retained_variable record={
		.guid=item->guid,
		.attributes=item->attrs,
		.name_bytes=name_size,
		.data_bytes=item->len,
		.record_bytes=bytes,
	};
	snapshot_variable_write(runtime,state->variable_bytes,&record,sizeof(record));
	snapshot_variable_write(runtime,state->variable_bytes+sizeof(record),item->name,name_size);
	snapshot_variable_write(runtime,state->variable_bytes+sizeof(record)+name_size,item->data,item->len);
	state->variable_bytes+=bytes;
	return EFI_SUCCESS;
}

efi_status efi_retained_refresh(efi_retained_runtime*runtime,efi_domain*domain,efi_clock_counter source){
	if(
		!runtime||!domain||(runtime->state->phase!=EFI_RETAINED_BOOT_SERVICES&&runtime->state->phase!=EFI_RETAINED_EXITING)||
		!efi_clock_counter_valid(source)
	)return EFI_INVALID_PARAMETER;
	efi_retained_state*state=runtime->state;
	state->variable_bytes=0;
	efi_status status=efi_variable_snapshot_runtime(domain,snapshot_variable,runtime,&state->variable_storage_used);
	if(status!=EFI_SUCCESS){
		state->variable_bytes=0;
		return status;
	}
	efi_service_time_snapshot(&state->clock,source);
	return EFI_SUCCESS;
}

efi_status efi_retained_rewrite_variable(efi_retained_runtime*runtime,const efi_guid*guid,const char16*name,
	const void*data,size_t size){
	if(!runtime||!runtime->state||!guid||!name||!data)return EFI_INVALID_PARAMETER;
	efi_retained_state*state=runtime->state;
	if(state->variable_bytes>EFI_RETAINED_VARIABLE_BYTES||
		state->variable_bytes%sizeof(uint64_t))return EFI_DEVICE_ERROR;
	size_t name_characters=0;
	while(name_characters<EFI_RETAINED_NAME_CHARACTERS&&name[name_characters])name_characters++;
	if(name_characters==EFI_RETAINED_NAME_CHARACTERS)return EFI_INVALID_PARAMETER;
	size_t name_size=(name_characters+1)*sizeof(char16);
	char16 record_name[EFI_RETAINED_NAME_CHARACTERS];
	if(name_size>sizeof(record_name))return EFI_INVALID_PARAMETER;
	for(size_t at=0;at+sizeof(efi_retained_variable)<=state->variable_bytes;){
		efi_retained_variable record;
		snapshot_variable_read(runtime,&record,at,sizeof(record));
		size_t remaining=state->variable_bytes-at;
		if(
			record.record_bytes<sizeof(record)||record.record_bytes>remaining||
			record.name_bytes>record.record_bytes-sizeof(record)||
			record.data_bytes>record.record_bytes-sizeof(record)-record.name_bytes||
			record.name_bytes>sizeof(record_name)
		)break;
		if(!memcmp(&record.guid,guid,sizeof(*guid))&&record.name_bytes==name_size){
			snapshot_variable_read(runtime,record_name,at+sizeof(record),record.name_bytes);
			if(!memcmp(record_name,name,name_size)){
				if(record.data_bytes!=size)return EFI_BAD_BUFFER_SIZE;
				snapshot_variable_write(runtime,at+sizeof(record)+name_size,data,size);
				snapshot_variable_flush(runtime,at+sizeof(record)+name_size,size);
				return EFI_SUCCESS;
			}
		}
		at+=record.record_bytes;
	}
	return EFI_NOT_FOUND;
}

uintn_t efi_retained_wrapper(efi_retained_runtime*runtime,efi_retained_method method){
	if(!runtime||method>=EFI_RETAINED_METHOD_COUNT)return 0;
	return runtime->state->wrappers+method*EFI_RETAINED_WRAPPER_SIZE;
}

uintn_t efi_retained_vectors(efi_retained_runtime*runtime){
	return runtime?mm_pinned_phys(runtime->code)+EFI_RETAINED_CODE_VECTORS_OFFSET+
		EFI_RETAINED_VECTOR_TABLE_OFFSET:0;
}

#if defined(CONFIG_SELFTEST)
efi_status efi_retained_invoke(
	efi_retained_runtime*runtime,efi_retained_method method,uintn_t a0,uintn_t a1,uintn_t a2,uintn_t a3,uintn_t a4
){
	if(!runtime||!runtime->code_alias)return EFI_INVALID_PARAMETER;
	/* The in-kernel selftests execute through the kernel's page table. */
	uint64_t variable_pages[EFI_RETAINED_VARIABLE_PAGE_COUNT];
	bool variable_read=method==EFI_RETAINED_GET_VARIABLE||method==EFI_RETAINED_NEXT_VARIABLE;
	if(variable_read)for(size_t i=0;i<EFI_RETAINED_VARIABLE_PAGE_COUNT;i++){
		variable_pages[i]=runtime->state->variable_pages[i];
		runtime->state->variable_pages[i]=runtime->variable_kernel_pages[i];
	}
	typeof(efi_retained_dispatch)*entry=runtime->code_alias+runtime->dispatcher;
	efi_status status=entry(a0,a1,a2,a3,a4,0,method,runtime->state);
	if(variable_read)for(size_t i=0;i<EFI_RETAINED_VARIABLE_PAGE_COUNT;i++)
		runtime->state->variable_pages[i]=variable_pages[i];
	if(
		method==EFI_RETAINED_SET_VIRTUAL_MAP&&status==EFI_NO_MAPPING&&
		runtime->state->reason==EFI_RETAINED_REASON_RTCODE_RTDATA_OFFSET
	)log_warn(
		"EFI retained Runtime: RtCode/RtData virtual offset mismatch (code=%#llx dispatch=%#llx proposed_code=%#llx proposed_dispatch=%#llx)",
		(unsigned long long)runtime->state->code,
		(unsigned long long)runtime->state->dispatch_state,
		(unsigned long long)runtime->state->diagnostic.code_virtual,
		(unsigned long long)runtime->state->diagnostic.dispatch_virtual
	);
	return status;
}
#endif
