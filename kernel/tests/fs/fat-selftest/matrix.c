// SPDX-License-Identifier: LGPL-3.0-or-later

#include<kernel/core/cmdline.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include"fat-selftest-private.h"

#define MATRIX_RECORDS 1024U
#define MATRIX_ENTRIES 1024U
#define MATRIX_MAX_POINTS 30U
#define MATRIX_POINT_FLUSH 99U
#define MATRIX_POINT_QUARTER 91U
#define MATRIX_POINT_HALF 95U
#define MATRIX_POINT_LAST 99U
#define MATRIX_COMMITTED_SIZE 512U
#define MATRIX_GROW_SIZE 512U
#define MATRIX_GROW_APPEND 512U
#define MATRIX_TRUNC_NEW (2U*BLOCK_SECTOR_SIZE)
#define MATRIX_CREATE_SIZE 700U

enum{
	MATRIX_OP_GROW=0,
	MATRIX_OP_RENAME=1,
	MATRIX_OP_TRUNCATE=2,
	MATRIX_OP_CREATE=3,
	MATRIX_OP_UNLINK=4,
	MATRIX_OP_MKDIR=5,
	MATRIX_OPS=6,
};

enum{
	MATRIX_MODE_WRITE=0,
	MATRIX_MODE_FLUSH=1,
	MATRIX_MODE_RECOVERY=2,
	MATRIX_MODES=3,
};

static const char matrix_committed_name[]="COMMITTED.BIN";
static const char matrix_grow_name[]="GROW.BIN";
static const char matrix_trunc_name[]="TRUNC.BIN";
static const char matrix_create_name[]="CREATED.BIN";
static const char matrix_unlink_name[]="UNLINK.BIN";
static const char matrix_mkdir_name[]="NEWDIR";
static const char matrix_rename_src[]=
	"multi-slot-rename-source-file-one-with-extra-characters.dat";
static const char matrix_rename_dst[]=
	"multi-slot-rename-destination-file-two-with-extra-characters.dat";

typedef struct matrix_entry{
	uint64_t id;
	unsigned kind;
	unsigned mode;
	unsigned op;
	unsigned point;
	char label[FILE_NAME_MAX];
}matrix_entry;

typedef struct matrix_pending{
	sector_t sector;
	uint8_t data[BLOCK_SECTOR_SIZE];
}matrix_pending;

typedef struct matrix_disk{
	gendisk disk;
	request_queue queue;
	gendisk*source;
	unsigned writes;
	unsigned crash_after;
	bool crashed;
	bool deferred;
	matrix_pending*pending;
	size_t pending_count;
	size_t pending_capacity;
}matrix_disk;

typedef struct matrix_stats{
	unsigned total;
	unsigned crashes;
	unsigned extras;
	uint32_t covered;
	bool measured;
}matrix_stats;

static uint8_t matrix_byte(size_t i,unsigned mul,unsigned add){
	return (uint8_t)(i*mul+add);
}

static matrix_pending* matrix_pending_find(matrix_disk*md,sector_t sector){
	for(size_t i=0;i<md->pending_count;i++)
		if(md->pending[i].sector==sector)return &md->pending[i];
	return NULL;
}

static int matrix_pending_store(
	matrix_disk*md,sector_t sector,const void*data,size_t bytes
){
	const uint8_t*src=data;
	if(unlikely(bytes%BLOCK_SECTOR_SIZE))RET(EINVAL);
	for(size_t off=0;off<bytes;off+=BLOCK_SECTOR_SIZE){
		sector_t at=sector+off/BLOCK_SECTOR_SIZE;
		matrix_pending*pending=matrix_pending_find(md,at);
		if(!pending){
			if(md->pending_count==md->pending_capacity){
				size_t want=md->pending_capacity?
					md->pending_capacity*2U:16U;
				matrix_pending*next=realloc(
					md->pending,want*sizeof(*next)
				);
				if(unlikely(!next))RET(ENOMEM);
				md->pending=next;
				md->pending_capacity=want;
			}
			pending=&md->pending[md->pending_count++];
			pending->sector=at;
		}
		memcpy(pending->data,src+off,BLOCK_SECTOR_SIZE);
	}
	return 0;
}

