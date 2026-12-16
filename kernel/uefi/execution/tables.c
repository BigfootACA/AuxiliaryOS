/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"execution-private.h"
#include"../retained/image/retained-state.h"
#include<efi/guids/debug_image_info.h>
#include"../providers/provider-private.h"
#if defined(__aarch64__)
#include"arm64/cpu-state.h"
#endif

static void table_header(efi_table_header*header,uint64_t signature,size_t size){
	header->sign=signature;
	header->revision=EFI_TARGET_REVISION;
	header->header_size=size;
	header->crc32=0;
	header->crc32=crc32(header,size);
}

int efi_execution_tables_create(efi_domain*domain){
	_Static_assert(PAGE_SIZE==EFI_RETAINED_PAGE_SIZE,"retained EFI pages match the domain page size");
	efi_execution_tables*tables;
	uint32_t*stubs;
	uintn_t data=0,code=0;
	uintn_t copies[EFI_CONFIG_COPY_COUNT]={0};
	size_t pages[EFI_CONFIG_COPY_COUNT]={0};
	efi_status status;
	int r=0;
	bool created=false;
	uintn_t failed_outputs[2]={0};
	if(domain->handoff!=EFI_HANDOFF_VM&&(r=firmware_tables_init()))return r;
	mutex_lock_uninterruptible(&domain->lock);
	if(domain->state!=EFI_DOMAIN_LIVE){
		r=ECANCELED;
		goto done;
	}
	if(domain->tables)goto done;
	status=efi_allocate_locked(domain,allocate_any_pages,efi_rs_data,1,EFI_ALLOCATION_OWNED,VM_READ|VM_WRITE,&data);
	if(status!=EFI_SUCCESS){
		r=ENOMEM;
		goto done;
	}
	/* One RuntimeCode descriptor: the MAT splits the RX stubs from their
	 * adjacent RW/NX target page without splitting GetMemoryMap's range. */
	status=efi_allocate_locked(domain,allocate_any_pages,efi_rs_code,2,EFI_ALLOCATION_OWNED,VM_READ|VM_EXEC,&code);
	if(status!=EFI_SUCCESS){
		r=ENOMEM;
		goto done;
	}
	status=efi_domain_protect_owned_locked(domain,code+PAGE_SIZE,1,efi_rs_code,VM_READ|VM_WRITE);
	if(status!=EFI_SUCCESS){
		r=status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
		goto done;
	}
	tables=(void*)mm_phys_to_virt(data);
	stubs=(void*)mm_phys_to_virt(code);
	_Static_assert(sizeof(*tables)<=PAGE_SIZE,"EFI service table backing size");
	_Static_assert(EFI_SVC_COUNT*EFI_STUB_SIZE<=PAGE_SIZE,"EFI stub backing size");
	for(unsigned i=0;i<EFI_SVC_COUNT;i++){
		stubs[i*4]=0xD2800008U|(i<<5); /* movz x8, #service */
		stubs[i*4+1]=efi_service_trap_instruction(domain);
		stubs[i*4+2]=0xD65F03C0U; /* ret */
		stubs[i*4+3]=0xD503201FU; /* nop */
	}
	uintn_t*slots=(void*)((uint8_t*)&tables->boot+sizeof(efi_table_header));
	for(unsigned i=EFI_SVC_RAISE_TPL;i<EFI_SVC_BOOT_LIMIT;i++)slots[i]=code+i*EFI_STUB_SIZE;
	tables->boot.reserved=NULL;
	slots=(void*)((uint8_t*)&tables->runtime+sizeof(efi_table_header));
	for(unsigned i=EFI_SVC_GET_TIME;i<EFI_SVC_RS_LIMIT;i++)slots[i-EFI_SVC_RS_BASE]=code+i*EFI_STUB_SIZE;
	for(unsigned output=0;output<2;output++){
		slots=(void*)&tables->output[output];
		for(unsigned i=EFI_SVC_TEXT_RESET;i<EFI_SVC_TEXT_LIMIT;i++)slots[i-EFI_SVC_TEXT_BASE]=code+i*EFI_STUB_SIZE;
		tables->output[output].mode=(void*)(data+offsetof(efi_execution_tables,mode)+output*sizeof(tables->mode[0]));
		tables->mode[output].max_mode=1;
		tables->mode[output].attribute.num=EFI_LIGHTGRAY;
		tables->mode[output].cursor_visible=true;
	}
	const char16 vendor[]=L"AuxiliaryOS";
	memcpy(tables->vendor,vendor,sizeof(vendor));
	tables->system.firmware_vendor=(void*)(data+offsetof(efi_execution_tables,vendor));
	tables->system.firmware_revision=1;
	tables->system.boot_services=(void*)(data+offsetof(efi_execution_tables,boot));
	tables->system.runtime_services=(void*)(data+offsetof(efi_execution_tables,runtime));
	tables->system.con_stdout=(void*)(data+offsetof(efi_execution_tables,output));
	tables->system.con_stderr=tables->system.con_stdout+1;
	tables->system.con_stdout_handle=(efi_handle)tables->system.con_stdout;
	tables->system.con_stderr_handle=(efi_handle)tables->system.con_stderr;
	if((r=efi_configuration_populate_locked(domain,tables,data,copies,pages)))goto done;
	table_header(&tables->boot.header,EFI_BOOT_SERVICES_SIGNATURE,sizeof(tables->boot));
	table_header(&tables->runtime.header,EFI_RUNTIME_SERVICES_SIGNATURE,sizeof(tables->runtime));
	table_header(&tables->system.header,EFI_SYSTEM_TABLE_SIGNATURE,sizeof(tables->system));
	cache_inv_ins(stubs,PAGE_SIZE);
	for(size_t i=0;i<2;i++){
		uintn_t handle=data+offsetof(efi_execution_tables,output)+i*sizeof(tables->output[0]);
		if(efi_protocol_install(domain,&handle,&gEfiSimpleTextOutProtocolGuid,handle,false)!=EFI_SUCCESS){
			r=ENOMEM;
			break;
		}
	}
	if(!r){
		domain->stubs=code;
		domain->tables=data;
		created=true;
	}else for(size_t i=0;i<2;i++)
		failed_outputs[i]=data+offsetof(efi_execution_tables,output)+i*sizeof(tables->output[0]);
done:
	if(r)domain->deferred_ram=NULL;
	mutex_unlock(&domain->lock);
	if(r){
		for(size_t i=0;i<2;i++)if(failed_outputs[i])
			(void)efi_protocol_remove_handle(domain,failed_outputs[i]);
		for(size_t i=0;i<ARRAY_SIZE(copies);i++)if(copies[i]&&i!=EFI_CONFIG_COPY_MEMORY_ATTRIBUTES)
			efi_domain_free_owned(domain,copies[i],pages[i]);
		if(domain->memory_attributes_table)efi_domain_free_owned(domain,domain->memory_attributes_table,domain->memory_attributes_pages);
		if(domain->debug_image_entries)efi_domain_free_owned(domain,domain->debug_image_entries,1);
		if(domain->debug_image_records)efi_domain_free_owned(domain,domain->debug_image_records,
			round_up(domain->debug_image_capacity*sizeof(efi_debug_image_info_normal),PAGE_SIZE)/PAGE_SIZE);
		domain->memory_attributes_table=0;
		domain->memory_attributes_pages=0;
		domain->memory_attributes_generation=0;
		domain->debug_image_table=0;
		domain->debug_image_entries=0;
		domain->debug_image_records=0;
		domain->debug_image_capacity=0;
		if(code)efi_domain_free_owned(domain,code,2);
		if(data)efi_domain_free_owned(domain,data,1);
	}
	if(!r&&created)r=efi_providers_refresh(domain);
#if defined(__aarch64__)
	if(!r&&created)r=efi_arm64_cpu_prepare(domain);
#endif
	return r;
}
