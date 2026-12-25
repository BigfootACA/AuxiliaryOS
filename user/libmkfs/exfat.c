/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"internal.h"

/* little endian code units, from exfat-upcase.S */
extern const uint16_t exfat_upcase[],exfat_upcase_end[];

#define CLUSTER_BYTES 32768U
#define UPCASE_BYTES ((size_t)((const uint8_t*)exfat_upcase_end-(const uint8_t*)exfat_upcase))

static uint32_t checksum(uint32_t sum,uint8_t byte){
	return ((sum>>1)|(sum<<31))+byte;
}

static int boot_region(mkfs_disk*d,uint32_t fatlen,uint32_t heap,uint32_t count,
                       uint32_t root,uint32_t serial,uint32_t used){
	uint32_t s=d->sector,sum=0;
	uint8_t*boot=calloc(12,s);
	int r;
	if(!boot)return ENOMEM;
	memcpy(boot,"\xeb\x76\x90" "EXFAT   ",11);
	put64(boot+72,d->bytes/s);
	put32(boot+80,24);
	put32(boot+84,fatlen);
	put32(boot+88,heap);
	put32(boot+92,count);
	put32(boot+96,root);
	put32(boot+100,serial);
	put16(boot+104,0x100);
	boot[108]=__builtin_ctz(s);
	boot[109]=__builtin_ctz(CLUSTER_BYTES/s);
	boot[110]=1;
	boot[111]=0x80;
	boot[112]=(uint64_t)used*100/count;
	put16(boot+510,0xaa55);
	for(unsigned i=1;i<=8;i++)put32(boot+(i+1)*s-4,0xaa550000);
	for(unsigned i=0;i<11*s;i++)
		if(i!=106&&i!=107&&i!=112)sum=checksum(sum,boot[i]);
	for(unsigned i=11*s;i<12*s;i+=4)put32(boot+i,sum);
	r=mkfs_write(d,12*s,boot,12*s);
	if(!r)r=mkfs_write(d,0,boot,12*s);
	free(boot);
	return r;
}
int mkfs_exfat_format(mkfs_disk*d,uint64_t unused){
	uint64_t sectors=d->bytes/d->sector,max=d->bytes/CLUSTER_BYTES;
	uint64_t fatlen=div_up((max+2)*4,d->sector);
	uint32_t spc=CLUSTER_BYTES/d->sector;
	uint64_t heap=div_up(24+fatlen,spc)*spc;
	uint32_t count,bitmap_bytes,bitmap_clusters,upcase,root,used,sum=0;
	uint64_t data;
	uint8_t uuid[16],dir[96]={0},fat[4];
	uint8_t*table;
	int r;
	(void)unused;
	if(d->bytes<2*1024*1024)return ENOSPC;
	if(max>0xfffffff5U||heap>UINT32_MAX||heap>=sectors)return EFBIG;
	count=(sectors-heap)/spc;
	bitmap_bytes=div_up(count,8);
	bitmap_clusters=div_up(bitmap_bytes,CLUSTER_BYTES);
	upcase=2+bitmap_clusters;
	root=upcase+div_up(UPCASE_BYTES,CLUSTER_BYTES);
	used=root-1;
	if(used>=count)return ENOSPC;
	if((r=mkfs_uuid(uuid)))return r;
	if(!(table=malloc(UPCASE_BYTES)))return ENOMEM;
	for(unsigned i=0;i<UPCASE_BYTES/2;i++){
		put16(table+i*2,exfat_upcase[i]);
		sum=checksum(checksum(sum,table[i*2]),table[i*2+1]);
	}
	data=heap*d->sector;
	r=mkfs_zero(d,0,data+(uint64_t)used*CLUSTER_BYTES);
	if(r)goto done;
	for(uint32_t i=0;i<=root;i++){
		uint32_t next=i+1;
		if(!i)next=0xfffffff8;
		else if(i==1||i==upcase-1||i==root-1||i==root)next=UINT32_MAX;
		put32(fat,next);
		if((r=mkfs_write(d,(uint64_t)24*d->sector+i*4ULL,fat,4)))goto done;
	}
	if((r=mkfs_write(d,data+(uint64_t)bitmap_clusters*CLUSTER_BYTES,table,UPCASE_BYTES)))goto done;
	memset(table,0xff,UPCASE_BYTES);
	for(uint32_t bytes=used/8,offset=0;offset<bytes;){
		uint32_t n=bytes-offset;
		if(n>UPCASE_BYTES)n=UPCASE_BYTES;
		if((r=mkfs_write(d,data+offset,table,n)))goto done;
		offset+=n;
	}
	table[0]=(1U<<(used%8))-1;
	if((r=mkfs_write(d,data+used/8,table,1)))goto done;
	dir[0]=0x83; /* empty volume label */
	dir[32]=0x81;
	put32(dir+32+20,2);
	put64(dir+32+24,bitmap_bytes);
	dir[64]=0x82;
	put32(dir+64+4,sum);
	put32(dir+64+20,upcase);
	put64(dir+64+24,UPCASE_BYTES);
	r=mkfs_write(d,data+(uint64_t)(root-2)*CLUSTER_BYTES,dir,sizeof(dir));
	if(!r)r=boot_region(d,fatlen,heap,count,root,get32(uuid),used);
done:
	free(table);
	return r;
}
