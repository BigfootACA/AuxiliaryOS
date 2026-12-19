/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "userdata-keymint-runtime"
#include<defines.h>
#include<errno.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/crypt/crypto.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/storage/userdata-keymint-runtime.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>

typedef struct userdata_metadata_bus{
	userdata_metadata_runtime*runtime;
	ipcbus_kmethod*open;
	ipcbus_kmethod*close;
	ipcbus_kproperty*state;
}userdata_metadata_bus;

static userdata_metadata_bus metadata_bus;
static mutex metadata_lock=mutex_initiator("userdata-metadata");
static userdata_metadata_runtime global_runtime={.enforcing=true};

static bool digits(const char*value,size_t size){
	for(size_t i=0;i<size;i++)if(value[i]<'0'||value[i]>'9')return false;
	return true;
}

static unsigned decimal(const char*value,size_t size){
	unsigned result=0;
	for(size_t i=0;i<size;i++)result=result*10U+(value[i]-'0');
	return result;
}

int userdata_metadata_compare_patch(const char*h,size_t header_size,
	const char*a,size_t android_size){
	unsigned hy,hm,ay,am,day,max_day;
	if(!h||!a||!header_size||!android_size)return ENODATA;
	if(header_size!=7U||android_size!=10U||h[4]!='-'||a[4]!='-'||a[7]!='-'||
		!digits(h,4)||!digits(h+5,2)||!digits(a,4)||!digits(a+5,2)||!digits(a+8,2))return EINVAL;
	hy=decimal(h,4);hm=decimal(h+5,2);ay=decimal(a,4);am=decimal(a+5,2);day=decimal(a+8,2);
	if(hy<2000U||hy>2127U||!hm||hm>12U||!ay||!am||am>12U||!day)return EINVAL;
	max_day=am==2U?28U+(!(ay%4U)&&(ay%100U||!(ay%400U))):30U+((am<8U)==(am%2U!=0));
	if(day>max_day)return EINVAL;
	if(hy<ay||(hy==ay&&hm<am))return -1;
	if(hy>ay||(hy==ay&&hm>am))return 1;
	return 0;
}

static void runtime_reason(userdata_metadata_runtime*runtime,const char*reason,int error){
	runtime->state.error=error;
	strlcpy(runtime->state.reason,reason,sizeof(runtime->state.reason));
}

static bool request_valid(const userdata_metadata_request*request){
	if(!request||!request->userdata_partuuid||!request->metadata_partuuid||
		!request->dm_params||!request->dm_params_size||
		request->dm_params_size>USERDATA_METADATA_DM_PARAMS_MAX||
		strlen(request->userdata_partuuid)>=USERDATA_METADATA_PARTUUID_MAX||
		strlen(request->metadata_partuuid)>=USERDATA_METADATA_PARTUUID_MAX)return false;
	return true;
}

static bool provider_valid(const userdata_metadata_provider*provider){
	return provider&&provider->acquire&&provider->install&&provider->remove;
}

int userdata_metadata_runtime_init(userdata_metadata_runtime*runtime,
	const userdata_metadata_provider*provider,bool enforcing){
	if(!runtime||(provider&&!provider_valid(provider)))return EINVAL;
	memset(runtime,0,sizeof(*runtime));
	if(provider)runtime->provider=*provider;
	runtime->enforcing=enforcing;
	runtime->state.phase=USERDATA_METADATA_IDLE;
	return 0;
}

int userdata_metadata_configure_provider(const userdata_metadata_provider*provider){
	int r=0;
	if(!provider_valid(provider))return EINVAL;
	mutex_lock_uninterruptible(&metadata_lock);
	if(global_runtime.provider.acquire||global_runtime.conversion_used||global_runtime.state.poisoned)r=EBUSY;
	else global_runtime.provider=*provider;
	mutex_unlock(&metadata_lock);
	return r;
}

