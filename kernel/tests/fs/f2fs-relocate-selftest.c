/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "../../fs/f2fs/write.h"
#include <kernel/crypt/hash.h>
#include <kernel/tests/selftest.h>
#include <kernel/core/log.h>
#include <stdio.h>

/* Only the explicit host runner supplies this disposable filesystem. */
static const uint8_t fixture_uuid[16]={
	0x68,0x92,0x5d,0x34,0x7b,0x66,0x47,0xc7,
	0x8c,0x30,0xd1,0xfd,0xef,0x1a,0x21,0x52
};

static int open_fixture(gendisk*disk,bool readonly,filesystem**fs,file**root,file**child){
	if(!(*fs=filesystem_new())||!(*root=file_new()))return ENOMEM;
	(*fs)->drv=fs_driver_lookup("f2fs");
	if(!(*fs)->drv)return ENODEV;
	(*fs)->source=disk;
	(*fs)->mount_flags=readonly?MS_RDONLY:0;
	strlcpy((*fs)->mount_options,readonly?"ro":"rw",sizeof((*fs)->mount_options));
	(*root)->fs=filesystem_ref(*fs);
	(*root)->flags=readonly?FILE_READ:FILE_RW;
	(*root)->type=FILE_FOLDER;
	int r=(*fs)->drv->fs_mount(*fs,*root);
	return r?r:file_open(*root,child,"relocate",readonly?FILE_READ:FILE_RW);
}

static void close_fixture(filesystem**fs,file**root,file**child){
	if(*child)file_unref(*child);
	if(*root)file_unref(*root);
	if(*fs)filesystem_unref(*fs);
	*fs=NULL;*root=NULL;*child=NULL;
}

static int page_address(optical_super*super,uint32_t ino,uint32_t*block){
	optical_node*node=NULL;
	int r=f2fs_load(super,ino,&node);
	if(!r)r=f2fs_map_block(node->private,1,block);
	optical_node_put(node);
	return r;
}

static int relocate_fixture(void){
	int r=ENODEV;
	filesystem*fs=NULL;
	file*root=NULL,*child=NULL;
	uint8_t key[64],id[16],patch[257],digest[32];
	uint8_t*data=malloc(8192);
	if(!data)return ENOMEM;
	gendisk*disk=NULL;
	const char*names[]={"vda","vdb"};
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		disk=blk_disk_get_by_name(names[i]);
		if(!disk)continue;
		if(disk->capacity==96U*2048U&&!blk_read(disk,0,data,4096)&&
			!memcmp(data+1024+108,fixture_uuid,sizeof(fixture_uuid)))break;
		blk_disk_put(disk);disk=NULL;
	}
	if(!disk)goto out;
	for(unsigned i=0;i<sizeof(key);i++)key[i]=i;
	for(unsigned i=0;i<sizeof(patch);i++)patch[i]=(uint8_t)(37*i+9);
	uint32_t before=0,after=0;
	if((r=open_fixture(disk,false,&fs,&root,&child)))goto out;
	uint32_t ino=((optical_node*)child->userdata)->location;
	if(file_pread(child,4096,data,1)!=ENOKEY||file_pwrite(child,4096,patch,1)!=ENOKEY){
		r=EIO;goto out;
	}
	if((r=f2fs_fscrypt_key_add(fs->userdata,key,sizeof(key),NULL,id)))goto out;
	r=file_pread(child,4096,data,4096);
	if(r){
		log_error("F2FS encrypted file read errno=%d",r);
		goto out;
	}
	for(unsigned i=0;i<4096;i++){
		if(data[i]!=(uint8_t)(17*i+23)){r=EIO;goto out;}
	}
	r=file_pwrite(child,4096+123,patch,sizeof(patch));
	if(r){
		log_error("F2FS encrypted file write errno=%d",r);
		goto out;
	}
	if((r=file_pread(child,4096,data,4096)))goto out;
	for(unsigned i=0;i<4096;i++){
		uint8_t expected=(i>=123&&i<123+sizeof(patch))?patch[i-123]:(uint8_t)(17*i+23);
		if(data[i]!=expected){r=EIO;goto out;}
	}
	log_info("F2FS encrypted file read/write verified");
	if((r=file_sync(child))||
		(r=page_address(fs->userdata,ino,&before)))goto out;
	f2fs_tx*tx=NULL;
	f2fs_block_owner owner;
	if((r=f2fs_tx_begin(fs->userdata,0,&tx)))goto out;
	r=f2fs_tx_owner(tx,before,&owner);
	if(!r&&(!owner.encrypted_data||owner.ino!=ino||owner.logical!=1))r=EUCLEAN;
	if(!r)r=f2fs_tx_relocate(tx,before,&owner,NULL);
	if(r){f2fs_tx_abort(tx);goto out;}
	if((r=f2fs_tx_commit(tx)))goto out;
	close_fixture(&fs,&root,&child);
	if((r=open_fixture(disk,true,&fs,&root,&child)))goto out;
	if(((optical_node*)child->userdata)->location!=ino){r=EUCLEAN;goto out;}
	if((r=page_address(fs->userdata,ino,&after)))goto out;
	if(!after||after==before){r=EUCLEAN;goto out;}
	if((r=f2fs_fscrypt_key_add(fs->userdata,key,sizeof(key),id,NULL))||
		(r=file_pread(child,0,data,8192)))goto out;
	crypto_hash*hash=crypto_hash_create(CRYPTO_ALGORITHM_SHA256);
	if(!hash){r=ENOMEM;goto out;}
	r=crypto_hash_update(hash,data,8192);
	if(!r)r=crypto_hash_final(hash,digest,sizeof(digest));
	crypto_hash_free(hash);
	if(r||(r=f2fs_fscrypt_key_remove(fs->userdata,id)))goto out;
	if(file_pread(child,0,data,1)!=ENOKEY){r=EIO;goto out;}
	char hex[65];
	for(unsigned i=0;i<32;i++)snprintf(hex+i*2,3,"%02x",digest[i]);
	log_info("F2FS relocation ino=%u logical=1 before=%u after=%u sha256=%s",ino,before,after,hex);
out:
	if(r)log_error("F2FS relocation fixture failed errno=%d",r);
	close_fixture(&fs,&root,&child);
	if(disk)blk_disk_put(disk);
	f2fs_wipe(key,sizeof(key));f2fs_free(data,8192);
	return r;
}

REGISTER_DRIVER_SELFTEST(f2fs_relocation,"f2fs-relocation","Encrypted F2FS relocation",
	relocate_fixture,SELFTEST_EXPLICIT);
