/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"block-common.h"

typedef struct blkid_data{
	char device[KTOOL_PATH_MAX];
	char type[32];
	char uuid[65];
	char label[65];
	char version[32];
}blkid_data;

static void blkid_usage(void){
	puts("Usage: blkid [OPTION]... [DEVICE]...\n"
	     "Locate or print block device attributes.\n\n"
	     "  -o, --output FORMAT    full, value, device, export or udev\n"
	     "  -s, --match-tag TAG    print only TAG (UUID, LABEL, TYPE or VERSION)\n"
	     "  -t, --tag TOKEN        find devices matching TAG=VALUE\n"
	     "  -L, --label LABEL      find a device by filesystem label\n"
	     "  -U, --uuid UUID        find a device by filesystem UUID\n"
	     "  -p, --probe            probe directly (the default)\n"
	     "  -c, --cache FILE       use FILE as cache (accepted and ignored)\n"
	     "      --sysroot DIR      scan block nodes below DIR/dev\n"
	     "  -h, --help             display this help\n"
	     "  -V, --version          display version information");
}

static uint16_t le16(const void*data){
	const uint8_t*p=data;
	return (uint16_t)p[0]|(uint16_t)p[1]<<8;
}

static uint32_t le32(const void*data){
	const uint8_t*p=data;
	return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}

static int read_at(int fd,uint64_t offset,void*buffer,size_t size){
	size_t done=0;
	if(offset>(uint64_t)INT64_MAX||(uint64_t)(off_t)offset!=offset){
		errno=EOVERFLOW;
		return -1;
	}
	if(lseek(fd,(off_t)offset,SEEK_SET)<0)return -1;
	while(done<size){
		ssize_t got=read(fd,(char*)buffer+done,size-done);
		if(got<0&&errno==EINTR)continue;
		if(got<0)return -1;
		if(!got)return 0;
		done+=(size_t)got;
	}
	return 1;
}

static void copy_text(
	char*out,size_t capacity,const void*source,size_t length
){
	const uint8_t*text=source;
	size_t used=0;
	if(!capacity)return;
	for(size_t i=0;i<length&&used+1<capacity;i++){
		uint8_t byte=text[i];
		if(!byte)break;
		out[used++]=byte>=0x20&&byte<0x7f?(char)byte:'?';
	}
	while(used&&out[used-1]==' ')used--;
	out[used]=0;
}

static void copy_exfat_label(
	char*out,size_t capacity,const uint16_t*label,size_t count
){
	size_t used=0;
	if(!capacity)return;
	for(size_t i=0;i<count&&used+1<capacity&&label[i];i++)
		out[used++]=label[i]>=0x20&&label[i]<0x7f?(char)label[i]:'?';
	while(used&&out[used-1]==' ')used--;
	out[used]=0;
}

static void format_uuid(char*out,size_t size,const uint8_t*uuid){
	snprintf(out,size,"%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
		uuid[0],uuid[1],uuid[2],uuid[3],uuid[4],uuid[5],uuid[6],uuid[7],
		uuid[8],uuid[9],uuid[10],uuid[11],uuid[12],uuid[13],uuid[14],uuid[15]);
}

static int probe_ext(int fd,blkid_data*data){
	uint8_t super[1024];
	uint32_t compat,incompat;
	int r;
	if((r=read_at(fd,1024,super,sizeof(super)))!=1)return r;
	if(le16(super+56)!=0xef53)return 0;
	compat=le32(super+92),incompat=le32(super+96);
	if((incompat&(0x40U|0x80U|0x100U|0x200U|0x400U|0x1000U|0x8000U|0x10000U|0x20000U))||
	   (compat&0x0200U))strlcpy(data->type,"ext4",sizeof(data->type));
	else if(compat&0x0004U)strlcpy(data->type,"ext3",sizeof(data->type));
	else strlcpy(data->type,"ext2",sizeof(data->type));
	if(le32(super+76)>=1)strlcpy(data->version,"1.0",sizeof(data->version));
	format_uuid(data->uuid,sizeof(data->uuid),super+104);
	copy_text(data->label,sizeof(data->label),super+120,16);
	return 1;
}

static int probe_fat(int fd,blkid_data*data){
	uint8_t boot[512];
	unsigned label_offset,signature_offset,serial;
	int r;
	if((r=read_at(fd,0,boot,sizeof(boot)))!=1)return r;
	if(boot[510]!=0x55||boot[511]!=0xaa)return 0;
	if(!memcmp(boot+3,"EXFAT   ",8)){
		uint16_t label[11];
		strlcpy(data->type,"exfat",sizeof(data->type));
		serial=le32(boot+100);
		snprintf(data->uuid,sizeof(data->uuid),"%04X-%04X",serial>>16,serial&0xffff);
		if((r=read_at(fd,96,label,sizeof(label)))!=1)return r;
		copy_exfat_label(data->label,sizeof(data->label),label,11);
		return 1;
	}
	if(!memcmp(boot+54,"FAT12   ",8))strlcpy(data->type,"vfat",sizeof(data->type)),strlcpy(data->version,"FAT12",sizeof(data->version));
	else if(!memcmp(boot+54,"FAT16   ",8))strlcpy(data->type,"vfat",sizeof(data->type)),strlcpy(data->version,"FAT16",sizeof(data->version));
	else if(!memcmp(boot+82,"FAT32   ",8))strlcpy(data->type,"vfat",sizeof(data->type)),strlcpy(data->version,"FAT32",sizeof(data->version));
	else return 0;
	label_offset=le16(boot+16)>=32?71:43;
	signature_offset=le16(boot+16)>=32?66:38;
	serial=le32(boot+67);
	snprintf(data->uuid,sizeof(data->uuid),"%04X-%04X",serial>>16,serial&0xffff);
	if(boot[signature_offset]==0x29)
		copy_text(data->label,sizeof(data->label),boot+label_offset,11);
	return 1;
}

