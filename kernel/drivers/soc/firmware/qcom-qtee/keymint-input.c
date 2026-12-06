/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-keymint"
#include"keymint.h"
#include<kernel/core/cmdline.h>
#include<kernel/core/log.h>
#include<kernel/crypt/hash.h>
#include<kernel/fs/filesystem.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static int number(const char*key,uint32_t*out){
	char text[32],*end;
	unsigned long value;
	if(!cmdline_get_value(text,sizeof(text),key)||!text[0])return EINVAL;
	for(unsigned i=0;text[i];i++)if(text[i]<'0'||text[i]>'9')return EINVAL;
	errno=0;
	value=strtoul(text,&end,10);
	if(errno||*end||!value||value>UINT32_MAX)return EINVAL;
	*out=value;
	return 0;
}

static int read_file(file*directory,const char*name,void*data,size_t capacity,size_t*size){
	file*f=NULL;
	size_t length=0,done=0;
	int r=file_open(directory,&f,name,FILE_READ|FILE_NOFOLLOW);
	if(r)return r;
	if(f->type!=FILE_NORMAL){r=EINVAL;goto out;}
	r=file_get_size(f,&length);
	if(r)goto out;
	if(!length||length>capacity){r=EMSGSIZE;goto out;}
	r=file_read(f,data,length,&done);
	if(!r&&done!=length)r=EIO;
	if(!r)*size=length;
out:
	file_close(f);
	return r;
}

int qcom_keymint_read_input(qcom_keymint_input *input, bool decrypt, bool configure)
{
	static const char path[]="f2fs://[block:partlabel:metadata]/vold/metadata_encryption/key";
	static const uint8_t prefix[128]="Android secdiscardable SHA512";
	char binding[16];
	file*directory=NULL,*pending=NULL;
	crypto_hash*hash=NULL;
	uint8_t*discardable=NULL,version;
	size_t size=0;
	int r;
	if(!input)return EINVAL;
	memset(input,0,sizeof(*input));
	input->decrypt=decrypt;
	/* An explicit reviewed binding policy is required; there is no default. */
	if(!cmdline_get_value(binding,sizeof(binding),"qcom_qtee.binding")||strcmp(binding,"none"))return EPERM;
	if (configure) {
		r = number("qcom_qtee.os_version", &input->os_version);
		if (!r)
			r = number("qcom_qtee.os_patch", &input->os_patch);
		if (!r)
			r = number("qcom_qtee.vendor_patch", &input->vendor_patch);
		if (r)
			goto out;
		log_debug("configure inputs os_version=%u os_patch=%u vendor_patch=%u binding=none",
			 input->os_version, input->os_patch, input->vendor_patch);
	}
	r=file_open(NULL,&directory,path,FILE_READ|FILE_DIR|FILE_NOFOLLOW|FILE_URL);
	if(r)goto out;
	if(!directory->fs||!(directory->fs->mount_flags&MS_RDONLY)){r=EROFS;goto out;}
	r=file_open(directory,&pending,"keymaster_key_blob_upgraded",FILE_READ|FILE_NOFOLLOW);
	if(r!=ENOENT){if(!r)r=EBUSY;goto out;}
	r=read_file(directory,"version",&version,1,&size);
	if(r||size!=1||version!='1'){if(!r)r=ENOTSUP;goto out;}
	r=read_file(directory,"keymaster_key_blob",input->blob,sizeof(input->blob),&input->blob_size);
	if(r)goto out;
	if(decrypt){
		r=read_file(directory,"encrypted_key",input->encrypted,sizeof(input->encrypted),&input->encrypted_size);
		if(r||input->encrypted_size!=sizeof(input->encrypted)){if(!r)r=EINVAL;goto out;}
	}
	discardable=malloc(16384);
	if(!discardable){r=ENOMEM;goto out;}
	r=read_file(directory,"secdiscardable",discardable,16384,&size);
	if(r||size!=16384){if(!r)r=EINVAL;goto out;}
	hash=crypto_hash_create(CRYPTO_ALGORITHM_SHA512);
	if(!hash){r=errno?:ENOMEM;goto out;}
	r=crypto_hash_update(hash,prefix,sizeof(prefix));
	if(!r)r=crypto_hash_update(hash,discardable,size);
	if(!r)r=crypto_hash_final(hash,input->appid,sizeof(input->appid));
	if(!r)log_debug("metadata input read-only path=%s blob_bytes=%zu",path,input->blob_size);
out:
	if(hash)crypto_hash_free(hash);
	if(discardable){crypto_memzero(discardable,16384);free(discardable);}
	if(pending)file_close(pending);
	if(directory)file_close(directory);
	if(r)crypto_memzero(input,sizeof(*input));
	return r;
}
