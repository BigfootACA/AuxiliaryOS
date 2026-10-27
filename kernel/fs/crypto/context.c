/* SPDX-License-Identifier: GPL-2.0-only */
/* Layouts and version mapping from Linux fs/crypto and uapi/linux/fscrypt.h. */
#include<kernel/fs/fscrypt.h>
#include<errno.h>
#include<stdbool.h>
#include<string.h>

static bool overlaps(const void*a,size_t size,const void*b,size_t length){
	uintptr_t x=(uintptr_t)a,y=(uintptr_t)b;
	if(size>UINTPTR_MAX-x||length>UINTPTR_MAX-y)return true;
	return size&&length&&x<y+length&&y<x+size;
}

static int decode(const uint8_t*data,size_t size,bool context,fscrypt_policy_info*policy){
	bool v1;
	size_t expected;
	if(!size)return EINVAL;
	if(data[0]==(context?FSCRYPT_CONTEXT_V1:FSCRYPT_POLICY_V1))v1=true;
	else if(data[0]==(context?FSCRYPT_CONTEXT_V2:FSCRYPT_POLICY_V2))v1=false;
	else return ENOTSUP;
	expected=v1?FSCRYPT_POLICY_V1_SIZE:FSCRYPT_POLICY_V2_SIZE;
	if(size!=expected+(context?FSCRYPT_FILE_NONCE_SIZE:0U))return EINVAL;
	memset(policy,0,sizeof(*policy));
	policy->version=v1?FSCRYPT_POLICY_V1:FSCRYPT_POLICY_V2;
	policy->contents_mode=data[1],policy->filenames_mode=data[2],policy->flags=data[3];
	policy->key_reference_size=v1?FSCRYPT_KEY_DESCRIPTOR_SIZE:FSCRYPT_KEY_IDENTIFIER_SIZE;
	if(!v1){
		policy->log2_data_unit_size=data[4];
		memcpy(policy->reserved,data+5,sizeof(policy->reserved));
	}
	memcpy(policy->key_reference,data+(v1?4:8),policy->key_reference_size);
	return 0;
}

int fscrypt_policy_decode(const void*data,size_t size,fscrypt_policy_info*policy){
	fscrypt_policy_info v;
	int r;
	if(!data||!policy||overlaps(data,size,policy,sizeof(*policy)))return EINVAL;
	if((r=decode(data,size,false,&v))!=0)return r;
	*policy=v;
	return 0;
}

int fscrypt_context_decode(const void*data,size_t size,fscrypt_context_info*context){
	fscrypt_context_info v;
	int r;
	if(!data||!context||overlaps(data,size,context,sizeof(*context)))return EINVAL;
	if((r=decode(data,size,true,&v.policy))!=0)return r;
	memcpy(v.nonce,(const uint8_t*)data+size-sizeof(v.nonce),sizeof(v.nonce));
	*context=v;
	return 0;
}
