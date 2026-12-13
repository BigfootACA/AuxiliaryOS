/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"domain-private.h"
#include"variable-store.h"
#include<kernel/fs/filesystem.h>
#include<kernel/firmware/efi-variable.h>
#include<kernel/firmware/efi-protocol.h>
#include<efi/protocols/device_path.h>
#include<efi/protocols/simple_text_input.h>
#include<efi/protocols/simple_text_output.h>
#include<kernel/security/security.h>
#include<kernel/security/read-file.h>

#define EFI_VARIABLE_STORE_DIRECTORY "/var/lib/efi"
#define EFI_VARIABLE_STORE_BASENAME "variables"

static size_t name_bytes_limit(const char16*name,size_t limit){
	if(!name)return 0;
	for(size_t i=0;i<limit;i++)if(!name[i])return (i+1)*sizeof(char16);
	return 0;
}

static size_t name_bytes(const char16*name){
	return name_bytes_limit(name,EFI_VARIABLE_NAME_MAX);
}

static efi_domain_variable*find_locked(efi_domain*domain,const char16*name,const efi_guid*guid);
static void release_variable(efi_domain_variable*variable);

static bool name_equal(const char16*left,const char16*right){
	size_t left_bytes=name_bytes(left),right_bytes=name_bytes(right);
	return left_bytes&&left_bytes==right_bytes&&!memcmp(left,right,left_bytes);
}

static efi_status attribute_status(uint32_t attributes,bool deleting){
	if(attributes&~EFI_VARIABLE_ATTRIBUTES_MASK)return EFI_INVALID_PARAMETER;
	if((attributes&EFI_VARIABLE_RUNTIME_ACCESS)&&!(attributes&EFI_VARIABLE_BOOTSERVICE_ACCESS))return EFI_INVALID_PARAMETER;
	if(!deleting&&!(attributes&EFI_VARIABLE_BOOTSERVICE_ACCESS))return EFI_INVALID_PARAMETER;
	if(attributes&(EFI_VARIABLE_AUTHENTICATED_WRITE_ACCESS|EFI_VARIABLE_TIME_BASED_AUTHENTICATED_WRITE_ACCESS))
		return EFI_SECURITY_VIOLATION;
	return EFI_SUCCESS;
}

static const efi_guid global_variable_guid={0x8be4df61,0x93ca,0x11d2,{0xaa,0x0d,0x00,0xe0,0x98,0x03,0x2b,0x8c}};

static efi_status seed_locked(efi_domain*domain,const char16*name,const void*data,size_t size,
	uint32_t attributes,bool read_only){
	efi_domain_variable*variable=find_locked(domain,name,&global_variable_guid);
	size_t name_size=name_bytes(name);
	if(variable){
		if(read_only)variable->read_only=true;
		return EFI_SUCCESS;
	}
	if(!name_size||name_size<=sizeof(char16)||size>EFI_VARIABLE_DATA_MAX||
		domain->variable_bytes>EFI_VARIABLE_STORAGE_MAX-(sizeof(*variable)+name_size+size))
		return EFI_OUT_OF_RESOURCES;
	variable=zalloc(sizeof(*variable));
	if(!variable||!(variable->item.name=malloc(name_size))||
		(size&&!(variable->item.data=malloc(size)))){
		release_variable(variable);
		return EFI_OUT_OF_RESOURCES;
	}
	memcpy(variable->item.name,name,name_size);
	if(size)memcpy(variable->item.data,data,size);
	variable->item.guid=global_variable_guid;
	variable->item.attrs=attributes;
	variable->item.len=size;
	variable->read_only=read_only;
	if(list_obj_add(&domain->variables,&variable->node)){
		release_variable(variable);
		return EFI_OUT_OF_RESOURCES;
	}
	domain->variable_bytes+=sizeof(*variable)+name_size+size;
	return EFI_SUCCESS;
}

static efi_status seed_item(efi_domain*domain,const char16*name,const void*data,size_t size,
	uint32_t attributes,bool read_only){
	efi_status status;
	mutex_lock_uninterruptible(&domain->variable_lock);
	status=__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)==EFI_DOMAIN_LIVE?
		seed_locked(domain,name,data,size,attributes,read_only):EFI_ABORTED;
	mutex_unlock(&domain->variable_lock);
	return status;
}

