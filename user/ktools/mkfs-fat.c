/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Create FAT12, FAT16 or FAT32 filesystems on a block device.
 */

#include"ktools.h"
#include<time.h>

#define FAT_SECTOR_BYTES 512U
#define FAT_MAX_SPC 128U
#define FAT_KIND_12_MAX 4084U
#define FAT_KIND_16_MIN 4085U
#define FAT_KIND_32_MIN 65525U
#define FAT_KIND_32_MAX 0x0fffffefU
#define FAT_BLKGETSIZE64 0x80081272U

typedef enum fat_format_kind{
	FAT_FORMAT_12=12,
	FAT_FORMAT_16=16,
	FAT_FORMAT_32=32,
}fat_format_kind;

typedef struct fat_format_layout{
	fat_format_kind kind;
	uint32_t total;
	uint32_t spf;
	uint32_t clusters;
	uint32_t root_sectors;
	uint32_t first_fat;
	uint32_t first_root;
	uint32_t first_data;
	uint16_t reserved;
	uint16_t root_entries;
	uint16_t bytes_per_sector;
	uint8_t sectors_per_cluster;
	uint8_t fats;
	uint16_t fsinfo;
	uint16_t backup;
}fat_format_layout;

static void mkfs_usage(void){
	puts("Usage: mkfs.fat [OPTION] DEVICE\n"
	     "Create a FAT12, FAT16 or FAT32 filesystem.\n\n"
	     "  -F TYPE       filesystem type: 12, 16 or 32\n"
	     "  -S BYTES      bytes per sector: 512, 1024, 2048 or 4096\n"
	     "  -s COUNT      sectors per cluster (power of two, up to 128)\n"
	     "  -n LABEL      volume label (up to 11 characters)\n"
	     "  -R COUNT      reserved sectors\n"
	     "  -r COUNT      root directory entries for FAT12/FAT16\n"
	     "  -f COUNT      number of allocation tables (default 2)\n"
	     "  -h COUNT      hidden sectors\n"
	     "  -i ID         volume ID\n"
	     "  -a            accepted for mkfs.fat option parity\n"
	     "      --help    display this help and exit\n"
	     "      --version output version information and exit");
}

static void put16(uint8_t*at,uint16_t value){
	at[0]=(uint8_t)value,at[1]=(uint8_t)(value>>8);
}

static void put32(uint8_t*at,uint32_t value){
	at[0]=(uint8_t)value,at[1]=(uint8_t)(value>>8);
	at[2]=(uint8_t)(value>>16),at[3]=(uint8_t)(value>>24);
}

static uint32_t fat_round_up(uint64_t value,uint32_t unit){
	return (uint32_t)((value+unit-1U)/unit);
}

static uint32_t default_root_entries(fat_format_kind kind){
	if(kind==FAT_FORMAT_32)return 0;
	if(kind==FAT_FORMAT_12)return 224;
	return 512;
}

static uint32_t default_reserved(fat_format_kind kind){
	return kind==FAT_FORMAT_32?32:1;
}