int userdata_metadata_runtime_open(userdata_metadata_runtime*runtime,
	const userdata_metadata_request*request,userdata_metadata_result*result,
	bool root,bool service){
	uint8_t wrapped[USERDATA_METADATA_WRAPPED_SIZE]={0};
	bool converted=false;
	int r,compare;
	if(!runtime||!request||!result)return EINVAL;
	if(!root|| (runtime->enforcing&&!service))return EPERM;
	if(!request_valid(request))return EINVAL;
	mutex_lock_uninterruptible(&metadata_lock);
	if(runtime->state.phase==USERDATA_METADATA_READY||runtime->state.phase==USERDATA_METADATA_CLOSED){
		r=EALREADY;
		runtime_reason(runtime,"userdata.shrink.conversion_used",r);
		goto out;
	}
	if(runtime->state.poisoned){r=EROFS;goto out;}
	if(runtime->state.patch_older){r=EPERM;goto out;}
	runtime->state.phase=USERDATA_METADATA_INPUT;
	compare=userdata_metadata_compare_patch(request->boot_patch_level,request->boot_patch_level_size,
		request->android_patch_level,request->android_patch_level_size);
	if(compare==ENODATA){
		r=EPERM;
		runtime_reason(runtime,"userdata.shrink.patch_unknown",r);
		goto poison;
	}
	if(compare<0){
		r=EPERM;
		runtime->state.patch_older=true;
		runtime_reason(runtime,"userdata.shrink.patch_older",r);
		goto no_poison;
	}
	if(compare>1||request->os_patch_level!=decimal(request->boot_patch_level,4)*100U+
		decimal(request->boot_patch_level+5,2)){
		r=EPROTO;
		runtime_reason(runtime,"userdata.shrink.patch_invalid",r);
		goto poison;
	}
	if(!runtime->provider.acquire){
		r=ENOTSUP;
		runtime_reason(runtime,"userdata.shrink.disabled",r);
		goto no_poison;
	}
	if(runtime->conversion_used){
		r=EALREADY;
		runtime_reason(runtime,"userdata.shrink.conversion_used",r);
		goto poison;
	}
	runtime->conversion_used=true;
	runtime->state.phase=USERDATA_METADATA_CONFIGURE;
	r=runtime->provider.acquire(runtime->provider.data,request,wrapped,&converted);
	runtime->state.conversions+=converted;
	if(r){
		runtime_reason(runtime,r==EKEYREJECTED?"userdata.shrink.version_mismatch":
			r==EBUSY?"userdata.shrink.metadata_state":r==EALREADY?"userdata.shrink.conversion_used":
			"userdata.shrink.keymint_policy",r);
		goto poison;
	}
	if(!converted){r=EPROTO;runtime_reason(runtime,"userdata.shrink.keymint_policy",r);goto poison;}
	memset(result,0,sizeof(*result));
	runtime->state.phase=USERDATA_METADATA_CONVERT;
	r=runtime->provider.install(runtime->provider.data,request,wrapped,result->disk,sizeof(result->disk));
	crypto_memzero(wrapped,sizeof(wrapped));
	if(r){
		runtime_reason(runtime,"userdata.shrink.key_verify",r);
		goto poison;
	}
	runtime->state.phase=USERDATA_METADATA_READY;
	runtime->state.key_present=true;
	runtime->state.lease=++runtime->state.opens;
	result->lease=runtime->state.lease;
	runtime_reason(runtime,"",0);
	r=0;
	goto out;
poison:
	runtime->state.poisoned=true;
	runtime->state.phase=USERDATA_METADATA_POISONED;
	goto out;
no_poison:
	runtime->state.phase=USERDATA_METADATA_IDLE;
out:
	crypto_memzero(wrapped,sizeof(wrapped));
	mutex_unlock(&metadata_lock);
	return r;
}

int userdata_metadata_runtime_close(userdata_metadata_runtime*runtime,uint64_t lease,
	bool root,bool service){
	int r=0;
	if(!runtime||!root|| (runtime->enforcing&&!service))return EPERM;
	mutex_lock_uninterruptible(&metadata_lock);
	if(runtime->state.phase!=USERDATA_METADATA_READY||!lease||lease!=runtime->state.lease)r=ENOENT;
	else{
		r=runtime->provider.remove(runtime->provider.data);
		if(r){
			runtime->state.poisoned=true;
			runtime->state.phase=USERDATA_METADATA_POISONED;
			runtime_reason(runtime,"userdata.shrink.key_evict",r);
		}else{
			runtime->state.key_present=false;
			runtime->state.phase=USERDATA_METADATA_CLOSED;
			runtime_reason(runtime,"",0);
		}
	}
	mutex_unlock(&metadata_lock);
	return r;
}

