/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../fs/f2fs/f2fs.h"
#include"../../fs/f2fs/write.h"
#include"../../fs/f2fs/writer-private.h"
#include<kernel/fs/f2fs.h>
#include<kernel/fs/fiemap.h>
#include<kernel/fs/inode.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<linux/dm-ioctl.h>
#include<linux/fiemap.h>
#include<kernel/storage/block.h>
#include<kernel/mm/vma.h>
#include<kernel/task/fd.h>
#include<kernel/task/task-api.h>
#include<kernel/task/syscall.h>
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>

typedef struct fiemap_fake{
	gendisk disk;
	request_queue queue;
	uint8_t super[2][4096],cp[2][4096],summary[4096];
	uint8_t root_inode[4096];
	uint8_t frag_inode[4096];
	uint8_t enc_inode[4096];
	uint8_t inline_inode[4096];
	uint8_t hole_inode[4096];
	uint8_t data_zero[4096];
}fiemap_fake;

static void le16(void*p,uint16_t v){uint8_t*b=p;b[0]=v;b[1]=v>>8;}
static void le32(void*p,uint32_t v){
	uint8_t*b=p;
	for(unsigned i=0;i<4;i++)b[i]=v>>(i*8U);
}
static void le64(void*p,uint64_t v){le32(p,v);le32((uint8_t*)p+4,v>>32);}

static int fake_submit(gendisk*d,bio*b){
	fiemap_fake*f=d->private;
	uint64_t offset=b->sector*512U;
	int r=0;
	if(b->op!=BIO_READ)return EROFS;
	for(size_t i=0;i<b->vec_count&&!r;i++)for(size_t j=0;j<b->vecs[i].len;j+=4096){
		uint64_t block=offset/4096;
		const uint8_t*data=NULL;
		if(block<2)data=f->super[block];
		else if(block==512||block==514)data=f->cp[0];
		else if(block==1024||block==1026)data=f->cp[1];
		else if(block==513||block==1025)data=f->summary;
		else if(block==4096)data=f->root_inode;
		else if(block==4097)data=f->frag_inode;
		else if(block==4098)data=f->enc_inode;
		else if(block==4099)data=f->inline_inode;
		else if(block==4100)data=f->hole_inode;
		else if(block>=4101&&block<4608)data=f->data_zero;
		if(!data){r=EIO;break;}
		memcpy((uint8_t*)b->vecs[i].data+j,data,4096);
		offset+=4096;
	}
	bio_endio(b,r);
	return 0;
}

static int fake_flush(gendisk*d){(void)d;return EROFS;}
static const block_device_operations fake_ops={.submit=fake_submit,.flush=fake_flush};

static void set_sit_valid(uint8_t*sit_bmp,uint32_t main_off){
	sit_bmp[main_off/8U]|=(uint8_t)(0x80U>>(main_off&7U));
}

static void add_nat_journal(uint8_t*sum,unsigned idx,uint32_t nid,uint32_t ino,uint32_t blk){
	uint8_t*e=sum+2U+idx*13U;
	le32(e,nid);
	e[4]=0;
	le32(e+5,ino);
	le32(e+9,blk);
}

static void add_root_entry(uint8_t*root,unsigned slot,const char*name,uint32_t ino){
	unsigned region=(F2FS_DEF_ADDRS_PER_INODE-F2FS_DEFAULT_INLINE_XATTR_ADDRS-1U)*4U;
	unsigned count=region*8U/(F2FS_DENTRY_SIZE*8U+F2FS_SLOT_SIZE*8U+1U);
	unsigned bitmap=(count+7U)/8U,reserved=region-count*(F2FS_DENTRY_SIZE+F2FS_SLOT_SIZE)-bitmap;
	uint8_t*base=root+F2FS_INODE_ADDR_OFFSET+4U;
	uint8_t*entry=base+bitmap+reserved+slot*F2FS_DENTRY_SIZE;
	size_t len=strlen(name);
	base[slot/8U]|=(uint8_t)(1U<<(slot&7U));
	le32(entry+4,ino);
	le16(entry+8,(uint16_t)len);
	entry[10]=1;
	memcpy(base+bitmap+reserved+count*F2FS_DENTRY_SIZE+slot*8U,name,len);
}

