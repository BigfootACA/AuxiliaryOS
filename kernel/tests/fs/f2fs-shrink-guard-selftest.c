/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "../../fs/f2fs/resize.h"
#include "../../fs/f2fs/writer-private.h"
#include<kernel/core/cmdline.h>
#include<kernel/core/log.h>
#include<kernel/crypt/crypto.h>
#include<kernel/fs/f2fs.h>
#include<kernel/fs/f2fs-shrink-guard.h>
#include<kernel/storage/block-write-fence.h>
#include<kernel/storage/device-mapper.h>
#include<kernel/tests/selftest.h>

#define UNIT (F2FS_BLOCK_SIZE/BLOCK_SECTOR_SIZE)

static int test_mount(gendisk*disk,filesystem*fs,file*root){
	fs->source=disk;
	fs->drv=fs_driver_lookup("f2fs");
	fs->anonymous=true;
	memcpy(fs->mount_options,"rw",sizeof("rw"));
	return fs->drv?fs->drv->fs_mount(fs,root):ENOENT;
}

static void test_unmount(filesystem*fs,file*root){
	optical_close(root);
	optical_umount(fs);
}

static int loose_verify(gendisk*disk,uint64_t blocks){
	return f2fs_shrink_guard_verify(disk,blocks);
}

static void expect(const char*test,int want,int got,unsigned*failures){
	if(want!=got)(*failures)++;
	log_info("WP3b %s %s expected=%d actual=%d",test,want==got?"PASS":"FAIL",want,got);
}

static int mutate(gendisk*disk,uint32_t block,unsigned offset,uint32_t value,unsigned width,uint64_t blocks){
	uint8_t*page=malloc(F2FS_BLOCK_SIZE);
	if(!page)return ENOMEM;
	int r=blk_read(disk,(uint64_t)block*UNIT,page,F2FS_BLOCK_SIZE);
	if(!r){
		uint32_t old=width==2?optical_le16(page+offset):optical_le32(page+offset);
		if(width==2)f2fs_put16(page+offset,value);
		else f2fs_put32(page+offset,value);
		r=blk_write(disk,(uint64_t)block*UNIT,page,F2FS_BLOCK_SIZE);
		if(!r){
			r=loose_verify(disk,blocks);
			if(width==2)f2fs_put16(page+offset,old);
			else f2fs_put32(page+offset,old);
			int restored=blk_write(disk,(uint64_t)block*UNIT,page,F2FS_BLOCK_SIZE);
			if(restored)r=restored;
		}
	}
	free(page);
	return r;
}

