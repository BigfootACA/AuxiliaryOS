/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"mkfs.h"
#include<crc.h>
#include<time.h>

#define BLOCK_BYTES 4096U
#define SEG_BLOCKS 512U
#define F2FS_MAGIC 0xf2f52010U
#define ROOT_NID 3U

typedef struct f2_layout{
	uint32_t segments,sit_segments,nat_segments,ssa_segments,main_segments;
	uint32_t sit,nat,ssa,main;
	uint64_t blocks,version;
	uint8_t uuid[16];
	uint8_t block[BLOCK_BYTES];
}f2_layout;

static int layout(mkfs_disk*d,f2_layout*f){
	f->blocks=d->bytes/BLOCK_BYTES;
	if(f->blocks>UINT32_MAX)return EFBIG;
	if(f->blocks<32*SEG_BLOCKS)return ENOSPC;
	f->segments=f->blocks/SEG_BLOCKS-1;
	/* One SIT block has 55 entries, one NAT block has 455. */
	f->sit_segments=div_up(f->segments,55*SEG_BLOCKS);
	f->nat_segments=div_up(f->blocks,455*SEG_BLOCKS);
	if(f->sit_segments>=60)return EFBIG;
	if(f->nat_segments>60-f->sit_segments)f->nat_segments=60-f->sit_segments;
	f->ssa_segments=div_up(f->segments,SEG_BLOCKS);
	f->sit=3*SEG_BLOCKS;
	f->nat=f->sit+2*f->sit_segments*SEG_BLOCKS;
	f->ssa=f->nat+2*f->nat_segments*SEG_BLOCKS;
	f->main=f->ssa+f->ssa_segments*SEG_BLOCKS;
	f->main_segments=f->segments+1-f->main/SEG_BLOCKS;
	return 0;
}

static int write_block(mkfs_disk*d,f2_layout*f,uint32_t block){
	return mkfs_write(d,(uint64_t)block*BLOCK_BYTES,f->block,BLOCK_BYTES);
}

static int root_directory(mkfs_disk*d,f2_layout*f){
	uint8_t*b=f->block;
	uint32_t node=f->main+3*SEG_BLOCKS,now=time(NULL);
	int r;
	memset(b,0,BLOCK_BYTES);
	b[0]=3;
	for(unsigned i=0;i<2;i++){
		uint8_t*entry=b+30+i*11;
		put32(entry+4,ROOT_NID);
		put16(entry+8,i+1);
		entry[10]=2;
		memset(b+30+214*11+i*8,'.',i+1);
	}
	if((r=write_block(d,f,f->main)))return r;
	memset(b,0,BLOCK_BYTES);
	put16(b,0040755);
	put32(b+12,2);
	put64(b+16,BLOCK_BYTES);
	put64(b+24,2);
	put64(b+32,now);
	put64(b+40,now);
	put64(b+48,now);
	put32(b+72,1);
	put32(b+360,f->main);
	put32(b+4072,ROOT_NID);
	put32(b+4076,ROOT_NID);
	put64(b+4084,f->version);
	put32(b+4092,node+1);
	return write_block(d,f,node);
}

static int allocation_tables(mkfs_disk*d,f2_layout*f){
	uint8_t*b=f->block;
	int r;
	memset(b,0,BLOCK_BYTES);
	for(unsigned i=1;i<=ROOT_NID;i++){
		put32(b+i*9+1,i);
		put32(b+i*9+5,i==ROOT_NID?f->main+3*SEG_BLOCKS:1);
	}
	if((r=write_block(d,f,f->nat)))return r;
	memset(b,0,BLOCK_BYTES);
	for(unsigned i=0;i<6;i++){
		bool used=i==0||i==3;
		put16(b+i*74,(i<<10)|used);
		if(used)b[i*74+2]=0x80;
	}
	return write_block(d,f,f->sit);
}

