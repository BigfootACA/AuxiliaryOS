// SPDX-License-Identifier: LGPL-3.0-or-later

#include<kernel/core/cmdline.h>
#include<kernel/storage/block.h>
#include<kernel/storage/block-registry.h>
#include<kernel/task/task-api.h>
#include<kernel/tests/selftest.h>
#include"fat-selftest-private.h"

#define MATRIX_RECORDS 256U
#define MATRIX_ENTRIES 192U
#define MATRIX_MAX_POINTS 30U
#define MATRIX_COMMITTED_SIZE 512U
#define MATRIX_GROW_SIZE 512U
#define MATRIX_TRUNC_SIZE 3000U
#define MATRIX_RENAME_SIZE 1024U

enum{
	MATRIX_OP_GROW=0,
	MATRIX_OP_RENAME=1,
	MATRIX_OP_TRUNCATE=2,
	MATRIX_OPS=3,
};

static const char matrix_committed_name[]="COMMITTED.BIN";
static const char matrix_grow_name[]="GROW.BIN";
static const char matrix_trunc_name[]="TRUNC.BIN";
static const char matrix_rename_src[]=
	"multi-slot-rename-source-file-one-with-extra-characters.dat";
static const char matrix_rename_dst[]=
	"multi-slot-rename-destination-file-two-with-extra-characters.dat";

typedef struct matrix_entry{
	uint64_t id;
	unsigned kind;
	unsigned op;
	unsigned point;
	char label[FILE_NAME_MAX];
}matrix_entry;

typedef struct matrix_disk{
	gendisk disk;
	request_queue queue;
	gendisk*source;
	unsigned writes;
	unsigned crash_after;
	bool crashed;
}matrix_disk;

typedef struct matrix_check{
	int r;
	const char*what;
}matrix_check;

static uint8_t matrix_byte(size_t i,unsigned mul,unsigned add){
	return (uint8_t)(i*mul+add);
}

static int matrix_submit(gendisk*disk,bio*b){
	matrix_disk*md=disk?disk->private:NULL;
	sector_t sector;
	int r=0;
	if(unlikely(!md||!md->source||!b))RET(EINVAL);
	if(b->op==BIO_FLUSH){
		if(md->crashed)return ECANCELED;
		r=blk_flush(md->source);
		bio_endio(b,r);
		return 0;
	}
	if(unlikely(b->op!=BIO_READ&&b->op!=BIO_WRITE))RET(ENOTSUP);
	if(unlikely(md->crashed&&b->op==BIO_WRITE))return ECANCELED;
	sector=b->sector;
	for(size_t i=0;i<b->vec_count&&!r;i++){
		if(b->op==BIO_READ)
			r=blk_read(md->source,sector,b->vecs[i].data,b->vecs[i].len);
		else r=blk_write_owner_unprotected(
			md->source,sector,b->vecs[i].data,b->vecs[i].len,md,true
		);
		sector+=b->vecs[i].len/BLOCK_SECTOR_SIZE;
	}
	if(!r&&b->op==BIO_WRITE){
		md->writes++;
		if(md->crash_after&&md->writes>=md->crash_after){
			md->crashed=true;
			r=ECANCELED;
		}
	}
	bio_endio(b,r);
	return 0;
}

static const block_device_operations matrix_ops={
	.submit=matrix_submit,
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
		case 'g':entry->op=MATRIX_OP_GROW;break;
		case 'r':entry->op=MATRIX_OP_RENAME;break;
		case 't':entry->op=MATRIX_OP_TRUNCATE;break;
		default:RET(EINVAL);
	}
	if(*p++!='-')RET(EINVAL);
	while(*p){
		if(*p<'0'||*p>'9')RET(EINVAL);
		value=value*10U+(unsigned)(*p-'0');
		if(++digits>2U||value>MATRIX_MAX_POINTS)RET(EINVAL);
		p++;
	}
	if(!digits)RET(EINVAL);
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

