/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<efi/efi_spec.h>
#include<efi/protocols/hash2.h>
#include"../../kernel/tests/fixtures/hash-vectors.h"

void*memcpy(void*destination,const void*source,size_t size){
	volatile uint8_t*out=destination;
	const uint8_t*in=source;
	for(size_t i=0;i<size;i++)out[i]=in[i];
	return destination;
}

void*memset(void*destination,int value,size_t size){
	volatile uint8_t*out=destination;
	for(size_t i=0;i<size;i++)out[i]=(uint8_t)value;
	return destination;
}

static efi_hash2_hash original_hash;
static unsigned patched_calls;

static efi_status efiapi patched_hash(
	const efi_hash2_protocol*this,const efi_guid*algorithm,const uint8_t*data,uintn_t size,efi_hash2_output*output
){
	patched_calls++;
	return original_hash(this,algorithm,data,size,output);
}

static int algorithm_probe(efi_hash2_protocol*hash,const efi_guid*algorithm,const hash_vector*vector){
	uintn_t size=0;
	efi_hash2_output digest;
	if(hash->get_hash_size(hash,algorithm,&size)!=EFI_SUCCESS||size!=vector->size)return 0;
	memset(&digest,0xa5,sizeof(digest));
	if(hash->hash(hash,algorithm,(const void*)"abc",3,&digest)!=EFI_SUCCESS||!hash_matches(&digest,vector->abc,size))return 0;
	for(size_t i=size;i<sizeof(digest);i++)if(((uint8_t*)&digest)[i]!=0xa5)return 0;
	if(hash->hash_init(hash,algorithm)!=EFI_SUCCESS||hash->hash_init(hash,algorithm)!=EFI_ALREADY_STARTED)return 0;
	if(hash->hash_final(hash,&digest)!=EFI_NOT_READY)return 0;
	if(hash->hash_update(hash,(const void*)"a",1)!=EFI_SUCCESS||hash->hash_update(hash,(const void*)"bc",2)!=EFI_SUCCESS)return 0;
	if(hash->hash_final(hash,&digest)!=EFI_SUCCESS||!hash_matches(&digest,vector->abc,size))return 0;
	if(hash->hash_update(hash,(const void*)"a",1)!=EFI_NOT_READY||hash->hash_final(hash,&digest)!=EFI_NOT_READY)return 0;
	if(hash->hash_init(hash,algorithm)!=EFI_SUCCESS||hash->hash_update(hash,NULL,0)!=EFI_SUCCESS)return 0;
	if(hash->hash_final(hash,&digest)!=EFI_SUCCESS||!hash_matches(&digest,vector->empty,size))return 0;
	return 1;
}

