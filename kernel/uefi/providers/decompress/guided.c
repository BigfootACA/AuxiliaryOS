/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"decompress-private.h"
#include"../../dxe/firmware-private.h"
#include<crc.h>

extern const efi_guid gEfiSecurityPolicyProtocolGuid;

typedef struct guided_input{
	size_t size;
	size_t header;
	uint16_t offset;
	uint16_t flags;
	uint32_t checksum;
}guided_input;

static efi_status input_header(efi_domain*domain,uintn_t address,const efi_guid*guid,bool crc,guided_input*out){
	uint8_t bytes[sizeof(efi_section_header2)+sizeof(efi_guid)+2*sizeof(uint16_t)+sizeof(uint32_t)];
	efi_section_header header;
	if(mm_copy_from_user(domain->mm,&header,address,sizeof(header))||header.type!=EFI_SECTION_GUID_DEFINED)return EFI_INVALID_PARAMETER;
	size_t size=efi_fv_size24(header.size),fixed=sizeof(header);
	if(size==EFI_SECTION_EXTENDED_SIZE){
		uint32_t extended=0;
		if(address>UINTN_MAX-sizeof(header)||mm_copy_from_user(domain->mm,&extended,address+sizeof(header),sizeof(extended))||
			extended<EFI_SECTION_EXTENDED_SIZE)return EFI_INVALID_PARAMETER;
		size=extended;
		fixed=sizeof(efi_section_header2);
	}
	if(size>EFI_FV_BYTES_LIMIT)return EFI_OUT_OF_RESOURCES;
	size_t required=fixed+sizeof(efi_guid)+2*sizeof(uint16_t)+(crc?sizeof(uint32_t):0);
	if(size<required||!efi_provider_user_range(domain->mm,address,size,VM_READ)||
		mm_copy_from_user(domain->mm,bytes,address,required))return EFI_INVALID_PARAMETER;
	if(memcmp(bytes+fixed,guid,sizeof(*guid)))return EFI_INVALID_PARAMETER;
	memcpy(&out->offset,bytes+fixed+sizeof(*guid),sizeof(out->offset));
	memcpy(&out->flags,bytes+fixed+sizeof(*guid)+sizeof(out->offset),sizeof(out->flags));
	if(out->offset<required||out->offset>size||
		out->flags&~(EFI_GUID_SECTION_PROCESSING_REQUIRED|EFI_GUID_SECTION_AUTH_STATUS_VALID))return EFI_INVALID_PARAMETER;
	if(crc)memcpy(&out->checksum,bytes+required-sizeof(out->checksum),sizeof(out->checksum));
	out->size=size;
	out->header=fixed;
	return EFI_SUCCESS;
}

static efi_status copy_crc(efi_decompress_state*state,uintn_t input,const guided_input*header,uintn_t output,uint32_t*authentication){
	uint8_t chunk[256];
	size_t size=header->size-header->offset;
	uint32_t checksum=0;
	for(size_t at=0;at<size;){
		if(__atomic_load_n(&state->domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE)return EFI_ABORTED;
		size_t count=MIN(size-at,sizeof(chunk));
		if(mm_copy_from_user(state->domain->mm,chunk,input+header->offset+at,count)||
			mm_copy_to_user(state->domain->mm,output+at,chunk,count))return EFI_INVALID_PARAMETER;
		checksum=crc32_update(checksum,chunk,count);
		at+=count;
	}
	*authentication=0;
	if(header->flags&EFI_GUID_SECTION_AUTH_STATUS_VALID){
		uint32_t value=EFI_AUTH_STATUS_IMAGE_SIGNED;
		uintn_t policy=0;
		if(efi_protocol_first(state->domain,&gEfiSecurityPolicyProtocolGuid,&policy)==EFI_SUCCESS)value|=EFI_AUTH_STATUS_PLATFORM_OVERRIDE;
		else if(checksum!=header->checksum)value|=EFI_AUTH_STATUS_TEST_FAILED;
		*authentication=value|(value<<EFI_AUTH_STATUS_LOCAL_SHIFT);
	}
	return EFI_SUCCESS;
}

efi_status efi_guided_builtin(efi_decompress_state*state,efi_decompress_method method,const uint64_t*args){
	efi_domain*domain=state->domain;
	for(unsigned i=1;i<5;i++)if(args[i]>UINTN_MAX)return EFI_INVALID_PARAMETER;
	if(!efi_provider_user_range(domain->mm,args[2],sizeof(uintn_t),VM_WRITE)||
		!efi_provider_user_range(domain->mm,args[3],sizeof(uintn_t),VM_WRITE)||
		!efi_provider_user_range(domain->mm,args[4],sizeof(uint32_t),VM_WRITE))return EFI_INVALID_PARAMETER;
	bool crc=method==EFI_DECOMPRESS_CRC32;
	const efi_guid*guid=crc?&gEfiCrc32GuidedSectionExtractionGuid:&gTianoCustomDecompressGuid;
	guided_input header={0};
	efi_status status=input_header(domain,args[1],guid,crc,&header);
	if(status!=EFI_SUCCESS)return status;
	size_t size=header.size-header.offset;
	if(!crc){
		status=efi_decompress_header(domain,args[1]+header.offset,size,&size);
		if(status!=EFI_SUCCESS)return status;
		if(size>EFI_FV_BYTES_LIMIT)return EFI_OUT_OF_RESOURCES;
	}
	uintn_t output=0,output_size=size;
	uint32_t authentication=0;
	status=efi_domain_allocate_pool(domain,efi_bs_data,MAX(size,1),&output);
	if(status!=EFI_SUCCESS)return status;
	if(crc)status=copy_crc(state,args[1],&header,output,&authentication);
	else status=efi_decompress_buffer(state,args[1]+header.offset,header.size-header.offset,output,size,TIANO_COMPRESSION);
	if(status==EFI_SUCCESS&&(
		mm_copy_to_user(domain->mm,args[3],&output_size,sizeof(output_size))||
		mm_copy_to_user(domain->mm,args[4],&authentication,sizeof(authentication))||
		mm_copy_to_user(domain->mm,args[2],&output,sizeof(output))
	))status=EFI_INVALID_PARAMETER;
	if(status!=EFI_SUCCESS)(void)efi_domain_free_pool(domain,output);
	return status;
}