static int matrix_apply_pending(matrix_disk*md){
	for(size_t i=0;i<md->pending_count;i++){
		int r=blk_write_owner_unprotected(
			md->source,md->pending[i].sector,md->pending[i].data,
			BLOCK_SECTOR_SIZE,md,true
		);
		if(r)return r;
	}
	md->pending_count=0;
	return 0;
}

static void matrix_disk_destroy(matrix_disk*md){
	if(!md)return;
	free(md->pending);
	md->pending=NULL;
	md->pending_count=0;
	md->pending_capacity=0;
}

static int matrix_submit(gendisk*disk,bio*b){
	matrix_disk*md=disk?disk->private:NULL;
	sector_t sector;
	int r=0;
	if(unlikely(!md||!md->source||!b))RET(EINVAL);
	if(b->op==BIO_FLUSH){
		if(md->crashed)return ECANCELED;
		if(md->deferred)r=matrix_apply_pending(md);
		if(!r)r=blk_flush(md->source);
		if(
			!r&&md->deferred&&md->crash_after&&
			md->writes>=md->crash_after
		){
			md->crashed=true;
			r=ECANCELED;
		}
		bio_endio(b,r);
		return 0;
	}
	if(unlikely(b->op!=BIO_READ&&b->op!=BIO_WRITE))RET(ENOTSUP);
	if(unlikely(md->crashed&&b->op==BIO_WRITE))return ECANCELED;
	sector=b->sector;
	for(size_t i=0;i<b->vec_count&&!r;i++){
		if(b->op==BIO_READ){
			r=blk_read(md->source,sector,b->vecs[i].data,b->vecs[i].len);
			if(
				!r&&md->deferred&&md->pending_count&&
				!(b->vecs[i].len%BLOCK_SECTOR_SIZE)
			){
				for(
					size_t off=0;off<b->vecs[i].len;
					off+=BLOCK_SECTOR_SIZE
				){
					matrix_pending*pending=matrix_pending_find(
						md,sector+off/BLOCK_SECTOR_SIZE
					);
					if(pending)memcpy(
						(uint8_t*)b->vecs[i].data+off,
						pending->data,BLOCK_SECTOR_SIZE
					);
				}
			}
		}else if(md->deferred){
			if(unlikely(b->vecs[i].len%BLOCK_SECTOR_SIZE)){
				r=EINVAL;
				break;
			}
			if(md->crash_after&&md->writes>=md->crash_after){
				md->crashed=true;
				r=ECANCELED;
				break;
			}
			r=matrix_pending_store(
				md,sector,b->vecs[i].data,b->vecs[i].len
			);
			if(!r)md->writes++;
		}else{
			r=blk_write_owner_unprotected(
				md->source,sector,b->vecs[i].data,b->vecs[i].len,
				md,true
			);
			if(!r){
				md->writes++;
				if(md->crash_after&&md->writes>=md->crash_after){
					md->crashed=true;
					r=ECANCELED;
				}
			}
		}
		sector+=b->vecs[i].len/BLOCK_SECTOR_SIZE;
	}
	bio_endio(b,r);
	return 0;
}

static int matrix_flush(gendisk*disk){
	matrix_disk*md=disk?disk->private:NULL;
	int r=0;
	if(unlikely(!md||!md->source))RET(EINVAL);
	if(md->crashed)RET(ECANCELED);
	if(md->deferred)r=matrix_apply_pending(md);
	if(!r)r=blk_flush(md->source);
	if(
		!r&&md->deferred&&md->crash_after&&
		md->writes>=md->crash_after
	){
		md->crashed=true;
		r=ECANCELED;
	}
	return r;
}

static const block_device_operations matrix_ops={
	.submit=matrix_submit,
	.flush=matrix_flush,
};

