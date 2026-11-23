#include"../provider-private.h"
#include<kernel/firmware/efi-protocol.h>
#include<kernel/crypt/hash.h>
#include<efi/protocols/hash.h>

typedef enum hash_method{
	HASH_CREATE_CHILD,
	HASH_DESTROY_CHILD,
	HASH_GET_SIZE,
	HASH_HASH,
	HASH_METHOD_COUNT,
}hash_method;

typedef struct hash_child{
	list node;
	uintn_t backing;
	uintn_t handle;
}hash_child;

typedef struct hash_state{
	uintn_t stubs;
	uintn_t backing;
	uintn_t handle;
	list*children;
}hash_state;

typedef struct hash_child_output{
	efi_domain*domain;
	uintn_t address;
}hash_child_output;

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

static efi_status emit_child(uintn_t handle,void*context){
	hash_child_output*output=context;
	return mm_copy_to_user(output->domain->mm,output->address,&handle,sizeof(handle))?
		EFI_INVALID_PARAMETER:EFI_SUCCESS;
}

static void free_child(efi_domain*domain,hash_child*child){
	if(child->backing)(void)efi_domain_free_owned(domain,child->backing,1);
	free(child);
}

static efi_status create_child(efi_domain*domain,hash_state*state,uint64_t address){
	uintn_t token=0;
	if(address>UINTN_MAX||!efi_provider_user_range(domain->mm,address,sizeof(token),VM_READ|VM_WRITE))return EFI_INVALID_PARAMETER;
	if(mm_copy_from_user(domain->mm,&token,address,sizeof(token)))return EFI_INVALID_PARAMETER;
	hash_child*child=zalloc(sizeof(*child));
	if(!child)return EFI_OUT_OF_RESOURCES;
	efi_status status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&child->backing);
	if(status!=EFI_SUCCESS)goto fail;
	const efi_hash_protocol protocol={
		.get_hash_size=(efi_hash_get_size)(state->stubs+HASH_GET_SIZE*EFI_PROVIDER_STUB_SIZE),
		.hash=(efi_hash_hash)(state->stubs+HASH_HASH*EFI_PROVIDER_STUB_SIZE),
	};
	if(mm_copy_to_user(domain->mm,child->backing,&protocol,sizeof(protocol))){
		status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	hash_child_output output={domain,address};
	status=efi_protocol_install_child(domain,state->handle,&gEfiHashServiceBindingProtocolGuid,state->handle,
		&token,&gEfiHashProtocolGuid,child->backing,emit_child,&output);
	if(status!=EFI_SUCCESS)goto fail;
	child->handle=token;
	list_obj_add(&state->children,&child->node);
	return EFI_SUCCESS;
fail:
	free_child(domain,child);
	return status;
}

static efi_status destroy_child(efi_domain*domain,hash_state*state,uint64_t handle){
	if(!handle||handle>UINTN_MAX)return EFI_INVALID_PARAMETER;
	for(list*node=list_first(state->children);node;node=list_next(node)){
		container_val(child,node,hash_child,node);
		if(child->handle!=handle)continue;
		efi_protocol_binding binding={gEfiHashProtocolGuid,child->backing};
		efi_status status=efi_protocol_uninstall_many(domain,child->handle,&binding,1);
		if(status!=EFI_SUCCESS)return status;
		(void)efi_protocol_close(domain,state->handle,&gEfiHashServiceBindingProtocolGuid,state->handle,child->handle);
		list_obj_strip(&state->children,&child->node);
		free_child(domain,child);
		return EFI_SUCCESS;
	}
	return EFI_UNSUPPORTED;
}

static void destroy(efi_domain*domain,void*data){
	hash_state*state=data;
	if(!state)return;
	while(state->children){
		container_val(child,list_first(state->children),hash_child,node);
		list_obj_strip(&state->children,&child->node);
		efi_protocol_remove_handle(domain,child->handle);
		free_child(domain,child);
	}
	if(state->handle)efi_protocol_remove_handle(domain,state->handle);
	if(state->backing)(void)efi_domain_free_owned(domain,state->backing,1);
	if(state->stubs)(void)efi_domain_free_owned(domain,state->stubs,1);
	free(state);
}

static int create(efi_domain*domain,void**output){
	hash_state*state=zalloc(sizeof(*state));
	if(!state)return ENOMEM;
	efi_status status=efi_provider_stubs_create(domain,EFI_PROVIDER_HASH,HASH_METHOD_COUNT,&state->stubs);
	if(status==EFI_SUCCESS)status=efi_domain_allocate_owned(domain,efi_bs_data,1,VM_READ|VM_WRITE,&state->backing);
	if(status!=EFI_SUCCESS)goto fail;
	const efi_service_binding_protocol binding={
		.create_child=(efi_service_create_child)state->stubs,
		.destroy_child=(efi_service_destroy_child)(state->stubs+HASH_DESTROY_CHILD*EFI_PROVIDER_STUB_SIZE),
	};
	if(mm_copy_to_user(domain->mm,state->backing,&binding,sizeof(binding))){
		status=EFI_INVALID_PARAMETER;
		goto fail;
	}
	state->handle=state->backing;
	const efi_protocol_binding protocol={gEfiHashServiceBindingProtocolGuid,state->backing};
	status=efi_protocol_install_many(domain,&state->handle,&protocol,1,false,false,NULL,NULL);
	if(status!=EFI_SUCCESS)goto fail;
	*output=state;
	return 0;
fail:
	destroy(domain,state);
	return status==EFI_OUT_OF_RESOURCES?ENOMEM:EIO;
}

