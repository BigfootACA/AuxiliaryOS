/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * EFI_CPU_ARCH_PROTOCOL for loaders that manage their own DMA buffers, such
 * as the Windows boot debugger: SetMemoryAttributes changes the memory type
 * of pages the Runtime allocated, FlushDataCache maintains the data cache
 * over the Runtime's memory. Interrupts, timers and CPU initialization stay
 * with the host, so those methods are unsupported.
 */

#include"cpu-arch-private.h"
#include<kernel/mm/cache.h>
#include<kernel/mm/memory.h>

static void destroy(efi_domain*domain,void*data){
	efi_cpu_arch_state*state=data;
	if(state->handle)efi_protocol_remove_handle(domain,state->handle);
	if(state->backing)(void)efi_domain_free_owned(domain,state->backing,1);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

/* The data cache line the CPU maintains, and the writeback granule a DMA
 * buffer must be aligned to so no line straddles it and its neighbors. */
static uint32_t data_line(void){
#if defined(__aarch64__)
	uint64_t ctr;
	asm volatile("mrs %0,ctr_el0":"=r"(ctr));
	return UINT32_C(4)<<((ctr>>16)&0xf);
#else
	return 64;
#endif
}

static uint32_t writeback_granule(void){
#if defined(__aarch64__)
	uint64_t ctr;
	asm volatile("mrs %0,ctr_el0":"=r"(ctr));
	unsigned cwg=(ctr>>24)&0xf;
	/* Zero means no information: the architectural maximum of 2 KiB. */
	return cwg?UINT32_C(4)<<cwg:UINT32_C(2048);
#else
	return 64;
#endif
}

static int create(efi_domain*domain,void**data){
	efi_cpu_arch_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_CPU_ARCH,EFI_CPU_ARCH_METHOD_COUNT,&state->stubs);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->backing);
	if(status!=EFI_SUCCESS)goto fail;
#define STUB(method) (state->stubs+(method)*EFI_PROVIDER_STUB_SIZE)
	const efi_cpu_arch_protocol protocol={
		.flush_data_cache=(efi_cpu_flush_data_cache)STUB(EFI_CPU_ARCH_FLUSH_DATA_CACHE),
		.enable_interrupt=(efi_cpu_enable_interrupt)STUB(EFI_CPU_ARCH_ENABLE_INTERRUPT),
		.disable_interrupt=(efi_cpu_disable_interrupt)STUB(EFI_CPU_ARCH_DISABLE_INTERRUPT),
		.get_interrupt_state=(efi_cpu_get_interrupt_state)STUB(EFI_CPU_ARCH_GET_INTERRUPT_STATE),
		.init=(efi_cpu_init_fn)STUB(EFI_CPU_ARCH_INIT),
		.register_interrupt_handler=(efi_cpu_register_interrupt_handler)STUB(EFI_CPU_ARCH_REGISTER_INTERRUPT_HANDLER),
		.get_timer_value=(efi_cpu_get_timer_value)STUB(EFI_CPU_ARCH_GET_TIMER_VALUE),
		.set_memory_attributes=(efi_cpu_set_memory_attributes)STUB(EFI_CPU_ARCH_SET_MEMORY_ATTRIBUTES),
		.number_of_timers=0,
		.dma_buffer_alignment=writeback_granule(),
	};
#undef STUB
	if(mm_copy_to_user(domain->mm,state->backing,&protocol,sizeof(protocol))){
		status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	efi_protocol_binding binding={gEfiCpuArchProtocolGuid,state->backing};
	state->handle=state->backing;
	status=efi_protocol_install_many(domain,&state->handle,&binding,1,false,false,NULL,NULL);
	if(status!=EFI_SUCCESS)goto fail;
	*data=state;
	return 0;
fail:
	destroy(domain,state);
	return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
}