static efi_status seed_protocol_path(efi_domain*domain,const char16*name,uintn_t handle){
	uintn_t path_address=0;
	void*path=NULL;
	size_t path_size=0;
	efi_status status=efi_protocol_lookup(domain,handle,&gEfiDevicePathProtocolGuid,&path_address);
	if(status!=EFI_SUCCESS)return status;
	status=efi_protocol_read_path(domain,path_address,&path,&path_size);
	if(status==EFI_SUCCESS)status=seed_item(domain,name,path,path_size,
		EFI_VARIABLE_ATTRIBUTE_NV_BS_RT,false);
	free(path);
	return status;
}

efi_status efi_variables_seed_globals(efi_domain*domain){
	static const char platform_lang[]="en-US";
	static const char platform_lang_codes[]="en-US;en";
	static const uint64_t indications=0;
	efi_protocol_view input={0},*outputs=NULL;
	size_t output_count=0,output_capacity=0;
	efi_status status;
	if(!domain)return EFI_INVALID_PARAMETER;
	status=seed_item(domain,L"OsIndicationsSupported",&indications,sizeof(indications),
		EFI_VARIABLE_ATTRIBUTE_BS_RT,true);
	if(status!=EFI_SUCCESS)return status;
	status=seed_item(domain,L"PlatformLang",platform_lang,sizeof(platform_lang),
		EFI_VARIABLE_ATTRIBUTE_NV_BS_RT,false);
	if(status!=EFI_SUCCESS)return status;
	status=seed_item(domain,L"PlatformLangCodes",platform_lang_codes,sizeof(platform_lang_codes),
		EFI_VARIABLE_ATTRIBUTE_BS_RT,true);
	if(status!=EFI_SUCCESS)return status;
	if(efi_protocol_view_first(domain,&gEfiSimpleTextInProtocolGuid,&input)==EFI_SUCCESS)
		(void)seed_protocol_path(domain,L"ConIn",input.handle);
	if(efi_protocol_views(domain,&gEfiSimpleTextOutProtocolGuid,NULL,0,&output_capacity)==EFI_BUFFER_TOO_SMALL&&output_capacity){
		outputs=calloc(output_capacity,sizeof(*outputs));
		if(outputs&&efi_protocol_views(domain,&gEfiSimpleTextOutProtocolGuid,outputs,output_capacity,&output_count)!=EFI_SUCCESS)
			output_count=0;
	}
	if(output_count>0){
		(void)seed_protocol_path(domain,L"ConOut",outputs[0].handle);
		(void)seed_protocol_path(domain,L"ErrOut",outputs[output_count>1?1:0].handle);
	}
	free(outputs);
	return EFI_SUCCESS;
}

efi_status efi_variables_seed_image(efi_domain*domain,const void*path,size_t path_size){
	uint8_t*option;
	char16 description[]=L"AuxiliaryOS EFI";
	efi_status status;
	size_t description_size=sizeof(description),total=6+description_size+path_size;
	uint16_t path_length;
	uint16_t boot_number=0;
	if(!domain||!path||path_size<sizeof(efi_device_path_protocol)||path_size>UINT16_MAX)return EFI_INVALID_PARAMETER;
	if(total>EFI_VARIABLE_DATA_MAX||path_size>UINT16_MAX-sizeof(efi_device_path_protocol))return EFI_OUT_OF_RESOURCES;
	path_length=(uint16_t)path_size;
	option=calloc(1,total);
	if(!option)return EFI_OUT_OF_RESOURCES;
	option[0]=1;
	memcpy(option+4,&path_length,sizeof(path_length));
	memcpy(option+6,description,description_size);
	memcpy(option+6+description_size,path,path_size);
	status=seed_item(domain,L"Boot0000",option,total,EFI_VARIABLE_ATTRIBUTE_NV_BS_RT,false);
	free(option);
	if(status!=EFI_SUCCESS)return status;
	status=seed_item(domain,L"BootOrder",&boot_number,sizeof(boot_number),EFI_VARIABLE_ATTRIBUTE_NV_BS_RT,false);
	if(status!=EFI_SUCCESS)return status;
	return seed_item(domain,L"BootCurrent",&boot_number,sizeof(boot_number),EFI_VARIABLE_ATTRIBUTE_BS_RT,true);
}

