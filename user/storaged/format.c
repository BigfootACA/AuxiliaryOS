/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * A filesystem on a device that has none. The kernel's FAT driver reads
 * the layout the boot sector describes, so this writes that layout: a boot
 * sector, the allocation tables it points at, and an empty root directory.
 */

#include"storaged-private.h"
#include<ctype.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<unistd.h>

#define FAT_SECTOR_SIZE 512
#define FAT_SECTORS_PER_CLUSTER_MIN 1
#define FAT_MAX_SECTORS_PER_CLUSTER 128
#define FAT_CLUSTERS_16_MIN 4085U
#define FAT_CLUSTERS_32_MIN 65525U
#define FAT_CLUSTERS_32_MAX 0x0fffffeFU
#define FAT_ZERO_CHUNK 512U
#define FAT_COUNT 2U

typedef struct fat_layout{
	uint32_t total_sectors;
	uint16_t reserved;
	uint8_t fats;
	uint16_t root_entries;
	uint8_t spc;
	uint32_t spf;
	uint32_t clusters;
	uint32_t root_sectors;
	uint32_t first_fat;
	uint32_t first_root;
	uint32_t first_data;
	bool fat32;
}fat_layout;

static void fat_put_le16(uint8_t*at,uint16_t value){
	at[0]=(uint8_t)value;
	at[1]=(uint8_t)(value>>8);
}

static void fat_put_le32(uint8_t*at,uint32_t value){
	at[0]=(uint8_t)value;
	at[1]=(uint8_t)(value>>8);
	at[2]=(uint8_t)(value>>16);
	at[3]=(uint8_t)(value>>24);
}

static uint32_t fat_div_round_up(uint64_t value,uint32_t divisor){
	return (uint32_t)((value+divisor-1U)/divisor);
}

/* Choose a table size that matches the clusters left after reserving it. */
static uint32_t fat_layout_clusters(uint32_t total,uint32_t reserved,
	uint32_t root_sectors,uint32_t spc,uint32_t entry_size,uint32_t*spf){
	uint64_t fixed=(uint64_t)reserved+root_sectors;
	uint32_t low=1,high;
	if(fixed>=total)return 0;
	high=(uint32_t)(((uint64_t)total-fixed)/FAT_COUNT);
	if(!high)return 0;
	while(low<high){
		uint32_t mid=low+(high-low)/2U;
		uint32_t clusters=(uint32_t)(((uint64_t)total-fixed-
			(uint64_t)FAT_COUNT*mid)/spc);
		uint32_t need=fat_div_round_up(((uint64_t)clusters+2U)*entry_size,
					       FAT_SECTOR_SIZE);
		if(mid>=need)high=mid;
		else low=mid+1U;
	}
	*spf=low;
	return (uint32_t)(((uint64_t)total-fixed-
		(uint64_t)FAT_COUNT*low)/spc);
}

/*
 * The size of the volume decides which kind it is, the way the driver
 * decides when it reads it back: many small clusters make FAT12, more make
 * FAT16, and a large volume with wide clusters makes FAT32.
 */
/* The smallest cluster size that gives the volume the kind it should have. */
static int fat_choose_layout(fat_layout*layout,uint64_t bytes){
	uint64_t total64=bytes/FAT_SECTOR_SIZE;
	uint32_t total;
	if(!total64){errno=EINVAL;return -1;}
	if(total64>UINT32_MAX){errno=EFBIG;return -1;}
	total=(uint32_t)total64;
	for(uint32_t spc=1;spc<=FAT_MAX_SECTORS_PER_CLUSTER;spc*=2){
		uint32_t reserved=32,clusters,spf;
		clusters=fat_layout_clusters(total,reserved,0,spc,4,&spf);
		if(clusters<FAT_CLUSTERS_32_MIN||clusters>FAT_CLUSTERS_32_MAX)continue;
		layout->total_sectors=total;
		layout->reserved=(uint16_t)reserved;
		layout->fats=FAT_COUNT;
		layout->root_entries=0;
		layout->spc=(uint8_t)spc;
		layout->spf=spf;
		layout->clusters=clusters;
		layout->root_sectors=0;
		layout->first_fat=reserved;
		layout->first_root=reserved+FAT_COUNT*spf;
		layout->first_data=layout->first_root;
		layout->fat32=true;
		return 0;
	}
	/* Too small for FAT32: FAT16 with a fixed root directory. */
	for(uint32_t spc=1;spc<=FAT_MAX_SECTORS_PER_CLUSTER;spc*=2){
		uint32_t reserved=1,root_sectors=32,clusters,spf;
		clusters=fat_layout_clusters(total,reserved,root_sectors,spc,2,&spf);
		if(clusters<FAT_CLUSTERS_16_MIN||clusters>=FAT_CLUSTERS_32_MIN)continue;
		layout->total_sectors=total;
		layout->reserved=(uint16_t)reserved;
		layout->fats=FAT_COUNT;
		layout->root_entries=512;
		layout->spc=(uint8_t)spc;
		layout->spf=spf;
		layout->clusters=clusters;
		layout->root_sectors=root_sectors;
		layout->first_fat=reserved;
		layout->first_root=reserved+FAT_COUNT*spf;
		layout->first_data=layout->first_root+root_sectors;
		layout->fat32=false;
		return 0;
	}
	errno=ENOSPC;
	return -1;
}