static unsigned argument_count(unsigned method){
	switch(method){
		case EFI_CPU_ARCH_ENABLE_INTERRUPT:
		case EFI_CPU_ARCH_DISABLE_INTERRUPT:return 1;
		case EFI_CPU_ARCH_GET_INTERRUPT_STATE:
		case EFI_CPU_ARCH_INIT:return 2;
		case EFI_CPU_ARCH_REGISTER_INTERRUPT_HANDLER:return 3;
		case EFI_CPU_ARCH_FLUSH_DATA_CACHE:
		case EFI_CPU_ARCH_GET_TIMER_VALUE:
		case EFI_CPU_ARCH_SET_MEMORY_ATTRIBUTES:return 4;
		default:return 0;
	}
}

static efi_status flush_data_cache(efi_domain*domain,uint64_t start,uint64_t length,uint64_t type){
	if(type>=efi_cpu_max_flush_type)return EFI_UNSUPPORTED;
	if(!length)return EFI_SUCCESS;
	if(start>UINTN_MAX||length>UINTN_MAX-start)return EFI_INVALID_PARAMETER;
	/* Only memory this Runtime owns or maps is the loader's to maintain,
	 * whatever mix of protections its pages have. */
	if(efi_domain_check_owned(domain,start,length)!=EFI_SUCCESS)return EFI_INVALID_PARAMETER;
	uint8_t*base=(uint8_t*)mm_phys_to_virt(start);
	switch(type){
		case efi_cpu_flush_type_write_back:
			cache_wb_data(base,length);
			break;
		case efi_cpu_flush_type_write_back_invalidate:
			cache_wb_inv_data(base,length);
			break;
		default:{
			/* Lines the range shares with neighbors are written back first,
			 * so invalidating them cannot discard data outside it. */
			uintn_t line=data_line(),first=(uintn_t)base,end=first+length;
			uintn_t inner=round_up(first,line),outer=round_down(end,line);
			if(inner>=outer){
				cache_wb_inv_data(base,length);
				break;
			}
			if(inner!=first)cache_wb_inv_data(base,inner-first);
			cache_inv_data((void*)inner,outer-inner);
			if(outer!=end)cache_wb_inv_data((void*)outer,end-outer);
			break;
		}
	}
	return EFI_SUCCESS;
}

static efi_status set_memory_attributes(efi_domain*domain,uint64_t base,uint64_t length,uint64_t attributes){
	if(!length)return EFI_INVALID_PARAMETER;
	if(attributes&~(EFI_CACHE_ATTRIBUTE_MASK|EFI_MEMORY_ACCESS_MASK))return EFI_UNSUPPORTED;
	uint64_t cache=attributes&EFI_CACHE_ATTRIBUTE_MASK,access=attributes&EFI_MEMORY_ACCESS_MASK;
	if(!cache&&!access)return EFI_INVALID_PARAMETER;
	efi_status status=EFI_SUCCESS;
	if(cache)status=efi_domain_set_memory_cache(domain,base,length,cache);
	/* Access bits, when given, replace the range's protection; a call
	 * naming only a memory type leaves it as it was. */
	if(status==EFI_SUCCESS&&access)status=efi_domain_update_memory_attributes(
		domain,base,length,access,EFI_MEMORY_ATTRIBUTE_REPLACE
	);
	/* The caller may touch the range right after this returns, on this or
	 * another processor: the new attributes must already be in force. */
	return status==EFI_SUCCESS?efi_domain_apply_translation(domain):status;
}

static efi_status invoke(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	efi_cpu_arch_state*state=data;
	if(method>=EFI_CPU_ARCH_METHOD_COUNT)return EFI_UNSUPPORTED;
	if(args[0]!=state->backing)return EFI_INVALID_PARAMETER;
	switch(method){
		case EFI_CPU_ARCH_FLUSH_DATA_CACHE:return flush_data_cache(domain,args[1],args[2],args[3]);
		case EFI_CPU_ARCH_SET_MEMORY_ATTRIBUTES:return set_memory_attributes(domain,args[1],args[2],args[3]);
		/* The host owns interrupts, CPU initialization and timers. */
		default:return EFI_UNSUPPORTED;
	}
}

static const efi_provider_ops cpu_arch_provider={
	.type=EFI_PROVIDER_CPU_ARCH,
	.create=create,
	.destroy=destroy,
	.argument_count=argument_count,
	.invoke=invoke,
};

REGISTER_EFI_PROVIDER(cpu_arch_provider);