int userdata_metadata_runtime_state(const userdata_metadata_runtime*runtime,
	userdata_metadata_state*state){
	if(!runtime||!state)return EINVAL;
	mutex_lock_uninterruptible(&metadata_lock);
	*state=runtime->state;
	mutex_unlock(&metadata_lock);
	return 0;
}

static int parse_text(ipcbus_view value,const char**text,size_t*size){
	const char*string=ipcbus_view_string(value,size);
	if(!string||memchr(string,0,*size))return EINVAL;
	*text=string;
	return 0;
}

static int parse_open(ipcbus_view request,userdata_metadata_request*out,
	char*userdata_uuid,char*metadata_uuid,char*dm,char*boot_patch,char*android_patch){
	ipcbus_view value;
	int64_t integer;
	size_t size;
	const char*text;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return EINVAL;
	memset(out,0,sizeof(*out));
	value=ipcbus_view_get(request,"os_version");
	if(!ipcbus_view_int(value,&integer)||integer<0||integer>UINT32_MAX)return EINVAL;
	out->os_version=integer;
	value=ipcbus_view_get(request,"os_patch_level");
	if(!ipcbus_view_int(value,&integer)||integer<0||integer>UINT32_MAX)return EINVAL;
	out->os_patch_level=integer;
	value=ipcbus_view_get(request,"vendor_patch_level");
	if(!ipcbus_view_int(value,&integer)||integer<0||integer>UINT32_MAX)return EINVAL;
	out->vendor_patch_level=integer;
	if(parse_text(ipcbus_view_get(request,"userdata_partuuid"),&text,&size)||size>=USERDATA_METADATA_PARTUUID_MAX)return EINVAL;
	memcpy(userdata_uuid,text,size);userdata_uuid[size]=0;out->userdata_partuuid=userdata_uuid;
	if(parse_text(ipcbus_view_get(request,"metadata_partuuid"),&text,&size)||size>=USERDATA_METADATA_PARTUUID_MAX)return EINVAL;
	memcpy(metadata_uuid,text,size);metadata_uuid[size]=0;out->metadata_partuuid=metadata_uuid;
	if(parse_text(ipcbus_view_get(request,"dm_params"),&text,&size)||size>USERDATA_METADATA_DM_PARAMS_MAX)return EINVAL;
	memcpy(dm,text,size);dm[size]=0;out->dm_params=dm;out->dm_params_size=size;
	if(parse_text(ipcbus_view_get(request,"boot_patch_level"),&text,&size)||size>=USERDATA_METADATA_PATCH_MAX)return EINVAL;
	memcpy(boot_patch,text,size);out->boot_patch_level=boot_patch;out->boot_patch_level_size=size;
	if(parse_text(ipcbus_view_get(request,"android_patch_level"),&text,&size)||size>=USERDATA_METADATA_PATCH_MAX)return EINVAL;
	memcpy(android_patch,text,size);out->android_patch_level=android_patch;out->android_patch_level_size=size;
	return 0;
}