static int matrix_commit(file*root){
	uint8_t data[MATRIX_COMMITTED_SIZE];
	file*fo=NULL;
	size_t done=0;
	int r;
	for(size_t i=0;i<sizeof(data);i++)data[i]=matrix_byte(i,19,5);
	r=file_lookup(root,&fo,matrix_committed_name,FILE_RW);
	if(r==ENOENT)r=file_create(root,&fo,matrix_committed_name,FILE_RW,0600);
	if(!r&&(r=file_set_pos(fo,0))==0)
		r=file_write(fo,data,sizeof(data),&done);
	if(!r&&done!=sizeof(data))r=EIO;
	if(!r)r=file_sync(fo);
	if(fo)file_unref(fo);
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

static int matrix_grow(file*root){
	uint8_t data[MATRIX_GROW_SIZE];
	file*fo=NULL;
	size_t done=0;
	int r;
	for(size_t i=0;i<sizeof(data);i++)data[i]=matrix_byte(i,53,7);
	r=file_lookup(root,&fo,matrix_grow_name,FILE_RW);
	if(!r)r=file_set_pos(fo,MATRIX_GROW_SIZE);
	if(!r)r=file_write(fo,data,sizeof(data),&done);
	if(!r&&done!=sizeof(data))r=EIO;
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
	if(dst_dir)file_unref(dst_dir);
	if(src)file_unref(src);
	if(src_dir)file_unref(src_dir);
	return r;
}

static int matrix_truncate(file*root){
	file*fo=NULL;
	int r=file_lookup(root,&fo,matrix_trunc_name,FILE_RW);
	if(!r)r=file_truncate(fo,600);
	if(fo)file_unref(fo);
	return r;
}

static int matrix_operation(file*root,unsigned op){
	switch(op){
		case MATRIX_OP_GROW:return matrix_grow(root);
		case MATRIX_OP_RENAME:return matrix_rename(root);
		case MATRIX_OP_TRUNCATE:return matrix_truncate(root);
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
			if(!!(saved[off]&1U)!=dirty)return EIO;
		}
	}
	return 0;
}

static int matrix_check_fsinfo(fat_super*sb,uint32_t*actual){
	uint8_t info[512];
	uint32_t free_count=0,declared;
	int r;
	if(sb->kind!=FAT_KIND_32)return 0;
	if((r=fat_recount_free(sb,&free_count)))return r;
	if(!sb->free_count_valid||sb->free_clusters!=free_count)return EIO;
	if((r=fat_raw_read(sb,(uint64_t)sb->fsinfo_sector*sb->bytes_per_sector,
		info,sizeof(info))))return r;
	if(
		fat_get_le32(info)!=0x41615252U||
		fat_get_le32(info+484)!=0x61417272U||
		fat_get_le32(info+508)!=0xaa550000U
	)return EIO;
	declared=fat_get_le32(info+488);
	if(declared!=free_count)return EIO;
	if(actual)*actual=free_count;
	return 0;
}

static int matrix_run_entry(
	matrix_entry*entry,unsigned*point_total,unsigned*covered
){
	matrix_disk*md=NULL;
	fat_test_mount mount={0},recover={0};
	gendisk*source=NULL;
	fat_super*sb;
	uint32_t actual=0,state=0,clean=0;
	unsigned writes;
	bool crashed=false;
	const char*stage="lookup";
	int r=0,close_r;
	source=blk_disk_get_by_id(entry->id);
	if(!source)return EIO;
	if(!(md=zalloc(sizeof(*md)))){r=ENOMEM;goto out;}
	matrix_wrap(md,source);
	if(md->disk.read_only){r=EACCES;goto out;}
	stage="mount";
	if((r=fat_test_mount_disk(&md->disk,&mount,0))!=0)goto out;
	stage="mount-state";
	sb=mount.fs->userdata;
	if(sb->kind!=(fat_kind)entry->kind||sb->read_only){r=EIO;goto mounted_out;}
	if((r=matrix_check_boot(source,entry->kind,true))!=0)goto mounted_out;
	if(entry->kind!=12){
		clean=entry->kind==16?0x8000U:0x08000000U;
		if((r=fat_entry_get(sb,1,&state))!=0)goto mounted_out;
		if(state&clean){r=EIO;goto mounted_out;}
	}else if((r=fat_entry_get(sb,1,&state))!=0||state!=0x0fffU){
		r=EIO;goto mounted_out;
	}
	stage="commit";
	if((r=matrix_commit(mount.root))!=0)goto mounted_out;
	md->writes=0,md->crashed=false,md->crash_after=entry->point;
	stage="operation";
	r=matrix_operation(mount.root,entry->op);
	writes=md->writes;
	crashed=md->crashed;
	md->crash_after=0;
	if(entry->point){
		if(entry->point<=*point_total){
			if(!crashed||r==0){if(!r)r=EIO;goto mounted_out;}
		}else if(crashed||r){if(!r)r=EIO;goto mounted_out;}
	}else{
		if(crashed||r){if(!r)r=EIO;goto mounted_out;}
		*point_total=writes;
		*covered=1U;
	}
	if(entry->point&&entry->point<=*point_total)
		*covered|=1U<<entry->point;
	r=0;
mounted_out:
	if(!r)stage="unmount";
	close_r=fat_test_mount_close(&mount);
	if(!r)r=close_r;
	if(r)goto out;
	if(crashed&&(r=matrix_check_boot(source,entry->kind,true))!=0)goto out;
	md->crashed=false,md->crash_after=0,md->writes=0;
	stage="recover-mount";
	if((r=fat_test_mount_disk(&md->disk,&recover,0))!=0)goto out;
	sb=recover.fs->userdata;
	stage="recover-check";
	if(crashed){
		if(!sb->was_dirty||!sb->dirty){r=EIO;goto recover_out;}
		if((r=fat_mirror_validate(sb))!=0)goto recover_out;
		if((r=matrix_check_fsinfo(sb,&actual))!=0)goto recover_out;
	}
	if((r=matrix_check_committed(recover.root))!=0)goto recover_out;
recover_out:
	stage="unmount-clean";
	close_r=fat_test_mount_close(&recover);
	if(!r)r=close_r;
	if(r)goto out;
	stage="boot-clean";
	if((r=matrix_check_boot(source,entry->kind,false))!=0)goto out;
out:
	if(r)log_error(
		"FAIL: FAT crash matrix %s at %s: %s",
		entry->label,stage,strerror(r)
	);
	if(recover.fs)fat_test_mount_close(&recover);
	if(mount.fs)fat_test_mount_close(&mount);
	free(md);
	blk_disk_put(source);
	return r;
}