efi_status efi_entry(efi_handle image,efi_system_table*system){
	if(!system||!system->boot_services||!system->con_stdout)return EFI_LOAD_ERROR;
	static const efi_guid binding_guid=EFI_HASH2_SERVICE_BINDING_PROTOCOL_GUID,hash_guid=EFI_HASH2_PROTOCOL_GUID;
	static const efi_guid algorithms[]={
		EFI_HASH_ALGORITHM_MD5_GUID,EFI_HASH_ALGORITHM_SHA1_GUID,EFI_HASH_ALGORITHM_SHA224_GUID,
		EFI_HASH_ALGORITHM_SHA256_GUID,EFI_HASH_ALGORITHM_SHA384_GUID,EFI_HASH_ALGORITHM_SHA512_GUID,
	};
	efi_service_binding_protocol*binding=NULL;
	if(system->boot_services->locate_proto(&binding_guid,NULL,(void**)&binding)!=EFI_SUCCESS||!binding)return EFI_NOT_FOUND;
	if(binding->create_child(NULL,NULL)!=EFI_INVALID_PARAMETER||binding->create_child(binding,NULL)!=EFI_INVALID_PARAMETER)
		return EFI_COMPROMISED_DATA;
	efi_handle children[2]={NULL,NULL};
	efi_hash2_protocol*hash[2]={NULL,NULL};
	for(unsigned i=0;i<2;i++){
		if(binding->create_child(binding,&children[i])!=EFI_SUCCESS||!children[i])return EFI_DEVICE_ERROR;
		if(system->boot_services->handle_proto(children[i],&hash_guid,(void**)&hash[i])!=EFI_SUCCESS||!hash[i])return EFI_DEVICE_ERROR;
	}
	if(hash[0]==hash[1]||children[0]==children[1])return EFI_COMPROMISED_DATA;
	for(unsigned i=0;i<sizeof(algorithms)/sizeof(algorithms[0]);i++)
		if(!algorithm_probe(hash[0],&algorithms[i],&hash_vectors[i]))return EFI_COMPROMISED_DATA;
	efi_hash2_output digest;
	uintn_t size=0;
	const efi_guid unknown={0};
	if(
		hash[0]->get_hash_size(NULL,&algorithms[3],&size)!=EFI_INVALID_PARAMETER||
		hash[0]->get_hash_size(hash[0],NULL,&size)!=EFI_UNSUPPORTED||
		hash[0]->get_hash_size(hash[0],&unknown,&size)!=EFI_UNSUPPORTED||
		hash[0]->get_hash_size(hash[0],&algorithms[3],NULL)!=EFI_INVALID_PARAMETER||
		hash[0]->hash(hash[0],&algorithms[3],(const void*)"abc",3,NULL)!=EFI_INVALID_PARAMETER
	)return EFI_COMPROMISED_DATA;
	if(hash[0]->hash_init(hash[0],&algorithms[3])!=EFI_SUCCESS||hash[1]->hash_init(hash[1],&algorithms[3])!=EFI_SUCCESS)
		return EFI_DEVICE_ERROR;
	if(hash[0]->hash_update(hash[0],(const void*)"abc",3)!=EFI_SUCCESS||hash[1]->hash_update(hash[1],NULL,0)!=EFI_SUCCESS)
		return EFI_DEVICE_ERROR;
	if(hash[0]->hash_final(hash[0],&digest)!=EFI_SUCCESS||!hash_matches(&digest,hash_vectors[3].abc,32))return EFI_COMPROMISED_DATA;
	if(hash[1]->hash_final(hash[1],&digest)!=EFI_SUCCESS||!hash_matches(&digest,hash_vectors[3].empty,32))return EFI_COMPROMISED_DATA;
	original_hash=hash[0]->hash;
	hash[0]->hash=patched_hash;
	efi_status status=hash[0]->hash(hash[0],&algorithms[3],(const void*)"abc",3,&digest);
	hash[0]->hash=original_hash;
	if(status!=EFI_SUCCESS||patched_calls!=1||!hash_matches(&digest,hash_vectors[3].abc,32))return EFI_COMPROMISED_DATA;
	if(hash[0]->hash(hash[0],&algorithms[3],NULL,0,&digest)!=EFI_SUCCESS||patched_calls!=1)return EFI_COMPROMISED_DATA;
	if(binding->destroy_child(binding,NULL)!=EFI_INVALID_PARAMETER||binding->destroy_child(binding,image)!=EFI_UNSUPPORTED)
		return EFI_COMPROMISED_DATA;
	for(unsigned i=0;i<2;i++)if(binding->destroy_child(binding,children[i])!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	/* The caller's existing LoadedImage handle must survive removing Hash2. */
	efi_handle borrowed=image;
	if(binding->create_child(binding,&borrowed)!=EFI_SUCCESS||borrowed!=image)return EFI_DEVICE_ERROR;
	if(binding->destroy_child(binding,borrowed)!=EFI_SUCCESS)return EFI_DEVICE_ERROR;
	return system->con_stdout->output_string(system->con_stdout,L"EFI Hash2 standard ABI and service binding probe passed\r\n");
}
