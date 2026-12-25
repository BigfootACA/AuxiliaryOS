/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "../../fs/f2fs/writer-private.h"
#include <kernel/fs/f2fs-namespace.h>
#include <kernel/crypt/hash.h>
#include <kernel/tests/selftest.h>
#include <kernel/core/log.h>
#include <kernel/mm/writeback.h>
#include <kernel/time/timer.h>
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
	strlcpy((*fs)->mount_options,readonly?"ro":"rw,inline_xattr",sizeof((*fs)->mount_options));
	(*root)->fs=filesystem_ref(*fs);
	(*root)->flags=readonly?FILE_READ:FILE_RW;
	(*root)->type=FILE_FOLDER;
	int r=(*fs)->drv->fs_mount(*fs,*root);
	return r?r:file_open(*root,child,"relocate",readonly?FILE_READ:FILE_RW);
}

static void close_fixture(filesystem**fs,file**root,file**child){
	if(*child)file_unref(*child);
	if(*root)file_unref(*root);
	if(*fs){
		(void)writeback_global_sync_scope(*fs);
		filesystem_unref(*fs);
	}
	*fs=NULL;*root=NULL;*child=NULL;
}

static int page_address(optical_super*super,uint32_t ino,uint32_t logical,uint32_t*block){
	optical_node*node=NULL;
	int r=f2fs_load(super,ino,&node);
	if(!r)r=f2fs_map_block(node->private,logical,block);
	optical_node_put(node);
	return r;
}

/* These two fixture hooks provide the directory's name and the new child's
 * deterministic context. The production symlink encoder and store are used. */
static int fixture_name(void*ctx,uint32_t dir,const uint8_t*name,size_t len,f2fs_ns_name*out){
	f2fs_ns_store*store=ctx;
	f2fs_inode_crypt_ref*ref=NULL;
	int r=f2fs_inode_crypt_get(store->super,store->tx,dir,&ref);
	if(!r)r=fscrypt_fname_encrypt(ref->info,name,len,out->bytes,sizeof(out->bytes),&out->length);
	if(!r){out->encrypted=true;r=f2fs_ns_hash_name(out->bytes,out->length,&out->hash);}
	f2fs_inode_crypt_put(ref);
	return r;
}

static int fixture_context(void*ctx,uint32_t parent,uint32_t ino,fscrypt_context_info*out){
	(void)ctx;
	if(!ino||ino==parent)return EINVAL;
	uint8_t key[64];
	for(unsigned i=0;i<sizeof(key);i++)key[i]=i;
	*out=(fscrypt_context_info){.policy={.version=2,.contents_mode=1,.filenames_mode=4,
		.key_reference_size=16}};
	memset(out->nonce,0x37,sizeof(out->nonce));
	return fscrypt_key_identifier(key,sizeof(key),out->policy.key_reference);
}

static const char link_target[]="../documents/known-target";

static int fixture_symlink(file*root,bool create,uint32_t*ino){
	file*dir=NULL,*link=NULL;
	f2fs_ns_store store={0};
	f2fs_ns_store_ops ops={.prepare_context=fixture_context,.prepare_name=fixture_name};
	int r=file_open(root,&dir,"vault",FILE_READ|FILE_DIR);
	if(r)return r;
	if(create){
		f2fs_ns_inode made;
		r=f2fs_ns_store_bind(&store,root->fs->userdata,&ops);
		if(r)log_error("symlink bind errno=%d",r);
		if(!r)r=f2fs_ns_symlink(&ops,((optical_node*)dir->userdata)->location,
			(const uint8_t*)"alias",5,(const uint8_t*)link_target,sizeof(link_target)-1,&made);
		if(r)log_error("symlink create errno=%d",r);
		if(r)goto out;
		*ino=made.ino;
	}
	char name[FILE_NAME_MAX],target[sizeof(link_target)];
	size_t used=0,pos=0;
	if(create)strlcpy(name,"alias",sizeof(name));
	else r=file_readdir(dir,&pos,name,sizeof(name));
	if(!r)r=file_open(dir,&link,name,FILE_PATH|FILE_NOFOLLOW);
	if(!r&&((optical_node*)link->userdata)->location!=*ino)r=EUCLEAN;
	if(!r)r=file_readlink(link,target,sizeof(target),&used);
	if(!r&&(used!=sizeof(link_target)-1||memcmp(target,link_target,used)))r=EIO;
	if(!r&&!create){
		uint32_t block;
		r=f2fs_map_block(((optical_node*)link->userdata)->private,0,&block);
		if(!r)log_info("F2FS encrypted symlink ino=%u block=%u readlink verified",*ino,block);
	}
out:
	if(link)file_unref(link);
	file_unref(dir);
	return r;
}

