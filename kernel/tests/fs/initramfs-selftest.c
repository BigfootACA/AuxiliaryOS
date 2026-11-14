/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "initramfs-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/fs-config.h>
#include<kernel/fs/cpio.h>
#include<kernel/core/fdt.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/board-serial.h>
#include<stdio.h>
#include<kernel/core/sections.h>
#include<kernel/mm/memory.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include"../fixtures/initramfs-vectors.h"
#include"../../fs/cpio/cpio-private.h"

#define IMAGE_CAPACITY 16384U

struct image{
	uint8_t*data;
	size_t len;
};

static void add(struct image*i,const uint8_t*data,size_t len){
	if(i->len+len>IMAGE_CAPACITY)return;
	memcpy(i->data+i->len,data,len);
	i->len+=len;
}

static void pad(struct image*i,size_t len){
	if(i->len+len>IMAGE_CAPACITY)return;
	memset(i->data+i->len,0,len);
	i->len+=len;
}

static file*new_root(void){
	filesystem*fs=filesystem_new();
	file*root=file_new();
	if(!fs||!root){
		if(fs)filesystem_unref(fs);
		if(root)file_unref(root);
		return NULL;
	}
	root->fs=fs;
	root->type=FILE_FOLDER;
	root->flags=FILE_READ;
	fs->anonymous=true;
	fs->drv=fs_driver_lookup("tmpfs");
	if(!fs->drv||fs->drv->fs_mount(fs,root)){
		file_unref(root);
		return NULL;
	}
	return root;
}

static bool expect_file(file*root,const char*name,const char*content){
	file*fo=NULL;
	char buff[64];
	size_t len=0;
	int r=file_open(root,&fo,name,FILE_READ);
	if(r)return false;
	r=file_read(fo,buff,sizeof(buff),&len);
	file_unref(fo);
	return !r&&len==strlen(content)&&!memcmp(buff,content,len);
}

static int policy_owner(void){
	uint8_t image[INITRAMFS_ONE_SIZE];
	file*root=new_root(),*fo=NULL;
	file_perm perm;
	int r;
	uid_t uid=123;
	gid_t gid=456;
	mode_t mode=0600;
	fs_config_apply("/etc/adb/adb_keys",&uid,&gid,&mode);
	if(uid||gid!=999||mode!=0640)return EIO;
	if(!root)return ENOMEM;
	memcpy(image,initramfs_one,sizeof(image));
	memcpy(image+22,"000003e8",8);
	memcpy(image+30,"000003e9",8);
	r=initramfs_extract(root,image,sizeof(image),NULL);
	if(!r)r=file_open(root,&fo,"a",FILE_READ);
	if(!r){
		r=file_get_perm(fo,&perm);
		if(!r){
			if(perm.uid||perm.gid)r=EIO;
			file_perm_fini(&perm);
		}
	}
	if(fo)file_unref(fo);
	file_unref(root);
	return r;
}

static int policy_path_case(const char*name,int reject){
	uint8_t bytes[512]={0},header[110];
	struct image image={.data=bytes};
	file*root=new_root(),*fo=NULL;
	file_perm perm;
	char number[9];
	size_t namesize=strlen(name)+1;
	int r;
	if(!root)return ENOMEM;
	if(reject==ELOOP){
		r=file_create(root,&fo,"etc",FILE_DIR|FILE_READ,0755);
		if(r)goto out;
		file_unref(fo);fo=NULL;
		r=file_symlink(root,&fo,"alias","etc");
		if(r)goto out;
		file_unref(fo);fo=NULL;
	}
	memcpy(header,initramfs_one,sizeof(header));
	memcpy(header+14,"000081b6",8);
	snprintf(number,sizeof(number),"%08x",(unsigned)namesize);
	memcpy(header+94,number,8);
	add(&image,header,sizeof(header));
	add(&image,(const uint8_t*)name,namesize);
	pad(&image,(4-image.len%4)%4);
	add(&image,initramfs_one+112,6);
	pad(&image,(4-image.len%4)%4);
	add(&image,initramfs_one+120,INITRAMFS_ONE_SIZE-120);
	r=initramfs_extract(root,bytes,image.len,NULL);
	if(reject){
		if(r!=reject)r=EIO;
		else r=0;
	}else{
		if(!r)r=file_open(root,&fo,"etc/adb/adb_keys",FILE_READ);
		if(!r){
			r=file_get_perm(fo,&perm);
			if(!r){
				if(perm.uid||perm.gid!=999||(perm.mode&07777)!=0640)r=EIO;
				file_perm_fini(&perm);
			}
		}
	}
out:
	if(fo)file_unref(fo);
	file_unref(root);
	return r;
}