/*
 * The label as the eleven bytes a FAT directory entry holds. The driver
 * writes the label as it is and refuses the names it cannot write, so the
 * same names are refused here: a label that the driver would not accept
 * is a label that could not be read back.
 */
static int fat_label_bytes(const char*label,uint8_t out[11]){
	size_t length;
	memset(out,' ',11);
	if(!label||!label[0]){
		memcpy(out,"NO NAME    ",11);
		return 0;
	}
	length=strlen(label);
	if(length>11){errno=ENAMETOOLONG;return -1;}
	for(size_t i=0;i<length;i++){
		unsigned char c=(unsigned char)label[i];
		if(c>=0x80||c<0x20||strchr("\"*+,./:;<=>?[\\]|",c)){
			errno=EINVAL;
			return -1;
		}
	}
	if(label[length-1]==' '){errno=EINVAL;return -1;}
	memcpy(out,label,length);
	return 0;
}

static int fat_write_at(int fd,const void*data,size_t size,uint64_t offset){
	const uint8_t*at=data;
	while(size){
		ssize_t written=pwrite(fd,at,size,(off_t)offset);
		if(written<0){
			if(errno==EINTR)continue;
			return -1;
		}
		if(!written){errno=EIO;return -1;}
		at+=written,size-=(size_t)written,offset+=(uint64_t)written;
	}
	return 0;
}

static __attribute__((noinline)) int fat_write_zeros(
	int fd,uint64_t offset,uint64_t bytes
){
	uint8_t zeros[FAT_ZERO_CHUNK];
	memset(zeros,0,sizeof(zeros));
	while(bytes){
		size_t chunk=bytes>sizeof(zeros)?sizeof(zeros):(size_t)bytes;
		if(fat_write_at(fd,zeros,chunk,offset)<0)return -1;
		offset+=chunk,bytes-=chunk;
	}
	return 0;
}

/* The boot sector, the way the driver reads it back. */
static int fat_build_boot(
	const fat_layout*layout,const uint8_t encoded[11],uint8_t*boot
){
	uint32_t id=0;
	memset(boot,0,FAT_SECTOR_SIZE);
	boot[0]=0xeb,boot[1]=0x58,boot[2]=0x90;
	fat_put_le16(boot+11,FAT_SECTOR_SIZE);
	boot[13]=layout->spc;
	fat_put_le16(boot+14,layout->reserved);
	boot[16]=layout->fats;
	fat_put_le16(boot+17,layout->root_entries);
	if(layout->total_sectors<=0xffffU)fat_put_le16(boot+19,(uint16_t)layout->total_sectors);
	else fat_put_le32(boot+32,layout->total_sectors);
	boot[21]=0xf8;
	fat_put_le16(boot+24,63);
	fat_put_le16(boot+26,255);
	fat_put_le32(boot+28,0);
	if(!layout->fat32){
		fat_put_le16(boot+22,(uint16_t)layout->spf);
	}else{
		fat_put_le32(boot+36,layout->spf);
		fat_put_le16(boot+40,0);
		fat_put_le16(boot+42,0);
		fat_put_le32(boot+44,2);
		fat_put_le16(boot+48,1);
		fat_put_le16(boot+50,6);
	}
	{
		const char*at=(encoded[0]&&encoded[0]!=' ')?(const char*)encoded:"AUXIL";
		for(unsigned i=0;i<4U&&at[i];i++)
			id=(id<<8)|(uint32_t)(unsigned char)at[i];
	}
	/*
	 * The label and the serial are written where the driver looks for
	 * them. The two kinds of FAT keep them in different places, and the
	 * driver reads the label of a volume from there when the root
	 * directory holds none.
	 */
	if(layout->fat32){
		boot[64]=0x80;
		boot[66]=0x29;
		fat_put_le32(boot+67,id?(id^layout->total_sectors):1U);
		memcpy(boot+71,encoded,11);
		memcpy(boot+82,"FAT32   ",8);
	}else{
		boot[38]=0x29;
		fat_put_le32(boot+39,id?(id^layout->total_sectors):1U);
		memcpy(boot+43,encoded,11);
		memcpy(boot+54,"FAT16   ",8);
	}
	boot[510]=0x55,boot[511]=0xaa;
	return 0;
}