static void matrix_wrap(matrix_disk*md,gendisk*source){
	memzero(md,sizeof(*md));
	blk_queue_init(&md->queue);
	spinlock_init(&md->disk.claim_lock);
	spinlock_init(&md->disk.lifetime_lock);
	strlcpy(md->disk.name,"fat-crash-matrix",sizeof(md->disk.name));
	md->disk.capacity=source->capacity;
	md->disk.logical_block_size=source->logical_block_size;
	md->disk.physical_block_size=source->physical_block_size;
	md->disk.queue=&md->queue;
	md->disk.ops=&matrix_ops;
	md->disk.private=md;
	md->disk.registered=true;
	md->disk.read_only=blk_disk_read_only(source);
	md->source=source;
}

static int matrix_parse_label(const char*label,matrix_entry*entry){
	const char*p;
	unsigned value=0,digits=0;
	if(strncmp(label,"fc-",3))RET(ENOENT);
	p=label+3;
	if(!strncmp(p,"12-",3))entry->kind=12,p+=3;
	else if(!strncmp(p,"16-",3))entry->kind=16,p+=3;
	else if(!strncmp(p,"32-",3))entry->kind=32,p+=3;
	else RET(EINVAL);
	switch(*p++){
		case 'w':entry->mode=MATRIX_MODE_WRITE;break;
		case 'f':entry->mode=MATRIX_MODE_FLUSH;break;
		case 'r':entry->mode=MATRIX_MODE_RECOVERY;break;
		default:RET(EINVAL);
	}
	if(*p++!='-')RET(EINVAL);
	switch(*p++){
		case 'g':entry->op=MATRIX_OP_GROW;break;
		case 'r':entry->op=MATRIX_OP_RENAME;break;
		case 't':entry->op=MATRIX_OP_TRUNCATE;break;
		case 'c':entry->op=MATRIX_OP_CREATE;break;
		case 'u':entry->op=MATRIX_OP_UNLINK;break;
		case 'm':entry->op=MATRIX_OP_MKDIR;break;
		default:RET(EINVAL);
	}
	if(*p++!='-')RET(EINVAL);
	while(*p){
		if(*p<'0'||*p>'9')RET(EINVAL);
		value=value*10U+(unsigned)(*p-'0');
		if(++digits>2U||value>MATRIX_POINT_FLUSH)RET(EINVAL);
		p++;
	}
	if(!digits)RET(EINVAL);
	if(entry->mode==MATRIX_MODE_WRITE){
		if(value>MATRIX_MAX_POINTS)RET(EINVAL);
	}else if(entry->mode==MATRIX_MODE_FLUSH){
		if(value!=0&&value!=1&&value!=MATRIX_POINT_FLUSH)RET(EINVAL);
	}else if(
		value!=0&&value!=MATRIX_POINT_QUARTER&&
		value!=MATRIX_POINT_HALF&&value!=MATRIX_POINT_LAST
	)RET(EINVAL);
	entry->point=value;
	strlcpy(entry->label,label,sizeof(entry->label));
	return 0;
}

static unsigned matrix_kind_index(unsigned kind){
	return kind==12?0:kind==16?1:2;
}