static int policy_paths(void){
	int r=policy_path_case("alias/adb/adb_keys",ELOOP);
	if(r)return r;
	r=policy_path_case("etc//adb/adb_keys",0);
	if(r)return r;
	r=policy_path_case("./etc/./adb/adb_keys",0);
	if(r)return r;
	return policy_path_case("etc/../etc/adb/adb_keys",EINVAL);
}

static int policy_owner_denied(file*fo,unsigned what,const file_perm*perm){
	(void)fo;
	(void)what;
	(void)perm;
	return EIO;
}

static int policy_failure(void){
	file*root=new_root(),*fo=NULL;
	// deferred writeback may release the filesystem after this returns
	static fs_driver driver;
	int r;
	if(!root)return ENOMEM;
	driver=*root->fs->drv;
	driver.fs_set_perm=policy_owner_denied;
	root->fs->drv=&driver;
	r=initramfs_extract(root,initramfs_one,INITRAMFS_ONE_SIZE,NULL);
	if(r!=EIO||file_lookup(root,&fo,"a",FILE_READ)!=ENOENT)r=EINVAL;
	else r=0;
	if(fo)file_unref(fo);
	file_unref(root);
	return r;
}

static int mixed_codecs(void){
	struct image image={.data=malloc(IMAGE_CAPACITY)};
	file*root=new_root();
	size_t entries=0;
	int r;
	if(!image.data||!root){
		free(image.data);
		if(root)file_unref(root);
		return ENOMEM;
	}
	add(&image,initramfs_one,INITRAMFS_ONE_SIZE);
	pad(&image,4);
	add(&image,initramfs_gzip_two,INITRAMFS_GZIP_TWO_SIZE);
	pad(&image,8);
	add(&image,initramfs_lz4_legacy_one,INITRAMFS_LZ4_LEGACY_ONE_SIZE);
	pad(&image,4);
	add(&image,initramfs_zstd_one,INITRAMFS_ZSTD_ONE_SIZE);
	pad(&image,4);
	add(&image,initramfs_xz_two,INITRAMFS_XZ_TWO_SIZE);
	pad(&image,4);
	add(&image,initramfs_lzma_two,INITRAMFS_LZMA_TWO_SIZE);
	pad(&image,4);
	add(&image,initramfs_bzip2_one,INITRAMFS_BZIP2_ONE_SIZE);
	pad(&image,4);
	add(&image,initramfs_lz4_frame_two,INITRAMFS_LZ4_FRAME_TWO_SIZE);
	r=initramfs_extract(root,image.data,image.len,&entries);
	if(!r&&(entries!=12||!expect_file(root,"a","second\n")||
		!expect_file(root,"b","bee\n")))r=EIO;
	file_unref(root);
	free(image.data);
	return r;
}

static int plain_concatenation(void){
	struct image image={.data=malloc(IMAGE_CAPACITY)};
	file*root=new_root();
	size_t entries=0;
	int r;
	if(!image.data||!root){
		free(image.data);
		if(root)file_unref(root);
		return ENOMEM;
	}
	add(&image,initramfs_one,INITRAMFS_ONE_SIZE);
	pad(&image,4);
	add(&image,initramfs_two,INITRAMFS_TWO_SIZE);
	r=initramfs_extract(root,image.data,image.len,&entries);
	if(!r&&(entries!=3||!expect_file(root,"a","second\n")||
		!expect_file(root,"b","bee\n")))r=EIO;
	file_unref(root);
	free(image.data);
	return r;
}