static efi_domain_variable*find_locked(efi_domain*domain,const char16*name,const efi_guid*guid){
	list*l;
	if((l=list_first(domain->variables)))do{
		container_val(variable,l,efi_domain_variable,node);
		if(!memcmp(&variable->item.guid,guid,sizeof(*guid))&&name_equal(variable->item.name,name))return variable;
	}while((l=list_next(l)));
	return NULL;
}

static void release_variable(efi_domain_variable*variable){
	free(variable->item.name);
	free(variable->item.data);
	free(variable);
}

static efi_status snapshot(efi_domain*domain,bool runtime_only,efi_variable_snapshot_fn visitor,void*context,size_t*storage_used){
	if(!domain||!visitor||!storage_used)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->variable_lock);
	efi_status status=EFI_SUCCESS;
	if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE)status=EFI_ABORTED;
	else for(list*l=list_first(domain->variables);l;l=list_next(l)){
		container_val(variable,l,efi_domain_variable,node);
		if(runtime_only&&!(variable->item.attrs&EFI_VARIABLE_RUNTIME_ACCESS))continue;
		if((status=visitor(&variable->item,context))!=EFI_SUCCESS)break;
	}
	if(status==EFI_SUCCESS)*storage_used=domain->variable_bytes;
	mutex_unlock(&domain->variable_lock);
	return status;
}

efi_status efi_variable_snapshot_runtime(efi_domain*domain,efi_variable_snapshot_fn visitor,void*context,size_t*storage_used){
	return snapshot(domain,true,visitor,context,storage_used);
}

efi_status efi_variable_snapshot_all(efi_domain*domain,efi_variable_snapshot_fn visitor,void*context,size_t*storage_used){
	return snapshot(domain,false,visitor,context,storage_used);
}

efi_status efi_variable_get_state(efi_domain*domain,efi_variable_state*state){
	if(!domain||!state)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->variable_lock);
	if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE){
		mutex_unlock(&domain->variable_lock);
		return EFI_ABORTED;
	}
	state->generation=domain->variable_generation;
	state->storage_used=domain->variable_bytes;
	state->read_only=domain->variables_read_only||domain->variables_frozen;
	mutex_unlock(&domain->variable_lock);
	return EFI_SUCCESS;
}

void efi_variables_clear(efi_domain*domain){
	mutex_lock_uninterruptible(&domain->variable_lock);
	while(domain->variables){
		container_val(variable,list_first(domain->variables),efi_domain_variable,node);
		list_obj_strip(&domain->variables,&variable->node);
		release_variable(variable);
	}
	domain->variable_bytes=0;
	mutex_unlock(&domain->variable_lock);
}

void efi_variables_mark_read_only(efi_domain*domain){
	if(!domain)return;
	mutex_lock_uninterruptible(&domain->variable_lock);
	domain->variables_read_only=true;
	mutex_unlock(&domain->variable_lock);
}

void efi_variables_freeze(efi_domain*domain){
	if(!domain)return;
	mutex_lock_uninterruptible(&domain->variable_lock);
	domain->variables_frozen=true;
	mutex_unlock(&domain->variable_lock);
}

void efi_variables_thaw(efi_domain*domain){
	if(!domain)return;
	mutex_lock_uninterruptible(&domain->variable_lock);
	domain->variables_frozen=false;
	mutex_unlock(&domain->variable_lock);
}

efi_status efi_variables_attach_store(efi_domain*domain,const char*directory,const char*base){
	if(!domain||!directory||!base)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->variable_lock);
	efi_status status=EFI_SUCCESS;
	if(domain->variable_store)status=EFI_ALREADY_STARTED;
	else{
		int r=efi_variable_store_open(domain,directory,base);
		if(r)status=r==EPROTO?EFI_COMPROMISED_DATA:EFI_DEVICE_ERROR;
		else if((status=efi_variable_store_load(domain))!=EFI_SUCCESS)
			efi_variable_store_close(domain);
	}
	mutex_unlock(&domain->variable_lock);
	return status;
}

void efi_variables_detach_store(efi_domain*domain){
	if(!domain)return;
	mutex_lock_uninterruptible(&domain->variable_lock);
	efi_variable_store_close(domain);
	mutex_unlock(&domain->variable_lock);
}

static int directory_open(file*parent,const char*name,file**out){
	int r=file_open(parent,out,name,FILE_READ|FILE_DIR);
	if(r==ENOENT){
		r=file_mkdir(parent,out,name,0755);
		if(r==EEXIST)r=file_open(parent,out,name,FILE_READ|FILE_DIR);
	}
	return r;
}