static bool layout_for(
	fat_format_kind kind,uint32_t total,uint16_t bps,uint8_t spc,
	uint16_t reserved,uint8_t fats,uint16_t root_entries,
	fat_format_layout*layout
){
	uint32_t spf=1,root_sectors,data,clusters,first_data,new_spf;
	uint64_t fat_bytes,entries,needed;
	unsigned iteration;
	if(!bps||!spc||!fats||!reserved||!total)return false;
	if(kind!=FAT_FORMAT_32&&!root_entries)return false;
	root_sectors=((uint32_t)root_entries*32U+bps-1U)/bps;
	for(iteration=0;iteration<32;iteration++){
		if((uint64_t)reserved+(uint64_t)fats*spf+root_sectors>=total)return false;
		data=total-(reserved+(uint32_t)fats*spf+root_sectors);
		clusters=data/spc;
		if(!clusters)return false;
		entries=(uint64_t)clusters+2U;
		if(kind==FAT_FORMAT_12)needed=(entries*3U+1U)/2U;
		else needed=entries*(kind==FAT_FORMAT_16?2U:4U);
		new_spf=fat_round_up(needed,bps);
		if(!new_spf)return false;
		if(new_spf==spf)break;
		spf=new_spf;
	}
	if(iteration==32)return false;
	if(kind==FAT_FORMAT_12&&clusters>FAT_KIND_12_MAX)return false;
	if(kind==FAT_FORMAT_16&&(clusters<FAT_KIND_16_MIN||clusters>0xffedU))return false;
	if(kind==FAT_FORMAT_32&&(clusters<FAT_KIND_32_MIN||clusters>FAT_KIND_32_MAX))return false;
	if(kind!=FAT_FORMAT_32&&spf>UINT16_MAX)return false;
	fat_bytes=(uint64_t)spf*bps;
	entries=kind==FAT_FORMAT_12?(fat_bytes*2U)/3U:
		fat_bytes/(kind==FAT_FORMAT_16?2U:4U);
	if(entries<(uint64_t)clusters+2U)return false;
	first_data=reserved+(uint32_t)fats*spf+root_sectors;
	if(first_data>=total)return false;
	memzero(layout,sizeof(*layout));
	layout->kind=kind,layout->total=total,layout->spf=spf;
	layout->clusters=clusters,layout->root_sectors=root_sectors;
	layout->first_fat=reserved,layout->first_root=reserved+(uint32_t)fats*spf;
	layout->first_data=first_data,layout->reserved=reserved;
	layout->root_entries=root_entries,layout->bytes_per_sector=bps;
	layout->sectors_per_cluster=spc,layout->fats=fats;
	if(kind==FAT_FORMAT_32){
		layout->fsinfo=reserved>1?1:0;
		layout->backup=reserved>7?6:UINT16_MAX;
	}
	return true;
}

static bool choose_layout(
	uint64_t bytes,bool type_set,fat_format_kind wanted,
	bool spc_set,unsigned requested_spc,uint16_t bps,
	bool reserved_set,uint32_t requested_reserved,
	bool root_set,uint32_t requested_root,uint8_t fats,
	fat_format_layout*layout
){
	static const fat_format_kind automatic[]={
		FAT_FORMAT_16,FAT_FORMAT_32,FAT_FORMAT_12
	};
	unsigned i;
	uint32_t total=bytes/bps;
	unsigned count=type_set?1:(unsigned)(sizeof(automatic)/sizeof(automatic[0]));
	if(!total)return false;
	for(i=0;i<count;i++){
		fat_format_kind kind=type_set?wanted:automatic[i];
		unsigned start=spc_set?requested_spc:1;
		unsigned end=spc_set?requested_spc+1:129;
		for(unsigned spc=start;spc<end;spc<<=1){
			uint16_t reserved=reserved_set?(uint16_t)requested_reserved:
				(uint16_t)default_reserved(kind);
			uint16_t roots=root_set?(uint16_t)requested_root:
				(uint16_t)default_root_entries(kind);
			if(kind==FAT_FORMAT_32&&roots)continue;
			if(layout_for(kind,total,bps,(uint8_t)spc,reserved,fats,roots,layout))
				return true;
			if(spc_set)break;
		}
	}
	return false;
}

static int write_at(int fd,const void*data,size_t length,uint64_t offset){
	const uint8_t*bytes=data;
	while(length){
		ssize_t written=pwrite(fd,bytes,length,(off_t)offset);
		if(written<0){
			if(errno==EINTR)continue;
			return -1;
		}
		if(!written){errno=EIO;return -1;}
		bytes+=written,length-=(size_t)written,offset+=(uint64_t)written;
	}
	return 0;
}