static int legacy_followed_by_gzip(void){
	struct image image={.data=malloc(IMAGE_CAPACITY)};
	file*root=new_root();
	size_t entries=0;
	int r;
	if(!image.data||!root){
		free(image.data);
		if(root)file_unref(root);
		return ENOMEM;
	}
	add(&image,initramfs_lz4_legacy_one,INITRAMFS_LZ4_LEGACY_ONE_SIZE);
	add(&image,initramfs_gzip_two,INITRAMFS_GZIP_TWO_SIZE);
	r=initramfs_extract(root,image.data,image.len,&entries);
	if(!r&&(entries!=3||!expect_file(root,"a","second\n")||
		!expect_file(root,"b","bee\n")))r=EIO;
	file_unref(root);
	free(image.data);
	return r;
}

static int verified_boot_tail(void){
	struct image image={.data=malloc(IMAGE_CAPACITY)};
	file*root=new_root();
	size_t entries=0;
	int r;
	if(!image.data||!root){
		free(image.data);
		if(root)file_unref(root);
		return ENOMEM;
	}
	add(&image,initramfs_lz4_legacy_one,INITRAMFS_LZ4_LEGACY_ONE_SIZE);
	add(&image,(const uint8_t*)"AVB0",4);
	pad(&image,32);
	r=initramfs_extract(root,image.data,image.len,&entries);
	if(!r&&(entries!=1||!expect_file(root,"a","first\n")))r=EIO;
	file_unref(root);
	if(!r){
		file*fallback=new_root();
		if(!fallback)r=ENOMEM;
		else{
			memset(image.data,0,image.len);
			memcpy(image.data,"AVB0",4);
			r=initramfs_extract(fallback,image.data,image.len,NULL)==EBADMSG?0:EIO;
			file_unref(fallback);
		}
	}
	free(image.data);
	return r;
}

static int damaged_segments(void){
	uint8_t*image=malloc(IMAGE_CAPACITY);
	file*root=new_root();
	int r,result=0;
	if(!image||!root){
		free(image);
		if(root)file_unref(root);
		return ENOMEM;
	}
	memcpy(image,initramfs_gzip_two,INITRAMFS_GZIP_TWO_SIZE);
	image[INITRAMFS_GZIP_TWO_SIZE/2]^=0x40;
	r=initramfs_extract(root,image,INITRAMFS_GZIP_TWO_SIZE,NULL);
	if(r!=EBADMSG)result=EIO;
	else{
		memset(image,0xde,64);
		r=initramfs_extract(root,image,64,NULL);
		if(r!=EBADMSG)result=EIO;
	}
	file_unref(root);
	free(image);
	return result;
}

static int truncated_segment(void){
	file*root=new_root();
	int r;
	if(!root)return ENOMEM;
	r=initramfs_extract(root,initramfs_gzip_two,INITRAMFS_GZIP_TWO_SIZE-3,NULL);
	file_unref(root);
	return r==EBADMSG?0:EIO;
}