static int probe_iso9660(int fd,blkid_data*data){
	uint8_t sector[64];
	int r;
	if((r=read_at(fd,32768,sector,sizeof(sector)))!=1)return r;
	if(memcmp(sector+1,"CD001",5))return 0;
	strlcpy(data->type,"iso9660",sizeof(data->type));
	copy_text(data->label,sizeof(data->label),sector+40,32);
	return 1;
}

static int probe_erofs(int fd,blkid_data*data){
	uint8_t super[80];
	int r;
	if((r=read_at(fd,1024,super,sizeof(super)))!=1)return r;
	if(le32(super)!=0xe0f5e1e2)return 0;
	strlcpy(data->type,"erofs",sizeof(data->type));
	format_uuid(data->uuid,sizeof(data->uuid),super+48);
	copy_text(data->label,sizeof(data->label),super+64,16);
	return 1;
}

static int probe_luks(int fd,blkid_data*data){
	uint8_t header[208];
	int r;
	if((r=read_at(fd,0,header,sizeof(header)))!=1)return r;
	if(memcmp(header,"LUKS\xba\xbe",6))return 0;
	strlcpy(data->type,"crypto_LUKS",sizeof(data->type));
	copy_text(data->uuid,sizeof(data->uuid),header+168,40);
	return 1;
}

static int probe_btrfs(int fd,blkid_data*data){
	uint8_t super[80];
	int r;
	if((r=read_at(fd,0x10000,super,sizeof(super)))!=1)return r;
	if(memcmp(super+64,"_BHRfS_M",8))return 0;
	strlcpy(data->type,"btrfs",sizeof(data->type));
	format_uuid(data->uuid,sizeof(data->uuid),super+32);
	return 1;
}

static int probe_xfs(int fd,blkid_data*data){
	uint8_t super[48];
	int r;
	if((r=read_at(fd,0,super,sizeof(super)))!=1)return r;
	if(memcmp(super,"XFSB",4))return 0;
	strlcpy(data->type,"xfs",sizeof(data->type));
	format_uuid(data->uuid,sizeof(data->uuid),super+32);
	return 1;
}

static int probe_swap(int fd,blkid_data*data){
	uint8_t header[1068],signature[10];
	int r;
	if((r=read_at(fd,1024,header,sizeof(header)))!=1)return r;
	if((r=read_at(fd,1024+4086,signature,sizeof(signature)))!=1)return r;
	if(memcmp(signature,"SWAPSPACE2",sizeof(signature)))return 0;
	strlcpy(data->type,"swap",sizeof(data->type));
	snprintf(data->version,sizeof(data->version),"%u",le32(header+1024));
	format_uuid(data->uuid,sizeof(data->uuid),header+1036);
	copy_text(data->label,sizeof(data->label),header+1052,16);
	return 1;
}

static int blkid_probe(const char*device,blkid_data*data){
	static int(*const probes[])(int,blkid_data*)={
		probe_ext,probe_fat,probe_iso9660,probe_erofs,
		probe_luks,probe_btrfs,probe_xfs,probe_swap,
	};
	int fd,r=ENODEV,error=0;
	memset(data,0,sizeof(*data));
	strlcpy(data->device,device,sizeof(data->device));
	if((fd=open(device,O_RDONLY|O_CLOEXEC))<0)return errno;
	for(size_t i=0;i<ARRAY_SIZE(probes);i++){
		int found=probes[i](fd,data);
		if(found>0){r=0;break;}
		if(found<0&&!error)error=errno?:EIO;
	}
	if(r&&error)r=error;
	close(fd);
	return r;
}

static const char*blkid_tag(const blkid_data*data,const char*tag){
	if(!strcasecmp(tag,"UUID"))return data->uuid;
	if(!strcasecmp(tag,"LABEL"))return data->label;
	if(!strcasecmp(tag,"TYPE"))return data->type;
	if(!strcasecmp(tag,"VERSION"))return data->version;
	return NULL;
}

static bool blkid_tag_valid(const char*tag){
	return blkid_tag(&(blkid_data){0},tag);
}

