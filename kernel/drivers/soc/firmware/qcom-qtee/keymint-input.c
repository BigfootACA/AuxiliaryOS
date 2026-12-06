/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-keymint"
#include"keymint.h"
#include<kernel/core/cmdline.h>
#include<kernel/core/log.h>
#include<kernel/crypt/hash.h>
#include<kernel/fs/block-volume.h>
#include<kernel/fs/filesystem.h>
#include<kernel/storage/ufs-readonly.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>

static int read_file(file*directory,const char*name,void*data,size_t capacity,size_t*size){
	file*f=NULL;
	size_t length=0,done=0;
	int r=file_open(directory,&f,name,FILE_READ|FILE_NOFOLLOW);
	if(r)return r;
	if(f->fs!=directory->fs){r=EXDEV;goto out;}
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

int qcom_keymint_read_directory(file*directory,bool decrypt,qcom_keymint_input*input){
	static const uint8_t prefix[128]="Android secdiscardable SHA512";
	char binding[16];
	file*pending=NULL;
	crypto_hash*hash=NULL;
	uint8_t*discardable=NULL,version;
	size_t size=0;
	int r;
	if(!directory||!input)return EINVAL;
	crypto_memzero(input,sizeof(*input));
	if(!decrypt||!cmdline_get_value(binding,sizeof(binding),"qcom_qtee.binding")||
		strcmp(binding,"none"))return EPERM;
	if(!directory->fs||!(directory->fs->mount_flags&MS_RDONLY))return EROFS;
	input->decrypt=true;
	r=file_open(directory,&pending,"keymaster_key_blob_upgraded",FILE_READ|FILE_NOFOLLOW);
	if(r!=ENOENT){if(!r)r=EBUSY;goto out;}
	r=read_file(directory,"version",&version,1,&size);
	if(r||size!=1||version!='1'){if(!r)r=ENOTSUP;goto out;}
	r=read_file(directory,"keymaster_key_blob",input->blob,sizeof(input->blob),&input->blob_size);
	if(r)goto out;
	r=read_file(directory,"encrypted_key",input->encrypted,sizeof(input->encrypted),&input->encrypted_size);
	if(r||input->encrypted_size!=sizeof(input->encrypted)){if(!r)r=EINVAL;goto out;}
	discardable=malloc(16384);
	if(!discardable){r=ENOMEM;goto out;}
	r=read_file(directory,"secdiscardable",discardable,16384,&size);
	if(r||size!=16384){if(!r)r=EINVAL;goto out;}
	hash=crypto_hash_create(CRYPTO_ALGORITHM_SHA512);
	if(!hash){r=errno?:ENOMEM;goto out;}
	r=crypto_hash_update(hash,prefix,sizeof(prefix));
	if(!r)r=crypto_hash_update(hash,discardable,size);
	if(!r)r=crypto_hash_final(hash,input->appid,sizeof(input->appid));
	if(!r)log_debug("verified metadata input read-only blob_bytes=%zu",input->blob_size);
out:
	if(hash)crypto_hash_free(hash);
	if(discardable){crypto_memzero(discardable,16384);free(discardable);}
	if(pending)file_close(pending);
	if(r)crypto_memzero(input,sizeof(*input));
	return r;
}

int qcom_keymint_read_input(qcom_keymint_input*input,const gendisk*userdata){
	static const char*const path[]={"vold","metadata_encryption","key"};
	char partuuid[38];
	gendisk*disk=NULL;
	fs_driver*driver;
	file*root=NULL,*directory=NULL;
	int r;
	if(!input)return EINVAL;
	crypto_memzero(input,sizeof(*input));
	if(!cmdline_get_value(partuuid,sizeof(partuuid),"qcom_ufs.metadata_partuuid"))return EPERM;
	disk=blk_disk_get_by_partlabel("metadata");
	if(!qcom_ufs_readonly_metadata(disk,userdata,partuuid)){r=EROFS;goto out;}
	driver=fs_driver_lookup("f2fs");
	if(!driver){r=ENODEV;goto out;}
	r=file_open_block_volume(driver,disk->registry_id,true,&root);
	if(r)goto out;
	if(!root->fs||!(root->fs->mount_flags&MS_RDONLY)){r=EROFS;goto out;}
	for(unsigned i=0;i<ARRAY_SIZE(path);i++){
		file*next=NULL;
		r=file_open(directory?:root,&next,path[i],FILE_READ|FILE_DIR|FILE_NOFOLLOW);
		if(r)goto out;
		if(directory)file_close(directory);
		directory=next;
		if(directory->fs!=root->fs){r=EXDEV;goto out;}
	}
	r=qcom_keymint_read_directory(directory,true,input);
out:
	if(directory)file_close(directory);
	if(root)file_close(root);
	if(disk)blk_disk_put(disk);
	return r;
}