static int wp3b_negative(void){
	gendisk*disk=blk_disk_get_by_name("vda");
	if(!disk)return ENODEV;
	filesystem*fs=zalloc(sizeof(*fs));
	file*root=zalloc(sizeof(*root));
	uint8_t*page=malloc(F2FS_BLOCK_SIZE);
	int r=ENOMEM;
	if(!fs||!root||!page)goto out;
	if((r=blk_read_raw(disk,0,page,F2FS_BLOCK_SIZE)))goto out;
	static const uint8_t uuid[16]={0x3a,0x72,0x58,0x71,0x85,0x40,0x4b,0x39,0xae,0xc7,0x2f,0x48,0x7d,0x2a,0xb4,0x44};
	if(memcmp(page+F2FS_SUPER_OFFSET+108,uuid,sizeof(uuid))){r=ENODEV;goto out;}
	f2fs_shrink_identity id={.install_id={1},.partuuid={2},.disk_guid={3}};
	crypto_request hash={.algorithm=CRYPTO_ALGORITHM_SHA256,.src=page,.length=F2FS_BLOCK_SIZE,
		.digest=id.primary_sha256,.digest_length=sizeof(id.primary_sha256)};
	if((r=crypto_submit(&hash)))goto out;
	if((r=test_mount(disk,fs,root)))goto out;
	optical_super*super=fs->userdata;
	f2fs_volume*v=f2fs_volume_of(super);
	id.old_blocks=v->block_count;
	uint32_t main=v->main_blkaddr,segs=v->segment_count_main,per=v->segs_per_sec;
	uint32_t end=main+segs*F2FS_BLOCKS_PER_SEG;
	uint32_t sit_index=(segs-1)/F2FS_SIT_ENTRY_PER_BLOCK;
	uint32_t sit=v->sit_blkaddr+sit_index+(f2fs_test_bit(sit_index,v->sit_bitmap)?v->sit_blocks:0);
	uint32_t sit_off=((segs-1)%F2FS_SIT_ENTRY_PER_BLOCK)*F2FS_SIT_ENTRY_SIZE;
	uint32_t data=0,nat=0,nat_off=0,slot=0;
	f2fs_nat_entry entry={0};
	for(uint32_t nid=v->root_ino+1;!r&&nid<v->max_nid;nid++){
		r=f2fs_nat_lookup(super,nid,&entry);
		if(r||!entry.block||entry.ino!=nid)continue;
		if((r=f2fs_node_read(super,nid,page)))break;
		if(!S_ISREG(optical_le16(page))||optical_le64(page+16)<F2FS_BLOCK_SIZE)continue;
		unsigned extra=(page[3]&F2FS_EXTRA_ATTR)?optical_le16(page+360):0;
		slot=F2FS_INODE_ADDR_OFFSET+extra;
		if(optical_le32(page+slot)<main)continue;
		uint32_t index=nid/F2FS_NAT_ENTRY_PER_BLOCK;
		nat=v->nat_blkaddr+2*(index/F2FS_BLOCKS_PER_SEG)*F2FS_BLOCKS_PER_SEG+index%F2FS_BLOCKS_PER_SEG;
		if(f2fs_test_bit(index,v->nat_bitmap))nat+=F2FS_BLOCKS_PER_SEG;
		data=entry.block;
		nat_off=(nid%F2FS_NAT_ENTRY_PER_BLOCK)*F2FS_NAT_ENTRY_SIZE+5;
		break;
	}
	if(!r&&!data)r=ENOENT;
	if(r){test_unmount(fs,root);goto out;}

	unsigned failures=0;
	uint8_t*bits=zalloc((id.old_blocks+7)/8);
	blk_write_fence fence={.allowed=bits,.units=id.old_blocks,.unit_sectors=UNIT,.owner=super};
	uint32_t seg=(data-main)/F2FS_BLOCKS_PER_SEG;
	f2fs_sit_entry sit_entry;
	if(!bits)r=ENOMEM;
	if(!r)r=f2fs_sit_lookup(super,seg,&sit_entry);
	if(!r){
		uint32_t base=main+seg*F2FS_BLOCKS_PER_SEG;
		for(unsigned i=0;i<sizeof(sit_entry.valid);i++)bits[base/8+i]=~sit_entry.valid[i];
		r=blk_read(disk,(uint64_t)data*UNIT,page,F2FS_BLOCK_SIZE);
	}
	if(r){
		free(bits);
		test_unmount(fs,root);
		goto out;
	}
	r=blk_write_fence_set(disk,&fence);
	if(!r){
		r=blk_write_owner(disk,(uint64_t)data*UNIT,page,F2FS_BLOCK_SIZE,super);
		if(r==EROFS)r=blk_write_raw(disk,(uint64_t)data*UNIT,page,F2FS_BLOCK_SIZE,super);
	}
	blk_write_fence_clear(disk,super);
	free(bits);
	expect("valid-block write",EROFS,r,&failures);
	id.new_blocks=end-per*F2FS_BLOCKS_PER_SEG;
	test_unmount(fs,root);

	expect("clean image",0,loose_verify(disk,id.old_blocks),&failures);
	expect("data pointer past end",EUCLEAN,mutate(disk,data,slot,end,4,id.old_blocks),&failures);
	expect("SIT count mismatch",EUCLEAN,mutate(disk,sit,sit_off,511,2,id.old_blocks),&failures);
	expect("NAT pointer past end",EUCLEAN,mutate(disk,nat,nat_off,end,4,id.old_blocks),&failures);
	disk->partition.scheme=BLK_PARTITION_GPT;
	memcpy(disk->partition.unique_guid,id.partuuid,16);
	memcpy(disk->partition.disk_guid,id.disk_guid,16);
	uint64_t writes=disk->write_ops;
	r=f2fs_shrink_guard_run(disk,disk,&id,0);
	if(disk->write_ops!=writes)r=EIO;
	expect("tail backup capacity",ENOBUFS,r,&failures);
	r=failures?EUCLEAN:0;
out:
	free(page);
	free(root);
	free(fs);
	blk_disk_put(disk);
	return r;
}

