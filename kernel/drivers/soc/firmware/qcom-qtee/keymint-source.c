// SPDX-License-Identifier: GPL-2.0-only
#define TAG "qcom-keymint"
#include"keymint-source.h"
#include<kernel/core/log.h>
#include<kernel/crypt/crypto.h>
#include<errno.h>
#include<string.h>

typedef struct keymint_capture{
	uint8_t wrapped[USERDATA_KEY_WRAPPED_SIZE];
	unsigned calls;
}keymint_capture;

/* The approved conversion is a boot-global resource, not a source-local one. */
static bool conversion_used;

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
	if(__atomic_exchange_n(&conversion_used,true,__ATOMIC_ACQ_REL)){r=EBUSY;goto out;}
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