static efi_status load_algorithm(efi_domain *domain, uint64_t address,
	crypto_algorithm *algorithm)
{
	if (!address || address > UINTN_MAX ||
		!efi_provider_user_range(domain->mm, address, sizeof(efi_guid),
			VM_READ))
		return EFI_INVALID_PARAMETER;
	efi_guid guid;
	if(mm_copy_from_user(domain->mm,&guid,address,sizeof(guid)))return EFI_INVALID_PARAMETER;
	for(size_t index=0;index<ARRAY_SIZE(algorithms);index++){
		if(memcmp(&guid,algorithms[index].guid,sizeof(guid)))continue;
		*algorithm=algorithms[index].algorithm;
		return EFI_SUCCESS;
	}
	return EFI_UNSUPPORTED;
}

static efi_status get_size(efi_domain*domain,const uint64_t*args){
	if(args[2]>UINTN_MAX||!efi_provider_user_range(domain->mm,args[2],sizeof(uintn_t),VM_WRITE))return EFI_INVALID_PARAMETER;
	crypto_algorithm algorithm;
	efi_status status=load_algorithm(domain,args[1],&algorithm);
	if(status!=EFI_SUCCESS)return status;
	uintn_t size=crypto_hash_size(algorithm);
	return mm_copy_to_user(domain->mm,args[2],&size,sizeof(size))?EFI_INVALID_PARAMETER:EFI_SUCCESS;
}

static efi_status calculate(efi_domain*domain,const uint64_t*args){
	crypto_algorithm algorithm;
	efi_status status=load_algorithm(domain,args[1],&algorithm);
	if(status!=EFI_SUCCESS)return status;
	if(!args[3]||!args[4]||args[3]>UINTN_MAX||args[4]>SIZE_MAX||args[5]>UINTN_MAX||
		!efi_provider_user_range(domain->mm,args[3],args[4],VM_READ)||
		!efi_provider_user_range(domain->mm,args[5],sizeof(uintn_t),VM_READ))return EFI_INVALID_PARAMETER;
	uintn_t destination=0;
	if(mm_copy_from_user(domain->mm,&destination,args[5],sizeof(destination)))return EFI_INVALID_PARAMETER;
	size_t size=crypto_hash_size(algorithm);
	if(!efi_provider_user_range(domain->mm,destination,size,VM_WRITE))return EFI_INVALID_PARAMETER;
	if(args[2])return EFI_UNSUPPORTED;
	crypto_hash*hash=crypto_hash_create(algorithm);
	if(!hash)return EFI_OUT_OF_RESOURCES;
	uint8_t chunk[512],digest[CRYPTO_SHA512_DIGEST_SIZE];
	for(uint64_t offset=0;offset<args[4];){
		if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE){status=EFI_ABORTED;break;}
		size_t count=MIN(sizeof(chunk),args[4]-offset);
		if(mm_copy_from_user(domain->mm,chunk,args[3]+offset,count)){status=EFI_INVALID_PARAMETER;break;}
		if(crypto_hash_update(hash,chunk,count)){status=EFI_OUT_OF_RESOURCES;break;}
		offset+=count;
	}
	if(status==EFI_SUCCESS&&crypto_hash_final(hash,digest,sizeof(digest)))status=EFI_OUT_OF_RESOURCES;
	if(status==EFI_SUCCESS&&mm_copy_to_user(domain->mm,destination,digest,size))status=EFI_INVALID_PARAMETER;
	memzero(chunk,sizeof(chunk));
	memzero(digest,sizeof(digest));
	crypto_hash_free(hash);
	return status;
}

static unsigned argument_count(unsigned method){
	static const uint8_t counts[HASH_METHOD_COUNT]={2,2,3,6};
	return method<HASH_METHOD_COUNT?counts[method]:0;
}

static efi_status invoke(efi_domain*domain,void*data,unsigned method,const uint64_t*args){
	hash_state*state=data;
	if(method>=HASH_METHOD_COUNT)return EFI_UNSUPPORTED;
	if(method==HASH_CREATE_CHILD||method==HASH_DESTROY_CHILD){
		if(args[0]!=state->backing)return EFI_INVALID_PARAMETER;
		return method==HASH_CREATE_CHILD?create_child(domain,state,args[1]):destroy_child(domain,state,args[1]);
	}
	for(list*node=list_first(state->children);node;node=list_next(node)){
		container_val(child,node,hash_child,node);
		if(args[0]!=child->backing)continue;
		return method==HASH_GET_SIZE?get_size(domain,args):calculate(domain,args);
	}
	return EFI_INVALID_PARAMETER;
}

static const efi_provider_ops hash_provider={
	.type=EFI_PROVIDER_HASH,
	.create=create,
	.destroy=destroy,
	.argument_count=argument_count,
	.invoke=invoke,
};

REGISTER_EFI_PROVIDER(hash_provider);