static void build_fixture(fiemap_fake*f){
	memzero(f,sizeof(*f));
	uint8_t*s=f->super[0]+1024;
	le32(s,F2FS_MAGIC);le32(s+8,9);le32(s+12,3);le32(s+16,12);le32(s+20,9);
	le32(s+24,1);le32(s+28,1);le64(s+36,4608);le32(s+44,1);le32(s+48,8);
	le32(s+52,2);le32(s+56,2);le32(s+60,2);le32(s+64,1);le32(s+68,1);
	le32(s+72,512);le32(s+76,512);le32(s+80,1536);le32(s+84,2560);le32(s+88,3584);
	le32(s+92,4096);le32(s+96,3);le32(s+100,1);le32(s+104,2);
	le32(s+2180,0x801);
	le32(s+32,3068);le32(s+3068,f2fs_crc32(F2FS_MAGIC,s,3068));
	memcpy(f->super[1],f->super[0],4096);

	for(unsigned copy=0;copy<2U;copy++){
		uint8_t*p=f->cp[copy];
		le64(p,copy+1U);le64(p+8,256);le64(p+16,10);
		le32(p+132,5);le32(p+136,3);le32(p+140,1);le32(p+144,1);le32(p+148,1);
		le32(p+156,64);le32(p+160,64);le32(p+164,4092);
		if(copy==1)le32(p+28,1);
		le32(p+4092,f2fs_crc32(F2FS_MAGIC,p,4092));
	}

	le16(f->summary,5);
	add_nat_journal(f->summary,0,3,3,4096);
	add_nat_journal(f->summary,1,4,4,4097);
	add_nat_journal(f->summary,2,5,5,4098);
	add_nat_journal(f->summary,3,6,6,4099);
	add_nat_journal(f->summary,4,7,7,4100);

	uint8_t*sitj=f->summary+F2FS_SUM_JOURNAL_SIZE;
	le16(sitj,1);
	le32(sitj+2,0);
	le16(sitj+6,10);
	uint8_t*bmp=sitj+8;
	set_sit_valid(bmp,0);
	set_sit_valid(bmp,1);
	set_sit_valid(bmp,2);
	set_sit_valid(bmp,3);
	set_sit_valid(bmp,4);
	set_sit_valid(bmp,10);
	set_sit_valid(bmp,11);
	set_sit_valid(bmp,20);
	set_sit_valid(bmp,30);
	set_sit_valid(bmp,40);

	le16(f->root_inode,S_IFDIR|0755);
	f->root_inode[3]=F2FS_INLINE_DENTRY;
	le64(f->root_inode+16,4096);le64(f->root_inode+24,1);
	le32(f->root_inode+F2FS_NODE_FOOTER_OFFSET,3);
	le32(f->root_inode+F2FS_NODE_FOOTER_OFFSET+4,3);
	add_root_entry(f->root_inode,0,"frag",4);
	add_root_entry(f->root_inode,1,"enc",5);
	add_root_entry(f->root_inode,2,"inline",6);
	add_root_entry(f->root_inode,3,"hole",7);

	le16(f->frag_inode,S_IFREG|0644);
	le64(f->frag_inode+16,7ULL*4096ULL);le64(f->frag_inode+24,7);
	le32(f->frag_inode+F2FS_INODE_ADDR_OFFSET+0*4,4106);
	le32(f->frag_inode+F2FS_INODE_ADDR_OFFSET+1*4,4107);
	le32(f->frag_inode+F2FS_INODE_ADDR_OFFSET+2*4,0);
	le32(f->frag_inode+F2FS_INODE_ADDR_OFFSET+3*4,4116);
	le32(f->frag_inode+F2FS_INODE_ADDR_OFFSET+4*4,F2FS_NEW_ADDR);
	le32(f->frag_inode+F2FS_INODE_ADDR_OFFSET+5*4,F2FS_NEW_ADDR);
	le32(f->frag_inode+F2FS_INODE_ADDR_OFFSET+6*4,4126);
	le32(f->frag_inode+F2FS_NODE_FOOTER_OFFSET,4);
	le32(f->frag_inode+F2FS_NODE_FOOTER_OFFSET+4,4);

	le16(f->enc_inode,S_IFREG|0644);
	f->enc_inode[2]=0x04;
	f->enc_inode[3]=F2FS_INLINE_XATTR;
	le64(f->enc_inode+16,4096);le64(f->enc_inode+24,2);
	le32(f->enc_inode+F2FS_INODE_ADDR_OFFSET,4136);
	size_t xoff=F2FS_INODE_ADDR_OFFSET+(F2FS_DEF_ADDRS_PER_INODE-F2FS_DEFAULT_INLINE_XATTR_ADDRS)*4U;
	le32(f->enc_inode+xoff,F2FS_XATTR_MAGIC);
	le32(f->enc_inode+xoff+4,1);
	f->enc_inode[xoff+24]=F2FS_XATTR_INDEX_ENCRYPTION;
	f->enc_inode[xoff+25]=1;
	le16(f->enc_inode+xoff+26,40);
	f->enc_inode[xoff+28]='c';
	f->enc_inode[xoff+29]=2;
	f->enc_inode[xoff+30]=1;
	f->enc_inode[xoff+31]=4;
	le32(f->enc_inode+F2FS_NODE_FOOTER_OFFSET,5);
	le32(f->enc_inode+F2FS_NODE_FOOTER_OFFSET+4,5);

	le16(f->inline_inode,S_IFREG|0644);
	f->inline_inode[3]=F2FS_INLINE_DATA|F2FS_DATA_EXIST;
	le64(f->inline_inode+16,64);le64(f->inline_inode+24,1);
	le32(f->inline_inode+F2FS_NODE_FOOTER_OFFSET,6);
	le32(f->inline_inode+F2FS_NODE_FOOTER_OFFSET+4,6);

	le16(f->hole_inode,S_IFREG|0644);
	le64(f->hole_inode+16,16384);le64(f->hole_inode+24,1);
	le32(f->hole_inode+F2FS_NODE_FOOTER_OFFSET,7);
	le32(f->hole_inode+F2FS_NODE_FOOTER_OFFSET+4,7);

	blk_queue_init(&f->queue);
	f->disk=(gendisk){
		.capacity=4608U*8U,.logical_block_size=4096,.read_only=true,.registered=true,
		.queue=&f->queue,.ops=&fake_ops,.private=f,
	};
	spinlock_init(&f->disk.claim_lock);
	spinlock_init(&f->disk.lifetime_lock);
}