static __attribute__((noinline)) int write_zeros(
	int fd,uint64_t offset,uint64_t length
){
	uint8_t zeros[2048];
	memzero(zeros,sizeof(zeros));
	while(length){
		size_t part=length>sizeof(zeros)?sizeof(zeros):(size_t)length;
		if(write_at(fd,zeros,part,offset)<0)return -1;
		offset+=part,length-=part;
	}
	return 0;
}

static bool label_bytes(const char*label,uint8_t output[11]){
	size_t length;
	memset(output,' ',11);
	if(!label||!label[0]){
		memcpy(output,"NO NAME    ",11);
		return true;
	}
	length=strlen(label);
	if(length>11){errno=ENAMETOOLONG;return false;}
	for(size_t i=0;i<length;i++){
		unsigned char c=(unsigned char)label[i];
		if(c<0x20||c>=0x80||strchr("\"*+,./:;<=>?[\\]|",c)){
			errno=EINVAL;
			return false;
		}
	}
	if(label[length-1]==' '){errno=EINVAL;return false;}
	memcpy(output,label,length);
	return true;
}

static void build_boot(
	const fat_format_layout*layout,const uint8_t label[11],
	uint32_t volume_id,uint32_t hidden,uint8_t*boot
){
	memzero(boot,layout->bytes_per_sector);
	if(layout->kind==FAT_FORMAT_32){
		boot[0]=0xeb,boot[1]=0x58,boot[2]=0x90;
	}else{
		boot[0]=0xeb,boot[1]=0x3c,boot[2]=0x90;
	}
	memcpy(boot+3,"AUXOS   ",8);
	put16(boot+11,layout->bytes_per_sector);
	boot[13]=layout->sectors_per_cluster;
	put16(boot+14,layout->reserved);
	boot[16]=layout->fats;
	put16(boot+17,layout->root_entries);
	if(layout->total<=UINT16_MAX)put16(boot+19,(uint16_t)layout->total);
	else put32(boot+32,layout->total);
	boot[21]=0xf8;
	put16(boot+24,63);
	put16(boot+26,255);
	put32(boot+28,hidden);
	if(layout->kind==FAT_FORMAT_32){
		put32(boot+36,layout->spf);
		put16(boot+40,0);
		put16(boot+42,0);
		put32(boot+44,2);
		put16(boot+48,layout->fsinfo);
		put16(boot+50,layout->backup);
		boot[64]=0x80;
		boot[66]=0x29;
		put32(boot+67,volume_id);
		memcpy(boot+71,label,11);
		memcpy(boot+82,"FAT32   ",8);
	}else{
		put16(boot+22,(uint16_t)layout->spf);
		boot[36]=0x80;
		boot[38]=0x29;
		put32(boot+39,volume_id);
		memcpy(boot+43,label,11);
		memcpy(
			boot+54,layout->kind==FAT_FORMAT_12?"FAT12   ":"FAT16   ",8
		);
	}
	boot[510]=0x55,boot[511]=0xaa;
	boot[layout->bytes_per_sector-2]=0x55;
	boot[layout->bytes_per_sector-1]=0xaa;
}

static void build_fsinfo(const fat_format_layout*layout,uint8_t*info){
	memzero(info,FAT_SECTOR_BYTES);
	put32(info,0x41615252U);
	put32(info+484,0x61417272U);
	put32(info+488,layout->clusters-1U);
	put32(info+492,3);
	put32(info+508,0xaa550000U);
}

static int write_fat(int fd,const fat_format_layout*layout,unsigned copy){
	uint64_t offset=((uint64_t)layout->first_fat+(uint64_t)copy*layout->spf)*
		layout->bytes_per_sector;
	uint8_t header[12];
	size_t length;
	memzero(header,sizeof(header));
	if(layout->kind==FAT_FORMAT_12){
		header[0]=0xf8,header[1]=0xff,header[2]=0xff;
		length=3;
	}else if(layout->kind==FAT_FORMAT_16){
		header[0]=0xf8,header[1]=0xff,header[2]=0xff,header[3]=0xff;
		length=4;
	}else{
		put32(header,0x0ffffff8U);
		put32(header+4,0x0fffffffU);
		put32(header+8,0x0fffffffU);
		length=12;
	}
	if(write_zeros(fd,offset,(uint64_t)layout->spf*layout->bytes_per_sector)<0)
		return -1;
	return write_at(fd,header,length,offset);
}