static int matrix_selftest(void){
	matrix_entry*entries=NULL;
	unsigned count=0,expected=0;
	unsigned totals[3][MATRIX_OPS]={0};
	unsigned covered[3][MATRIX_OPS]={0};
	unsigned crashes[3][MATRIX_OPS]={0};
	unsigned extras[3][MATRIX_OPS]={0};
	char value[32];
	int r;
	if(!cmdline_get_value(value,sizeof(value),"fat_crash_count")){
		for(size_t i=0;value[i];i++){
			if(value[i]<'0'||value[i]>'9')return EINVAL;
			expected=expected*10U+(unsigned)(value[i]-'0');
		}
	}
	if((r=matrix_collect(&entries,&count,expected))!=0){
		log_error("FAIL: collect FAT crash matrix partitions: %s",strerror(r));
		return r;
	}
	for(unsigned pass=0;pass<2U;pass++){
		for(unsigned i=0;i<count;i++){
			matrix_entry*entry=&entries[i];
			unsigned ki=matrix_kind_index(entry->kind);
			unsigned*covered_slot=&covered[ki][entry->op];
			if((pass==0)!=(entry->point==0))continue;
			if(pass&&!totals[ki][entry->op])continue;
			if((r=matrix_run_entry(
				entry,&totals[ki][entry->op],covered_slot
			))!=0){
				log_error(
					"FAIL: FAT crash matrix %s: %s",
					entry->label,strerror(r)
				);
				goto out;
			}
			if(entry->point&&entry->point<=totals[ki][entry->op])crashes[ki][entry->op]++;
			else if(entry->point)extras[ki][entry->op]++;
			if(entry->point==0&&!totals[ki][entry->op]){
				log_error("FAIL: FAT crash matrix %s produced no write points",entry->label);
				r=EIO;
				goto out;
			}
		}
	}
	for(unsigned ki=0;ki<3U;ki++)for(unsigned op=0;op<MATRIX_OPS;op++){
		unsigned total=totals[ki][op];
		if(!total)continue;
		if(total>MATRIX_MAX_POINTS){
			log_error("FAIL: FAT crash matrix write points %u exceed %u",total,MATRIX_MAX_POINTS);
			r=E2BIG;
			goto out;
		}
		uint32_t mask=total==31U?0xffffffffU:((1U<<(total+1U))-1U);
		if((covered[ki][op]&mask)!=mask){
			log_error(
				"FAIL: FAT crash matrix FAT%u op %u covered %#x, expected %#x",
				ki==0?12:ki==1?16:32,op,covered[ki][op],mask
			);
			r=EIO;
			goto out;
		}
		log_info(
			"FAT crash matrix FAT%u op %u: %u writes, %u crashes, %u extras",
			ki==0?12:ki==1?16:32,op,total,crashes[ki][op],extras[ki][op]
		);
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
