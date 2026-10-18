/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"hash2-private.h"

static const struct{
	const efi_guid*guid;
	crypto_algorithm algorithm;
}algorithms[]={
	{&gEfiHashAlgorithmMD5Guid,CRYPTO_ALGORITHM_MD5},
	{&gEfiHashAlgorithmSha1Guid,CRYPTO_ALGORITHM_SHA1},
	{&gEfiHashAlgorithmSha224Guid,CRYPTO_ALGORITHM_SHA224},
	{&gEfiHashAlgorithmSha256Guid,CRYPTO_ALGORITHM_SHA256},
	{&gEfiHashAlgorithmSha384Guid,CRYPTO_ALGORITHM_SHA384},
	{&gEfiHashAlgorithmSha512Guid,CRYPTO_ALGORITHM_SHA512},
};

static void reset_child(efi_hash2_child*child){
	crypto_hash_free(child->hash);
	child->hash=NULL;
	child->phase=EFI_HASH2_IDLE;
}

static efi_status load_algorithm(efi_domain*domain,uint64_t address,crypto_algorithm*algorithm){
	if(!address)return EFI_UNSUPPORTED;
	if(address>UINTN_MAX)return EFI_INVALID_PARAMETER;
	efi_guid guid;
	if(mm_copy_from_user(domain->mm,&guid,address,sizeof(guid)))return EFI_INVALID_PARAMETER;
	for(size_t i=0;i<ARRAY_SIZE(algorithms);i++)if(!memcmp(&guid,algorithms[i].guid,sizeof(guid))){
		*algorithm=algorithms[i].algorithm;
		return EFI_SUCCESS;
	}
	return EFI_UNSUPPORTED;
}

static bool message_valid(efi_domain*domain,uint64_t address,uint64_t length){
	if(address>UINTN_MAX||length>SIZE_MAX)return false;
	if(!length)return true;
	return efi_provider_user_range(domain->mm,address,length,VM_READ);
}

static efi_status message_update(efi_domain*domain,crypto_hash*hash,uint64_t address,uint64_t length){
	uint8_t chunk[512];
	for(uint64_t offset=0;offset<length;){
		if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE)return EFI_ABORTED;
		size_t size=MIN(sizeof(chunk),length-offset);
		if(mm_copy_from_user(domain->mm,chunk,address+offset,size))return EFI_INVALID_PARAMETER;
		if(crypto_hash_update(hash,chunk,size))return EFI_OUT_OF_RESOURCES;
		offset+=size;
	}
	return EFI_SUCCESS;
}

static efi_status get_size(efi_domain*domain,const uint64_t*args){
	if(args[2]>UINTN_MAX||!efi_provider_user_range(domain->mm,args[2],sizeof(uintn_t),VM_WRITE))return EFI_INVALID_PARAMETER;
	crypto_algorithm algorithm;
	efi_status status=load_algorithm(domain,args[1],&algorithm);
	if(status!=EFI_SUCCESS)return status;
	uintn_t size=crypto_hash_size(algorithm);
	if(mm_copy_to_user(domain->mm,args[2],&size,sizeof(size)))return EFI_INVALID_PARAMETER;
	return EFI_SUCCESS;
}

static efi_status oneshot(efi_domain*domain,efi_hash2_child*child,const uint64_t*args){
	crypto_algorithm algorithm;
	efi_status status=load_algorithm(domain,args[1],&algorithm);
	if(status!=EFI_SUCCESS)return status;
	size_t size=crypto_hash_size(algorithm);
	if(args[4]>UINTN_MAX||!efi_provider_user_range(domain->mm,args[4],size,VM_WRITE)||!message_valid(domain,args[2],args[3]))
		return EFI_INVALID_PARAMETER;
	reset_child(child);
	crypto_hash*hash=crypto_hash_create(algorithm);
	if(!hash)return EFI_OUT_OF_RESOURCES;
	uint8_t digest[CRYPTO_SHA512_DIGEST_SIZE];
	status=message_update(domain,hash,args[2],args[3]);
	if(status==EFI_SUCCESS&&crypto_hash_final(hash,digest,sizeof(digest)))status=EFI_OUT_OF_RESOURCES;
	if(status==EFI_SUCCESS&&mm_copy_to_user(domain->mm,args[4],digest,size))status=EFI_INVALID_PARAMETER;
	crypto_hash_free(hash);
	return status;
}

static efi_status initialize(efi_domain*domain,efi_hash2_child*child,const uint64_t*args){
	crypto_algorithm algorithm;
	efi_status status=load_algorithm(domain,args[1],&algorithm);
	if(status!=EFI_SUCCESS)return status;
	if(child->hash)return EFI_ALREADY_STARTED;
	crypto_hash*hash=crypto_hash_create(algorithm);
	if(!hash)return EFI_OUT_OF_RESOURCES;
	child->hash=hash;
	child->algorithm=algorithm;
	child->phase=EFI_HASH2_INITIALIZED;
	return EFI_SUCCESS;
}

static efi_status update(efi_domain*domain,efi_hash2_child*child,const uint64_t*args){
	if(!child->hash)return EFI_NOT_READY;
	if(!message_valid(domain,args[1],args[2]))return EFI_INVALID_PARAMETER;
	crypto_hash*next=crypto_hash_clone(child->hash);
	if(!next)return EFI_OUT_OF_RESOURCES;
	efi_status status=message_update(domain,next,args[1],args[2]);
	if(status==EFI_SUCCESS){
		crypto_hash_free(child->hash);
		child->hash=next;
		child->phase=EFI_HASH2_UPDATED;
	}else crypto_hash_free(next);
	return status;
}

static efi_status finalize(efi_domain*domain,efi_hash2_child*child,const uint64_t*args){
	if(args[1]>UINTN_MAX||!args[1])return EFI_INVALID_PARAMETER;
	if(!child->hash||child->phase!=EFI_HASH2_UPDATED)return EFI_NOT_READY;
	size_t size=crypto_hash_size(child->algorithm);
	if(!efi_provider_user_range(domain->mm,args[1],size,VM_WRITE))return EFI_INVALID_PARAMETER;
	crypto_hash*copy=crypto_hash_clone(child->hash);
	if(!copy)return EFI_OUT_OF_RESOURCES;
	uint8_t digest[CRYPTO_SHA512_DIGEST_SIZE];
	efi_status status=crypto_hash_final(copy,digest,sizeof(digest))?EFI_OUT_OF_RESOURCES:EFI_SUCCESS;
	if(status==EFI_SUCCESS&&mm_copy_to_user(domain->mm,args[1],digest,size))status=EFI_INVALID_PARAMETER;
	crypto_hash_free(copy);
	if(status==EFI_SUCCESS)reset_child(child);
	return status;
}

efi_status efi_hash2_service(efi_domain*domain,efi_hash2_child*child,efi_hash2_method method,const uint64_t*args){
	switch(method){
		case EFI_HASH2_GET_SIZE:return get_size(domain,args);
		case EFI_HASH2_HASH:return oneshot(domain,child,args);
		case EFI_HASH2_INIT:return initialize(domain,child,args);
		case EFI_HASH2_UPDATE:return update(domain,child,args);
		case EFI_HASH2_FINAL:return finalize(domain,child,args);
		default:return EFI_UNSUPPORTED;
	}
}