static void blkid_print(const blkid_data*data,const char*format,const char*select){
	static const char*tags[]={"LABEL","UUID","VERSION","TYPE"};
	if(!strcmp(format,"device")){puts(data->device);return;}
	if(!strcmp(format,"value")){
		if(select){
			const char*value=blkid_tag(data,select);
			if(value&&*value)puts(value);
			return;
		}
		for(size_t i=0;i<ARRAY_SIZE(tags);i++){
			const char*value=blkid_tag(data,tags[i]);
			if(value&&*value)puts(value);
		}
		return;
	}
	if(!strcmp(format,"export")||!strcmp(format,"udev")){
		bool udev=!strcmp(format,"udev");
		for(size_t i=0;i<ARRAY_SIZE(tags);i++){
			const char*value=blkid_tag(data,tags[i]);
			if(!value||!*value||(select&&strcasecmp(select,tags[i])))continue;
			if(udev)printf("ID_FS_%s=%s\n",tags[i],value);
			else if(!strcmp(tags[i],"TYPE"))printf("TYPE=%s\n",value);
			else if(!strcmp(tags[i],"VERSION"))printf("VERSION=%s\n",value);
			else printf("%s=%s\n",tags[i],value);
		}
		return;
	}
	printf("%s:",data->device);
	for(size_t i=0;i<ARRAY_SIZE(tags);i++){
		const char*value=blkid_tag(data,tags[i]);
		if(!value||!*value||(select&&strcasecmp(select,tags[i])))continue;
		printf(" %s=\"%s\"",tags[i],value);
	}
	putchar('\n');
}

static bool blkid_match(const blkid_data*data,const char*select,const char*value){
	const char*found=blkid_tag(data,select);
	if(!found)return false;
	return !strcmp(found,value);
}

int blkid_main(int argc,char**argv){
	static const struct option long_options[]={
		{"output",required_argument,NULL,'o'},
		{"match-tag",required_argument,NULL,'s'},
		{"tag",required_argument,NULL,'t'},
		{"label",required_argument,NULL,'L'},
		{"uuid",required_argument,NULL,'U'},
		{"probe",no_argument,NULL,'p'},
		{"cache",required_argument,NULL,'c'},
		{"sysroot",required_argument,NULL,256},
		{"help",no_argument,NULL,'h'},
		{"version",no_argument,NULL,'V'},
		{NULL,0,NULL,0},
	};
	const char*format="full",*select=NULL,*tag=NULL,*label=NULL,*uuid=NULL,*root="";
	const char*match_tag=NULL,*match_value=NULL;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"o:s:t:L:U:pc:hV",long_options,NULL))!=-1)
		switch(option){
			case 'o':format=optarg;break;
			case 's':select=optarg;break;
			case 't':tag=optarg;break;
			case 'L':label=optarg;break;
			case 'U':uuid=optarg;break;
			case 'p':case 'c':break;
			case 256:root=optarg;break;
			case 'h':blkid_usage();return 0;
			case 'V':puts("blkid 1.0 (ktools)");return 0;
			default:blkid_usage();return 1;
		}
	if(strcmp(format,"full")&&strcmp(format,"value")&&strcmp(format,"device")&&
	   strcmp(format,"export")&&strcmp(format,"udev")){
		ktool_error("unsupported output format '%s'",format);return 1;
	}
	if(select&&!blkid_tag_valid(select)){
		ktool_error("unsupported tag '%s'",select);return 1;
	}
	char tag_name[32]={0};
	if(tag){
		const char*equal=strchr(tag,'=');
		if(!equal||(size_t)(equal-tag)>=sizeof(tag_name)||!equal[1]){
			ktool_error("invalid tag '%s'",tag);return 1;
		}
		memcpy(tag_name,tag,(size_t)(equal-tag));
		if(!blkid_tag_valid(tag_name)){
			ktool_error("unsupported tag '%s'",tag_name);return 1;
		}
		match_tag=tag_name,match_value=equal+1;
	}
	if(label)match_tag="LABEL",match_value=label;
	if(uuid)match_tag="UUID",match_value=uuid;
	ktool_block_device*devices=NULL;
	size_t count=0;
	if(optind==argc){
		if(ktool_block_scan(root,&devices,&count)<0){ktool_perror(root);return 1;}
	}
	bool found=false;
	if(optind<argc)for(int i=optind;i<argc;i++){
		blkid_data data;
		int r=blkid_probe(argv[i],&data);
		if(r){
			if(!match_value)ktool_error("%s: %s",argv[i],strerror(r));
			status=1;
			continue;
		}
		if(match_value&&!blkid_match(&data,match_tag,match_value))continue;
		if(label||uuid)puts(data.device);
		else blkid_print(&data,format,select);
		found=true;
	} else for(size_t i=0;i<count;i++){
		blkid_data data;
		if(blkid_probe(devices[i].path,&data))continue;
		if(match_value&&!blkid_match(&data,match_tag,match_value))continue;
		if(label||uuid)puts(data.device);
		else blkid_print(&data,format,select);
		found=true;
	}
	ktool_block_free(devices);
	if(match_value&&!found)status=2;
	return status;
}