static int matrix_collect(matrix_entry**out,unsigned*count,unsigned expected){
	blk_disk_record*records=NULL;
	matrix_entry*entries=NULL;
	unsigned capacity=0,found=0;
	int r=ENOMEM;
	if(!(records=malloc(MATRIX_RECORDS*sizeof(*records))))goto out;
	for(unsigned attempt=0;attempt<500U;attempt++){
		size_t written=0,total=0;
		found=0;
		if((r=blk_registry_snapshot(
			records,MATRIX_RECORDS,&written,&total
		))!=0)goto out;
		if(total>MATRIX_RECORDS){r=E2BIG;goto out;}
		for(size_t i=0;i<written;i++){
			matrix_entry entry={0};
			if(strncmp(records[i].part_label,"fc-",3))continue;
			if((r=matrix_parse_label(records[i].part_label,&entry))!=0)goto out;
			if(found==capacity){
				unsigned want=capacity?capacity*2U:32U;
				matrix_entry*next;
				if(want>MATRIX_ENTRIES)want=MATRIX_ENTRIES;
				if(found==want){r=E2BIG;goto out;}
				if(!(next=realloc(entries,want*sizeof(*next)))){r=ENOMEM;goto out;}
				entries=next,capacity=want;
			}
			entry.id=records[i].id;
			entries[found++]=entry;
		}
		if(expected?found>=expected:found>0)break;
		task_msleep(10);
	}
	if(expected&&found!=expected){r=EIO;goto out;}
	if(!found){r=ENODEV;goto out;}
	for(unsigned i=0;i<found;i++)for(unsigned j=i+1;j<found;j++)
		if(strcmp(entries[j].label,entries[i].label)<0){
			matrix_entry swap=entries[i];
			entries[i]=entries[j],entries[j]=swap;
		}
	*out=entries,*count=found;
	entries=NULL;
	r=0;
out:
	free(entries);
	free(records);
	return r;
}

static int matrix_write_pattern(
	file*fo,size_t offset,size_t size,unsigned mul,unsigned add
){
	uint8_t*data=NULL;
	size_t done=0;
	int r=ENOMEM;
	if(!(data=malloc(size)))goto out;
	for(size_t i=0;i<size;i++)data[i]=matrix_byte(i,mul,add);
	if(offset&&(r=file_set_pos(fo,(off_t)offset))!=0)goto out;
	r=file_write(fo,data,size,&done);
	if(!r&&done!=size)r=EIO;
out:
	free(data);
	return r;
}

static int matrix_check_committed(file*root){
	uint8_t data[MATRIX_COMMITTED_SIZE];
	file*fo=NULL;
	size_t done=0;
	int r;
	r=file_lookup(root,&fo,matrix_committed_name,FILE_READ);
	if(!r)r=file_read(fo,data,sizeof(data),&done);
	if(!r&&done!=sizeof(data))r=EIO;
	for(size_t i=0;!r&&i<sizeof(data);i++)
		if(data[i]!=matrix_byte(i,19,5))r=EIO;
	if(fo)file_unref(fo);
	return r;
}

/* Each operation ends in a sync, so that a crash point covers every write it needs. */
static int matrix_grow(file*root){
	file*fo=NULL;
	int r=file_lookup(root,&fo,matrix_grow_name,FILE_RW);
	if(!r)r=matrix_write_pattern(
		fo,MATRIX_GROW_SIZE,MATRIX_GROW_APPEND,53,7
	);
	if(!r)r=file_sync(fo);
	if(fo)file_unref(fo);
	return r;
}

static int matrix_rename(file*root){
	file*src_dir=NULL,*src=NULL,*dst_dir=NULL;
	int r;
	r=file_lookup(root,&src_dir,"SRC",FILE_RW);
	if(!r)r=file_lookup(src_dir,&src,matrix_rename_src,FILE_RW);
	if(!r)r=file_lookup(root,&dst_dir,"DST",FILE_RW);
	if(!r)r=file_rename(src,dst_dir,matrix_rename_dst);
	if(!r)r=file_sync(root);
	if(dst_dir)file_unref(dst_dir);
	if(src)file_unref(src);
	if(src_dir)file_unref(src_dir);
	return r;
}

static int matrix_truncate(file*root){
	file*fo=NULL;
	int r=file_lookup(root,&fo,matrix_trunc_name,FILE_RW);
	if(!r)r=file_truncate(fo,MATRIX_TRUNC_NEW);
	if(!r)r=file_sync(fo);
	if(fo)file_unref(fo);
	return r;
}

static int matrix_create(file*root){
	file*fo=NULL;
	int r=file_create(root,&fo,matrix_create_name,FILE_RW,0600);
	if(!r)r=matrix_write_pattern(fo,0,MATRIX_CREATE_SIZE,41,13);
	if(!r)r=file_sync(fo);
	if(fo)file_unref(fo);
	return r;
}

