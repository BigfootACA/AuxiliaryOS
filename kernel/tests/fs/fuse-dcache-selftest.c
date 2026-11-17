/* SPDX-License-Identifier: GPL-2.0-or-later */
#define TAG "fuse-dcache-test"
#include"../../fs/fuse/cache-private.h"
#include<kernel/fs/dcache.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>

static unsigned passed,failed,lookups,forgets;
static uint64_t entry_seconds;
static bool missing,invalidate_lookup;

static bool check(bool good,const char*message){
	if(good)passed++;else failed++,log_error("FAIL: %s",message);
	return good;
}

static int peer_rpc(fuse_super*super,const void*input,size_t size,void*output,size_t capacity,size_t*used){
	const fuse_in_header*in=input;
	fuse_out_header*out=output;
	void*body=out+1;
	size_t length=0;
	int error=0;
	(void)size;
	memset(output,0,capacity);
	switch(in->opcode){
		case FUSE_INIT:{
			fuse_init_out*init=body;
			*init=(fuse_init_out){.major=7,.minor=31,.max_write=4096};
			length=sizeof(*init);break;
		}
		case FUSE_GETATTR:{
			fuse_attr_out*attr=body;
			attr->attr=(fuse_attr){.ino=in->nodeid==1?1:77,.mode=in->nodeid==1?S_IFDIR|0755:S_IFREG|0644};
			attr->attr_valid=3600;
			length=sizeof(*attr);break;
		}
		case FUSE_LOOKUP:{
			lookups++;
			if(invalidate_lookup){invalidate_lookup=false;fuse_cache_invalidate(super);}
			if(missing){error=-ENOENT;break;}
			fuse_entry_out*entry=body;
			entry->nodeid=!strcmp((const char*)(in+1),"other")?3:2;
			entry->entry_valid=entry_seconds;entry->attr_valid=3600;
			entry->attr=(fuse_attr){.ino=77,.mode=S_IFREG|0644,.nlink=1};
			length=sizeof(*entry);break;
		}
		default:break;
	}
	*out=(fuse_out_header){.len=sizeof(*out)+length,.error=error,.unique=in->unique};
	*used=out->len;
	return 0;
}

static int peer_forget(fuse_super*super,const void*input,size_t size){
	(void)super;(void)size;
	const fuse_in_header*in=input;
	if(in->opcode==FUSE_FORGET)forgets+=((const fuse_forget_in*)(in+1))->nlookup;
	return 0;
}

static void peer_put(fuse_transport*transport){(void)transport;}

static void transport_checks(const char*driver){
	fuse_transport transport={.rpc=peer_rpc,.forget=peer_forget,.put=peer_put};
	filesystem*fs=filesystem_new();
	file*root=file_new(),*a=NULL,*b=NULL;
	fuse_super*super=zalloc(sizeof(*super));
	if(!fs||!root||!super){check(false,"allocate cache peer");goto out;}
	fs->drv=fs_driver_lookup(driver);fs->userdata=super;
	root->fs=filesystem_ref(fs);root->type=FILE_FOLDER;
	super->transport=&transport;super->next_unique=1;super->max_read=FUSE_MAX_READ;
	lookups=forgets=0;entry_seconds=0;missing=invalidate_lookup=false;
	if(!check(!fuse_start_init(super)&&!fs->drv->fs_mount(fs,root),"mount independent cache peer"))goto out;
	for(unsigned i=0;i<2;i++){
		check(!file_lookup(root,&a,"data",FILE_READ),"resolve zero-TTL entry");
		file_unref(a);a=NULL;
	}
	check(lookups==2,"entry_valid=0 sends a LOOKUP on every resolution");
	dcache_invalidate(fs);entry_seconds=3600;
	unsigned before=lookups;
	for(unsigned i=0;i<100;i++){
		int r=file_lookup(root,&a,"data",FILE_READ);
		if(r){check(false,"resolve cached peer entry");goto out;}
		file_unref(a);a=NULL;
	}
	check(lookups==before+1,"valid entries share one LOOKUP across independent descriptions");
	check(!file_lookup(root,&a,"data",FILE_READ)&&!file_lookup(root,&b,"other",FILE_READ),
		"look up distinct server node IDs");
	if(a&&b)check(a->ino==b->ino&&a->f_inode!=b->f_inode,"server node ID prevents attr.ino aliases");
	file_unref(a);a=NULL;file_unref(b);b=NULL;
	before=lookups;fuse_cache_invalidate(super);
	check(!file_lookup(root,&a,"data",FILE_READ)&&lookups==before+1,"invalidation forces the next LOOKUP");
	file_unref(a);a=NULL;
	fuse_cache_invalidate(super);invalidate_lookup=true;before=lookups;
	check(!file_lookup(root,&a,"data",FILE_READ),"receive a LOOKUP while invalidation is in flight");
	file_unref(a);a=NULL;
	check(!file_lookup(root,&a,"data",FILE_READ)&&lookups==before+2,"in-flight invalidation prevents stale publication");
	file_unref(a);a=NULL;
	dcache_invalidate(fs);missing=true;before=lookups;
	for(unsigned i=0;i<2;i++)check(file_lookup(root,&a,"missing",FILE_READ)==ENOENT,"remote negative resolution");
	check(lookups==before+2,"remote negative entries without a TTL revalidate");
	missing=false;
	dcache_invalidate(fs);
	check(forgets==lookups-2,"every positive server LOOKUP is forgotten exactly once");
out:
	file_unref(a);file_unref(b);file_unref(root);
	if(fs&&fs->userdata==super)super=NULL;
	filesystem_unref(fs);free(super);
}

static int fuse_dcache_selftest(void){
	passed=failed=0;
	transport_checks("fuse");transport_checks("virtio-fs");
	log_info("fuse dcache self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(fuse_dcache,"fuse-dcache","remote entry cache validity",fuse_dcache_selftest,SELFTEST_DEFAULT);
