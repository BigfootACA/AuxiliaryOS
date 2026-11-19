/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"mkfs.h"
#include<time.h>

#define EXT4_MAGIC 0xef53U
#define EXT4_FEATURE_INCOMPAT_FILETYPE 2U
#define EXT4_FEATURE_RO_COMPAT_SPARSE_SUPER 1U
#define EXT4_FEATURE_RO_COMPAT_LARGE_FILE 2U
#define EXT4_BLOCK 4096U
#define EXT4_GROUP 32768U
#define EXT4_DESC 32U

static int ext4_group(mkfs_disk*d,uint64_t blocks,uint32_t groups,uint32_t first,
                      uint32_t inodes,uint32_t inodes_per,uint32_t desc){
	uint8_t*buf=calloc(1,EXT4_DESC*groups),*bitmap=calloc(1,EXT4_BLOCK);
	int r=0;
	(void)blocks;
	if(!buf||!bitmap){r=ENOMEM;goto done;}
	for(uint32_t g=0;g<groups;g++){
		uint64_t base=(uint64_t)first+g*EXT4_GROUP;
		uint32_t used=base+(g?12:13);
		put32(buf+g*desc,base+2);
		put32(buf+g*desc+4,base+3);
		put32(buf+g*desc+8,base+4);
		uint32_t group_blocks=(uint32_t)MIN((uint64_t)EXT4_GROUP,blocks-base);
		put32(buf+g*desc+12,group_blocks-(used-base));
		put16(buf+g*desc+14,g?inodes_per:inodes-10);
		put16(buf+g*desc+16,g?0:1);
		put16(buf+g*desc+28,g?0:inodes_per-inodes);
		memset(bitmap,0xff,EXT4_BLOCK);
		for(uint32_t i=12;i<(g?EXT4_GROUP:group_blocks);i++)
			if(!g&&i==36)continue;
			else bitmap[i/8]&=~(1U<<(i&7));
		r=mkfs_write(d,(base+2)*EXT4_BLOCK,bitmap,EXT4_BLOCK); if(r)break;
		memset(bitmap,0,EXT4_BLOCK);
		for(uint32_t i=0;i<10;i++)bitmap[i/8]|=1U<<(i&7);
		for(uint32_t i=inodes;i<EXT4_BLOCK*8;i++)bitmap[i/8]|=1U<<(i&7);
		r=mkfs_write(d,(base+3)*EXT4_BLOCK,bitmap,EXT4_BLOCK); if(r)break;
	}
	if(!r)r=mkfs_write(d,(uint64_t)(first+1)*EXT4_BLOCK,buf,EXT4_DESC*groups);
done:
	free(bitmap);free(buf);return r;
}

static int ext4_format(mkfs_disk*d,uint64_t blocks_arg){
	uint64_t blocks=d->bytes/EXT4_BLOCK;
		uint32_t groups,first=0,inodes,desc;
	uint8_t*s=calloc(1,EXT4_BLOCK);
	uint8_t uuid[16];
	int r;
	if(!s)return ENOMEM;
	if(d->sector!=512&&d->sector!=4096){r=EINVAL;goto done;}
	if(blocks<1024||blocks>UINT32_MAX){r=ENOSPC;goto done;}
	if(blocks_arg){if(blocks_arg>blocks) {r=ERANGE;goto done;} blocks=blocks_arg;}
	groups=div_up(blocks-1,EXT4_GROUP);
	inodes=256;
	desc=groups*EXT4_DESC;
	if(desc>EXT4_BLOCK*2){r=EFBIG;goto done;}
	if((r=mkfs_uuid(uuid)))goto done;
	put32(s+0,inodes); put32(s+4,blocks); put32(s+8,blocks/50);
	put32(s+12,blocks-(groups*12+1)); put32(s+16,inodes-10);
	put32(s+20,0);put32(s+24,2);put32(s+28,2);
	put32(s+32,EXT4_GROUP);put32(s+36,EXT4_GROUP);
	put32(s+40,inodes);put32(s+44,time(NULL));put16(s+54,0xffff);
	put16(s+56,EXT4_MAGIC);put16(s+58,1);put16(s+60,1);
	put32(s+76,1);put32(s+84,11);put16(s+88,128);put16(s+90,0);put32(s+92,0);
	put32(s+96,EXT4_FEATURE_INCOMPAT_FILETYPE);
	put32(s+100,EXT4_FEATURE_RO_COMPAT_SPARSE_SUPER|EXT4_FEATURE_RO_COMPAT_LARGE_FILE);
	memcpy(s+104,uuid,16);
	put32(s+0xfc,0);
	if((r=mkfs_zero(d,0,(uint64_t)blocks*EXT4_BLOCK)))goto done;
	if((r=mkfs_write(d,1024,s,1024)))goto done;
	r=ext4_group(d,blocks,groups,first,inodes,inodes,EXT4_DESC);
	if(!r)r=mkfs_write(d,1024,s,1024);
	if(!r){
		uint8_t inode[128]={0},*dir=calloc(1,EXT4_BLOCK);
		if(!dir){r=ENOMEM;goto done;}
		put16(inode,0x41ed); put32(inode+4,EXT4_BLOCK); put16(inode+26,2);
		put32(inode+28,8); put32(inode+40,36);
		put32(inode+8,time(NULL)); put32(inode+12,time(NULL)); put32(inode+16,time(NULL));
		put16(dir,2); put16(dir+4,12); dir[6]=1; dir[7]=2; dir[8]='.';
		put16(dir+12,2); put16(dir+16,EXT4_BLOCK-12); dir[18]=2; dir[19]=2; dir[20]='.'; dir[21]='.';
		r=mkfs_write(d,4*EXT4_BLOCK+128,inode,sizeof(inode));
		if(!r)r=mkfs_write(d,36*EXT4_BLOCK,dir,EXT4_BLOCK);
		free(dir);
	}
done:free(s);return r;
}

int mkfs_ext4_main(int argc,char**argv){return mkfs_run(argc,argv,ext4_format,true);}