/* The first 4096 bytes of data are scratch space. */
static gendisk*fixture_disk(uint8_t*data){
	const char*names[]={"vda","vdb"};
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		gendisk*disk=blk_disk_get_by_name(names[i]);
		if(!disk)continue;
		if(disk->capacity==96U*2048U&&!blk_read(disk,0,data,4096)&&
			!memcmp(data+1024+108,fixture_uuid,sizeof(fixture_uuid)))return disk;
		blk_disk_put(disk);
	}
	return NULL;
}

/* A sparse file whose written parts straddle every kind of node boundary. */
#define PART_BLOCKS 8U
#define CHUNK_BLOCKS 32U
#define RUN_FIRST 8U
#define RUN_BLOCKS 64U

typedef struct contents_fixture{
	gendisk*disk;
	filesystem*fs;
	file*root,*child;
	uint32_t borders[4],blocks;
	unsigned data_reads,other_reads;
	uint64_t spent_ns;
	uint8_t bytes[CHUNK_BLOCKS*F2FS_BLOCK_SIZE];
}contents_fixture;

static uint8_t contents_byte(const contents_fixture*fixture,uint64_t at){
	uint32_t logical=at/F2FS_BLOCK_SIZE;
	bool written=logical>=RUN_FIRST&&logical<RUN_FIRST+RUN_BLOCKS;
	for(unsigned i=0;i<ARRAY_SIZE(fixture->borders);i++)
		written|=logical>=fixture->borders[i]-PART_BLOCKS/2U&&logical<fixture->borders[i]+PART_BLOCKS/2U;
	return written?(uint8_t)(logical*31U+at%F2FS_BLOCK_SIZE*7U+5U):0;
}

static int contents_write(contents_fixture*fixture,uint32_t logical){
	uint64_t at=(uint64_t)logical*F2FS_BLOCK_SIZE;
	for(unsigned i=0;i<PART_BLOCKS*F2FS_BLOCK_SIZE;i++)fixture->bytes[i]=contents_byte(fixture,at+i);
	return file_pwrite(fixture->child,at,fixture->bytes,PART_BLOCKS*F2FS_BLOCK_SIZE);
}

static void contents_count(bio*b,void*context){
	contents_fixture*fixture=context;
	if(b->op==BIO_READ&&b->disk==fixture->disk&&b->crypt_ctx)
		__atomic_add_fetch(&fixture->data_reads,1U,__ATOMIC_RELAXED);
}

static int contents_read(contents_fixture*fixture,uint64_t at,size_t length){
	struct timespec from={0},to={0};
	blk_stat_summary before,after;
	int r;
	memset(fixture->bytes,0xa5,length);
	__atomic_store_n(&fixture->data_reads,0U,__ATOMIC_RELAXED);
	blk_disk_stats_get(fixture->disk,&before);
	blk_test_set_bio_endio_hook(contents_count,fixture);
	(void)kernel_clock_gettime(CLOCK_MONOTONIC,&from);
	r=file_pread(fixture->child,at,fixture->bytes,length);
	(void)kernel_clock_gettime(CLOCK_MONOTONIC,&to);
	fixture->spent_ns+=(uint64_t)(to.tv_sec-from.tv_sec)*1000000000U+to.tv_nsec-from.tv_nsec;
	blk_test_set_bio_endio_hook(NULL,NULL);
	blk_disk_stats_get(fixture->disk,&after);
	/* The disk saw one read for each encrypted one; the rest looked blocks up. */
	fixture->other_reads=(unsigned)(after.reads-before.reads)-fixture->data_reads;
	for(size_t i=0;!r&&i<length;i++)if(fixture->bytes[i]!=contents_byte(fixture,at+i)){
		log_error("F2FS encrypted read differs at %llu",(unsigned long long)(at+i));
		r=EIO;
	}
	return r;
}