static int matrix_unlink(file*root){
	file*fo=NULL;
	int r=file_lookup(root,&fo,matrix_unlink_name,FILE_RW);
	if(!r)r=file_remove(fo);
	if(fo)file_unref(fo),fo=NULL;
	if(!r)r=file_sync(root);
	return r;
}

static int matrix_mkdir(file*root){
	file*fo=NULL;
	int r=file_mkdir(root,&fo,matrix_mkdir_name,0700);
	if(!r)r=file_sync(root);
	if(fo)file_unref(fo);
	return r;
}

static int matrix_operation(file*root,unsigned op){
	switch(op){
		case MATRIX_OP_GROW:return matrix_grow(root);
		case MATRIX_OP_RENAME:return matrix_rename(root);
		case MATRIX_OP_TRUNCATE:return matrix_truncate(root);
		case MATRIX_OP_CREATE:return matrix_create(root);
		case MATRIX_OP_UNLINK:return matrix_unlink(root);
		case MATRIX_OP_MKDIR:return matrix_mkdir(root);
		default:return EINVAL;
	}
}

static int matrix_read_boot(gendisk*source,uint8_t boot[BLOCK_SECTOR_SIZE]){
	return blk_read(source,0,boot,BLOCK_SECTOR_SIZE);
}

static int matrix_check_boot(gendisk*source,unsigned kind,bool dirty){
	uint8_t boot[BLOCK_SECTOR_SIZE];
	unsigned off=fat_boot_state_offset((fat_kind)kind);
	uint16_t bps;
	int r;
	if((r=matrix_read_boot(source,boot)))return r;
	if(!fat_boot_state_valid(boot,(fat_kind)kind))return EIO;
	if(!!(boot[off]&1U)!=dirty)return EIO;
	if(kind==32){
		uint16_t backup=fat_get_le16(boot+50);
		bps=fat_get_le16(boot+11);
			if(backup){
			uint8_t saved[BLOCK_SECTOR_SIZE];
			sector_t sector=(uint64_t)backup*bps/BLOCK_SECTOR_SIZE;
			if((r=blk_read(
				source,sector,saved,sizeof(saved)
			)))return r;
				if(saved[off]&1U)return EIO;
		}
	}
	return 0;
}

static int matrix_mount_ready(
	matrix_disk*md,fat_test_mount*mount,unsigned kind,const char**stage
){
	fat_super*sb;
	uint32_t state=0,clean;
	int r;
	*stage="mount";
	if((r=fat_test_mount_disk(&md->disk,mount,FAT_MOUNT_TEST_CRASH))!=0)return r;
	sb=mount->fs->userdata;
	*stage="mount-state";
	if(sb->kind!=(fat_kind)kind||sb->read_only)return EIO;
	if((r=matrix_check_boot(md->source,kind,true))!=0)return r;
	if(kind!=12){
		clean=kind==16?0x8000U:0x08000000U;
		if((r=fat_entry_get(sb,1,&state))!=0)return r;
		if(state&clean)return EIO;
	}else if((r=fat_entry_get(sb,1,&state))!=0||state!=0x0fffU)return EIO;
	return 0;
}

static int matrix_recover_ready(
	matrix_disk*md,fat_test_mount*recover,unsigned kind,
	bool recount,const char**stage
){
	fat_super*sb;
	uint32_t actual=0;
	int r;
	*stage="recover-mount";
	if((r=fat_test_mount_disk(&md->disk,recover,FAT_MOUNT_TEST_CRASH))!=0)return r;
	sb=recover->fs->userdata;
	*stage="recover-check";
	if(!sb->was_dirty||!sb->dirty)return EIO;
	if((r=fat_mirror_validate(sb))!=0)return r;
	if(kind==32){
		if(!sb->free_count_valid||!sb->free_count_recounted)return EIO;
		if(recount){
			if((r=fat_recount_free(sb,&actual))!=0)return r;
			if(actual!=sb->free_clusters)return EIO;
		}
	}
	if((r=matrix_check_committed(recover->root))!=0)return r;
	return 0;
}