static int physical_ranges(void){
	void*tree=malloc(4096);
	void*empty_tree=NULL;
	const uintn_t physical=0x40000000;
	void*address;
	size_t size;
	unsigned passed=0,failed=0;
	int chosen,memory,empty_memory,reserved,node,r=EIO;
	fdt64_t range[]={cpu_to_fdt64(physical),cpu_to_fdt64(PAGE_SIZE)};
	if(!tree)return ENOMEM;
	if(fdt_create_empty_tree(tree,4096)||
	   fdt_setprop_u32(tree,0,"#address-cells",2)||
	   fdt_setprop_u32(tree,0,"#size-cells",2))goto out;
	if((memory=fdt_add_subnode(tree,0,"memory"))<0||
	   fdt_setprop_string(tree,memory,"device_type","memory"))goto out;
	if(fdt_setprop(tree,memory,"reg",range,sizeof(range)))goto out;
	#define check(test,message) do{if(test)passed++;else{failed++;log_error("FAIL: %s",message);}}while(0)
	check(!mm_fdt_check_initrd_range(tree,physical,PAGE_SIZE),
		"accept a payload ending exactly at the end of its RAM bank");
	check(mm_fdt_check_initrd_range(tree,physical,0)==EINVAL,
		"reject a zero-size physical extent");
	check(mm_check_boot_initrd(physical,0)==EINVAL,
		"the live mapping gate also rejects zero size");
	check(mm_fdt_check_initrd_range(tree,0,PAGE_SIZE)==EINVAL,
		"reject a null physical start");
	check(mm_fdt_check_initrd_range(tree,UINTN_MAX-PAGE_SIZE+1,2*PAGE_SIZE)==ERANGE,
		"reject wrapping physical extents before mapping");
	check(mm_check_boot_initrd(UINTN_MAX-PAGE_SIZE+1,2*PAGE_SIZE)==ERANGE,
		"the live mapping gate also rejects wrapping extents");
	check(mm_check_boot_initrd((uintn_t)image_phy_start,64)==EACCES,
		"the kernel image is never admitted as an initrd");
	if((chosen=fdt_add_subnode(tree,0,"chosen"))<0||
	   fdt_setprop_u64(tree,chosen,"linux,initrd-start",physical)||
	   fdt_setprop_u64(tree,chosen,"linux,initrd-end",physical+PAGE_SIZE+1))goto out;
	check(fdt_get_initrd(tree,&address,&size)&&
		mm_fdt_check_initrd_range(tree,(uintn_t)address,size)==ERANGE,
		"reject a payload extending one byte past RAM");
	empty_tree=malloc(4096);
	if(!empty_tree)goto out;
	fdt64_t empty_bank[]={cpu_to_fdt64(physical),cpu_to_fdt64(0)};
	if(fdt_create_empty_tree(empty_tree,4096)||
	   fdt_setprop_u32(empty_tree,0,"#address-cells",2)||
	   fdt_setprop_u32(empty_tree,0,"#size-cells",2)||
	   (empty_memory=fdt_add_subnode(empty_tree,0,"memory"))<0||
	   fdt_setprop_string(empty_tree,empty_memory,"device_type","memory")||
	   fdt_setprop(empty_tree,empty_memory,"reg",empty_bank,sizeof(empty_bank)))goto out;
	uint64_t empty_base=0,empty_len=0;
	check(fdt_get_memory(empty_tree,0,&empty_base,&empty_len)&&empty_len==0,
		"build a FDT with one zero-length RAM bank");
	check(!mm_fdt_check_initrd_range(empty_tree,physical+2*PAGE_SIZE,PAGE_SIZE),
		"ignore an empty memory bank when checking an EFI transport tree");
	free(empty_tree);
	empty_tree=NULL;
	if(fdt_setprop_u64(tree,chosen,"linux,initrd-end",physical))goto out;
	check(!fdt_get_initrd(tree,&address,&size),"reject identical DT start and end");
	if(fdt_setprop_u64(tree,chosen,"linux,initrd-start",UINT64_MAX-PAGE_SIZE+1)||
	   fdt_setprop_u64(tree,chosen,"linux,initrd-end",PAGE_SIZE))goto out;
	check(!fdt_get_initrd(tree,&address,&size),"reject a wrapped DT end");
	if(fdt_get_initrd(fdt_address,&address,&size)){
		check(!mm_check_boot_initrd((uintn_t)address,size),
			"the real boot initrd keeps its admitted physical extent");
		check(mm_check_boot_initrd((uintn_t)address,size+1)==EACCES,
			"mapping cannot extend the admitted boot extent");
	}
	if((reserved=fdt_add_subnode(tree,0,"reserved-memory"))<0||
	   fdt_setprop_u32(tree,reserved,"#address-cells",2)||
	   fdt_setprop_u32(tree,reserved,"#size-cells",2)||
	   fdt_setprop_empty(tree,reserved,"ranges")||
	   (node=fdt_add_subnode(tree,reserved,"firmware"))<0||
	   fdt_setprop_empty(tree,node,"no-map")||
	   fdt_setprop(tree,node,"reg",range,sizeof(range)))goto out;
	check(mm_fdt_check_initrd_range(tree,physical,1)==EACCES,
		"reject no-map reserved RAM before reading it");
	if(fdt_del_node(tree,of_path_offset(tree,"/reserved-memory")))goto out;
	if(fdt_add_mem_rsv(tree,physical,PAGE_SIZE))goto out;
	check(!mm_fdt_check_initrd_range(tree,physical,PAGE_SIZE),
		"accept the firmware reservation covering the exact initrd range");
	if(fdt_del_mem_rsv(tree,0)||
	   fdt_add_mem_rsv(tree,physical,PAGE_SIZE))goto out;
	check(!mm_fdt_check_initrd_range(tree,physical+64,PAGE_SIZE-128),
		"accept the page-rounded firmware reservation for an unaligned initrd");
	if(fdt_del_mem_rsv(tree,0))goto out;
	uint64_t boundary=physical+PAGE_SIZE-1;
	if(fdt_add_mem_rsv(tree,boundary,1)||fdt_add_mem_rsv(tree,boundary,2))goto out;
	check(mm_fdt_check_initrd_range(tree,boundary,1)==EACCES,
		"reject another reservation partially overlapping an initrd self-reservation");
	if(fdt_del_mem_rsv(tree,0)||fdt_del_mem_rsv(tree,0))goto out;
	memory=of_path_offset(tree,"/memory");
	/* Adjacent banks are valid; a gap between them is not. */
	fdt64_t banks[]={cpu_to_fdt64(physical),cpu_to_fdt64(PAGE_SIZE),
		cpu_to_fdt64(physical+PAGE_SIZE),cpu_to_fdt64(PAGE_SIZE)};
	if(fdt_setprop(tree,memory,"reg",banks,sizeof(banks)))goto out;
	check(!mm_fdt_check_initrd_range(tree,physical,PAGE_SIZE+1),
		"accept contiguous RAM banks");
	banks[2]=cpu_to_fdt64(physical+2*PAGE_SIZE);
	if(fdt_setprop(tree,memory,"reg",banks,sizeof(banks)))goto out;
	check(mm_fdt_check_initrd_range(tree,physical,2*PAGE_SIZE+1)==ERANGE,
		"reject a hole between RAM banks");
	r=failed?EIO:0;
	log_info("initramfs physical range self test: %u passed, %u failed",passed,failed);
	#undef check
out:
	free(empty_tree);
	free(tree);
	return r;
}

