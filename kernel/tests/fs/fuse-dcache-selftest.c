/* SPDX-License-Identifier: GPL-2.0-or-later */
#define TAG "fuse-dcache-test"
#include"../../fs/fuse/cache-private.h"
#include<kernel/fs/dcache.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/task/task-api.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>

static unsigned passed,failed,lookups,positive_lookups,forgets;
static uint64_t entry_seconds,negative_seconds,opened_node;
static bool missing,invalidate_lookup,invalidate_getattr,invalidate_setattr,changed,replaced;

static int notify_inode(fuse_super*super,uint64_t ino){
	struct{fuse_out_header header;fuse_notify_inval_inode_out body;}notice={
		.header={.len=sizeof(notice),.error=FUSE_NOTIFY_INVAL_INODE},.body={.ino=ino,.off=-1},
	};
	return fuse_cache_notify(super,&notice.header,sizeof(notice));
}

static int notify_entry(fuse_super*super){
	struct{fuse_out_header header;fuse_notify_inval_entry_out body;char name[5];}notice={
		.header={.len=sizeof(fuse_out_header)+sizeof(fuse_notify_inval_entry_out)+5,.error=FUSE_NOTIFY_INVAL_ENTRY},
		.body={.parent=1,.namelen=4},.name="data",
	};
	return fuse_cache_notify(super,&notice.header,notice.header.len);
}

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
			attr->attr=(fuse_attr){.ino=in->nodeid==1?1:77,
				.size=in->nodeid==1?0:PAGE_SIZE,
				.mode=in->nodeid==1?S_IFDIR|0755:S_IFREG|0644};
			attr->attr_valid=3600;
			length=sizeof(*attr);break;
		}
		case FUSE_LOOKUP:{
			lookups++;
			fuse_entry_out*entry=body;
			if(missing){
				entry->entry_valid=negative_seconds;
				length=sizeof(*entry);break;
			}
			positive_lookups++;
			entry->nodeid=!strcmp((const char*)(in+1),"other")?3:replaced?4:2;
			entry->entry_valid=entry_seconds;entry->attr_valid=3600;
			entry->attr=(fuse_attr){.ino=77,.size=PAGE_SIZE,
				.mode=S_IFREG|(changed?0600:0644),.uid=changed?1234:0,.nlink=1};
			length=sizeof(*entry);break;
		}
		case FUSE_OPEN:{
			fuse_open_out*open=body;
			opened_node=in->nodeid;open->fh=1;
			length=sizeof(*open);break;
		}
		case FUSE_READ:{
			const fuse_read_in*read=(const fuse_read_in*)(in+1);
			memset(body,'x',read->size);
			length=read->size;break;
		}
		case FUSE_SETATTR:{
			fuse_attr_out*attr=body;
			attr->attr=(fuse_attr){.ino=77,.size=1,.mode=S_IFREG|0644};
			attr->attr_valid=3600;
			if(invalidate_setattr){
				invalidate_setattr=false;
				check(!notify_inode(super,2),
					"deliver INVAL_INODE before SETATTR applies");
			}
			length=sizeof(*attr);break;
		}
		default:break;
	}
	*out=(fuse_out_header){.len=sizeof(*out)+length,.error=error,.unique=in->unique};
	if(in->opcode==FUSE_LOOKUP&&invalidate_lookup){
		invalidate_lookup=false;missing=false;changed=true;
		check(!notify_inode(super,2),"deliver INVAL_INODE before the old LOOKUP reply");
	}
	if(in->opcode==FUSE_GETATTR&&in->nodeid==2&&invalidate_getattr){
		invalidate_getattr=false;replaced=true;
		check(!notify_entry(super),"replace the name before cached GETATTR returns");
	}
	*used=out->len;
	return 0;
}

static int peer_forget(fuse_super*super,const void*input,size_t size){
	(void)super;(void)size;
	const fuse_in_header*in=input;
	if(in->opcode==FUSE_FORGET)forgets+=((const fuse_forget_in*)(in+1))->nlookup;
	return 0;
}

static void peer_put(fuse_transport*transport){free(transport);}

