/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"domain-private.h"
#include<efi/efi_string.h>
#include<kernel/firmware/efi-path.h>
#include<kernel/firmware/efi-variable.h>
#include<kernel/ipc/ipcbus.h>

#define EFI_VARIABLE_BUS_PATH "/kernel/efi/variables"

static ipcbus_kmethod*info_method,*list_method,*get_method,*set_method,*snapshot_method;
static mutex variable_lock=mutex_initiator("efi-variables");

static size_t name_bytes(const char16*name){
	if(!name)return 0;
	for(size_t i=0;i<EFI_VARIABLE_NAME_MAX;i++)if(!name[i])return (i+1)*sizeof(char16);
	return 0;
}

static int status_errno(efi_status status){
	switch(status){
		case EFI_SUCCESS:return 0;
		case EFI_NOT_FOUND:return -ENOENT;
		case EFI_OUT_OF_RESOURCES:return -ENOSPC;
		case EFI_SECURITY_VIOLATION:return -EACCES;
		case EFI_WRITE_PROTECTED:return -EROFS;
		case EFI_ABORTED:return -ECANCELED;
		case EFI_UNSUPPORTED:return -EOPNOTSUPP;
		case EFI_INVALID_PARAMETER:return -EINVAL;
		default:return -EIO;
	}
}

static efi_domain*request_domain(ipcbus_view request){
	int64_t id=1,generation=0;
	ipcbus_view_int(ipcbus_view_get(request,"Id"),&id);
	ipcbus_view_int(ipcbus_view_get(request,"Generation"),&generation);
	if(id<1||generation<0){errno=EINVAL;return NULL;}
	efi_domain*domain=id==1?efi_domain_default_get():efi_domain_find_get((uint64_t)id);
	if(!domain){errno=ENOENT;return NULL;}
	efi_domain_info info;
	if(efi_domain_query(domain,&info)||info.state!=EFI_DOMAIN_LIVE||
		(generation&&(uint64_t)generation!=info.generation)){
		efi_domain_unref(domain);
		errno=ESTALE;
		return NULL;
	}
	return domain;
}

static efi_status write_item(const efi_variable_item*item,void*context){
	ipcbus_writer*w=context;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"Name");
	ipcbus_write_blob(w,item->name,name_bytes(item->name));
	ipcbus_write_key(w,"Guid");
	ipcbus_write_blob(w,&item->guid,sizeof(item->guid));
	ipcbus_write_key(w,"Attributes");
	ipcbus_write_int(w,item->attrs);
	ipcbus_write_key(w,"Data");
	ipcbus_write_blob(w,item->data,item->len);
	ipcbus_write_map_end(w);
	return EFI_SUCCESS;
}

static efi_status write_persistent_item(const efi_variable_item*item,void*context){
	if(!(item->attrs&EFI_VARIABLE_NON_VOLATILE))return EFI_SUCCESS;
	return write_item(item,context);
}

static void write_state(ipcbus_writer*w,efi_domain*domain,uint64_t maximum,uint64_t remaining,uint64_t variable_max){
	efi_variable_state state={0};
	efi_variable_get_state(domain,&state);
	ipcbus_write_key(w,"Maximum");
	ipcbus_write_int(w,maximum);
	ipcbus_write_key(w,"Remaining");
	ipcbus_write_int(w,remaining);
	ipcbus_write_key(w,"VariableMaximum");
	ipcbus_write_int(w,variable_max);
	ipcbus_write_key(w,"StorageUsed");
	ipcbus_write_int(w,state.storage_used);
	ipcbus_write_key(w,"Generation");
	ipcbus_write_int(w,state.generation);
	ipcbus_write_key(w,"ReadOnly");
	ipcbus_write_bool(w,state.read_only);
}