static int matrix_run_entry(
	matrix_entry*entry,matrix_stats*stats,matrix_stats*w_stats
){
	matrix_disk*md=NULL;
	fat_test_mount mount={0},recover={0};
	gendisk*source=NULL;
	unsigned effective=0,op_crash=0,rec_point=0;
	bool deferred=entry->mode==MATRIX_MODE_FLUSH;
	bool crashed=false;
	const char*stage="lookup";
	struct statfs st;
	int r=0,close_r;
	source=blk_disk_get_by_id(entry->id);
	if(!source)return EIO;
	if(!(md=zalloc(sizeof(*md)))){r=ENOMEM;goto out;}
	matrix_wrap(md,source);
	if(md->disk.read_only){r=EACCES;goto out;}
	md->deferred=deferred;
	if((r=matrix_mount_ready(md,&mount,entry->kind,&stage))!=0)goto out;
	if(entry->mode==MATRIX_MODE_RECOVERY){
		if(!w_stats||!w_stats->measured||w_stats->total<2U){r=EIO;goto out;}
		/* One write short, every operation leaves something for recovery to write. */
		op_crash=w_stats->total-1U;
		md->writes=0,md->crashed=false,md->crash_after=op_crash;
		stage="operation";
		r=matrix_operation(mount.root,entry->op);
		crashed=md->crashed;
		md->crash_after=0;
		if(!crashed){r=EIO;goto out;}
		r=0;
	}else if(entry->point==0){
		md->writes=0,md->crashed=false,md->crash_after=0;
		stage="operation";
		r=matrix_operation(mount.root,entry->op);
		crashed=md->crashed;
		if(crashed||r){if(!r)r=EIO;goto out;}
		stats->total=md->writes;
		stats->measured=true;
		if(!stats->total){r=EIO;goto out;}
		stage="unmount-clean";
		close_r=fat_test_mount_close(&mount);
		if(!r)r=close_r;
		if(r)goto out;
		if((r=matrix_check_boot(source,entry->kind,false))!=0)goto out;
		stats->covered|=1U;
		r=0;
		goto out;
	}else if(entry->mode==MATRIX_MODE_FLUSH){
		if(!stats->measured||stats->total<2U){r=EIO;goto out;}
		if(entry->point==1U)effective=1U;
		else if(entry->point==MATRIX_POINT_FLUSH)effective=stats->total;
		else{r=EINVAL;goto out;}
		md->writes=0,md->crashed=false,md->crash_after=effective;
		stage="operation";
		r=matrix_operation(mount.root,entry->op);
		crashed=md->crashed;
		md->crash_after=0;
		if(!crashed){r=EIO;goto out;}
		r=0;
		stats->crashes++;
		stats->covered|=entry->point==1U?1U<<1:1U<<2;
	}else{
		if(entry->point<=stats->total){
			effective=entry->point;
			md->writes=0,md->crashed=false,md->crash_after=effective;
			stage="operation";
			r=matrix_operation(mount.root,entry->op);
			crashed=md->crashed;
			md->crash_after=0;
			if(!crashed){r=EIO;goto out;}
			r=0;
			stats->crashes++;
			stats->covered|=1U<<entry->point;
		}else{
			md->writes=0,md->crashed=false,md->crash_after=0;
			stage="operation-extra";
			r=matrix_operation(mount.root,entry->op);
			crashed=md->crashed;
			if(crashed||r){if(!r)r=EIO;goto out;}
			/* The host checks the free count of these points, so have it counted. */
			if((r=file_statfs(mount.root,&st)))goto out;
			stats->extras++;
			stage="unmount-extra";
			close_r=fat_test_mount_close(&mount);
			if(!r)r=close_r;
			if(r)goto out;
			if((r=matrix_check_boot(source,entry->kind,false))!=0)goto out;
			r=0;
			goto out;
		}
	}
	stage="unmount-crash";
	close_r=fat_test_mount_close(&mount);
	if(!r)r=close_r;
	if(r)goto out;
	if((r=matrix_check_boot(source,entry->kind,true))!=0)goto out;
	if(entry->mode==MATRIX_MODE_RECOVERY){
		if(entry->point==0){
			md->writes=0,md->crashed=false,md->crash_after=0;
			if((r=matrix_recover_ready(
				md,&recover,entry->kind,true,&stage
			))!=0)goto out;
			stats->total=md->writes;
			stats->measured=true;
			if(!stats->total){r=EIO;goto out;}
			stats->covered|=1U;
			stage="unmount-clean";
			close_r=fat_test_mount_close(&recover);
			if(!r)r=close_r;
			if(r)goto out;
			if((r=matrix_check_boot(source,entry->kind,false))!=0)goto out;
			r=0;
			goto out;
		}
		if(!stats->measured||!stats->total){r=EIO;goto out;}
		switch(entry->point){
			case MATRIX_POINT_QUARTER:
				rec_point=MAX(1U,stats->total/4U);
				break;
			case MATRIX_POINT_HALF:
				rec_point=MAX(1U,stats->total/2U);
				break;
			default:rec_point=stats->total;break;
		}
		md->writes=0,md->crashed=false,md->crash_after=rec_point;
		stage="recover-crash";
		r=fat_test_mount_disk(&md->disk,&recover,FAT_MOUNT_TEST_CRASH);
		if(r==0){
			fat_test_mount_close(&recover);
			r=EIO;
			goto out;
		}
		if(!md->crashed){r=EIO;goto out;}
		md->crash_after=0,md->crashed=false;
		stage="recover-dirty";
		if((r=matrix_check_boot(source,entry->kind,true))!=0)goto out;
		md->writes=0;
		if((r=matrix_recover_ready(
			md,&recover,entry->kind,false,&stage
		))!=0)goto out;
		stats->crashes++;
		stats->covered|=entry->point==MATRIX_POINT_QUARTER?1U<<1:
			entry->point==MATRIX_POINT_HALF?1U<<2:1U<<3;
	}else{
		md->deferred=false;
		md->pending_count=0;
		md->writes=0,md->crashed=false,md->crash_after=0;
		if((r=matrix_recover_ready(
			md,&recover,entry->kind,false,&stage
		))!=0)goto out;
	}
	stage="unmount-recovered";
	close_r=fat_test_mount_close(&recover);
	if(!r)r=close_r;
	if(r)goto out;
	if((r=matrix_check_boot(source,entry->kind,false))!=0)goto out;
	r=0;
out:
	if(r)log_error(
		"FAIL: FAT crash matrix %s at %s: %s",
		entry->label,stage,strerror(r)
	);
	if(recover.fs)fat_test_mount_close(&recover);
	if(mount.fs)fat_test_mount_close(&mount);
	matrix_disk_destroy(md);
	free(md);
	blk_disk_put(source);
	return r;
}