efi_status efi_variables_attach_default_store(efi_domain*domain){
	file*root=NULL,*dir=NULL;
	if(!domain)return EFI_INVALID_PARAMETER;
	int r=file_open(NULL,&root,"/var",FILE_READ|FILE_DIR);
	if(!r)r=directory_open(root,"lib",&dir);
	if(!r){
		file_unref(root);
		root=dir;
		dir=NULL;
		r=directory_open(root,"efi",&dir);
	}
	if(dir)file_unref(dir);
	if(root)file_unref(root);
	if(r)return EFI_DEVICE_ERROR;
	efi_status status = efi_variables_attach_store(domain,
		EFI_VARIABLE_STORE_DIRECTORY, EFI_VARIABLE_STORE_BASENAME);
	if (status == EFI_SUCCESS)
		(void)efi_domain_monotonic_init(domain);
	return status;
}

efi_status efi_variables_commit(efi_domain*domain,uint64_t generation){
	if(!domain)return EFI_INVALID_PARAMETER;
	if(!domain->variable_store)return EFI_SUCCESS;
	return efi_variable_store_commit(domain,generation);
}

efi_status efi_variable_get(efi_domain*domain,const char16*name,const efi_guid*guid,uint32_t*attributes,uintn_t*size,void*data){
	efi_domain_variable*variable;
	if(!domain||!guid||!size||name_bytes(name)<=sizeof(char16))return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->variable_lock);
	if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE){
		mutex_unlock(&domain->variable_lock);
		return EFI_ABORTED;
	}
	variable=find_locked(domain,name,guid);
	if(!variable){
		mutex_unlock(&domain->variable_lock);
		return EFI_NOT_FOUND;
	}
	if(attributes)*attributes=(uint32_t)variable->item.attrs;
	if(*size<variable->item.len){
		*size=variable->item.len;
		mutex_unlock(&domain->variable_lock);
		return EFI_BUFFER_TOO_SMALL;
	}
	if(variable->item.len&&!data){
		mutex_unlock(&domain->variable_lock);
		return EFI_INVALID_PARAMETER;
	}
	memcpy(data,variable->item.data,variable->item.len);
	*size=variable->item.len;
	mutex_unlock(&domain->variable_lock);
	return EFI_SUCCESS;
}

