/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <kernel/fs/f2fs-namespace.h>
#include <kernel/tests/selftest.h>
#include <kernel/core/log.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int f2fs_ns_namespace_selftest(void){
	uint8_t*block=NULL,*converted=NULL,*inline_data=NULL,*xattrs=NULL;
	uint8_t value[]={0,1,2,3,0xfe,0xff},output[sizeof(value)];
	uint8_t long_name[F2FS_NS_NAME_MAX];
	f2fs_ns_dir_view view,inline_view,converted_view;
	f2fs_ns_name name,dot,dotdot,long_prepared,multi_slot;
	f2fs_ns_entry entry;
	uint32_t hash,index;
	size_t used,value_size;
	unsigned passed=0,failed=0;
	if(!(block=calloc(1,F2FS_NS_BLOCK_SIZE))||
		!(converted=calloc(1,F2FS_NS_BLOCK_SIZE))||
		!(inline_data=calloc(1,128U))||!(xattrs=calloc(1,256U))){
		free(block);free(converted);free(inline_data);free(xattrs);
		return ENOMEM;
	}
	#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL: %s",w);}}while(0)
	check(!f2fs_ns_hash_name((const uint8_t*)"a",1,&hash)&&hash==0x6d0ea4c1U,
		"TEA hash matches the one-byte F2FS vector");
	check(!f2fs_ns_hash_name((const uint8_t*)"test",4,&hash)&&hash==0xe4b47cc9U,
		"TEA hash matches the short F2FS vector");
	check(!f2fs_ns_hash_name((const uint8_t*)"0123456789abcdefg",17,&hash)&&
		hash==0xfb1a23ecU,"TEA hash continues across a 16-byte chunk");
	check(!f2fs_ns_hash_name((const uint8_t*)".",1,&hash)&&!hash&&
		!f2fs_ns_hash_name((const uint8_t*)"..",2,&hash)&&!hash,
		"dot entries use the reserved zero hash");
	check(f2fs_ns_hash_name((const uint8_t*)"x",F2FS_NS_NAME_MAX+1U,&hash)==ENAMETOOLONG,
		"hash rejects names beyond the F2FS limit");
	check(!f2fs_ns_dir_view_init(&view,block,F2FS_NS_BLOCK_SIZE,false),
		"regular dentry block geometry is accepted");
	check(f2fs_ns_dir_view_init(&view,block,F2FS_NS_BLOCK_SIZE-1U,false)==EINVAL,
		"truncated regular dentry block is rejected");
	check(!f2fs_ns_prepare_name((const uint8_t*)"alpha",5,&name),
		"plain filename preparation succeeds");
	check(!f2fs_ns_dir_view_init(&view,block,F2FS_NS_BLOCK_SIZE,false)&&
		!f2fs_ns_dir_insert(&view,17,1,&name,NULL)&&
		f2fs_ns_dir_insert(&view,18,1,&name,NULL)==EEXIST&&
		!f2fs_ns_dir_lookup(&view,&name,&entry)&&entry.ino==17,
		"regular entries insert, reject duplicates and preserve inode");
	check(!f2fs_ns_dir_remove(&view,&name,&entry)&&entry.ino==17&&
		f2fs_ns_dir_lookup(&view,&name,NULL)==ENOENT&&f2fs_ns_dir_empty(&view),
		"regular entry removal clears all occupied slots");
	memset(long_name,'x',sizeof(long_name));
	check(!f2fs_ns_prepare_name(long_name,sizeof(long_name),&long_prepared)&&
		!f2fs_ns_dir_insert(&view,19,1,&long_prepared,NULL)&&
		!f2fs_ns_dir_lookup(&view,&long_prepared,&entry)&&entry.ino==19,
		"maximum-length filename spans and validates all dentry slots");
	memset(block,0,F2FS_NS_BLOCK_SIZE);
	check(!f2fs_ns_prepare_name((const uint8_t*)"123456789",9,&multi_slot)&&
		!f2fs_ns_dir_view_init(&view,block,F2FS_NS_BLOCK_SIZE,false)&&
		!f2fs_ns_dir_insert(&view,21,1,&multi_slot,NULL),
		"multi-slot name prepares and inserts");
	block[0]&=(uint8_t)~2U;
	{
		uint16_t cursor=0;
		check(f2fs_ns_dir_next(&view,&cursor,&entry)==EIO,
			"malformed continuation bitmap is rejected");
	}
	check(!f2fs_ns_dir_view_init(&inline_view,inline_data,128U,true)&&
		!f2fs_ns_prepare_name((const uint8_t*)".",1,&dot)&&
		!f2fs_ns_prepare_name((const uint8_t*)"..",2,&dotdot)&&
		!f2fs_ns_dir_insert(&inline_view,3,2,&dot,NULL)&&
		!f2fs_ns_dir_insert(&inline_view,2,2,&dotdot,NULL)&&
		!f2fs_ns_dir_insert(&inline_view,20,1,&name,NULL)&&
		!f2fs_ns_dir_convert(inline_data,128U,converted,F2FS_NS_BLOCK_SIZE)&&
		!f2fs_ns_dir_view_init(&converted_view,converted,F2FS_NS_BLOCK_SIZE,false)&&
		!f2fs_ns_dir_lookup(&converted_view,&name,&entry)&&entry.ino==20,
		"inline dentry conversion preserves directory entries");
	check(!f2fs_ns_dir_empty(&inline_view),
		"dot entries do not hide a populated directory");
	check(!f2fs_ns_xattr_set(xattrs,256U,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"label",5,value,sizeof(value),F2FS_NS_XATTR_CREATE,&used)&&
		used>F2FS_NS_XATTR_HEADER_SIZE&&
		!f2fs_ns_xattr_get(xattrs,256U,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"label",5,output,sizeof(output),&value_size)&&
		value_size==sizeof(value)&&!memcmp(output,value,sizeof(value)),
		"xattr codec round-trips binary values");
	check(f2fs_ns_xattr_set(xattrs,256U,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"label",5,value,sizeof(value),F2FS_NS_XATTR_CREATE,&used)==EEXIST&&
		f2fs_ns_xattr_set(xattrs,256U,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"missing",7,value,sizeof(value),F2FS_NS_XATTR_REPLACE,&used)==ENODATA,
		"xattr create and replace flags reject conflicting state");
	check(!f2fs_ns_xattr_remove(xattrs,256U,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"label",5,&used)&&
		f2fs_ns_xattr_get(xattrs,256U,F2FS_NS_XATTR_INDEX_USER,
		(const uint8_t*)"label",5,output,sizeof(output),&value_size)==ENODATA,
		"xattr removal clears the requested entry");
	check(f2fs_ns_bucket_count(0,1)==2U&&f2fs_ns_bucket_blocks(0)==2U&&
		!f2fs_ns_dir_block_index(0,1,1,&index)&&index==2U&&
		!f2fs_ns_dir_block_index(1,1,0,&index)&&index==4U,
		"hashed directory bucket geometry matches F2FS levels");
	check(f2fs_ns_dir_block_index(0,1,2,&index)==EINVAL,
		"hashed directory geometry rejects an out-of-range bucket");
	check(f2fs_ns_validate_context(value,sizeof(value),&(fscrypt_context_info){0})!=0,
		"invalid fscrypt context framing is rejected");
	free(block);free(converted);free(inline_data);free(xattrs);
	log_info("=== F2FS namespace self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(f2fs_namespace,"f2fs-namespace",
	"F2FS directory and xattr codecs",f2fs_ns_namespace_selftest,SELFTEST_DEFAULT);