static int method_open(ipcbus_kcall*call,void*data){
	userdata_metadata_runtime*runtime=data;
	userdata_metadata_request request;
	userdata_metadata_result result;
	char userdata_uuid[USERDATA_METADATA_PARTUUID_MAX],metadata_uuid[USERDATA_METADATA_PARTUUID_MAX];
	char dm[USERDATA_METADATA_DM_PARAMS_MAX+1],boot_patch[USERDATA_METADATA_PATCH_MAX],android_patch[USERDATA_METADATA_PATCH_MAX];
	ipcbus_writer writer;
	const void*answer;
	size_t size;
	const char*unit;
	uid_t uid;
	int r;
	ipcbus_kcall_creds(call,&uid,NULL);
	if(uid)return -EPERM;
	unit=ipcbus_kcall_role_unit(call);
	if((r=parse_open(ipcbus_kcall_request(call),&request,userdata_uuid,metadata_uuid,dm,boot_patch,android_patch)))return -r;
	r=userdata_metadata_runtime_open(runtime,&request,&result,true,unit&&!strcmp(unit,"auxinstall"));
	if(r)return -r;
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"lease");ipcbus_write_int(&writer,(int64_t)result.lease);
	ipcbus_write_key(&writer,"disk");ipcbus_write_string(&writer,result.disk);ipcbus_write_map_end(&writer);
	r=ipcbus_writer_finish(&writer,&answer,&size);if(!r)r=ipcbus_kcall_reply(call,answer,size);ipcbus_writer_fini(&writer);
	if(r)(void)userdata_metadata_runtime_close(runtime,result.lease,true,true);
	return r?-r:0;
}

static int method_close(ipcbus_kcall*call,void*data){
	userdata_metadata_runtime*runtime=data;
	ipcbus_view value=ipcbus_view_get(ipcbus_kcall_request(call),"lease");
	const char*unit=ipcbus_kcall_role_unit(call);
	int64_t lease;
	uid_t uid;
	ipcbus_kcall_creds(call,&uid,NULL);
	if(uid||!ipcbus_view_int(value,&lease)||lease<=0)return -EPERM;
	return -userdata_metadata_runtime_close(runtime,(uint64_t)lease,true,unit&&!strcmp(unit,"auxinstall"));
}

static int property_state(ipcbus_writer*writer,const ipcbus_kread*read,void*data){
	userdata_metadata_runtime*runtime=data;
	userdata_metadata_state state;
	if(read->uid)return EACCES;
	if(userdata_metadata_runtime_state(runtime,&state))return EIO;
	ipcbus_write_map_begin(writer);ipcbus_write_key(writer,"phase");ipcbus_write_int(writer,state.phase);
	ipcbus_write_key(writer,"errno");ipcbus_write_int(writer,state.error);
	ipcbus_write_key(writer,"opens");ipcbus_write_int(writer,state.opens);
	ipcbus_write_key(writer,"conversions");ipcbus_write_int(writer,state.conversions);
	ipcbus_write_key(writer,"poisoned");ipcbus_write_bool(writer,state.poisoned);
	ipcbus_write_key(writer,"patch_older");ipcbus_write_bool(writer,state.patch_older);
	ipcbus_write_key(writer,"reason");ipcbus_write_string(writer,state.reason);
	return ipcbus_write_map_end(writer);
}

int userdata_metadata_register(userdata_metadata_runtime*runtime){
	int r;
	if(!runtime||metadata_bus.runtime)return EBUSY;
	metadata_bus.runtime=runtime;
	r=ipcbus_kmethod_create_group(USERDATA_METADATA_PATH,"Open",0,0,0600,method_open,runtime,&metadata_bus.open);
	if(!r)r=ipcbus_kmethod_create_group(USERDATA_METADATA_PATH,"Close",0,0,0600,method_close,runtime,&metadata_bus.close);
	if(!r)r=ipcbus_kproperty_create_lazy(USERDATA_METADATA_PATH,"State",IPCBUS_PROP_READONLY,0400,NULL,property_state,runtime,&metadata_bus.state);
	if(r)userdata_metadata_unregister(runtime);
	return r;
}

void userdata_metadata_unregister(userdata_metadata_runtime*runtime){
	if(!runtime||metadata_bus.runtime!=runtime)return;
	if(metadata_bus.state)ipcbus_kproperty_destroy(metadata_bus.state);
	if(metadata_bus.close)ipcbus_kmethod_destroy(metadata_bus.close);
	if(metadata_bus.open)ipcbus_kmethod_destroy(metadata_bus.open);
	metadata_bus=(userdata_metadata_bus){0};
}

static void userdata_metadata_probe_init(void){
	(void)userdata_metadata_register(&global_runtime);
}

REGISTER_PROBE_INIT(userdata_metadata_probe_init);