/* A boot image v4 loader passes the slot suffix only in the appended bootconfig. */
static int bootconfig_keys(void){
	static const char keys[]="androidboot.slot_suffix=_x\n\nkernel.other=1\n";
	const size_t length=sizeof(keys)-1;
	uint8_t image[96]={'0','7','0','7','0','1'};
	uint32_t sum=0;
	char saved[16],restore[48];
	char expected[16];
	const char*text;
	size_t found;
	bool applied;
	/* Booted with an initrd whose bootconfig sets this suffix. */
	if(cmdline_get_value(expected,sizeof(expected),"initramfs_selftest_slot")&&
		strcmp(board_slot_suffix(),expected)){
		log_error("bootconfig slot suffix '%s' did not reach the board, which has '%s'",
			expected,board_slot_suffix());
		return EIO;
	}
	memcpy(image+6,keys,length);
	for(size_t i=0;i<length;i++)
		sum+=(uint8_t)keys[i];
	for(unsigned i=0;i<4;i++){
		image[6+length+i]=(uint8_t)(length>>(8*i));
		image[10+length+i]=(uint8_t)(sum>>(8*i));
	}
	memcpy(image+14+length,"#BOOTCONFIG\n",12);
	if(initramfs_bootconfig_text(image,6,&text,&found)||text||found)return EIO;
	if(initramfs_bootconfig_text(image,26+length+2,&text,&found)||
		text!=(const char*)image+6||found!=length)return EIO;
	strlcpy(saved,board_slot_suffix(),sizeof(saved));
	cmdline_apply_lines(text,found,"androidboot.",INITDATA_CMDLINE);
	applied=!strcmp(board_slot_suffix(),"_x");
	snprintf(restore,sizeof(restore),"androidboot.slot_suffix=%s",saved);
	cmdline_apply_lines(restore,strlen(restore),"androidboot.",INITDATA_CMDLINE);
	if(!applied||strcmp(board_slot_suffix(),saved))return EIO;
	log_debug("initramfs self test: bootconfig androidboot keys applied");
	return 0;
}