static int variable_info(ipcbus_kcall*call,void*priv){
	(void)priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	efi_domain*domain=request_domain(request);
	if(!domain)return -errno;
	uint64_t maximum=0,remaining=0,variable_max=0;
	efi_status status=efi_variable_query(
		domain,EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS,
		&maximum,&remaining,&variable_max
	);
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	write_state(&w,domain,maximum,remaining,variable_max);
	ipcbus_write_map_end(&w);
	efi_domain_unref(domain);
	const void*data;
	size_t len;
	int r=status_errno(status);
	if(!r&&(r=ipcbus_writer_finish(&w,&data,&len)))r=-r;
	if(!r&&(r=ipcbus_kcall_reply(call,data,len)))r=-r;
	ipcbus_writer_fini(&w);
	return r;
}

static int variable_snapshot(ipcbus_kcall*call,void*priv){
	(void)priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	efi_domain*domain=request_domain(request);
	if(!domain)return -errno;
	uint64_t maximum=0,remaining=0,variable_max=0;
	efi_status status=efi_variable_query(
		domain,EFI_VARIABLE_BOOTSERVICE_ACCESS|EFI_VARIABLE_RUNTIME_ACCESS,
		&maximum,&remaining,&variable_max
	);
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	write_state(&w,domain,maximum,remaining,variable_max);
	ipcbus_write_key(&w,"Variables");
	ipcbus_write_array_begin(&w);
	size_t used=0;
	if(status==EFI_SUCCESS)status=efi_variable_snapshot_all(domain,write_persistent_item,&w,&used);
	ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	efi_domain_unref(domain);
	const void*data;
	size_t len;
	int r=status_errno(status);
	if(!r&&(r=ipcbus_writer_finish(&w,&data,&len)))r=-r;
	if(!r&&(r=ipcbus_kcall_reply(call,data,len)))r=-r;
	ipcbus_writer_fini(&w);
	return r;
}

static int convert_name(const char*name,char16**out){
	size_t units=0;
	int r=efi_utf8_to_utf16(name,NULL,0,&units);
	if(r)return -r;
	if(!units||units>=EFI_VARIABLE_NAME_MAX)return -EINVAL;
	char16*text=malloc((units+1)*sizeof(*text));
	if(!text)return -ENOMEM;
	r=efi_utf8_to_utf16(name,text,units+1,&units);
	if(r){
		free(text);
		return -r;
	}
	*out=text;
	return 0;
}

static int variable_get(ipcbus_kcall*call,void*priv){
	(void)priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*name=ipcbus_view_string(ipcbus_view_get(request,"Name"),NULL);
	if(!name)return -EINVAL;
	efi_guid guid={0};
	size_t size=0;
	const void*guid_data=ipcbus_view_blob(ipcbus_view_get(request,"Guid"),&size);
	if(guid_data){
		if(size!=sizeof(guid))return -EINVAL;
		memcpy(&guid,guid_data,sizeof(guid));
	}
	char16*text=NULL;
	int r=convert_name(name,&text);
	if(r)return r;
	efi_domain*domain=request_domain(request);
	if(!domain){
		free(text);
		return -errno;
	}
	uint32_t attributes=0;
	uintn_t length=0;
	efi_status status=efi_variable_get(domain,text,&guid,&attributes,&length,NULL);
	if(status!=EFI_BUFFER_TOO_SMALL||!length){
		efi_domain_unref(domain);
		free(text);
		return status_errno(status);
	}
	void*data=malloc(length);
	if(!data){
		efi_domain_unref(domain);
		free(text);
		return -ENOMEM;
	}
	status=efi_variable_get(domain,text,&guid,&attributes,&length,data);
	efi_domain_unref(domain);
	if(status!=EFI_SUCCESS||!(attributes&EFI_VARIABLE_NON_VOLATILE)){
		free(data);
		free(text);
		return status==EFI_SUCCESS?-ENOENT:status_errno(status);
	}
	efi_variable_item item={
		.guid=guid,.name=text,.attrs=attributes,.data=data,.len=length,
	};
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	write_item(&item,&w);
	free(data);
	free(text);
	const void*output;
	size_t output_len;
	r=ipcbus_writer_finish(&w,&output,&output_len);
	if(r)r=-r;
	if(!r&&(r=ipcbus_kcall_reply(call,output,output_len)))r=-r;
	ipcbus_writer_fini(&w);
	return r;
}

