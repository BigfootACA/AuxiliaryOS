/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"decompress-private.h"

static bool overlaps(uintn_t first,size_t first_size,uintn_t second,size_t second_size){
	if(!first_size||!second_size)return false;
	return first<=second?second-first<first_size:first-second<second_size;
}

static int read_source(void*data,size_t offset,void*buffer,size_t size){
	efi_decompress_io_context*io=data;
	if(__atomic_load_n(&io->domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE)return ECANCELED;
	if(offset>io->source_size||size>io->source_size-offset)return EINVAL;
	return mm_copy_from_user(io->domain->mm,buffer,io->source+offset,size);
}

static int read_destination(void*data,size_t offset,void*buffer,size_t size){
	efi_decompress_io_context*io=data;
	if(__atomic_load_n(&io->domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE)return ECANCELED;
	if(offset>io->destination_size||size>io->destination_size-offset)return EINVAL;
	return mm_copy_from_user(io->domain->mm,buffer,io->destination+offset,size);
}

static int write_destination(void*data,size_t offset,const void*buffer,size_t size){
	efi_decompress_io_context*io=data;
	if(__atomic_load_n(&io->domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE)return ECANCELED;
	if(offset>io->destination_size||size>io->destination_size-offset)return EINVAL;
	return mm_copy_to_user(io->domain->mm,io->destination+offset,buffer,size);
}

efi_status efi_decompress_header(efi_domain*domain,uintn_t source,size_t size,size_t*destination){
	uint8_t header[8];
	if(size<sizeof(header)||mm_copy_from_user(domain->mm,header,source,sizeof(header))||
		uefi_decompress_info(header,size,destination))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

efi_status efi_decompress_buffer(
	efi_decompress_state*state,uintn_t source,size_t size,uintn_t destination,size_t capacity,uefi_compression_format format
){
	size_t required=0;
	efi_status status=efi_decompress_header(state->domain,source,size,&required);
	if(status!=EFI_SUCCESS)return status;
	if(!destination||required>capacity||overlaps(source,size,destination,required)||
		!efi_provider_user_range(state->domain->mm,source,size,VM_READ)||
		(required&&!efi_provider_user_range(state->domain->mm,destination,required,VM_READ|VM_WRITE)))return EFI_INVALID_PARAMETER;
	efi_decompress_io_context context={state->domain,source,size,destination,required};
	const uefi_decompress_io io={&context,read_source,read_destination,write_destination};
	/* This workspace is allocated once at provider creation and serialized by
	 * the provider call mutex. Guest Scratch can never corrupt decoder state. */
	int error=uefi_decompress_run(&io,size,required,format,state->workspace,state->workspace_size);
	if(error==ECANCELED)return EFI_ABORTED;
	return error?EFI_INVALID_PARAMETER:EFI_SUCCESS;
}

static efi_status get_info(efi_decompress_state*state,const uint64_t*args){
	efi_domain*domain=state->domain;
	if(args[1]>UINTN_MAX||args[2]>UINT32_MAX||args[3]>UINTN_MAX||args[4]>UINTN_MAX||
		!efi_provider_user_range(domain->mm,args[3],sizeof(uint32_t),VM_WRITE)||
		!efi_provider_user_range(domain->mm,args[4],sizeof(uint32_t),VM_WRITE))return EFI_INVALID_PARAMETER;
	size_t required=0;
	efi_status status=efi_decompress_header(domain,args[1],args[2],&required);
	if(status!=EFI_SUCCESS)return status;
	uint32_t size=required,scratch=state->workspace_size;
	if(mm_copy_to_user(domain->mm,args[3],&size,sizeof(size))||mm_copy_to_user(domain->mm,args[4],&scratch,sizeof(scratch)))
		return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status decompress(efi_decompress_state*state,const uint64_t*args){
	if(args[1]>UINTN_MAX||args[2]>UINT32_MAX||args[3]>UINTN_MAX||args[4]>UINT32_MAX||args[5]>UINTN_MAX||args[6]>UINT32_MAX)
		return EFI_INVALID_PARAMETER;
	if(args[6]<state->workspace_size||!efi_provider_user_range(state->domain->mm,args[5],state->workspace_size,VM_READ|VM_WRITE)||
		overlaps(args[1],args[2],args[5],state->workspace_size)||overlaps(args[3],args[4],args[5],state->workspace_size))return EFI_INVALID_PARAMETER;
	return efi_decompress_buffer(state,args[1],args[2],args[3],args[4],UEFI_COMPRESSION);
}

static void destroy(efi_domain*domain,void*data){
	efi_decompress_state*state=data;
	if(state->handle)efi_protocol_remove_handle(domain,state->handle);
	if(state->backing)(void)efi_domain_free_owned(domain,state->backing,1);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state->workspace);
	free(state);
}

static int create(efi_domain*domain,void**data){
	efi_decompress_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	state->domain=domain;
	state->workspace_size=uefi_decompress_scratch_size();
	if(!(state->workspace=malloc(state->workspace_size))){
		destroy(domain,state);
		return ENOMEM;
	}
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_DECOMPRESS,EFI_DECOMPRESS_METHOD_COUNT,&state->stubs);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->backing);
	if(status!=EFI_SUCCESS)goto fail;
	efi_decompress_protocol protocol={
		.get_info=(efi_decompress_get_info)(state->stubs+EFI_DECOMPRESS_GET_INFO*EFI_PROVIDER_STUB_SIZE),
		.decompress=(efi_decompress_decode)(state->stubs+EFI_DECOMPRESS_DECODE*EFI_PROVIDER_STUB_SIZE),
	};
	efi_guided_section_extraction_protocol crc={
		.extract_section=(efi_extract_guided_section)(state->stubs+EFI_DECOMPRESS_CRC32*EFI_PROVIDER_STUB_SIZE),
	};
	efi_guided_section_extraction_protocol tiano={
		.extract_section=(efi_extract_guided_section)(state->stubs+EFI_DECOMPRESS_TIANO*EFI_PROVIDER_STUB_SIZE),
	};
	uintn_t crc_address=state->backing+sizeof(protocol),tiano_address=crc_address+sizeof(crc);
	if(mm_copy_to_user(domain->mm,state->backing,&protocol,sizeof(protocol))||
		mm_copy_to_user(domain->mm,crc_address,&crc,sizeof(crc))||mm_copy_to_user(domain->mm,tiano_address,&tiano,sizeof(tiano))){
		status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	efi_protocol_binding pairs[]={
		{gEfiDecompressProtocolGuid,state->backing},
		{gEfiCrc32GuidedSectionExtractionGuid,crc_address},
		{gTianoCustomDecompressGuid,tiano_address},
	};
	state->handle=state->backing;
	status=efi_protocol_install_many(domain,&state->handle,pairs,ARRAY_SIZE(pairs),false,false,NULL,NULL);
	if(status!=EFI_SUCCESS)goto fail;
	*data=state;
	return 0;
fail:
	destroy(domain,state);
	return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
}

static unsigned argument_count(unsigned method){
	switch(method){
		case EFI_DECOMPRESS_GET_INFO:case EFI_DECOMPRESS_CRC32:case EFI_DECOMPRESS_TIANO:return 5;
		case EFI_DECOMPRESS_DECODE:return 7;
		default:return 0;
	}
}

static efi_status invoke(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	(void)domain;
	efi_decompress_state*state=data;
	if(method>=EFI_DECOMPRESS_METHOD_COUNT)return EFI_UNSUPPORTED;
	uintn_t expected=state->backing;
	if(method==EFI_DECOMPRESS_CRC32)expected+=sizeof(efi_decompress_protocol);
	if(method==EFI_DECOMPRESS_TIANO)expected+=sizeof(efi_decompress_protocol)+sizeof(efi_guided_section_extraction_protocol);
	if(args[0]!=expected)return EFI_INVALID_PARAMETER;
	if(method==EFI_DECOMPRESS_GET_INFO)return get_info(state,args);
	if(method==EFI_DECOMPRESS_DECODE)return decompress(state,args);
	return efi_guided_builtin(state,(efi_decompress_method)method,args);
}

static const efi_provider_ops decompression_provider={
	.vm_safe=true,
	.type=EFI_PROVIDER_DECOMPRESS,
	.create=create,
	.destroy=destroy,
	.argument_count=argument_count,
	.invoke=invoke,
};

REGISTER_EFI_PROVIDER(decompression_provider);