/* One directory entry: the name, what it is, and where it starts. */
static void fat_build_entry(
	uint8_t*out,const char*name,uint8_t attr,uint16_t cluster
){
	memset(out,' ',11);
	memcpy(out,name,strlen(name)>11?11:strlen(name));
	out[11]=attr;
	fat_put_le16(out+20,(uint16_t)(cluster>>16));
	fat_put_le16(out+26,(uint16_t)(cluster&0xffff));
}

int storaged_format_fat(int fd,uint64_t bytes,const char*label){
	fat_layout layout;
	uint8_t boot[FAT_SECTOR_SIZE];
	uint8_t fat_sector[FAT_SECTOR_SIZE];
	uint8_t root[FAT_SECTOR_SIZE];
	uint8_t encoded[11];
	size_t slot=0;
	int result=-1;
	if(fd<0){errno=EINVAL;return -1;}
	if(fat_choose_layout(&layout,bytes)<0)return -1;
	if(fat_label_bytes(label,encoded)<0)return -1;
	fat_build_boot(&layout,encoded,boot);
	if(fat_write_at(fd,boot,sizeof(boot),0)<0)goto done;
	if(layout.fat32){
		uint8_t info[FAT_SECTOR_SIZE];
		memset(info,0,sizeof(info));
		fat_put_le32(info,0x41615252);
		fat_put_le32(info+484,0x61417272);
		fat_put_le32(info+488,layout.clusters-1);
		fat_put_le32(info+492,3);
		fat_put_le32(info+508,0xaa550000);
		if(fat_write_at(fd,info,sizeof(info),(uint64_t)FAT_SECTOR_SIZE)<0)goto done;
		if(fat_write_at(fd,boot,sizeof(boot),(uint64_t)6*FAT_SECTOR_SIZE)<0)goto done;
	}
	/* The allocation tables: the reserved entries and an empty root chain. */
	memset(fat_sector,0,sizeof(fat_sector));
	if(layout.fat32){
		fat_put_le32(fat_sector,0x0ffffff8);
		fat_put_le32(fat_sector+4,0x0fffffff);
		fat_put_le32(fat_sector+8,0x0fffffff);
	}else{
		fat_put_le16(fat_sector,0xfff8);
		fat_put_le16(fat_sector+2,0xffff);
	}
	for(uint32_t index=0;index<layout.fats;index++){
		uint64_t offset=(uint64_t)(layout.first_fat+(uint32_t)index*layout.spf)*
			FAT_SECTOR_SIZE;
		if(fat_write_at(fd,fat_sector,sizeof(fat_sector),offset)<0)goto done;
		if(layout.spf>1U&&
		   fat_write_zeros(
			fd,offset+FAT_SECTOR_SIZE,
			(uint64_t)(layout.spf-1U)*FAT_SECTOR_SIZE
		   )<0)goto done;
	}
	/*
	 * The root directory: the volume label, and the two entries it needs.
	 * It is written where the driver reads it from: the fixed directory
	 * that follows the tables for FAT16, the root cluster for FAT32.
	 * The label is the first entry, and the driver looks for it there.
	 */
	memset(root,0,sizeof(root));
	if(label&&label[0]){
		memcpy(root,encoded,11);
		root[11]=0x08;
		slot=1;
	}
	if(layout.fat32){
		fat_build_entry(root+slot*32,".          ",0x10,2);
		fat_build_entry(root+(slot+1U)*32,"..         ",0x10,0);
	}
	if(fat_write_at(
		fd,root,sizeof(root),
		(uint64_t)layout.first_root*FAT_SECTOR_SIZE
	)<0)goto done;
	/* What is left of the root holds no entries of its own. */
	if(layout.fat32){
		if(layout.spc>1U&&fat_write_zeros(
			fd,(uint64_t)(layout.first_root+1U)*FAT_SECTOR_SIZE,
			(uint64_t)(layout.spc-1U)*FAT_SECTOR_SIZE
		)<0)goto done;
	}else if(layout.root_sectors>1U&&fat_write_zeros(
		fd,(uint64_t)(layout.first_root+1U)*FAT_SECTOR_SIZE,
		(uint64_t)(layout.root_sectors-1U)*FAT_SECTOR_SIZE
	)<0)goto done;
	result=0;
done:
	return result;
}

int storaged_format_size_supported(uint64_t bytes,bool*fat32){
	fat_layout layout;
	if(fat_choose_layout(&layout,bytes)<0)return -1;
	if(fat32)*fat32=layout.fat32;
	return 0;
}