static void transport_checks(const char*driver){
	fuse_transport*transport=zalloc(sizeof(*transport));
	filesystem*fs=filesystem_new();
	file*root=file_new(),*a=NULL,*b=NULL;
	fuse_super*super=zalloc(sizeof(*super));
	if(!fs||!root||!super||!transport){check(false,"allocate cache peer");goto out;}
	*transport=(fuse_transport){.rpc=peer_rpc,.forget=peer_forget,.put=peer_put};
	fs->drv=fs_driver_lookup(driver);fs->userdata=super;
	root->fs=filesystem_ref(fs);root->type=FILE_FOLDER;
	super->transport=transport;super->next_unique=1;super->max_read=FUSE_MAX_READ;
	lookups=positive_lookups=forgets=0;entry_seconds=negative_seconds=opened_node=0;
	missing=invalidate_lookup=invalidate_getattr=invalidate_setattr=changed=replaced=false;
	if(!check(!fuse_start_init(super)&&!fs->drv->fs_mount(fs,root),
		"mount independent cache peer"))goto out;
	for(unsigned i=0;i<2;i++){
		check(!file_lookup(root,&a,"data",FILE_READ),"resolve zero-TTL entry");
		file_unref(a);a=NULL;
	}
	check(lookups==2,"entry_valid=0 sends a LOOKUP on every resolution");
	check(!dcache_count(fs),"zero-TTL entries retain no cached dentries");
	check(forgets==lookups,"zero-TTL LOOKUP references end with the final close");
	dcache_invalidate(fs);entry_seconds=3600;
	unsigned before=lookups;
	for(unsigned i=0;i<100;i++){
		int r=file_lookup(root,&a,"data",FILE_READ);
		if(r){check(false,"resolve cached peer entry");goto out;}
		file_unref(a);a=NULL;
	}
	check(lookups==before+1,"valid entries share one LOOKUP across independent descriptions");
	dcache_invalidate(fs);entry_seconds=1;before=lookups;
	check(!file_lookup(root,&a,"data",FILE_READ),"populate a one-second entry");
	file_unref(a);a=NULL;
	task_msleep(1100);
	check(!file_lookup(root,&a,"data",FILE_READ)&&lookups==before+2,"expired entry_valid forces a fresh LOOKUP");
	file_unref(a);a=NULL;entry_seconds=3600;
	check(!file_lookup(root,&a,"data",FILE_READ)&&!file_lookup(root,&b,"other",FILE_READ),
		"look up distinct server node IDs");
	if(a&&b){
		check(a->ino==b->ino&&a->f_inode!=b->f_inode&&!file_same_inode(a,b),
			"server node ID prevents attr.ino aliases");
		file_unref(b);b=NULL;
		file_read_guard*guard=NULL;
		if(check(!file_read_guard_acquire(a,&guard),"guard one server inode")){
			check(!file_lookup(root,&b,"other",FILE_WRITE),"distinct server inode remains writable despite attr.ino alias");
			file_read_guard_release(guard);
		}
	}
	file_unref(a);a=NULL;file_unref(b);b=NULL;
	before=lookups;fuse_cache_invalidate(super);
	check(!file_lookup(root,&a,"data",FILE_READ)&&lookups==before+1,"invalidation forces the next LOOKUP");
	file_unref(a);a=NULL;
	struct{fuse_out_header header;fuse_notify_inval_inode_out body;}inode_notice={
		.header={.len=sizeof(inode_notice),.error=FUSE_NOTIFY_INVAL_INODE},.body={.ino=2,.off=-1},
	};
	before=lookups;
	check(!fuse_cache_notify(super,&inode_notice.header,sizeof(inode_notice)),"accept INVAL_INODE wire notification");
	check(!file_lookup(root,&a,"data",FILE_READ)&&lookups==before+1,"INVAL_INODE revalidates the next lookup");
	file_unref(a);a=NULL;
	struct{fuse_out_header header;fuse_notify_inval_entry_out body;char name[5];}entry_notice={
		.header={.len=sizeof(fuse_out_header)+sizeof(fuse_notify_inval_entry_out)+5,.error=FUSE_NOTIFY_INVAL_ENTRY},
		.body={.parent=1,.namelen=4},.name="data",
	};
	before=lookups;
	check(!fuse_cache_notify(super,&entry_notice.header,entry_notice.header.len),"accept INVAL_ENTRY wire notification");
	check(!file_lookup(root,&a,"data",FILE_READ)&&lookups==before+1,"INVAL_ENTRY revalidates the next lookup");
	file_unref(a);a=NULL;
	entry_notice.header.len--;
	check(fuse_cache_notify(super,&entry_notice.header,entry_notice.header.len)==EINVAL,"reject truncated entry notification");
	before=lookups;
	check(!file_lookup(root,&a,"data",FILE_READ)&&lookups==before,"malformed notification preserves valid cache state");
	fuse_cache_invalidate(super);invalidate_lookup=true;before=lookups;
	int r=file_lookup(root,&b,"data",FILE_READ);
	fuse_attr attr;
	if(!r)fuse_inode_read(((fuse_file*)b->userdata)->node,&attr,NULL,NULL);
	check(!r&&b->mode==0600&&attr.uid==1234&&lookups==before+2,
		"the interrupted LOOKUP returns fresh mode and owner on this handle");
	if(b){
		fuse_inode_invalidate(((fuse_file*)b->userdata)->node);
		invalidate_getattr=true;before=lookups;
		file*opened=NULL;
		r=file_open(root,&opened,"data",FILE_READ);
		check(!r&&lookups==before+1&&opened_node==4&&file_inode_number(opened)==4,
			"open uses the replacement node after invalidation of a cached name");
		file_unref(opened);
		invalidate_getattr=false;
	}
	file_unref(b);b=NULL;
	file_unref(a);a=NULL;
	dcache_invalidate(fs);
	check(!file_lookup(root,&a,"data",FILE_RW),
		"open a writable FUSE file for SETATTR invalidation");
	if(a){
		fuse_inode*node=((fuse_file*)a->userdata)->node;
		folio*loaded=NULL,*cached=NULL;
		int map_error=filemap_fault(&node->mapping,0,&loaded);
		if(loaded)folio_unlock(loaded),folio_put(loaded);
		bool cached_page=!map_error&&
			!filemap_get_folio(&node->mapping,0,&cached);
		if(cached)folio_put(cached);
		check(cached_page,
			"populate the FUSE page cache through the mapping path");
		invalidate_setattr=true;
		check(file_truncate(a,1)==ESTALE,
			"reject a SETATTR reply invalidated by the server");
		fuse_attr stale;
		uint64_t until=1;
		fuse_inode_read(node,&stale,&until,NULL);
		cached=NULL;
		check(until==0&&stale.size==PAGE_SIZE&&
			filemap_get_folio(&node->mapping,0,&cached)==ENOENT,
			"rejected SETATTR invalidates attributes and cached pages");
		if(cached)folio_put(cached);
	}
	file_unref(a);a=NULL;
	file_unref(b);b=NULL;
	fuse_cache_invalidate(super);missing=invalidate_lookup=true;before=lookups;
	check(!file_lookup(root,&a,"data",FILE_READ)&&lookups==before+2,
		"discard an in-flight ENOENT after the name appears");
	file_unref(a);a=NULL;
	dcache_invalidate(fs);missing=true;before=lookups;
	for(unsigned i=0;i<2;i++)check(file_lookup(root,&a,"missing",FILE_READ)==ENOENT,"remote negative resolution");
	check(lookups==before+2,"remote negative entries without a TTL revalidate");
	missing=true;negative_seconds=3600;dcache_invalidate(fs);before=lookups;
	for(unsigned i=0;i<2;i++)
		check(file_lookup(root,&a,"missing",FILE_READ)==ENOENT,
			"remote negative TTL resolution");
	check(lookups==before+1&&dcache_count(fs),
		"remote negative entries with a TTL share one cached lookup");
	missing=false;
	dcache_invalidate(fs);
	check(forgets==positive_lookups,"every positive server LOOKUP is forgotten exactly once");
out:
	file_unref(a);file_unref(b);file_unref(root);
	if(fs&&super&&fs->userdata==super){super=NULL;transport=NULL;}
	filesystem_unref(fs);free(super);free(transport);
}

static int fuse_dcache_selftest(void){
	passed=failed=0;
	transport_checks("fuse");transport_checks("virtio-fs");
	log_info("fuse dcache self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(fuse_dcache,"fuse-dcache","remote entry cache validity",fuse_dcache_selftest,SELFTEST_DEFAULT);