/* The requests a read of count blocks needs with what the disk takes at once. */
static int contents_runs(contents_fixture*fixture,uint32_t logical,unsigned count,unsigned*runs){
	f2fs_inode*inode=((optical_node*)fixture->child->userdata)->private;
	unsigned limit=MIN(fixture->disk->queue->limits.max_segments?:CHUNK_BLOCKS,CHUNK_BLOCKS),length=0;
	uint32_t last=0;
	*runs=0;
	for(unsigned i=0;i<count;i++){
		uint32_t block;
		int r=f2fs_map_block(inode,logical+i,&block);
		if(r)return r;
		if(!block||block==F2FS_NEW_ADDR)return EUCLEAN;
		if(!i||block!=last+1U||length==limit)++*runs,length=0;
		last=block,length++;
	}
	return 0;
}

static bool contents_numbers(void){
	blk_crypto_key key={.data_unit_size_bits=12},small={.data_unit_size_bits=9};
	bio_crypt_ctx first={.bc_key=&key,.bc_dun={UINT32_MAX-1U}},next=first;
	bool good=!f2fs_contents_follow(&first,1,&next);
	next.bc_dun[0]++;
	good&=f2fs_contents_follow(&first,1,&next)&&!f2fs_contents_follow(&first,2,&next);
	/* A 32-bit number starts over at zero. */
	next.bc_dun[0]=0;
	good&=!f2fs_contents_follow(&first,2,&next);
	first.bc_dun[0]=UINT64_MAX,next.bc_dun[0]=0,next.bc_dun[1]=1;
	good&=f2fs_contents_follow(&first,1,&next);
	next.bc_key=&small;
	good&=!f2fs_contents_follow(&first,1,&next);
	first=(bio_crypt_ctx){.bc_key=&small,.bc_dun={16}},next=first,next.bc_dun[0]=24;
	return good&&f2fs_contents_follow(&first,1,&next);
}

static int contents_fixture_run(void){
	int r=ENOMEM;
	uint8_t key[64],id[16],digest[32];
	crypto_hash*hash=NULL;
	contents_fixture*fixture=zalloc(sizeof(*fixture));
	if(!fixture)return ENOMEM;
	r=ENODEV;
	if(!(fixture->disk=fixture_disk(fixture->bytes)))goto out;
	r=EIO;
	if(!contents_numbers())goto out;
	for(unsigned i=0;i<sizeof(key);i++)key[i]=i;
	if((r=open_fixture(fixture->disk,false,&fixture->fs,&fixture->root,&fixture->child))||
		(r=f2fs_fscrypt_key_add(fixture->fs->userdata,key,sizeof(key),NULL,id)))goto out;
	uint32_t direct=((f2fs_inode*)((optical_node*)fixture->child->userdata)->private)->direct_addrs;
	for(unsigned i=0;i<ARRAY_SIZE(fixture->borders);i++)
		fixture->borders[i]=direct+i*F2FS_ADDRS_PER_BLOCK;
	fixture->blocks=fixture->borders[3]+PART_BLOCKS/2U;
	for(unsigned i=0;!r&&i<RUN_BLOCKS;i+=PART_BLOCKS)r=contents_write(fixture,RUN_FIRST+i);
	for(unsigned i=0;!r&&i<ARRAY_SIZE(fixture->borders);i++)
		r=contents_write(fixture,fixture->borders[i]-PART_BLOCKS/2U);
	if(r||(r=file_sync(fixture->child)))goto out;
	close_fixture(&fixture->fs,&fixture->root,&fixture->child);
	if((r=open_fixture(fixture->disk,true,&fixture->fs,&fixture->root,&fixture->child))||
		(r=f2fs_fscrypt_key_add(fixture->fs->userdata,key,sizeof(key),id,NULL)))goto out;
	r=ENOMEM;
	if(!(hash=crypto_hash_create(CRYPTO_ALGORITHM_SHA256)))goto out;
	r=0;
	unsigned data=0,other=0,runs;
	uint64_t end=(uint64_t)fixture->blocks*F2FS_BLOCK_SIZE;
	for(uint64_t at=2U*F2FS_BLOCK_SIZE;!r&&at<end;at+=sizeof(fixture->bytes)){
		size_t length=MIN(end-at,(uint64_t)sizeof(fixture->bytes));
		if(!(r=contents_read(fixture,at,length)))r=crypto_hash_update(hash,fixture->bytes,length);
		data+=fixture->data_reads,other+=fixture->other_reads;
	}
	if(r||(r=crypto_hash_final(hash,digest,sizeof(digest))))goto out;
	char hex[65];
	for(unsigned i=0;i<32;i++)snprintf(hex+i*2,3,"%02x",digest[i]);
	uint32_t sample;
	if((r=f2fs_map_block(((optical_node*)fixture->child->userdata)->private,RUN_FIRST+33U,&sample)))goto out;
	log_info("F2FS encrypted contents blocks=%u direct=%u sample=%u:%u sha256=%s",
		fixture->blocks,direct,RUN_FIRST+33U,sample,hex);
	log_info("F2FS encrypted contents took %llu us, %u data and %u other reads",
		(unsigned long long)fixture->spent_ns/1000U,data,other);
	/* A run is one request, however the read is aligned. */
	if((r=contents_read(fixture,RUN_FIRST*F2FS_BLOCK_SIZE,CHUNK_BLOCKS*F2FS_BLOCK_SIZE))||
		(r=contents_runs(fixture,RUN_FIRST,CHUNK_BLOCKS,&runs)))goto out;
	log_info("F2FS encrypted run: %u runs, %u data and %u other reads",runs,fixture->data_reads,fixture->other_reads);
	if(fixture->data_reads!=runs||fixture->other_reads>2U*runs){r=EIO;goto out;}
	for(unsigned i=0;i<ARRAY_SIZE(fixture->borders);i++){
		uint32_t first=fixture->borders[i]-PART_BLOCKS/2U;
		if((r=contents_read(fixture,(uint64_t)first*F2FS_BLOCK_SIZE-77U,PART_BLOCKS*F2FS_BLOCK_SIZE))||
			(r=contents_runs(fixture,first,PART_BLOCKS,&runs)))goto out;
		log_info("F2FS encrypted border %u: %u runs, %u data and %u other reads",
			i,runs,fixture->data_reads,fixture->other_reads);
		/* Two leaves and their parent take three reads each, and a run may start another segment. */
		if(fixture->data_reads!=runs||fixture->other_reads>9U+2U*runs){r=EIO;goto out;}
	}
	if((r=f2fs_fscrypt_key_remove(fixture->fs->userdata,id)))goto out;
	if(file_pread(fixture->child,RUN_FIRST*F2FS_BLOCK_SIZE,fixture->bytes,1)!=ENOKEY){r=EIO;goto out;}
	log_info("F2FS encrypted contents verified");
out:
	if(r)log_error("F2FS encrypted contents fixture failed errno=%d",r);
	if(hash)crypto_hash_free(hash);
	close_fixture(&fixture->fs,&fixture->root,&fixture->child);
	if(fixture->disk)blk_disk_put(fixture->disk);
	f2fs_wipe(key,sizeof(key));f2fs_free(fixture,sizeof(*fixture));
	return r;
}