static int variable_set(ipcbus_kcall*call,void*priv){
	(void)priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*name=ipcbus_view_string(ipcbus_view_get(request,"Name"),NULL);
	ipcbus_view data_view=ipcbus_view_get(request,"Data");
	size_t data_len=0;
	const void*data=ipcbus_view_blob(data_view,&data_len);
	int64_t attributes=0;
	if(!name||!ipcbus_view_int(ipcbus_view_get(request,"Attributes"),&attributes)||
		(ipcbus_view_type(data_view)!=IPCBUS_TYPE_NULL&&!data))return -EINVAL;
	if(attributes<0||(uint64_t)attributes>UINT32_MAX)return -EINVAL;
	efi_guid guid={0};
	size_t guid_len=0;
	const void*guid_data=ipcbus_view_blob(ipcbus_view_get(request,"Guid"),&guid_len);
	if(guid_data){
		if(guid_len!=sizeof(guid))return -EINVAL;
		memcpy(&guid,guid_data,sizeof(guid));
	}
	char16*text=NULL;
	int r=convert_name(name,&text);
	if(r)return r;
	efi_domain*domain=request_domain(request);
	if(!domain){
		free(text);
		return -errno;
	}
	efi_status status=efi_variable_set(
		domain,text,&guid,(uint32_t)attributes,data_len,data
	);
	efi_domain_unref(domain);
	free(text);
	return status_errno(status);
}

static int variable_list(ipcbus_kcall*call,void*priv){
	(void)priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	efi_domain*domain=request_domain(request);
	if(!domain)return -errno;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"Variables");
	ipcbus_write_array_begin(&w);
	size_t used=0;
	efi_status status=efi_variable_snapshot_all(domain,write_persistent_item,&w,&used);
	ipcbus_write_array_end(&w);
	ipcbus_write_key(&w,"StorageUsed");
	ipcbus_write_int(&w,used);
	ipcbus_write_map_end(&w);
	efi_domain_unref(domain);
	const void*data;
	size_t len;
	int r=status_errno(status);
	if(!r&&(r=ipcbus_writer_finish(&w,&data,&len)))r=-r;
	if(!r&&(r=ipcbus_kcall_reply(call,data,len)))r=-r;
	ipcbus_writer_fini(&w);
	return r;
}

static int create_method(const char*name,ipcbus_kmethod_fn function,ipcbus_kmethod**out){
	int r=ipcbus_kmethod_create(EFI_VARIABLE_BUS_PATH,name,function,NULL,out);
	if(!r&&(r=ipcbus_kmethod_set_perm(*out,0,0,0600,NULL,0))){
		ipcbus_kmethod_destroy(*out);
		*out=NULL;
	}
	return r;
}

static int prepare(void){
	int r=0;
	mutex_lock_uninterruptible(&variable_lock);
	if(info_method)goto done;
	if(!(r=create_method("Info",variable_info,&info_method))&&
		!(r=create_method("List",variable_list,&list_method))&&
		!(r=create_method("Get",variable_get,&get_method))&&
		!(r=create_method("Set",variable_set,&set_method))&&
		!(r=create_method("Snapshot",variable_snapshot,&snapshot_method)))goto done;
	ipcbus_kmethod_destroy(snapshot_method);snapshot_method=NULL;
	ipcbus_kmethod_destroy(set_method);set_method=NULL;
	ipcbus_kmethod_destroy(get_method);get_method=NULL;
	ipcbus_kmethod_destroy(list_method);list_method=NULL;
	ipcbus_kmethod_destroy(info_method);info_method=NULL;
done:
	mutex_unlock(&variable_lock);
	return r;
}
REGISTER_IPCBUS_NAMESPACE(efi_variables,EFI_VARIABLE_BUS_PATH,prepare);