efi_status efi_variable_set(efi_domain*domain,const char16*name,const efi_guid*guid,uint32_t attributes,uintn_t size,const void*data){
	efi_domain_variable*variable;
	void*new_data=NULL;
	size_t name_size=name_bytes(name),new_size=size;
	bool append=attributes&EFI_VARIABLE_APPEND_WRITE;
	bool deleting=(!size&&!append)||!attributes;
	bool created=false;
	efi_status attach_status=EFI_SUCCESS;
	efi_status status;
	if(!domain||!guid||name_size<=sizeof(char16)||size>EFI_VARIABLE_DATA_MAX||(size&&!data))return EFI_INVALID_PARAMETER;
	if(security_locked_down(LOCKDOWN_EFI_TEST))return EFI_SECURITY_VIOLATION;
	if((status=attribute_status(attributes,deleting))!=EFI_SUCCESS)return status;
	if(!deleting&&(attributes&EFI_VARIABLE_NON_VOLATILE)&&!domain->variable_store&&domain->id==1)
		attach_status=efi_variables_attach_default_store(domain);
	mutex_lock_uninterruptible(&domain->variable_lock);
	if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE){
		mutex_unlock(&domain->variable_lock);
		return EFI_ABORTED;
	}
	if(domain->variables_read_only||domain->variables_frozen){
		mutex_unlock(&domain->variable_lock);
		return EFI_WRITE_PROTECTED;
	}
	variable=find_locked(domain,name,guid);
	if(variable&&variable->read_only){
		mutex_unlock(&domain->variable_lock);
		return EFI_WRITE_PROTECTED;
	}
	if(!deleting&&(attributes&EFI_VARIABLE_NON_VOLATILE)&&!domain->variable_store&&
		(!variable||!(variable->item.attrs&EFI_VARIABLE_NON_VOLATILE))){
		mutex_unlock(&domain->variable_lock);
		return attach_status==EFI_SUCCESS?EFI_UNSUPPORTED:attach_status;
	}
	if(deleting){
		if(!variable){
			mutex_unlock(&domain->variable_lock);
			return EFI_NOT_FOUND;
		}
		bool persistent=variable->item.attrs&EFI_VARIABLE_NON_VOLATILE;
		domain->variable_bytes-=sizeof(*variable)+name_size+variable->item.len;
		list_obj_strip(&domain->variables,&variable->node);
		status=persistent?efi_variables_commit(domain,domain->variable_generation+1):EFI_SUCCESS;
		if(status==EFI_SUCCESS){
			if(persistent)domain->variable_generation++;
			release_variable(variable);
		}
		else list_obj_add(&domain->variables,&variable->node),domain->variable_bytes+=sizeof(*variable)+name_size+variable->item.len;
		mutex_unlock(&domain->variable_lock);
		return status;
	}
	uint32_t stored_attributes=attributes&~EFI_VARIABLE_APPEND_WRITE;
	if(variable&&variable->item.attrs!=stored_attributes){
		mutex_unlock(&domain->variable_lock);
		return EFI_INVALID_PARAMETER;
	}
	if(!size){
		mutex_unlock(&domain->variable_lock);
		return EFI_SUCCESS;
	}
	if(variable&&append){
		if(variable->item.len>EFI_VARIABLE_DATA_MAX-size){
			mutex_unlock(&domain->variable_lock);
			return EFI_OUT_OF_RESOURCES;
		}
		new_size+=variable->item.len;
	}
	size_t old_size=variable?sizeof(*variable)+name_size+variable->item.len:0;
	uint32_t old_attributes=variable?variable->item.attrs:0;
	size_t old_length=variable?variable->item.len:0;
	if(domain->variable_bytes-old_size>EFI_VARIABLE_STORAGE_MAX-(sizeof(*variable)+name_size+new_size)){
		mutex_unlock(&domain->variable_lock);
		return EFI_OUT_OF_RESOURCES;
	}
	if(!(new_data=malloc(new_size))){
		mutex_unlock(&domain->variable_lock);
		return EFI_OUT_OF_RESOURCES;
	}
	if(variable&&append)memcpy(new_data,variable->item.data,variable->item.len);
	memcpy((uint8_t*)new_data+new_size-size,data,size);
	if(!variable){
		variable=zalloc(sizeof(*variable));
		if(!variable||!(variable->item.name=malloc(name_size))){
			free(variable);
			free(new_data);
			mutex_unlock(&domain->variable_lock);
			return EFI_OUT_OF_RESOURCES;
		}
		memcpy(variable->item.name,name,name_size);
		variable->item.guid=*guid;
		created=true;
		if(list_obj_add(&domain->variables,&variable->node)){
			release_variable(variable);
			free(new_data);
			mutex_unlock(&domain->variable_lock);
			return EFI_OUT_OF_RESOURCES;
		}
	}
	void*old_data=variable->item.data;
	variable->item.data=new_data;
	variable->item.attrs=stored_attributes;
	variable->item.len=new_size;
	domain->variable_bytes=domain->variable_bytes-old_size+sizeof(*variable)+name_size+new_size;
	bool persistent=stored_attributes&EFI_VARIABLE_NON_VOLATILE;
	status=persistent?efi_variables_commit(domain,domain->variable_generation+1):EFI_SUCCESS;
	if(status!=EFI_SUCCESS){
		variable->item.data=old_data;
		variable->item.attrs=old_attributes;
		variable->item.len=old_length;
		domain->variable_bytes=domain->variable_bytes-(sizeof(*variable)+name_size+new_size)+old_size;
		if(created){
			list_obj_strip(&domain->variables,&variable->node);
			release_variable(variable);
		}
		free(new_data);
		mutex_unlock(&domain->variable_lock);
		return status;
	}
	if(persistent)domain->variable_generation++;
	free(old_data);
	mutex_unlock(&domain->variable_lock);
	return EFI_SUCCESS;
}