REGISTER_DRIVER_SELFTEST(wp3b_negative,"f2fs-shrink-guard-negative","F2FS shrink rejection paths",wp3b_negative,SELFTEST_EXPLICIT);

typedef struct wp3b_fault_disk{
	gendisk*backing;
	unsigned cut,steps;
}wp3b_fault_disk;

static void fault_step(wp3b_fault_disk*fault){
	if(++fault->steps!=fault->cut)return;
	log_info("WP3b cut %u",fault->cut);
	for(;;)task_yield();
}

static int fault_submit(gendisk*disk,bio*b){
	wp3b_fault_disk*fault=disk->private;
	int r=EINVAL;
	if(b->vec_count==1){
		if(b->op==BIO_READ)r=blk_read_raw(fault->backing,b->sector,b->vecs[0].data,b->bytes);
		else if(b->op==BIO_WRITE){
			r=blk_write_raw(fault->backing,b->sector,b->vecs[0].data,b->bytes,NULL);
			if(!r)fault_step(fault);
		}
	}
	bio_endio(b,r);
	return 0;
}

static int fault_flush(gendisk*disk){
	wp3b_fault_disk*fault=disk->private;
	int r=blk_flush(fault->backing);
	if(!r)fault_step(fault);
	return r;
}

static const block_device_operations fault_ops={.submit=fault_submit,.flush=fault_flush};

static void fixture_identity(gendisk*disk,const f2fs_shrink_identity*id){
	disk->partition.scheme=BLK_PARTITION_GPT;
	memcpy(disk->partition.unique_guid,id->partuuid,16);
	memcpy(disk->partition.disk_guid,id->disk_guid,16);
}

static int read_original_sha(uint8_t*digest){
	char hash[65];
	if(!cmdline_get_value(hash,sizeof(hash),"wp3b_sha")||strlen(hash)!=64)return EINVAL;
	for(unsigned i=0;i<64;i++){
		char c=hash[i];
		unsigned nibble=(c>='0'&&c<='9')?(unsigned)(c-'0'):(unsigned)(c-'a'+10);
		if(nibble>15)return EINVAL;
		if(i%2)digest[i/2]|=nibble;
		else digest[i/2]=nibble<<4;
	}
	return 0;
}

static int trace_protected(gendisk*disk){
	filesystem*fs=zalloc(sizeof(*fs));
	file*root=zalloc(sizeof(*root));
	int r=ENOMEM;
	if(fs&&root&&!(r=test_mount(disk,fs,root))){
		optical_super*super=fs->userdata;
		f2fs_volume*v=f2fs_volume_of(super);
		log_info("WP3b metadata blocks %u",v->main_blkaddr);
		for(uint32_t i=0;i<v->segment_count_main&&!r;i++){
			f2fs_sit_entry entry;
			r=f2fs_sit_lookup(super,i,&entry);
			if(r)break;
			for(unsigned off=0;off<F2FS_BLOCKS_PER_SEG;){
				if(!f2fs_test_bit(off,entry.valid)){off++;continue;}
				unsigned first=off++;
				while(off<F2FS_BLOCKS_PER_SEG&&f2fs_test_bit(off,entry.valid))off++;
				log_info("WP3b live %u %u",v->main_blkaddr+i*F2FS_BLOCKS_PER_SEG+first,off-first);
			}
		}
		test_unmount(fs,root);
	}
	free(root);
	free(fs);
	return r;
}