static int write_root(
	int fd,const fat_format_layout*layout,const uint8_t label[11],
	bool have_label
){
	uint64_t offset,size;
	uint8_t entry[32];
	if(layout->kind==FAT_FORMAT_32){
		offset=((uint64_t)layout->first_data+
			(2U-2U)*layout->sectors_per_cluster)*layout->bytes_per_sector;
		size=(uint64_t)layout->sectors_per_cluster*layout->bytes_per_sector;
	}else{
		offset=(uint64_t)layout->first_root*layout->bytes_per_sector;
		size=(uint64_t)layout->root_sectors*layout->bytes_per_sector;
	}
	if(write_zeros(fd,offset,size)<0)return -1;
	if(!have_label)return 0;
	memzero(entry,sizeof(entry));
	memcpy(entry,label,11);
	entry[11]=0x08;
	return write_at(fd,entry,sizeof(entry),offset);
}

static int open_size(const char*path,uint64_t*bytes){
	struct stat st;
	uint64_t size;
	int fd=open(path,O_RDWR|O_CLOEXEC);
	if(fd<0)return -1;
	if(fstat(fd,&st)<0)goto fail;
	if(S_ISBLK(st.st_mode)){
		if(ioctl(fd,FAT_BLKGETSIZE64,&size)<0)goto fail;
	}else size=(uint64_t)st.st_size;
	if(!size){errno=ENOSPC;goto fail;}
	*bytes=size;
	return fd;
fail:
	{
		int error=errno;
		close(fd);
		errno=error;
	}
	return -1;
}