static int checkpoint(mkfs_disk*d,f2_layout*f,uint32_t base,uint64_t ver){
	uint8_t*b=f->block;
	uint32_t over=6+f->main_segments/20;
	int r;
	memset(b,0,BLOCK_BYTES);
	put64(b,ver);
	put64(b+8,(uint64_t)(f->main_segments-over)*SEG_BLOCKS);
	put64(b+16,2);
	put32(b+24,4);
	put32(b+28,over);
	put32(b+32,f->main_segments-6);
	for(unsigned i=0;i<8;i++){
		put32(b+36+4*i,i<3?i+3:UINT32_MAX);
		put32(b+84+4*i,i<3?i:UINT32_MAX);
	}
	put16(b+68,1);
	put16(b+116,1);
	put32(b+132,1); /* clean unmount, six uncompressed summaries */
	put32(b+136,8);
	put32(b+140,1);
	put32(b+144,1);
	put32(b+148,1);
	put32(b+152,4);
	put32(b+156,f->sit_segments*64);
	put32(b+160,f->nat_segments*64);
	put32(b+164,BLOCK_BYTES-4);
	put32(b+4092,~crc32_update(~F2FS_MAGIC,b,4092));
	if((r=write_block(d,f,base))||(r=write_block(d,f,base+7)))return r;
	for(unsigned i=0;i<6;i++){
		memset(b,0,BLOCK_BYTES);
		if(!i||i==3)put32(b,ROOT_NID);
		b[4091]=i>=3;
		if((r=write_block(d,f,base+1+i)))return r;
	}
	return 0;
}

static int superblock(mkfs_disk*d,f2_layout*f){
	uint8_t*s=f->block+1024;
	int r;
	memset(f->block,0,BLOCK_BYTES);
	put32(s,F2FS_MAGIC);
	put16(s+4,1);
	put16(s+6,15);
	put32(s+8,__builtin_ctz(d->sector));
	put32(s+12,12-__builtin_ctz(d->sector));
	put32(s+16,12);
	put32(s+20,9);
	put32(s+24,1);
	put32(s+28,1);
	put64(s+36,f->blocks);
	put32(s+44,f->main_segments);
	put32(s+48,f->segments);
	put32(s+52,2);
	put32(s+56,2*f->sit_segments);
	put32(s+60,2*f->nat_segments);
	put32(s+64,f->ssa_segments);
	put32(s+68,f->main_segments);
	put32(s+72,SEG_BLOCKS);
	put32(s+76,SEG_BLOCKS);
	put32(s+80,f->sit);
	put32(s+84,f->nat);
	put32(s+88,f->ssa);
	put32(s+92,f->main);
	put32(s+96,ROOT_NID);
	put32(s+100,1);
	put32(s+104,2);
	memcpy(s+108,f->uuid,16);
	if((r=write_block(d,f,1)))return r;
	return write_block(d,f,0);
}

static int f2fs_format(mkfs_disk*d,uint64_t unused){
	f2_layout*f=calloc(1,sizeof(*f));
	int r;
	(void)unused;
	if(!f)return ENOMEM;
	if((r=layout(d,f))||(r=mkfs_uuid(f->uuid)))goto done;
	f->version=get32(f->uuid)|1;
	if((r=mkfs_zero(d,0,(uint64_t)f->main*BLOCK_BYTES))||
	   (r=mkfs_zero(d,(uint64_t)(f->main+4*SEG_BLOCKS)*BLOCK_BYTES,BLOCK_BYTES))||
	   (r=allocation_tables(d,f))||(r=root_directory(d,f))||
	   (r=checkpoint(d,f,SEG_BLOCKS,f->version))||
	   (r=checkpoint(d,f,2*SEG_BLOCKS,f->version-1)))goto done;
	r=superblock(d,f);
done:
	free(f);
	return r;
}

int mkfs_f2fs_main(int argc,char**argv){
	return mkfs_run(argc,argv,f2fs_format,false);
}