static int oracle_map(gendisk*raw,blk_crypto_key*key,gendisk**view){
	gendisk*keys=blk_disk_get_by_name(!strcmp(raw->name,"vda")?"vdb":"vda");
	if(!keys)return ENODEV;
	if(keys->capacity!=UNIT||!blk_disk_read_only(keys)){
		blk_disk_put(keys);
		return EINVAL;
	}
	uint8_t*page=malloc(F2FS_BLOCK_SIZE);
	int r=page?blk_read_raw(keys,0,page,F2FS_BLOCK_SIZE):ENOMEM;
	blk_disk_put(keys);
	if(!r)r=blk_crypto_init_key(key,page,64,BLK_CRYPTO_KEY_TYPE_RAW,BLK_ENCRYPTION_MODE_AES_256_XTS,8,F2FS_BLOCK_SIZE);
	f2fs_free(page,F2FS_BLOCK_SIZE);
	if(r)return r;
	gendisk*ref=blk_disk_get_by_name(raw->name);
	if(!ref)return ENODEV;
	dm_default_key_params params={.sector_size=F2FS_BLOCK_SIZE,.skip=true};
	dm_target target={0};
	r=dm_target_default_key(&target,0,raw->capacity,ref,0,&params,key);
	if(r)blk_disk_put(ref);
	else{
		r=dm_create("wp3b-oracle",NULL,&target,1,false,view);
		if(r)dm_target_destroy(&target);
	}
	return r;
}

static int wp3b_transaction(void){
	char action[16],value[24];
	if(!cmdline_get_value(action,sizeof(action),"wp3b_action")||
		!cmdline_get_value(value,sizeof(value),"wp3b_target"))return EINVAL;
	f2fs_shrink_identity id={.install_id={1},.partuuid={2},.disk_guid={3},.new_blocks=strtoul(value,NULL,10)};
	int r=read_original_sha(id.primary_sha256);
	if(r)return r;
	bool oracle=cmdline_get_value(value,sizeof(value),"wp3b_oracle");
	wp3b_fault_disk fault={.backing=blk_disk_get_by_name("vda")};
	if(oracle&&fault.backing&&fault.backing->capacity==UNIT&&blk_disk_read_only(fault.backing)){
		blk_disk_put(fault.backing);
		fault.backing=blk_disk_get_by_name("vdb");
	}
	if(!fault.backing)return ENODEV;
	id.old_blocks=fault.backing->capacity/UNIT;
	if(cmdline_get_value(value,sizeof(value),"wp3b_cut"))fault.cut=strtoul(value,NULL,10);
	bool trace=cmdline_get_value(value,sizeof(value),"wp3b_trace");
	static request_queue queue;
	static gendisk fake;
	memzero(&queue,sizeof(queue));
	fake=(gendisk){
		.capacity=fault.backing->capacity,
		.logical_block_size=BLOCK_SECTOR_SIZE,
		.registered=true,
		.write_caching=true,
		.queue=&queue,
		.ops=&fault_ops,
		.private=&fault,
	};
	blk_queue_init(&queue);
	spinlock_init(&fake.claim_lock);
	spinlock_init(&fake.lifetime_lock);
	gendisk*raw=oracle?fault.backing:&fake,*view=raw;
	blk_crypto_key key={0};
	fixture_identity(raw,&id);
	if(!strcmp(action,"recover"))r=f2fs_shrink_guard_recover(raw,&id);
	else if(!strcmp(action,"mark"))r=f2fs_shrink_guard_mark_verified(raw,&id);
	else{
		if(oracle)r=oracle_map(raw,&key,&view);
		if(!r&&trace)r=trace_protected(view);
		if(!r&&!strcmp(action,"plan"))r=f2fs_shrink_guard_plan(view,raw,&id,0);
		if(!r&&!strcmp(action,"run"))r=f2fs_shrink_guard_run(view,raw,&id,0);
		if(!r&&!strcmp(action,"run"))r=f2fs_shrink_guard_verify(view,id.new_blocks);
		if(view!=raw){
			int removed=dm_remove(view);
			if(!r)r=removed;
		}
		f2fs_wipe(&key,sizeof(key));
		if(!r&&!strcmp(action,"run"))r=f2fs_shrink_guard_mark_verified(raw,&id);
	}
	log_info("WP3b transaction %s result=%d steps=%u",action,r,fault.steps);
	blk_disk_put(fault.backing);
	return r;
}

REGISTER_DRIVER_SELFTEST(wp3b_transaction,"f2fs-shrink-guard-transaction","F2FS shrink journal fixture",wp3b_transaction,SELFTEST_EXPLICIT);