static int initramfs_selftest(void){
	int r;
	uint8_t bootconfig[32]={'0','7','0','7','0','1','x',1,0,0,0,'x',0,0,0,
		'#','B','O','O','T','C','O','N','F','I','G','\n'};
	size_t payload;
	if((r=physical_ranges()))return r;
	for(size_t pad=0;pad<4;pad++)
		if(initramfs_payload_size(bootconfig,27+pad,&payload)||payload!=6)return EIO;
	bootconfig[11]++;
	if(initramfs_payload_size(bootconfig,27,&payload)!=EBADMSG)return EIO;
	bootconfig[11]--;
	bootconfig[7]=255;
	if(initramfs_payload_size(bootconfig,27,&payload)!=EBADMSG)return EIO;
	if(initramfs_payload_size(initramfs_one,INITRAMFS_ONE_SIZE,&payload)||payload!=INITRAMFS_ONE_SIZE)return EIO;
	if(initramfs_validate(initramfs_one,INITRAMFS_ONE_SIZE,INITRAMFS_ONE_SIZE,"303730373031"))return EIO;
	if(initramfs_validate(initramfs_one,INITRAMFS_ONE_SIZE,INITRAMFS_ONE_SIZE+1,"303730373031")!=ESTALE)return EIO;
	if(initramfs_validate(initramfs_lz4_legacy_one,INITRAMFS_LZ4_LEGACY_ONE_SIZE,0,"303730373031")!=ESTALE)return EIO;
	if(initramfs_validate(initramfs_lz4_legacy_one,INITRAMFS_LZ4_LEGACY_ONE_SIZE,0,NULL))return EIO;
	if(initramfs_validate("AVB0",4,0,NULL)!=EBADMSG)return EIO;
	if(initramfs_validate(initramfs_one,INITRAMFS_ONE_SIZE,0,"xyz")!=EINVAL)return EIO;
	if(initramfs_validate(NULL,SIZE_MAX,INITRAMFS_ONE_SIZE,NULL)!=ESTALE)return EIO;
	log_info("initramfs self test: payload size/magic validation passed");
	r=policy_owner();
	if(r)return r;
	r=policy_paths();
	if(r)return r;
	r=policy_failure();
	if(r)return r;
	if((r=mixed_codecs()))return r;
	if((r=plain_concatenation()))return r;
	if((r=legacy_followed_by_gzip()))return r;
	if((r=verified_boot_tail()))return r;
	if((r=damaged_segments()))return r;
	if((r=truncated_segment()))return r;
	if((r=bootconfig_keys()))return r;
	log_info("initramfs self test: mixed segments and damage handling passed");
	return 0;
}

REGISTER_DRIVER_SELFTEST(initramfs,"initramfs",
	"concatenated newc, gzip, xz, lzma, bzip2, lz4 and zstd segments",
	initramfs_selftest,SELFTEST_DEFAULT);
