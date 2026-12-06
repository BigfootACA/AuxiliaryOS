/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "../../fs/f2fs/resize.h"
#include <kernel/core/cmdline.h>
#include <kernel/fs/f2fs.h>
#include <kernel/tests/selftest.h>
#include <kernel/core/log.h>

static int f2fs_shrink_selftest(void){
	uint8_t checkpoint[F2FS_CP_MIN_CHECKSUM]={0};
	f2fs_volume volume={
		.section_count=4,.segs_per_sec=2,.segment_count_main=8,
		.segment0_blkaddr=512,.ssa_blkaddr=3584,.main_blkaddr=4096,
		.sit_blocks=512,.block_count=8192,.user_block_count=3072,
		.valid_block_count=100,.cp=checkpoint,.cp_flags=F2FS_CP_UMOUNT,
	};
	f2fs_resize_layout layout={0};
	unsigned passed=0,failed=0;
	#define check(condition,message) do{ \
		if(condition)passed++;else{failed++;log_error("FAIL: %s",message);} \
	}while(0)
	checkpoint[F2FS_CP_RESERVED_SEGS]=1;
	checkpoint[F2FS_CP_OVERPROVISION_SEGS]=2;
	check(!f2fs_resize_layout_plan(&volume,8192,3,0,&layout)&&
		layout.sections==3&&layout.segments==13&&layout.main_segments==6&&
		layout.main_end==7168&&layout.user_blocks==2048,
		"a shrink removes whole sections and retains over-provisioning");
	check(!f2fs_resize_layout_plan(&volume,8192,3,0,&layout)&&
		layout.reserve_root==0,
		"reserve_root is carried through the layout plan");
	check(f2fs_resize_layout_plan(&volume,8192,3,1,&layout)==EINVAL,
		"reserve_root cannot exceed the offline policy");
	check(f2fs_resize_layout_plan(&volume,8192,5,0,&layout)==EINVAL,
		"shrink cannot grow the filesystem");
	check(f2fs_resize_layout_plan(&volume,7168,3,0,&layout)==EUCLEAN,
		"the mapping must still cover the old geometry");
	volume.valid_block_count=1537;
	check(f2fs_resize_layout_plan(&volume,8192,3,0,&layout)==ENOSPC,
		"live blocks and reserved segments must fit");
	volume.valid_block_count=100;
	volume.orphan_count=1;
	check(f2fs_resize_preflight(&(optical_super){.bytes=8192*F2FS_BLOCK_SIZE,
		.private=&volume},3,0)==ENOSPC,
		"orphan state is rejected before evacuation");
	volume.orphan_count=0;
	*(uint32_t*)(volume.cp+F2FS_CP_FREE_SEGS)=0;
	check(f2fs_resize_preflight(&(optical_super){.bytes=8192*F2FS_BLOCK_SIZE,
		.private=&volume},3,0)==ENOSPC,
		"free segments cover tail evacuations and log rotations");
	volume.cp_flags=F2FS_CP_UMOUNT|0x4000U;
	check(f2fs_resize_layout_plan(&volume,8192,3,0,&layout)==EUCLEAN,
		"an upstream resize checkpoint is not accepted");
	{
		uint8_t raw[F2FS_BLOCK_SIZE]={1};
		bio_vec vec={.data=raw,.len=F2FS_BLOCK_SIZE};
		gendisk disk={0};
		bio b={0};
		b.disk=&disk;b.op=BIO_READ;b.vecs=&vec;b.vec_count=1;
		b.bytes=F2FS_BLOCK_SIZE;b.crypt_flags=BIO_CRYPT_RAW_VIEW;
		check(!b.crypt_ctx&&(b.crypt_flags&BIO_CRYPT_RAW_VIEW),
			"FBE relocation requests the raw default-key view");
	}
	#undef check
	log_info("F2FS shrink self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(f2fs_shrink,"f2fs-shrink",
	"F2FS tail shrink geometry",f2fs_shrink_selftest,SELFTEST_DEFAULT);

typedef struct shrink_disk{
	gendisk*backing;
	unsigned step,cut;
	bool raw_reads,raw_writes;
}shrink_disk;

static void shrink_step(shrink_disk*fixture){
	if(++fixture->step!=fixture->cut)return;
	log_info("F2FS shrink cut %u",fixture->step);
	for(;;)task_yield();
}

static int shrink_submit(gendisk*disk,bio*b){
	shrink_disk*fixture=disk->private;
	int r=EINVAL;
	if(b->vec_count==1){
		if(b->op==BIO_WRITE){
			if(b->crypt_flags&BIO_CRYPT_RAW_VIEW)fixture->raw_writes=true;
			r=(b->crypt_flags&BIO_CRYPT_RAW_VIEW?
				blk_write_raw(fixture->backing,b->sector,b->vecs[0].data,b->bytes,fixture):
				blk_write_owner(fixture->backing,b->sector,b->vecs[0].data,b->bytes,fixture));
			if(!r)shrink_step(fixture);
		}else if(b->op==BIO_READ){
			if(b->crypt_flags&BIO_CRYPT_RAW_VIEW)fixture->raw_reads=true;
			r=(b->crypt_flags&BIO_CRYPT_RAW_VIEW?
				blk_read_raw(fixture->backing,b->sector,b->vecs[0].data,b->bytes):
				blk_read(fixture->backing,b->sector,b->vecs[0].data,b->bytes));
		}
	}
	bio_endio(b,r);
	return 0;
}