/* A page whose key stays in hardware must not be marked for software encryption. */
static int hardware_key_page(optical_super*super,uint32_t ino){
	blk_crypto_key wrapped={0};
	bio_crypt_ctx ctx={.bc_key=&wrapped,.software=false};
	uint8_t*page=calloc(1,F2FS_BLOCK_SIZE);
	f2fs_tx*tx=NULL;
	uint32_t block=0;
	int r=page?f2fs_tx_begin(super,0,&tx):ENOMEM;
	if(!r)r=f2fs_tx_write_data(tx,ino,1,&ctx,page);
	if(!r)r=f2fs_tx_data_block(tx,ino,1,&block);
	if(!r){
		f2fs_write_page*p=f2fs_tx_page(tx,F2FS_TX_DATA,block,false);
		if(!p||p->crypto.software){
			log_error("F2FS hardware-key page marked for software encryption");
			r=EUCLEAN;
		}
	}
	if(tx)f2fs_tx_abort(tx);
	free(page);
	return r;
}

/* The handle that was renamed names the file where it went. */
static int renamed_handle(file*root){
	file*dir=NULL,*plain=NULL;
	int r=file_mkdir(root,&dir,"moved",0700);
	if(!r)r=file_create(root,&plain,"plain",FILE_RW,0600);
	if(!r)r=file_rename(plain,dir,"elsewhere");
	if(!r)r=file_rename(plain,root,"plain");
	if(r)log_error("F2FS renamed handle lost its name errno=%d",r);
	if(plain)file_unref(plain);
	if(dir)file_unref(dir);
	return r;
}