efi_status efi_variable_update(
	efi_domain*domain,const char16*name,const efi_guid*guid,uint32_t attributes,uintn_t size,efi_variable_update_fn update,void*context
){
	if(!domain||!guid||!update||!size||size>EFI_VARIABLE_DATA_MAX||name_bytes(name)<=sizeof(char16))return EFI_INVALID_PARAMETER;
	efi_status status=attribute_status(attributes,false);
	if(status!=EFI_SUCCESS)return status;
	mutex_lock_uninterruptible(&domain->variable_lock);
	void*copy=NULL;
	if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE){
		status=EFI_ABORTED;
		goto done;
	}
	if(domain->variables_read_only||domain->variables_frozen){
		status=EFI_WRITE_PROTECTED;
		goto done;
	}
	efi_domain_variable*variable=find_locked(domain,name,guid);
	if(!variable){
		status=EFI_NOT_FOUND;
		goto done;
	}
	if(variable->read_only){
		status=EFI_WRITE_PROTECTED;
		goto done;
	}
	if(variable->item.len!=size){
		status=EFI_BAD_BUFFER_SIZE;
		goto done;
	}
	if(variable->item.attrs!=attributes){
		status=EFI_ACCESS_DENIED;
		goto done;
	}
	copy=malloc(size);
	if(!copy){
		status=EFI_OUT_OF_RESOURCES;
		goto done;
	}
	memcpy(copy,variable->item.data,size);
	status=update(copy,size,context);
	if(status==EFI_SUCCESS){
		void*old=variable->item.data,*replacement=copy;
		bool persistent=variable->item.attrs&EFI_VARIABLE_NON_VOLATILE;
		variable->item.data=replacement;
		copy=NULL;
		status=persistent?efi_variables_commit(domain,domain->variable_generation+1):EFI_SUCCESS;
		if(status==EFI_SUCCESS){
			if(persistent)domain->variable_generation++;
			free(old);
		}
		else{
			variable->item.data=old;
			free(replacement);
		}
	}
done:
	free(copy);
	mutex_unlock(&domain->variable_lock);
	return status;
}

efi_status efi_variable_next(efi_domain*domain,uintn_t*size,char16*name,efi_guid*guid){
	list*l;
	efi_domain_variable*variable=NULL;
	size_t input_size;
	bool found=false;
	if(!domain||!size||!name||!guid||*size<sizeof(char16))return EFI_INVALID_PARAMETER;
	input_size=name_bytes_limit(name,MIN(*size/sizeof(char16),EFI_VARIABLE_NAME_MAX));
	if(!input_size||input_size>*size)return EFI_INVALID_PARAMETER;
	mutex_lock_uninterruptible(&domain->variable_lock);
	if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE){
		mutex_unlock(&domain->variable_lock);
		return EFI_ABORTED;
	}
	if(name[0]&&!find_locked(domain,name,guid)){
		mutex_unlock(&domain->variable_lock);
		return EFI_INVALID_PARAMETER;
	}
	if((l=list_first(domain->variables)))do{
		container_val(current,l,efi_domain_variable,node);
		if(!name[0]){
			variable=current;
			found=true;
			break;
		}
		if(!memcmp(&current->item.guid,guid,sizeof(*guid))&&name_equal(current->item.name,name)){
			l=list_next(l);
			if(l){
				container_val(next,l,efi_domain_variable,node);
				variable=next;
				found=true;
			}
			break;
		}
	}while((l=list_next(l)));
	if(!found){
		mutex_unlock(&domain->variable_lock);
		return EFI_NOT_FOUND;
	}
	size_t bytes=name_bytes(variable->item.name);
	if(*size<bytes){
		*size=bytes;
		mutex_unlock(&domain->variable_lock);
		return EFI_BUFFER_TOO_SMALL;
	}
	memcpy(name,variable->item.name,bytes);
	*size=bytes,*guid=variable->item.guid;
	mutex_unlock(&domain->variable_lock);
	return EFI_SUCCESS;
}

efi_status efi_variable_query(efi_domain*domain,uint32_t attributes,uint64_t*max,uint64_t*remaining,uint64_t*variable_max){
	efi_status status;
	if(!domain||!max||!remaining||!variable_max)return EFI_INVALID_PARAMETER;
	if((status=attribute_status(attributes,false))!=EFI_SUCCESS)return status;
	mutex_lock_uninterruptible(&domain->variable_lock);
	if(__atomic_load_n(&domain->state,__ATOMIC_ACQUIRE)!=EFI_DOMAIN_LIVE){
		mutex_unlock(&domain->variable_lock);
		return EFI_ABORTED;
	}
	*max=EFI_VARIABLE_STORAGE_MAX;
	*remaining=*max>domain->variable_bytes?*max-domain->variable_bytes:0;
	*variable_max=EFI_VARIABLE_DATA_MAX;
	mutex_unlock(&domain->variable_lock);
	return EFI_SUCCESS;
}