static int run_fiemap(file*fo,struct fiemap*fm){
	intn_t res=0;
	return file_ioctl(fo,FS_IOC_FIEMAP,(uint64_t)(uintptr_t)fm,NULL,&res);
}

static int fiemap_selftest(void){
	fiemap_fake*f=zalloc(sizeof(*f));
	file*root=NULL,*frag=NULL,*enc=NULL,*inl=NULL,*hole=NULL;
	unsigned passed=0,failed=0;
	struct{
		struct fiemap fm;
		struct fiemap_extent ext[8];
	}buf;
	if(!f)return ENOMEM;
	#define check(c,w) do{if(c)passed++;else{failed++;log_error("FAIL fiemap: %s",w);}}while(0)

	build_fixture(f);
	int r=f2fs_mount_readonly(&f->disk,&root);
	check(!r&&root,"mount synthetic F2FS volume for FS_IOC_FIEMAP");
	if(r)goto done;

	memset(&buf,0,sizeof(buf));
	buf.fm.fm_length=FIEMAP_MAX_OFFSET;
	buf.fm.fm_extent_count=8;
	check(run_fiemap(root,&buf.fm)==EINVAL,"directory rejects FS_IOC_FIEMAP");

	r=file_open(root,&frag,"frag",FILE_READ);
	check(!r&&frag,"open /frag");
	if(!r&&frag){
		memset(&buf,0,sizeof(buf));
		buf.fm.fm_length=FIEMAP_MAX_OFFSET;
		buf.fm.fm_flags=0x80000000U;
		check(run_fiemap(frag,&buf.fm)==EBADR,"unknown fm_flags returns EBADR");

		memset(&buf,0,sizeof(buf));
		buf.fm.fm_length=FIEMAP_MAX_OFFSET;
		buf.fm.fm_flags=FIEMAP_FLAG_SYNC;
		check(!run_fiemap(frag,&buf.fm)&&buf.fm.fm_mapped_extents==4,
			"count-only mode counts 4 coalesced extents");

		memset(&buf,0,sizeof(buf));
		buf.fm.fm_length=FIEMAP_MAX_OFFSET;
		buf.fm.fm_extent_count=8;
		r=run_fiemap(frag,&buf.fm);
		check(!r&&buf.fm.fm_mapped_extents==4,"full query returns 4 extents");
		check(buf.ext[0].fe_logical==0&&buf.ext[0].fe_physical==4106ULL*4096&&
		      buf.ext[0].fe_length==8192&&buf.ext[0].fe_flags==0,
		      "extent 0 coalesces contiguous physical blocks 4106..4107");
		check(buf.ext[1].fe_logical==12288&&buf.ext[1].fe_physical==4116ULL*4096&&
		      buf.ext[1].fe_length==4096&&buf.ext[1].fe_flags==0,
		      "extent 1 skips hole at logical 8192 and maps block 4116");
		check(buf.ext[2].fe_logical==16384&&buf.ext[2].fe_physical==0&&
		      buf.ext[2].fe_length==8192&&buf.ext[2].fe_flags==FIEMAP_EXTENT_UNWRITTEN,
		      "extent 2 coalesces preallocated F2FS_NEW_ADDR blocks as UNWRITTEN");
		check(buf.ext[3].fe_logical==24576&&buf.ext[3].fe_physical==4126ULL*4096&&
		      buf.ext[3].fe_length==4096&&buf.ext[3].fe_flags==FIEMAP_EXTENT_LAST,
		      "extent 3 marks final block with FIEMAP_EXTENT_LAST");

		memset(&buf,0,sizeof(buf));
		buf.fm.fm_length=FIEMAP_MAX_OFFSET;
		buf.fm.fm_extent_count=2;
		r=run_fiemap(frag,&buf.fm);
		check(!r&&buf.fm.fm_mapped_extents==2&&
		      !(buf.ext[1].fe_flags&FIEMAP_EXTENT_LAST),
		      "limited fm_extent_count=2 omits FIEMAP_EXTENT_LAST");

		memset(&buf,0,sizeof(buf));
		buf.fm.fm_start=12288;
		buf.fm.fm_length=4096;
		buf.fm.fm_extent_count=8;
		r=run_fiemap(frag,&buf.fm);
		check(!r&&buf.fm.fm_mapped_extents==1&&buf.ext[0].fe_logical==12288&&
		      !(buf.ext[0].fe_flags&FIEMAP_EXTENT_LAST),
		      "windowed query returns only matching range without LAST");
	}

	r=file_open(root,&enc,"enc",FILE_READ);
	check(!r&&enc,"open /enc");
	if(!r&&enc){
		memset(&buf,0,sizeof(buf));
		buf.fm.fm_length=FIEMAP_MAX_OFFSET;
		buf.fm.fm_extent_count=8;
		r=run_fiemap(enc,&buf.fm);
		check(!r&&buf.fm.fm_mapped_extents==1&&
		      buf.ext[0].fe_physical==4136ULL*4096&&
		      (buf.ext[0].fe_flags&(FIEMAP_EXTENT_ENCODED|FIEMAP_EXTENT_DATA_ENCRYPTED|FIEMAP_EXTENT_LAST))==
		      (FIEMAP_EXTENT_ENCODED|FIEMAP_EXTENT_DATA_ENCRYPTED|FIEMAP_EXTENT_LAST),
		      "encrypted file reports ENCODED|DATA_ENCRYPTED|LAST");
	}

	r=file_open(root,&inl,"inline",FILE_READ);
	check(!r&&inl,"open /inline");
	if(!r&&inl){
		memset(&buf,0,sizeof(buf));
		buf.fm.fm_length=FIEMAP_MAX_OFFSET;
		buf.fm.fm_extent_count=8;
		r=run_fiemap(inl,&buf.fm);
		check(!r&&buf.fm.fm_mapped_extents==1&&buf.ext[0].fe_length==64&&
		      (buf.ext[0].fe_flags&(FIEMAP_EXTENT_DATA_INLINE|FIEMAP_EXTENT_NOT_ALIGNED|FIEMAP_EXTENT_LAST))==
		      (FIEMAP_EXTENT_DATA_INLINE|FIEMAP_EXTENT_NOT_ALIGNED|FIEMAP_EXTENT_LAST),
		      "inline file reports DATA_INLINE|NOT_ALIGNED|LAST");
	}

	r=file_open(root,&hole,"hole",FILE_READ);
	check(!r&&hole,"open /hole");
	if(!r&&hole){
		memset(&buf,0,sizeof(buf));
		buf.fm.fm_length=FIEMAP_MAX_OFFSET;
		buf.fm.fm_extent_count=8;
		r=run_fiemap(hole,&buf.fm);
		check(!r&&buf.fm.fm_mapped_extents==0,"all-hole file reports 0 extents");
	}

	/* MF-5: Linux fiemap_prep() range, overflow and EBADR flag checks */
	if(frag){
		memset(&buf,0,sizeof(buf));
		buf.fm.fm_start=0;
		buf.fm.fm_length=0;
		buf.fm.fm_extent_count=4;
		check(run_fiemap(frag,&buf.fm)==EINVAL,"fm_length==0 returns EINVAL");

		memset(&buf,0,sizeof(buf));
		buf.fm.fm_start=(uint64_t)INT64_MAX+1ULL;
		buf.fm.fm_length=4096;
		buf.fm.fm_extent_count=4;
		check(run_fiemap(frag,&buf.fm)==EFBIG,"fm_start past INT64_MAX returns EFBIG");

		memset(&buf,0,sizeof(buf));
		buf.fm.fm_start=4096;
		buf.fm.fm_length=FIEMAP_MAX_OFFSET;
		buf.fm.fm_extent_count=8;
		r=run_fiemap(frag,&buf.fm);
		check(!r&&buf.fm.fm_mapped_extents>=1,"fm_start + FIEMAP_MAX_OFFSET clamps without overflow");

		memset(&buf,0,sizeof(buf));
		buf.fm.fm_start=0;
		buf.fm.fm_length=0;
		buf.fm.fm_mapped_extents=77;
		buf.fm.fm_extent_count=4;
		r=run_fiemap(frag,&buf.fm);
		check(r==EINVAL&&buf.fm.fm_mapped_extents==0,
			"fm_length==0 returns EINVAL and copies out fm_mapped_extents=0");

		memset(&buf,0,sizeof(buf));
		buf.fm.fm_start=(uint64_t)INT64_MAX;
		buf.fm.fm_length=4096;
		buf.fm.fm_mapped_extents=99;
		buf.fm.fm_extent_count=4;
		r=run_fiemap(frag,&buf.fm);
		check(r==EFBIG&&buf.fm.fm_mapped_extents==0,
			"fm_start==INT64_MAX returns EFBIG and copies out fm_mapped_extents=0");

		memset(&buf,0,sizeof(buf));
		buf.fm.fm_start=0;
		buf.fm.fm_length=4096;
		buf.fm.fm_flags=FIEMAP_FLAG_SYNC|0x80000000U;
		buf.fm.fm_mapped_extents=55;
		buf.fm.fm_extent_count=4;
		r=run_fiemap(frag,&buf.fm);
		check(r==EBADR&&buf.fm.fm_flags==0x80000000U&&buf.fm.fm_mapped_extents==0,
			"unsupported fm_flags returns EBADR with only unsupported bits and mapped=0");
	}

	/* MF-3: swapfile-style kernel extent pin denies write/truncate/remove/rename while pinned */
	{
		file*tdir=NULL,*tf=NULL,*tw=NULL;
		file_read_guard*pin=NULL;
		static const char payload[]="pinned-data-0123456789";
		size_t done_w=0;
		r=file_mkdir(filesystem_get_root(),&tdir,"fiemap-pin-test",0755);
		if(r==EEXIST)r=file_open(filesystem_get_root(),&tdir,"fiemap-pin-test",FILE_READ|FILE_DIR);
		check(!r&&tdir,"create tmpfs dir for extent pin test");
		if(!r&&tdir){
			r=file_open(tdir,&tf,"img.vhdx",FILE_RW|FILE_CREATE);
			check(!r&&tf,"create writable file for extent pin test");
			if(!r&&tf){
				r=file_write(tf,payload,sizeof(payload)-1,&done_w);
				check(!r&&done_w==sizeof(payload)-1,"write initial data before pin");
				file_close(tf);tf=NULL;
				r=file_open(tdir,&tf,"img.vhdx",FILE_READ);
				check(!r&&tf,"reopen file read-only for pinning");
				if(!r&&tf){
					r=file_extent_pin_acquire(tf,&pin);
					check(!r&&pin&&file_is_extent_pinned(tf),"acquire kernel extent pin");
					check(file_open(tdir,&tw,"img.vhdx",FILE_RW)==ETXTBSY,
						"open(FILE_WRITE) on pinned file fails with ETXTBSY");
					if(tw){file_close(tw);tw=NULL;}
					check(file_truncate(tf,0)==ETXTBSY,"truncate on pinned file fails with ETXTBSY");
					check(file_remove(tf)==ETXTBSY,"unlink on pinned file fails with ETXTBSY");
					check(file_rename(tf,tdir,"moved.vhdx")==ETXTBSY,
						"rename on pinned file fails with ETXTBSY");
					if(pin){file_read_guard_release(pin);pin=NULL;}
					check(!file_is_extent_pinned(tf),"unpin clears extent pin state");
					check(!file_rename(tf,tdir,"moved.vhdx"),"rename succeeds after unpin");
					file_close(tf);tf=NULL;
					r=file_open(tdir,&tf,"moved.vhdx",FILE_RW);
					check(!r&&tf&&!file_truncate(tf,4),"write open and truncate succeed after unpin");
					if(tf){(void)file_remove(tf);file_close(tf);tf=NULL;}
				}
			}
			(void)file_remove(tdir);
			file_close(tdir);
		}
	}

done:
	if(hole)file_close(hole);
	if(inl)file_close(inl);
	if(enc)file_close(enc);
	if(frag)file_close(frag);
	if(root)file_close(root);
	free(f);
	log_info("FIEMAP self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(fiemap,"fiemap","VFS/F2FS FS_IOC_FIEMAP extent mapping",
	fiemap_selftest,SELFTEST_DEFAULT);

static int dm_ctl_call(file*ctl,uint64_t cmd,void*arg){
	intn_t res=0;
	return file_ioctl(ctl,cmd,(uint64_t)(uintptr_t)arg,NULL,&res);
}

static int fiemap_dm_pin_selftest(void){
	fiemap_fake*f=zalloc(sizeof(*f));
	gendisk*rd=NULL,*dm_disk=NULL;
	file*mnt_dir=NULL,*frag=NULL,*ctl=NULL;
	filesystem*fs=NULL;
	uint8_t*blk=NULL;
	unsigned passed=0,failed=0;
	#define pcheck(c,w) do{if(c)passed++;else{failed++;log_error("FAIL dm-pin: %s",w);}}while(0)
	if(!f)return ENOMEM;
	blk=malloc(4096U);
	if(!blk){free(f);return ENOMEM;}
	build_fixture(f);
	int r=ramdisk_create("dm-f2fs-src",makedev(243,237),4608ULL*4096ULL,&rd);
	pcheck(!r&&rd,"create ramdisk for live /dev/mapper/control pinned-file test");
	if(r||!rd)goto done;
	(void)blk_write(rd,0,f->super[0],4096);
	(void)blk_write(rd,8,f->super[1],4096);
	(void)blk_write(rd,512*8,f->cp[0],4096);
	(void)blk_write(rd,514*8,f->cp[0],4096);
	(void)blk_write(rd,513*8,f->summary,4096);
	(void)blk_write(rd,1024*8,f->cp[1],4096);
	(void)blk_write(rd,1026*8,f->cp[1],4096);
	(void)blk_write(rd,1025*8,f->summary,4096);
	(void)blk_write(rd,4096*8,f->root_inode,4096);
	(void)blk_write(rd,4097*8,f->frag_inode,4096);
	memset(blk,0x5a,4096);
	memcpy(blk,"DM-PIN-VERIFIED-EXTENT-DATA-2026",32);
	(void)blk_write(rd,4106*8,blk,4096);
	memset(blk,0xa5,4096);
	memcpy(blk,"DM-PIN-SECOND-BLOCK-DATA-2026",29);
	(void)blk_write(rd,4107*8,blk,4096);

	r=file_mkdir(filesystem_get_root(),&mnt_dir,"dm-pin-f2fs",0755);
	if(r==EEXIST)r=file_open(filesystem_get_root(),&mnt_dir,"dm-pin-f2fs",FILE_READ|FILE_DIR);
	pcheck(!r&&mnt_dir,"create /dm-pin-f2fs mount point");
	if(r||!mnt_dir)goto done;
	r=filesystem_mount(mnt_dir,"f2fs","dm-f2fs-src",rd,&fs);
	pcheck(!r&&fs,"mount synthetic F2FS on /dm-pin-f2fs");
	if(r||!fs)goto done;
	r=file_open(filesystem_get_root(),&frag,"dm-pin-f2fs/frag",FILE_READ);
	pcheck(!r&&frag,"open /dm-pin-f2fs/frag");
	pcheck(frag&&!file_is_extent_pinned(frag),"file is unpinned before DM_TABLE_LOAD");
	r=file_open(filesystem_get_root(),&ctl,"dev/mapper/control",FILE_RW);
	pcheck(!r&&ctl,"open /dev/mapper/control");
	if(r||!ctl||!frag)goto done;

	struct dm_ioctl io;
	memset(&io,0,sizeof(io));
	io.version[0]=DM_VERSION_MAJOR;io.version[1]=0;io.data_size=0;io.data_start=0;
	pcheck(!dm_ctl_call(ctl,DM_VERSION,&io)&&io.version[0]==4&&io.version[1]==50&&io.version[2]==0,
		"DM_VERSION succeeds without data block and returns Linux 4.50.0");

	memset(&io,0,sizeof(io));
	io.version[0]=DM_VERSION_MAJOR;io.version[1]=DM_VERSION_MINOR+1;
	pcheck(dm_ctl_call(ctl,DM_VERSION,&io)==EINVAL&&io.version[0]==4&&io.version[1]==50&&io.version[2]==0,
		"DM_VERSION rejects user minor > kernel minor and copies kernel version back");

	memset(&io,0,sizeof(io));
	io.version[0]=DM_VERSION_MAJOR;io.version[1]=0;io.data_size=sizeof(io);io.data_start=sizeof(io);
	strlcpy(io.name,"nonexistent-dm-slot",sizeof(io.name));
	pcheck(dm_ctl_call(ctl,DM_DEV_STATUS,&io)==ENXIO&&io.version[0]==4&&io.version[1]==50&&io.version[2]==0,
		"DM_DEV_STATUS ENXIO copies kernel version 4.50.0 back");

	{
		task*cur_cap=task_current();
		mm_struct*umm=mm_new();
		if(cur_cap&&umm){
			uint64_t saved_cap=cur_cap->cap_effective;
			uintn_t uaddr=0x53000000;
			struct dm_ioctl uio={.version={DM_VERSION_MAJOR,0,0}};
			if(!mm_map_area(umm,uaddr,PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,NULL,0)&&
			   !mm_copy_to_user(umm,uaddr,&uio,sizeof(uio))){
				intn_t ures=0;
				cur_cap->cap_effective=0;
				int ur=file_ioctl(ctl,DM_VERSION,(uint64_t)uaddr,umm,&ures);
				cur_cap->cap_effective=saved_cap;
				pcheck(ur==EACCES,"dm-ioctl returns EACCES without CAP_SYS_ADMIN");
			}
			mm_unref(umm);
		}
	}

	memset(&io,0,sizeof(io));
	io.version[0]=DM_VERSION_MAJOR;io.data_size=sizeof(io);io.data_start=sizeof(io);
	io.flags=DM_READONLY_FLAG;
	strlcpy(io.name,"pin-selftest",sizeof(io.name));
	pcheck(!dm_ctl_call(ctl,DM_DEV_CREATE,&io)&&!(io.flags&(1U<<2)),
		"DM_DEV_CREATE succeeds with no non-Linux bit-2 flag");

	char params[64]="/dm-pin-f2fs/frag 0";
	task*cur=task_current();
	fd_table*orig_files=cur?cur->files:NULL;
	fd_table*tmp_files=fdtable_new();
	int proc_fd=-1;
	if(cur&&tmp_files){
		cur->files=tmp_files;
		proc_fd=fd_install(file_ref(frag),0,0);
		if(proc_fd>=0)snprintf(params,sizeof(params),"/proc/self/fd/%d 0",proc_fd);
	}
	size_t plen=strlen(params)+1U;
	size_t step=(sizeof(struct dm_target_spec)+plen+7U)&~7U;
	size_t total=sizeof(struct dm_ioctl)+step;
	uint8_t*tbuf=zalloc(total);
	if(tbuf){
		struct dm_ioctl*ld=(struct dm_ioctl*)tbuf;
		ld->version[0]=DM_VERSION_MAJOR;
		ld->data_size=(uint32_t)total;
		ld->data_start=sizeof(*ld);
		ld->target_count=1;
		ld->flags=DM_READONLY_FLAG;
		strlcpy(ld->name,"pin-selftest",sizeof(ld->name));
		struct dm_target_spec*sp=(struct dm_target_spec*)(tbuf+sizeof(*ld));
		sp->sector_start=0;
		sp->length=16;
		strlcpy(sp->target_type,"linear",sizeof(sp->target_type));
		memcpy((char*)(sp+1),params,plen);
		r=dm_ctl_call(ctl,DM_TABLE_LOAD,tbuf);
		free(tbuf);
		pcheck(!r,"DM_TABLE_LOAD pins /proc/self/fd/<N> and maps via kernel FIEMAP");
	}
	if(cur&&tmp_files){
		if(proc_fd>=0)fd_close(proc_fd);
		cur->files=orig_files;
		fdtable_unref(tmp_files);
		tmp_files=NULL;
	}
	pcheck(file_is_extent_pinned(frag)&&gendisk_ino_is_extent_pinned(rd,file_inode_number(frag)),
		"kernel extent pin survives creator fd close and process fdtable exit");
	pcheck(file_truncate(frag,0)==ETXTBSY,"truncate fails ETXTBSY while pinned by dm");
	pcheck(file_remove(frag)==ETXTBSY,"unlink fails ETXTBSY while pinned by dm");
	{
		uint64_t sblks=0;
		pcheck(f2fs_shrink(rd,1,0,&sblks)==ETXTBSY,"f2fs_shrink refuses disk with live pinned extent");
		optical_super*fake_os=zalloc(sizeof(*fake_os));
		f2fs_tx*fake_tx=zalloc(sizeof(*fake_tx));
		f2fs_block_owner own={.ino=4,.logical=0,.encrypted_data=false};
		f2fs_block_owner own_enc={.ino=4,.logical=0,.encrypted_data=true};
		uint8_t dummy[16]={0};
		if(fake_os&&fake_tx){
			fake_os->disk=rd;
			fake_tx->super=fake_os;
			pcheck(f2fs_tx_relocate_raw(fake_tx,4106,&own)==ETXTBSY,
				"f2fs_tx_relocate_raw refuses pinned inode with ETXTBSY");
			pcheck(f2fs_tx_relocate(fake_tx,4106,&own,NULL)==ETXTBSY,
				"f2fs_tx_relocate refuses pinned inode with ETXTBSY");
			pcheck(f2fs_tx_relocate_raw_data(fake_tx,4106,&own_enc)==ETXTBSY,
				"f2fs_tx_relocate_raw_data refuses pinned inode with ETXTBSY");
			pcheck(f2fs_tx_write_data(fake_tx,4,0,NULL,dummy)==ETXTBSY,
				"f2fs_tx_write_data refuses pinned inode with ETXTBSY");
			pcheck(f2fs_tx_punch_data(fake_tx,4,0,NULL)==ETXTBSY,
				"f2fs_tx_punch_data refuses pinned inode with ETXTBSY");
		}else pcheck(false,"allocate fake f2fs_tx for pin checks");
		free(fake_tx);
		free(fake_os);
		pcheck(syscall_dispatch(SYS_fallocate,0,0,0,4096,0,0)==-EOPNOTSUPP,
			"SYS_fallocate returns -EOPNOTSUPP on pinned file");
	}

	memset(&io,0,sizeof(io));
	io.version[0]=DM_VERSION_MAJOR;io.data_size=sizeof(io);io.data_start=sizeof(io);
	strlcpy(io.name,"pin-selftest",sizeof(io.name));
	r=dm_ctl_call(ctl,DM_DEV_SUSPEND,&io);
	pcheck(!r&&!strncmp(io.name,"dm-",3),"DM_DEV_SUSPEND activates /dev/dm-N");
	if(!r){
		dm_disk=blk_disk_get_by_name(io.name);
		pcheck(dm_disk!=NULL,"look up activated dm disk");
		if(dm_disk){
			memset(blk,0,4096);
			pcheck(!blk_read(dm_disk,0,blk,4096)&&!memcmp(blk,"DM-PIN-VERIFIED-EXTENT-DATA-2026",32),
				"dm sector 0 readback matches F2FS file block 0");
			memset(blk,0,4096);
			pcheck(!blk_read(dm_disk,8,blk,4096)&&!memcmp(blk,"DM-PIN-SECOND-BLOCK-DATA-2026",29),
				"dm sector 8 readback matches F2FS file block 1");
			blk_disk_put(dm_disk);
			dm_disk=NULL;
		}
	}

	memset(&io,0,sizeof(io));
	io.version[0]=DM_VERSION_MAJOR;io.data_size=sizeof(io);io.data_start=sizeof(io);
	strlcpy(io.name,"pin-selftest",sizeof(io.name));
	pcheck(!dm_ctl_call(ctl,DM_DEV_REMOVE,&io),"DM_DEV_REMOVE tears down pin-selftest");
	pcheck(!file_is_extent_pinned(frag)&&!gendisk_has_extent_pin(rd),"DM_DEV_REMOVE releases kernel extent pin exactly once");

done:
	if(ctl)file_close(ctl);
	if(frag)file_close(frag);
	if(fs)(void)filesystem_umount(mnt_dir);
	if(mnt_dir){(void)file_remove(mnt_dir);file_close(mnt_dir);}
	if(rd)(void)del_disk(rd);
	free(blk);
	free(f);
	#undef pcheck
	log_info("dm-pin self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(dm_pin,"dm-pin","Live /dev/mapper/control pinned-file dm map",
	fiemap_dm_pin_selftest,SELFTEST_DEFAULT);