static int matrix_selftest(void){
	matrix_entry*entries=NULL;
	unsigned count=0,expected=0;
	matrix_stats stats[3][MATRIX_MODES][MATRIX_OPS]={0};
	char value[32];
	int r;
	if(cmdline_get_value(value,sizeof(value),"fat_crash_count")){
		for(size_t i=0;value[i];i++){
			if(value[i]<'0'||value[i]>'9')return EINVAL;
			expected=expected*10U+(unsigned)(value[i]-'0');
		}
	}
	if((r=matrix_collect(&entries,&count,expected))!=0){
		log_error("FAIL: collect FAT crash matrix partitions: %s",strerror(r));
		return r;
	}
	for(unsigned mode=0;mode<MATRIX_MODES;mode++)for(unsigned i=0;i<count;i++){
		matrix_entry*entry=&entries[i];
		unsigned ki=matrix_kind_index(entry->kind);
		matrix_stats*slot=&stats[ki][entry->mode][entry->op];
		matrix_stats*w_slot=&stats[ki][MATRIX_MODE_WRITE][entry->op];
		if(entry->mode!=mode||entry->point!=0)continue;
		if((r=matrix_run_entry(entry,slot,entry->mode==MATRIX_MODE_RECOVERY?w_slot:NULL))!=0){
			log_error("FAIL: FAT crash matrix %s: %s",entry->label,strerror(r));
			goto out;
		}
	}
	for(unsigned mode=0;mode<MATRIX_MODES;mode++)for(unsigned i=0;i<count;i++){
		matrix_entry*entry=&entries[i];
		unsigned ki=matrix_kind_index(entry->kind);
		matrix_stats*slot=&stats[ki][entry->mode][entry->op];
		matrix_stats*w_slot=&stats[ki][MATRIX_MODE_WRITE][entry->op];
		if(entry->mode!=mode||entry->point==0)continue;
		if((r=matrix_run_entry(entry,slot,entry->mode==MATRIX_MODE_RECOVERY?w_slot:NULL))!=0){
			log_error("FAIL: FAT crash matrix %s: %s",entry->label,strerror(r));
			goto out;
		}
	}
	for(unsigned ki=0;ki<3U;ki++){
		unsigned kind=ki==0?12:ki==1?16:32;
		for(unsigned op=0;op<MATRIX_OPS;op++){
			matrix_stats*w=&stats[ki][MATRIX_MODE_WRITE][op];
			matrix_stats*f=&stats[ki][MATRIX_MODE_FLUSH][op];
			matrix_stats*c=&stats[ki][MATRIX_MODE_RECOVERY][op];
			if(w->measured)
				log_info(
					"FAT crash matrix FAT%u op %u w: %u writes, %u crashes, %u extras",
					kind,op,w->total,w->crashes,w->extras
				);
			if(f->measured)
				log_info(
					"FAT crash matrix FAT%u op %u f: %u writes, %u crashes",
					kind,op,f->total,f->crashes
				);
			if(c->measured)
				log_info(
					"FAT crash matrix FAT%u op %u r: %u recovery writes, %u crashes",
					kind,op,c->total,c->crashes
				);
		}
	}
	for(unsigned ki=0;ki<3U;ki++){
		unsigned kind=ki==0?12:ki==1?16:32;
		for(unsigned op=0;op<MATRIX_OPS;op++){
			matrix_stats*w=&stats[ki][MATRIX_MODE_WRITE][op];
			matrix_stats*f=&stats[ki][MATRIX_MODE_FLUSH][op];
			matrix_stats*c=&stats[ki][MATRIX_MODE_RECOVERY][op];
			if(w->measured){
				uint32_t mask;
				if(w->total>MATRIX_MAX_POINTS){
					log_error("FAIL: FAT crash matrix write points %u exceed %u",w->total,MATRIX_MAX_POINTS);
					r=E2BIG;
					goto out;
				}
				mask=((1U<<(w->total+1U))-1U);
				if((w->covered&mask)!=mask){
					log_error(
						"FAIL: FAT crash matrix FAT%u op %u write coverage %#x, expected %#x",
						kind,op,w->covered,mask
					);
					r=EIO;
					goto out;
				}
			}
			if(f->measured){
				if((f->covered&(1U|2U|4U))!=(1U|2U|4U)){
					log_error(
						"FAIL: FAT crash matrix FAT%u op %u flush mode coverage %#x",
						kind,op,f->covered
					);
					r=EIO;
					goto out;
				}
			}
			if(c->measured){
				if((c->covered&0x0fU)!=0x0fU){
					log_error(
						"FAIL: FAT crash matrix FAT%u op %u recovery mode coverage %#x",
						kind,op,c->covered
					);
					r=EIO;
					goto out;
				}
			}
		}
	}
	log_info("FAT crash matrix: %u partitions, 0 failed",count);
	r=0;
out:
	free(entries);
	return r;
}

REGISTER_DRIVER_SELFTEST(
	fat_crash_matrix,"fat-crash-matrix",
	"FAT12/16/32 crash recovery over host mkfs partitions",
	matrix_selftest,SELFTEST_EXPLICIT
);