/* A transaction keeps the key of the pages it queued, and of one file only. */
static int relocation_key(f2fs_tx*tx,uint32_t ino,uint32_t more,uint32_t second){
	f2fs_block_owner owner;
	uint32_t block;
	int r=f2fs_tx_data_block(tx,ino,1,&block);
	f2fs_write_page*p=r?NULL:f2fs_tx_page(tx,F2FS_TX_DATA,block,false);
	if(!r&&(!p||!tx->crypt||p->crypto.fscrypt_inode!=tx->crypt->info)){
		log_error("F2FS relocated page does not keep its key");
		r=EUCLEAN;
	}
	/* another block of the same file shares the key already held */
	if(!r)r=f2fs_tx_owner(tx,more,&owner);
	if(!r)r=f2fs_tx_relocate(tx,more,&owner,NULL);
	if(!r)r=f2fs_tx_owner(tx,second,&owner);
	if(!r&&f2fs_tx_relocate(tx,second,&owner,NULL)!=EBUSY){
		log_error("F2FS relocation took a second file key");
		r=EUCLEAN;
	}
	return r;
}

static int encrypted_file(file*root,uint32_t*ino){
	file*dir=NULL,*made=NULL;
	uint8_t*page=calloc(2,F2FS_BLOCK_SIZE);
	int r=page?file_open(root,&dir,"vault",FILE_READ|FILE_DIR):ENOMEM;
	if(!r)r=file_create(dir,&made,"other",FILE_RW,0600);
	if(!r)r=file_pwrite(made,0,page,F2FS_BLOCK_SIZE*2U);
	if(!r)r=file_sync(made);
	if(!r)*ino=((optical_node*)made->userdata)->location;
	if(r)log_error("F2FS second encrypted file errno=%d",r);
	if(made)file_unref(made);
	if(dir)file_unref(dir);
	free(page);
	return r;
}

static int remove_encrypted_file(file*root){
	file*dir=NULL;
	int r=file_open(root,&dir,"vault",FILE_READ|FILE_DIR);
	if(!r)r=file_remove_name_kernel(dir,"other");
	if(dir)file_unref(dir);
	return r;
}

static int relocate_fixture(void){
	int r=ENODEV;
	filesystem*fs=NULL;
	file*root=NULL,*child=NULL;
	uint8_t key[64],id[16],patch[257],digest[32];
	uint8_t*data=malloc(8192);
	if(!data)return ENOMEM;
	gendisk*disk=fixture_disk(data);
	if(!disk)goto out;
	for(unsigned i=0;i<sizeof(key);i++)key[i]=i;
	for(unsigned i=0;i<sizeof(patch);i++)patch[i]=(uint8_t)(37*i+9);
	uint32_t before=0,after=0,link_ino=0;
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
	uint32_t other_ino=0,other=0,head=0;
	if((r=renamed_handle(root))||(r=file_sync(child))||
		(r=encrypted_file(root,&other_ino))||
		(r=page_address(fs->userdata,other_ino,1,&other))||
		(r=page_address(fs->userdata,ino,0,&head))||
		(r=page_address(fs->userdata,ino,1,&before))||
		(r=hardware_key_page(fs->userdata,ino)))goto out;
	f2fs_tx*tx=NULL;
	f2fs_block_owner owner;
	if((r=f2fs_tx_begin(fs->userdata,0,&tx)))goto out;
	r=f2fs_tx_owner(tx,before,&owner);
	if(!r&&(!owner.encrypted_data||owner.ino!=ino||owner.logical!=1))r=EUCLEAN;
	if(!r)r=f2fs_tx_relocate(tx,before,&owner,NULL);
	if(!r)r=relocation_key(tx,ino,head,other);
	if(r){f2fs_tx_abort(tx);goto out;}
	if((r=f2fs_tx_commit(tx)))goto out;
	/* The symlink below is read back as the only name in its directory. */
	if((r=remove_encrypted_file(root))||(r=fixture_symlink(root,true,&link_ino)))goto out;
	close_fixture(&fs,&root,&child);
	if((r=open_fixture(disk,true,&fs,&root,&child)))goto out;
	if(((optical_node*)child->userdata)->location!=ino){r=EUCLEAN;goto out;}
	if((r=page_address(fs->userdata,ino,1,&after)))goto out;
	if(!after||after==before){r=EUCLEAN;goto out;}
	if((r=f2fs_fscrypt_key_add(fs->userdata,key,sizeof(key),id,NULL))||
		(r=fixture_symlink(root,false,&link_ino))||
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
REGISTER_DRIVER_SELFTEST(f2fs_contents,"f2fs-contents","Encrypted F2FS reads across node blocks",
	contents_fixture_run,SELFTEST_EXPLICIT);
