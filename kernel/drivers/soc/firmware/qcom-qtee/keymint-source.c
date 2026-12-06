// SPDX-License-Identifier: GPL-2.0-only
#define TAG "qcom-keymint"
#include"keymint-source.h"
#include<kernel/core/cmdline.h>
#include<kernel/storage/ufs-readonly.h>
#include<kernel/core/log.h>
#include<kernel/crypt/crypto.h>
#include<errno.h>
#include<string.h>

typedef struct keymint_capture{
	uint8_t wrapped[USERDATA_KEY_WRAPPED_SIZE];
	unsigned calls;
}keymint_capture;

static int capture_wrapped(void*data,const uint8_t*wrapped,size_t size){
	keymint_capture*capture=data;
	if(!capture||capture->calls||size!=sizeof(capture->wrapped))return EPROTO;
	memcpy(capture->wrapped,wrapped,size);
	capture->calls++;
	return 0;
}

static int acquire(void*data,userdata_key_role role,userdata_key_form form,
	userdata_key_material*material){
	qcom_keymint_key_source*keys=data;
	qcom_keymint_input input;
	keymint_capture capture;
	file*directory;
	int r;
	crypto_memzero(&input,sizeof(input));
	crypto_memzero(&capture,sizeof(capture));
	if(!keys||!material||form!=USERDATA_KEY_WRAPPED)return ENOTSUP;
	if((unsigned)role>=USERDATA_KEY_ROLE_COUNT)return EINVAL;
	directory=keys->directory[role];
	if(!directory)return ENODEV;
	r=qcom_keymint_read_directory(directory,true,&input);
	if(r)goto out;
	input.convert=true;
	input.metadata=capture_wrapped;
	input.metadata_data=&capture;
	r=qcom_keymint_gate(keys->session,keys->app,&input);
	if(r)goto out;
	if(capture.calls!=1){r=EPROTO;goto out;}
	material->form=USERDATA_KEY_WRAPPED;
	material->size=sizeof(capture.wrapped);
	memcpy(material->bytes,capture.wrapped,sizeof(capture.wrapped));
	log_info("acquired %s wrapped key bytes=%zu",userdata_key_role_name(role),material->size);
out:
	crypto_memzero(&capture,sizeof(capture));
	crypto_memzero(&input,sizeof(input));
	if(r)crypto_memzero(material,sizeof(*material));
	return r;
}

static const userdata_key_ops ops={
	.acquire=acquire,
};

int qcom_keymint_key_source_init(qcom_keymint_key_source*keys,
	qcom_qtee_session*session,uint32_t app,file*const directory[USERDATA_KEY_ROLE_COUNT]){
	int r;
	if(!keys||!session||!app||!directory)return EINVAL;
	memset(keys,0,sizeof(*keys));
	if((r=userdata_key_source_init(&keys->source,&ops,keys)))return r;
	keys->session=session;
	keys->app=app;
	for(unsigned role=0;role<USERDATA_KEY_ROLE_COUNT;role++)
		keys->directory[role]=directory[role];
	return 0;
}

void qcom_keymint_key_source_destroy(qcom_keymint_key_source*keys){
	if(!keys)return;
	userdata_key_source_destroy(&keys->source);
	crypto_memzero(keys,sizeof(*keys));
}
typedef struct qcom_keymint_capture{
	uint8_t wrapped[USERDATA_METADATA_WRAPPED_SIZE];
	unsigned calls;
}qcom_keymint_capture;

static int capture(void*data,const uint8_t*wrapped,size_t size){
	qcom_keymint_capture*capture=data;
	if(!capture||capture->calls||size!=sizeof(capture->wrapped))return EPROTO;
	memcpy(capture->wrapped,wrapped,size);
	capture->calls++;
	return 0;
}

int qcom_keymint_runtime_source_init(qcom_keymint_runtime_source*source,
	qcom_qtee_session*session,struct gendisk*userdata){
	if(!source||!session||!session->ops)return EINVAL;
	*source=(qcom_keymint_runtime_source){.session=session,.userdata=userdata};
	return 0;
}

int qcom_keymint_runtime_acquire(void*data,const userdata_metadata_request*request,
	uint8_t wrapped[USERDATA_METADATA_WRAPPED_SIZE],bool*converted){
	qcom_keymint_runtime_source*source=data;
	qcom_keymint_input input={0};
	qcom_keymint_capture capture_state={0};
	char enabled[3],binding[16];
	int r;
	if(!source||!request||!wrapped||!converted||!source->session)return EINVAL;
	*converted=false;
	if(!cmdline_get_value(enabled,sizeof(enabled),"qcom_qtee.volatile_keymint")||
		strcmp(enabled,"1"))return EPERM;
	if(!cmdline_get_value(binding,sizeof(binding),"qcom_qtee.binding")||
		strcmp(binding,"none"))return EPERM;
	if(!qcom_ufs_readonly_ready(source->userdata)||
		!qcom_ufs_readonly_userdata(source->userdata,request->userdata_partuuid))return EROFS;
	r=qcom_keymint_read_bound_input(&input,source->userdata,request->metadata_partuuid);
	if(r)goto out;
	input.os_version=request->os_version;
	input.os_patch=request->os_patch_level;
	input.vendor_patch=request->vendor_patch_level;
	input.convert=true;
	input.configure=true;
	input.conversion_attempted=converted;
	input.metadata=capture;
	input.metadata_data=&capture_state;
	r=qcom_qtee_metadata_query(source->session,&input);
	if(!r&&capture_state.calls!=1)r=EPROTO;
	if(!r)memcpy(wrapped,capture_state.wrapped,sizeof(capture_state.wrapped));
out:
	crypto_memzero(&capture_state,sizeof(capture_state));
	crypto_memzero(&input,sizeof(input));
	return r;
}