int mkfs_fat_main(int argc,char**argv){
	enum{OPTION_HELP=0x100,OPTION_VERSION};
	static const struct option options[]={
		{"help",no_argument,NULL,OPTION_HELP},
		{"version",no_argument,NULL,OPTION_VERSION},
		{NULL,0,NULL,0},
	};
	const char*label=NULL;
	uint64_t bytes=0,value=0;
	uint32_t hidden=0,volume_id=0;
	uint32_t requested_reserved=0,requested_root=0;
	fat_format_layout layout;
	fat_format_kind wanted=FAT_FORMAT_16;
	bool type_set=false,spc_set=false,reserved_set=false,root_set=false;
	unsigned requested_spc=1;
	uint16_t bps=FAT_SECTOR_BYTES;
	uint8_t fats=2,label_data[11];
	uint8_t*boot=NULL,info[FAT_SECTOR_BYTES];
	int option,fd,status=1;
	optind=0;
	while((option=getopt_long(argc,argv,"aF:S:s:n:R:r:f:h:i:vV",options,NULL))>=0)
		switch(option){
		case 'a':break;
		case 'F':
			if(!strcmp(optarg,"12"))wanted=FAT_FORMAT_12;
			else if(!strcmp(optarg,"16"))wanted=FAT_FORMAT_16;
			else if(!strcmp(optarg,"32"))wanted=FAT_FORMAT_32;
			else{
				ktool_error("invalid filesystem type '%s'",optarg);
				return 1;
			}
			type_set=true;
			break;
		case 'S':
			if(!ktool_parse_u64(optarg,&value,10)||
			   (value!=512&&value!=1024&&value!=2048&&value!=4096)){
				ktool_error("invalid bytes per sector '%s'",optarg);
				return 1;
			}
			bps=(uint16_t)value;
			break;
		case 's':
			if(!ktool_parse_u64(optarg,&value,10)||!value||value>FAT_MAX_SPC||
			   (value&(value-1))){
				ktool_error("invalid sectors per cluster '%s'",optarg);
				return 1;
			}
			requested_spc=(unsigned)value,spc_set=true;
			break;
		case 'n':label=optarg;break;
		case 'R':
			if(!ktool_parse_u64(optarg,&value,10)||!value||value>UINT16_MAX){
				ktool_error("invalid reserved sector count '%s'",optarg);
				return 1;
			}
			requested_reserved=(uint32_t)value,reserved_set=true;
			break;
		case 'r':
			if(!ktool_parse_u64(optarg,&value,10)||value>UINT16_MAX){
				ktool_error("invalid root entry count '%s'",optarg);
				return 1;
			}
			requested_root=(uint32_t)value,root_set=true;
			break;
		case 'f':
			if(!ktool_parse_u64(optarg,&value,10)||!value||value>4){
				ktool_error("invalid FAT count '%s'",optarg);
				return 1;
			}
			fats=(uint8_t)value;
			break;
		case 'h':
			if(!ktool_parse_u64(optarg,&value,10)||value>UINT32_MAX){
				ktool_error("invalid hidden sector count '%s'",optarg);
				return 1;
			}
			hidden=(uint32_t)value;
			break;
		case 'i':
			if(!ktool_parse_u64(optarg,&value,0)||value>UINT32_MAX){
				ktool_error("invalid volume ID '%s'",optarg);
				return 1;
			}
			volume_id=(uint32_t)value;
			break;
		case 'v':break;
		case 'V':case OPTION_VERSION:
			puts("mkfs.fat (ktools) 1.0");return 0;
		case OPTION_HELP:
			mkfs_usage();return 0;
		default:mkfs_usage();return 1;
		}
	if(argc-optind!=1){mkfs_usage();return 1;}
	if(geteuid()!=0){
		errno=EPERM;
		ktool_perror("mkfs.fat");
		return 1;
	}
	if(!label_bytes(label,label_data))return 1;
	if((fd=open_size(argv[optind],&bytes))<0){
		ktool_perror(argv[optind]);
		return 1;
	}
	if(!choose_layout(
		bytes,type_set,wanted,spc_set,requested_spc,bps,
		reserved_set,requested_reserved,root_set,requested_root,fats,&layout
	)){
		ktool_error("volume is too small or too large for the requested FAT type");
		goto out;
	}
	if(!volume_id)volume_id=(uint32_t)time(NULL)^layout.total;
	boot=malloc(bps);
	if(!boot){
		ktool_error("out of memory");
		goto out;
	}
	build_boot(&layout,label_data,volume_id,hidden,boot);
	if(write_zeros(fd,0,(uint64_t)layout.reserved*bps)<0)goto write_fail;
	if(write_at(fd,boot,bps,0)<0)goto write_fail;
	if(layout.kind==FAT_FORMAT_32&&layout.fsinfo){
		build_fsinfo(&layout,info);
		if(write_at(fd,info,sizeof(info),(uint64_t)layout.fsinfo*bps)<0)
			goto write_fail;
		if(layout.backup!=UINT16_MAX){
			if(write_at(fd,boot,bps,(uint64_t)layout.backup*bps)<0)goto write_fail;
			if(layout.fsinfo+layout.backup<layout.reserved&&
			   write_at(fd,info,sizeof(info),
				(uint64_t)(layout.backup+layout.fsinfo)*bps)<0)
				goto write_fail;
		}
	}
	for(unsigned copy=0;copy<layout.fats;copy++)
		if(write_fat(fd,&layout,copy)<0)goto write_fail;
	if(write_root(fd,&layout,label_data,label&&label[0])<0)goto write_fail;
	if(fsync(fd)<0)goto write_fail;
	printf(
		"mkfs.fat: FAT%u, %u bytes/sector, %u sectors/cluster, "
		"%u clusters\n",
		(unsigned)layout.kind,layout.bytes_per_sector,
		layout.sectors_per_cluster,layout.clusters
	);
	status=0;
	goto out;
write_fail:
	ktool_perror(argv[optind]);
out:
	free(boot);
	close(fd);
	return status;
}