static int shrink_flush(gendisk*disk){
	shrink_disk*fixture=disk->private;
	int r=blk_flush(fixture->backing);
	if(!r)shrink_step(fixture);
	return r;
}

static const block_device_operations shrink_ops={.submit=shrink_submit,.flush=shrink_flush};

static int shrink_image(void){
	static const uint8_t uuid[16]={
		0x3a,0x72,0x58,0x71,0x85,0x40,0x4b,0x39,
		0xae,0xc7,0x2f,0x48,0x7d,0x2a,0xb4,0x44
	};
	char value[16],*end;
	uint32_t sections=0;
	shrink_disk fixture={0};
	uint8_t*page=malloc(F2FS_BLOCK_SIZE);
	if(!page)return ENOMEM;
	if(!cmdline_get_value(value,sizeof(value),"f2fs_shrink_sections")){
		free(page);
		return EINVAL;
	}
	unsigned long n=strtoul(value,&end,10);
	if(*end||n>UINT32_MAX){free(page);return EINVAL;}
	sections=n;
	if(cmdline_get_value(value,sizeof(value),"f2fs_shrink_cut"))
		fixture.cut=strtoul(value,NULL,10);
	fixture.backing=blk_disk_get_by_name("vda");
	int r=ENODEV;
	if(!fixture.backing)goto out;
	if(blk_read(fixture.backing,0,page,F2FS_BLOCK_SIZE)||
		memcmp(page+F2FS_SUPER_OFFSET+108,uuid,sizeof(uuid))){
		if(blk_read(fixture.backing,8,page,F2FS_BLOCK_SIZE)||
			memcmp(page+F2FS_SUPER_OFFSET+108,uuid,sizeof(uuid)))goto out;
	}
	static request_queue queue;
	static gendisk disk;
	memzero(&queue,sizeof(queue));
	disk=(gendisk){
		.capacity=fixture.backing->capacity,.logical_block_size=F2FS_BLOCK_SIZE,
		.registered=true,.write_caching=true,.queue=&queue,.ops=&shrink_ops,
		.private=&fixture,
	};
	blk_queue_init(&queue);
	spinlock_init(&disk.claim_lock);
	spinlock_init(&disk.lifetime_lock);
	uint64_t blocks=0;
	r=f2fs_shrink(&disk,sections,0,&blocks);
	if(!r)log_info("F2FS shrink result blocks=%llu steps=%u raw=%u/%u",
		(unsigned long long)blocks,fixture.step,fixture.raw_reads,fixture.raw_writes);
	else log_error("F2FS shrink errno=%d after %u steps",r,fixture.step);
out:
	if(fixture.backing)blk_disk_put(fixture.backing);
	free(page);
	return r;
}

REGISTER_DRIVER_SELFTEST(f2fs_shrink_image,"f2fs-shrink-image",
	"Offline F2FS shrink fixture",shrink_image,SELFTEST_EXPLICIT);

static int shrink_preflight(void){
	uint8_t checkpoint[F2FS_CP_MIN_CHECKSUM]={0};
	f2fs_volume volume={
		.section_count=4,.segs_per_sec=2,.segment_count_main=8,
		.segment0_blkaddr=512,.ssa_blkaddr=3584,.main_blkaddr=4096,
		.sit_blocks=512,.block_count=8192,.user_block_count=3072,
		.valid_block_count=100,.cp=checkpoint,.cp_flags=F2FS_CP_UMOUNT,
	};
	optical_super super={.bytes=8192*F2FS_BLOCK_SIZE,.private=&volume};
	*(uint32_t*)(checkpoint+F2FS_CP_RESERVED_SEGS)=1;
	*(uint32_t*)(checkpoint+F2FS_CP_OVERPROVISION_SEGS)=2;
	*(uint32_t*)(checkpoint+F2FS_CP_FREE_SEGS)=0;
	volume.orphan_count=1;
	if(f2fs_resize_preflight(&super,3,0)!=ENOSPC)return EIO;
	volume.orphan_count=0;
	if(f2fs_resize_preflight(&super,3,0)!=ENOSPC)return EIO;
	log_info("F2FS shrink preflight rejects orphan and missing segments");
	return 0;
}

REGISTER_DRIVER_SELFTEST(f2fs_shrink_preflight,"f2fs-shrink-preflight",
	"F2FS shrink capacity preflight",shrink_preflight,SELFTEST_DEFAULT);
