/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bcd-internal.h"
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>
#include<sys/stat.h>
#include<unistd.h>

#define BCD_DEVICE_RECORD_MIN 0x48U
#define BCD_DEVICE_FILE_MIN 0x7cU

static int hex_digit(char c){
	if(c>='0'&&c<='9')return c-'0';
	if(c>='a'&&c<='f')return c-'a'+10;
	if(c>='A'&&c<='F')return c-'A'+10;
	return -1;
}

bool bcd_guid_parse(const char*text,bcd_guid*guid){
	static const uint8_t positions[]={0,2,4,6,9,11,14,16,19,21,24,26,28,30,32,34};
	uint8_t parsed[16];
	size_t length;
	if(!text||!guid)return false;
	while(*text==' '||*text=='\t')text++;
	if(*text=='{')text++;
	length=strlen(text);
	if(length&&text[length-1]=='}')length--;
	if(length!=36)return false;
	for(size_t i=0;i<16;i++){
		int high=hex_digit(text[positions[i]]),low=hex_digit(text[positions[i]+1]);
		if(high<0||low<0)return false;
		parsed[i]=(uint8_t)((high<<4)|low);
	}
	if(text[8]!='-'||text[13]!='-'||text[18]!='-'||text[23]!='-')return false;
	memcpy(guid->bytes,parsed,sizeof(parsed));
	return true;
}

char*bcd_guid_format(const bcd_guid*guid,char*text,size_t size){
	static const char hex[]="0123456789abcdef";
	static const uint8_t dashes[]={3,5,7,9};
	size_t used=0;
	if(!guid||!text||size<39){errno=EINVAL;return NULL;}
	text[used++]='{';
	for(size_t i=0;i<16;i++){
		text[used++]=hex[guid->bytes[i]>>4];
		text[used++]=hex[guid->bytes[i]&15];
		for(size_t d=0;d<sizeof(dashes);d++)
			if(i==dashes[d])text[used++]='-';
	}
	text[used++]='}',text[used]=0;
	return text;
}

bool bcd_guid_equal(const bcd_guid*a,const bcd_guid*b){
	return a&&b&&!memcmp(a,b,sizeof(*a));
}

int bcd_guid_list_parse(const char*text,bcd_guid**guids,size_t*count){
	bcd_guid*list=NULL;
	size_t used=0;
	if(!text||!guids||!count)return -(errno=EINVAL);
	while(*text){
		bcd_guid guid;
		bcd_guid*next;
		const char*start;
		char*token;
		while(*text&&(isspace((unsigned char)*text)||*text==','))text++;
		if(!*text)break;
		start=text;
		while(*text&&!isspace((unsigned char)*text)&&*text!=',')text++;
		if(!(token=strndup(start,(size_t)(text-start))))goto fail;
		bool valid=bcd_guid_parse(token,&guid);
		free(token);
		if(!valid)goto invalid;
		if(!(next=realloc(list,(used+1)*sizeof(*next))))goto fail;
		list=next,list[used++]=guid;
	}
	*guids=list,*count=used;
	return 0;
	invalid:
	errno=EINVAL;
	fail:
	free(list);
	return -1;
}

char*bcd_guid_list_text(const bcd_guid*guids,size_t count){
	char*text;
	size_t used=0;
	if(count&&!guids)return errno=EINVAL,NULL;
	if(count>(SIZE_MAX-1)/40)return errno=EOVERFLOW,NULL;
	if(!(text=malloc(count*40+1)))return NULL;
	for(size_t index=0;index<count;index++){
		char formatted[40];
		if(!bcd_guid_format(&guids[index],formatted,sizeof(formatted))){
			free(text);
			return NULL;
		}
		memcpy(text+used,formatted,38);
		used+=38;
		if(index+1<count)text[used++]='\n';
	}
	text[used]=0;
	return text;
}

void bcd_guid_list_free(bcd_guid*guids){
	free(guids);
}

static uint16_t get_le16(const uint8_t*data){
	return (uint16_t)(data[0]|((uint16_t)data[1]<<8));
}

static uint32_t get_le32(const uint8_t*data){
	uint32_t value=0;
	for(size_t index=0;index<4;index++)value|=(uint32_t)data[index]<<(index*8);
	return value;
}

static uint64_t get_le64(const uint8_t*data){
	uint64_t value=0;
	for(size_t i=0;i<8;i++)value|=(uint64_t)data[i]<<(i*8);
	return value;
}

static void put_le32(uint8_t*data,uint32_t value){
	for(size_t i=0;i<4;i++)data[i]=(uint8_t)(value>>(i*8));
}

static void put_le64(uint8_t*data,uint64_t value){
	for(size_t i=0;i<8;i++)data[i]=(uint8_t)(value>>(i*8));
}

static void guid_to_disk(uint8_t*out,const bcd_guid*guid){
	out[0]=guid->bytes[3],out[1]=guid->bytes[2];
	out[2]=guid->bytes[1],out[3]=guid->bytes[0];
	out[4]=guid->bytes[5],out[5]=guid->bytes[4];
	out[6]=guid->bytes[7],out[7]=guid->bytes[6];
	memcpy(out+8,guid->bytes+8,8);
}

static void guid_from_disk(bcd_guid*guid,const uint8_t*in){
	guid->bytes[0]=in[3],guid->bytes[1]=in[2];
	guid->bytes[2]=in[1],guid->bytes[3]=in[0];
	guid->bytes[4]=in[5],guid->bytes[5]=in[4];
	guid->bytes[6]=in[7],guid->bytes[7]=in[6];
	memcpy(guid->bytes+8,in+8,8);
}

static bool device_file_path(
	const uint8_t*raw,size_t length,size_t*offset,size_t*path_length
){
	uint32_t size,nested;
	size_t total;
	if(length<0x50)return false;
	size=get_le32(raw+0x18),nested=get_le32(raw+0x4c);
	if(size<BCD_DEVICE_FILE_MIN||(size_t)size+0x10!=length||
		nested<BCD_DEVICE_RECORD_MIN)
		return false;
	total=(size_t)nested+0x44;
	if(total>length)return false;
	*offset=total,*path_length=length-total;
	return *path_length>=2&&!(*path_length&1);
}

static bool device_path_valid(const uint8_t*raw,size_t length){
	size_t offset=0,path_length=0;
	char*text;
	bool valid=false;
	if(!device_file_path(raw,length,&offset,&path_length))return false;
	if(get_le16(raw+offset+path_length-2))return false;
	for(size_t index=offset;index+2<offset+path_length;index+=2)
		if(!get_le16(raw+index))return false;
	if(bcd_utf16_to_utf8(raw+offset,path_length,&text)<0)return false;
	valid=text[0]=='\\';
	free(text);
	return valid;
}

int bcd_device_validate(const bcd_device*device){
	const uint8_t*raw;
	uint32_t size;
	uint8_t local;
	if(!device)return -(errno=EINVAL);
	raw=device->payload?device->payload:device->raw;
	if(device->length<BCD_DEVICE_SIZE)return -(errno=EINVAL);
	size=get_le32(raw+0x18);
	if(size<BCD_DEVICE_RECORD_MIN||
		(size_t)size+0x10!=device->length)return -(errno=EINVAL);
	if(raw[0x10]!=device->type)return -(errno=EINVAL);
	switch(device->type){
	case BCD_DEVICE_DISK:
		if(size<BCD_DEVICE_FILE_MIN)return -(errno=EINVAL);
		local=raw[0x20];
		if(local!=BCD_LOCAL_RAMDISK&&local!=BCD_LOCAL_VIRTUAL_DISK)
			return -(errno=EINVAL);
		if(get_le32(raw+0x44)!=BCD_DEVICE_BOOT&&
			get_le32(raw+0x44)!=BCD_DEVICE_PARTITION)
			return -(errno=EINVAL);
		if(get_le32(raw+0x44)==BCD_DEVICE_PARTITION){
			uint32_t style=get_le32(raw+0x68);
			if(style>1)return -(errno=EINVAL);
		}
		if(!device_path_valid(raw,device->length))return -(errno=EINVAL);
		break;
	case BCD_DEVICE_BOOT:
		if(size!=BCD_DEVICE_RECORD_MIN)return -(errno=EINVAL);
		break;
	case BCD_DEVICE_LEGACY_PARTITION:
	case BCD_DEVICE_PARTITION:
		if(size!=BCD_DEVICE_RECORD_MIN||get_le32(raw+0x34)>1||
			(device->type==BCD_DEVICE_LEGACY_PARTITION&&
			get_le32(raw+0x34)!=1))return -(errno=EINVAL);
		break;
	case BCD_DEVICE_LOCATE:
		if(size!=BCD_DEVICE_RECORD_MIN||raw[0x30]>BCD_LOCAL_VIRTUAL_DISK)
			return -(errno=EINVAL);
		break;
	default:
		break;
	}
	return 0;
}

bool bcd_device_parse(const void*data,size_t length,bcd_device*device){
	const uint8_t*raw=data;
	uint32_t size;
	if(!data||!device||length<BCD_DEVICE_SIZE)return false;
	size=get_le32(raw+0x18);
	if(size<BCD_DEVICE_RECORD_MIN||(size_t)size+0x10!=length){
		errno=EINVAL;
		return false;
	}
	memset(device,0,sizeof(*device));
	memcpy(device->raw,raw,BCD_DEVICE_SIZE);
	device->length=length;
	if(length>BCD_DEVICE_SIZE){
		if(!(device->payload=malloc(length)))return false;
		memcpy(device->payload,raw,length);
	}
	guid_from_disk(&device->parent,raw);
	device->type=raw[0x10];
	device->local_type=raw[device->type==BCD_DEVICE_DISK?0x20:0x30];
	device->flags=get_le32(raw+0x14),device->size=size;
	device->partition_style=get_le32(raw+0x34);
	if(device->type==BCD_DEVICE_PARTITION&&device->partition_style==1){
		device->partition_offset=get_le64(raw+0x20);
		device->disk_signature=get_le32(raw+0x38);
	}else{
		guid_from_disk(&device->partition,raw+0x20);
		guid_from_disk(&device->disk,raw+0x38);
	}
	if(bcd_device_validate(device)<0){
		bcd_device_clear(device);
		return false;
	}
	return true;
}

void bcd_device_init(bcd_device*device,bcd_device_type type){
	if(!device)return;
	memset(device,0,sizeof(*device));
	device->type=(uint8_t)type;
	device->raw[0x10]=device->type;
	device->length=BCD_DEVICE_SIZE,device->size=BCD_DEVICE_SIZE-0x10;
	put_le32(device->raw+0x18,(uint32_t)device->size);
}

static void device_refresh_raw(bcd_device*device){
	device->raw[0x10]=device->type,device->raw[0x30]=device->local_type;
	guid_to_disk(device->raw,&device->parent);
	put_le32(device->raw+0x18,(uint32_t)device->size);
	guid_to_disk(device->raw+0x20,&device->partition);
	guid_to_disk(device->raw+0x38,&device->disk);
}

int bcd_device_set_partition(
	bcd_device*device,const bcd_guid*partition,const bcd_guid*disk
){
	if(!device||!partition||!disk)return -(errno=EINVAL);
	bcd_device_clear(device);
	bcd_device_init(device,BCD_DEVICE_PARTITION);
	device->type=BCD_DEVICE_PARTITION,device->local_type=BCD_LOCAL_DEVICE;
	device->partition=*partition,device->disk=*disk;
	device_refresh_raw(device);
	return 0;
}

int bcd_device_set_locate(bcd_device*device,bcd_local_device_type local){
	if(!device)return -(errno=EINVAL);
	bcd_device_clear(device);
	bcd_device_init(device,BCD_DEVICE_LOCATE);
	device->type=BCD_DEVICE_LOCATE,device->local_type=(uint8_t)local;
	memset(&device->partition,0,sizeof(device->partition));
	memset(&device->disk,0,sizeof(device->disk));
	device_refresh_raw(device);
	return 0;
}

int bcd_device_set_mbr(bcd_device*device,uint32_t signature,uint64_t offset){
	if(!device)return -(errno=EINVAL);
	bcd_device_clear(device);
	bcd_device_init(device,BCD_DEVICE_PARTITION);
	device->partition_style=1,device->disk_signature=signature;
	device->partition_offset=offset;
	device->raw[0x34]=1;
	put_le64(device->raw+0x20,offset);
	for(size_t index=0;index<4;index++)device->raw[0x38+index]=(uint8_t)(signature>>(index*8));
	return 0;
}

int bcd_device_set_disk_gpt(bcd_device*device,const bcd_guid*disk){
	if(!device||!disk)return -(errno=EINVAL);
	bcd_device_clear(device);
	bcd_device_init(device,BCD_DEVICE_PARTITION);
	device->disk=*disk;
	device_refresh_raw(device);
	return 0;
}

int bcd_device_set_disk_mbr(bcd_device*device,uint32_t signature){
	if(!device)return -(errno=EINVAL);
	bcd_device_clear(device);
	bcd_device_init(device,BCD_DEVICE_PARTITION);
	device->partition_style=1,device->disk_signature=signature;
	device->raw[0x34]=1;
	for(size_t index=0;index<4;index++)
		device->raw[0x38+index]=(uint8_t)(signature>>(index*8));
	return 0;
}

void bcd_device_clear(bcd_device*device){
	if(!device)return;
	free(device->payload);
	memset(device,0,sizeof(*device));
}

void bcd_device_free(bcd_device*device){
	if(!device)return;
	bcd_device_clear(device);
	free(device);
}

static int device_set_file(
	bcd_device*device,const bcd_guid*options,const bcd_device*container,
	bcd_local_device_type local,const char*path
){
	uint16_t*utf16;
	size_t length,total;
	uint8_t*raw;
	if(!device||!container||!path||path[0]!='\\'||
		(container->type!=BCD_DEVICE_PARTITION&&container->type!=BCD_DEVICE_BOOT))
		return -(errno=EINVAL);
	if(bcd_device_validate(container)<0)return -1;
	if(bcd_utf8_to_utf16(path,&utf16,&length)<0)return -1;
	if(length>UINT32_MAX-0x8c){free(utf16);return -(errno=EOVERFLOW);}
	total=0x8c+length;
	if(!(raw=calloc(1,total))){free(utf16);return -1;}
	if(options)guid_to_disk(raw,options);
	put_le32(raw+0x18,(uint32_t)(total-0x10));
	raw[0x14]=1,raw[0x20]=(uint8_t)local;
	memcpy(raw+0x44,container->raw+0x10,BCD_DEVICE_SIZE-0x10);
	memcpy(raw+0x8c,utf16,length);
	free(utf16),free(device->payload);
	memset(device,0,sizeof(*device));
	if(options)device->parent=*options;
	device->type=BCD_DEVICE_DISK,device->flags=1;
	device->local_type=(uint8_t)local,device->size=total-0x10;
	device->payload=raw,device->length=total;
	memcpy(device->raw,raw,BCD_DEVICE_SIZE);
	if(bcd_device_validate(device)<0){bcd_device_clear(device);return -1;}
	return 0;
}

int bcd_device_set_ramdisk(
	bcd_device*device,const bcd_guid*options,const bcd_device*container,const char*path
){
	if(!options)return -(errno=EINVAL);
	return device_set_file(device,options,container,BCD_LOCAL_RAMDISK,path);
}

int bcd_device_set_wim(
	bcd_device*device,const bcd_guid*options,const bcd_device*container,const char*path
){
	return bcd_device_set_ramdisk(device,options,container,path);
}

int bcd_device_set_vhd(
	bcd_device*device,const bcd_device*container,const char*path
){
	return device_set_file(device,NULL,container,BCD_LOCAL_VIRTUAL_DISK,path);
}

char*bcd_device_path(const bcd_device*device){
	size_t offset,length;
	char*text;
	const uint8_t*raw;
	if(!device||bcd_device_validate(device)<0)return errno=EINVAL,NULL;
	if(device->type!=BCD_DEVICE_DISK||
		(device->local_type!=BCD_LOCAL_RAMDISK&&
		device->local_type!=BCD_LOCAL_VIRTUAL_DISK))
		return errno=EINVAL,NULL;
	raw=device->payload?device->payload:device->raw;
	if(!device_file_path(raw,device->length,&offset,&length))
		return errno=EINVAL,NULL;
	if(bcd_utf16_to_utf8(raw+offset,length,&text)<0)return NULL;
	return text;
}

bcd_device_kind bcd_device_get_kind(const bcd_device*device){
	bool zero;
	static const bcd_guid empty;
	if(!device||bcd_device_validate(device)<0)return BCD_DEVICE_KIND_UNKNOWN;
	zero=!memcmp(&device->partition,&empty,sizeof(empty));
	if(device->type==BCD_DEVICE_BOOT)return BCD_DEVICE_KIND_BOOT;
	if(device->type==BCD_DEVICE_LOCATE)return BCD_DEVICE_KIND_LOCATE;
	if(device->type==BCD_DEVICE_DISK){
		if(device->local_type==BCD_LOCAL_RAMDISK)return BCD_DEVICE_KIND_WIM;
		if(device->local_type==BCD_LOCAL_VIRTUAL_DISK)return BCD_DEVICE_KIND_VHD;
		return BCD_DEVICE_KIND_UNKNOWN;
	}
	if(device->type==BCD_DEVICE_PARTITION||
		device->type==BCD_DEVICE_LEGACY_PARTITION){
		if(device->partition_style==1)
			return zero&&!device->partition_offset?BCD_DEVICE_KIND_MBR_DISK:
				BCD_DEVICE_KIND_MBR_PARTITION;
		if(device->partition_style==0)
			return zero?BCD_DEVICE_KIND_GPT_DISK:
				BCD_DEVICE_KIND_GPT_PARTITION;
	}
	return BCD_DEVICE_KIND_UNKNOWN;
}

static char*device_container_text(const bcd_device*device){
	char*base=bcd_device_text(device);
	char*wrapped;
	if(!base)return NULL;
	if(!strncmp(base,"partition=",10))
		wrapped=strdup(base+10);
	else wrapped=strdup(base);
	free(base);
	return wrapped;
}

char*bcd_device_text(const bcd_device*device){
	static const char*const locals[]={"device","floppy","cdrom","ramdisk",NULL,"file","virtualdisk"};
	char*text=NULL,partition[40],disk[40];
	bcd_device_kind kind;
	if(!device||bcd_device_validate(device)<0)return errno=EINVAL,NULL;
	kind=bcd_device_get_kind(device);
	bcd_guid_format(&device->partition,partition,sizeof(partition));
	bcd_guid_format(&device->disk,disk,sizeof(disk));
	if(device->type==BCD_DEVICE_PARTITION){
		if(device->partition_style==1){
			if(kind==BCD_DEVICE_KIND_MBR_DISK){
				if(asprintf(&text,"disk=mbr:%08x",device->disk_signature)<0)
					return NULL;
			}else if(asprintf(&text,"partition=mbr:%08x:%016llx",
				device->disk_signature,
				(unsigned long long)device->partition_offset)<0)return NULL;
		}else if(device->partition_style==0){
			if(kind==BCD_DEVICE_KIND_GPT_DISK){
				if(asprintf(&text,"disk=%s",disk)<0)return NULL;
			}else if(asprintf(&text,"partition=%s:%s",disk,partition)<0)
				return NULL;
		}else return errno=ENOTSUP,NULL;
	}else if(device->type==BCD_DEVICE_BOOT)return strdup("boot");
	else if(device->type==BCD_DEVICE_LOCATE&&device->local_type<sizeof(locals)/sizeof(locals[0])&&
		locals[device->local_type]){
		if(asprintf(&text,"locate=%s",locals[device->local_type])<0)return NULL;
	}else if(device->type==BCD_DEVICE_DISK){
		char*path=bcd_device_path(device),*base=NULL,options[40];
		const uint8_t*raw=device->payload?device->payload:device->raw;
		uint8_t nested[BCD_DEVICE_SIZE]={0};
		bcd_device container={0};
		if(!path)return NULL;
		memcpy(nested+0x10,raw+0x44,BCD_DEVICE_SIZE-0x10);
		if(bcd_device_parse(nested,sizeof(nested),&container)){
			base=device_container_text(&container);
			bcd_device_clear(&container);
		}
		if(base){
			bcd_guid_format(&device->parent,options,sizeof(options));
			if(kind==BCD_DEVICE_KIND_WIM){
				if(asprintf(&text,"ramdisk=[%s]%s,%s",base,path,options)<0)
					text=NULL;
			}else if(asprintf(&text,"vhd=[%s]%s",base,path)<0)text=NULL;
		}
		free(base),free(path);
	}else errno=ENOTSUP;
	return text;
}

static int partition_from_text(bcd_device*device,const char*text){
	bcd_guid partition,disk;
	if(!strncasecmp(text,"mbr:",4)){
		char*end;
		unsigned long long signature,offset;
		if(!isxdigit((unsigned char)text[4]))return -(errno=EINVAL);
		errno=0,signature=strtoull(text+4,&end,16);
		if(errno||*end!=':'||signature>UINT32_MAX||!isxdigit((unsigned char)end[1]))
			return -(errno=EINVAL);
		offset=strtoull(end+1,&end,16);
		if(errno||*end)return -(errno=EINVAL);
		return bcd_device_set_mbr(device,(uint32_t)signature,(uint64_t)offset);
	}
	const char*separator=strchr(text,':');
	memset(&disk,0,sizeof(disk));
	if(separator){
		char*disk_text=strndup(text,(size_t)(separator-text));
		if(!disk_text)return -1;
		bool valid=bcd_guid_parse(disk_text,&disk);
		free(disk_text);
		if(!valid)return -(errno=EINVAL);
		text=separator+1;
	}
	if(!bcd_guid_parse(text,&partition))return -(errno=EINVAL);
	return bcd_device_set_partition(device,&partition,&disk);
}

static int disk_from_text(bcd_device*device,const char*text){
	bcd_guid disk;
	if(!strncasecmp(text,"mbr:",4)){
		char*end;
		unsigned long long signature;
		if(!isxdigit((unsigned char)text[4]))return -(errno=EINVAL);
		errno=0,signature=strtoull(text+4,&end,16);
		if(errno||*end||signature>UINT32_MAX)return -(errno=EINVAL);
		return bcd_device_set_disk_mbr(device,(uint32_t)signature);
	}
	if(!bcd_guid_parse(text,&disk))return -(errno=EINVAL);
	return bcd_device_set_disk_gpt(device,&disk);
}

static int container_from_text(bcd_device*container,const char*text){
	if(!strcasecmp(text,"boot"))bcd_device_init(container,BCD_DEVICE_BOOT);
	else if(!strncasecmp(text,"partition=",10))
		return partition_from_text(container,text+10);
	else if(!strncasecmp(text,"disk=",5))
		return disk_from_text(container,text+5);
	else return partition_from_text(container,text);
	return bcd_device_validate(container);
}

static int file_from_text(
	const char*text,size_t prefix,bcd_device*device,bool wim
){
	const char*closing=strchr(text+prefix,']');
	const char*comma=NULL;
	char*base=NULL,*path=NULL,*options=NULL;
	bcd_device container={0};
	bcd_guid options_guid;
	int result=-1;
	if(!closing)goto invalid;
	if(wim){
		if(!(comma=strrchr(closing+1,',')))goto invalid;
		if(!(options=strndup(comma+1,strlen(comma+1)))||
			!bcd_guid_parse(options,&options_guid))goto invalid;
	}else comma=closing+strlen(closing);
	if(!(base=strndup(text+prefix,(size_t)(closing-text-prefix)))||
		!(path=strndup(closing+1,(size_t)(comma-closing-1))))
		goto done;
	if(container_from_text(&container,base)<0)goto done;
	result=wim?bcd_device_set_wim(device,&options_guid,&container,path):
		bcd_device_set_vhd(device,&container,path);
	goto done;
	invalid:
	errno=EINVAL;
	done:
	free(base),free(path),free(options),bcd_device_clear(&container);
	return result;
}

int bcd_device_parse_text(const char*text,bcd_device*device){
	int result=-1;
	if(!text||!device)return -(errno=EINVAL);
	bcd_device_init(device,BCD_DEVICE_BOOT);
	if(!strncasecmp(text,"ramdisk=[",9))
		result=file_from_text(text,9,device,true);
	else if(!strncasecmp(text,"vhd=[",5))
		result=file_from_text(text,5,device,false);
	else if(!strncasecmp(text,"partition=",10)){
		if(partition_from_text(device,text+10)<0)goto done;
		result=0;
	}else if(!strncasecmp(text,"disk=",5)){
		if(disk_from_text(device,text+5)<0)goto done;
		result=0;
	}else if(!strncasecmp(text,"locate=",7)){
		static const struct{const char*name;bcd_local_device_type type;}locals[]={
			{"device",BCD_LOCAL_DEVICE},
			{"ramdisk",BCD_LOCAL_RAMDISK},{"cdrom",BCD_LOCAL_CDROM},
			{"floppy",BCD_LOCAL_FLOPPY},{"file",BCD_LOCAL_FILE},
			{"virtualdisk",BCD_LOCAL_VIRTUAL_DISK},
		};
		bool found=false;
		for(size_t index=0;index<sizeof(locals)/sizeof(locals[0]);index++)
			if(!strcasecmp(text+7,locals[index].name)){
				bcd_device_set_locate(device,locals[index].type),found=true;
				break;
			}
		if(!found)goto invalid;
		result=0;
	}else if(strcasecmp(text,"boot"))goto invalid;
	else result=0;
	if(result==0&&bcd_device_validate(device)<0)result=-1;
	if(result==0)return 0;
	goto done;
	invalid:
	errno=EINVAL;
	done:
	bcd_device_clear(device);
	return result;
}

int bcd_element_set_device_text(bcd_element*element,const char*text){
	bcd_device device,canonical;
	bcd_device*original=NULL;
	char*previous=NULL,*next=NULL;
	int result=-1;
	if(!element)return -(errno=EINVAL);
	if(bcd_device_parse_text(text,&device)<0)return -1;
	if(element->value_length){
		if(!(original=bcd_element_device(element))||
			!(previous=bcd_device_text(original))||!(next=bcd_device_text(&device)))goto done;
		if(!strcmp(previous,next)){result=0;goto done;}
		if(bcd_device_parse_text(previous,&canonical)<0)goto done;
		uint8_t*raw=device.payload?:device.raw;
		const uint8_t*old=original->payload?:original->raw;
		const uint8_t*plain=canonical.payload?:canonical.raw;
		size_t prefix=original->type==BCD_DEVICE_DISK?0x8c:BCD_DEVICE_SIZE;
		bool same_type=device.type==original->type;
		bool compatible=same_type;
		if(compatible&&device.type==BCD_DEVICE_PARTITION)
			compatible=device.partition_style==original->partition_style;
		if(compatible&&device.type==BCD_DEVICE_DISK)
			compatible=get_le32(raw+0x44)==get_le32(old+0x44)&&
				get_le32(raw+0x68)==get_le32(old+0x68);
		if(original->length!=canonical.length||original->size!=canonical.size){
			bcd_device_clear(&canonical);errno=ENOTSUP;goto done;
		}
		if(!compatible&&same_type)
			for(size_t index=0;index<prefix;index++)
				if(old[index]!=plain[index]){
					bcd_device_clear(&canonical);errno=ENOTSUP;goto done;
				}
		if(compatible)
			for(size_t index=0;index<prefix;index++)
				if(old[index]!=plain[index]&&raw[index]==plain[index])
					raw[index]=old[index];
		bcd_device_clear(&canonical);
	}
	result=bcd_element_set_device(element,&device);
	if(result<0)element->object->store->failed=true;
	done:
	free(previous),free(next),bcd_device_free(original),bcd_device_clear(&device);
	return result;
}

const char*bcd_device_type_name(uint8_t type){
	static const char*const names[]={
		[BCD_DEVICE_DISK]="DiskDevice",
		[BCD_DEVICE_LEGACY_PARTITION]="LegacyPartitionDevice",
		[BCD_DEVICE_SERIAL]="SerialDevice",[BCD_DEVICE_UDP]="UdpDevice",
		[BCD_DEVICE_BOOT]="BootDevice",[BCD_DEVICE_PARTITION]="PartitionDevice",
		[BCD_DEVICE_LOCATE]="LocateDevice",
	};
	return type<sizeof(names)/sizeof(names[0])?names[type]:NULL;
}

const char*bcd_device_local_name(uint8_t type){
	static const char*const names[]={
		[BCD_LOCAL_DEVICE]="LocalDevice",[BCD_LOCAL_FLOPPY]="FloppyDevice",
		[BCD_LOCAL_CDROM]="CdRomDevice",[BCD_LOCAL_RAMDISK]="RamDiskDevice",
		[BCD_LOCAL_FILE]="FileDevice",[BCD_LOCAL_VIRTUAL_DISK]="VirtualDiskDevice",
	};
	return type<sizeof(names)/sizeof(names[0])?names[type]:NULL;
}

int bcd_utf8_to_utf16(const char*text,uint16_t**data,size_t*length){
	const unsigned char*input=(const unsigned char*)(text?text:"");
	size_t capacity=strlen((const char*)input)+1,used=0;
	uint16_t*output;
	if(!data||!length)return -(errno=EINVAL);
	if(!(output=malloc(capacity*2*sizeof(*output))))return -1;
	while(*input){
		uint32_t codepoint;
		if(*input<0x80)codepoint=*input++;
		else if((*input&0xe0)==0xc0&&(input[1]&0xc0)==0x80)
			codepoint=((*input&0x1f)<<6)|(input[1]&0x3f),input+=2;
		else if((*input&0xf0)==0xe0&&(input[1]&0xc0)==0x80&&(input[2]&0xc0)==0x80)
			codepoint=((*input&15)<<12)|((input[1]&0x3f)<<6)|
				(input[2]&0x3f),input+=3;
		else if((*input&0xf8)==0xf0&&(input[1]&0xc0)==0x80&&
			(input[2]&0xc0)==0x80&&(input[3]&0xc0)==0x80)
			codepoint=((*input&7)<<18)|((input[1]&0x3f)<<12)|
				((input[2]&0x3f)<<6)|(input[3]&0x3f),input+=4;
		else{free(output),errno=EILSEQ;return -1;}
		if(codepoint>0x10ffff||(codepoint>=0xd800&&codepoint<=0xdfff)){
			free(output),errno=EILSEQ;return -1;
		}
		if(codepoint>=0x10000){
			uint32_t high=0xd800|((codepoint-0x10000)>>10);
			uint32_t low=0xdc00|((codepoint-0x10000)&0x3ff);
			output[used++]=(uint16_t)high,output[used++]=(uint16_t)low;
		}else output[used++]=(uint16_t)codepoint;
	}
	output[used++]=0;
	*data=output,*length=used*sizeof(*output);
	return 0;
}

int bcd_utf16_to_utf8(const void*data,size_t length,char**text){
	const uint8_t*input=data;
	char*output;
	size_t used=0;
	if(!data||!text)return -(errno=EINVAL);
	if(!(output=malloc(length*2+1)))return -1;
	for(size_t index=0;index+1<length;){
		uint32_t codepoint=get_le16(input+index);
		index+=2;
		if(!codepoint)break;
		if(codepoint>=0xd800&&codepoint<=0xdbff){
			uint32_t low;
			if(index+1>=length)goto invalid;
			low=get_le16(input+index),index+=2;
			if(low<0xdc00||low>0xdfff)goto invalid;
			codepoint=0x10000+((codepoint-0xd800)<<10)+(low-0xdc00);
		}else if(codepoint>=0xdc00&&codepoint<=0xdfff)goto invalid;
		if(codepoint<0x80)output[used++]=(char)codepoint;
		else if(codepoint<0x800){
			output[used++]=(char)(0xc0|(codepoint>>6));
			output[used++]=(char)(0x80|(codepoint&0x3f));
		}else if(codepoint<0x10000){
			output[used++]=(char)(0xe0|(codepoint>>12));
			output[used++]=(char)(0x80|((codepoint>>6)&0x3f));
			output[used++]=(char)(0x80|(codepoint&0x3f));
		}else{
			output[used++]=(char)(0xf0|(codepoint>>18));
			output[used++]=(char)(0x80|((codepoint>>12)&0x3f));
			output[used++]=(char)(0x80|((codepoint>>6)&0x3f));
			output[used++]=(char)(0x80|(codepoint&0x3f));
		}
	}
	output[used]=0,*text=output;
	return 0;
	invalid:
	free(output),errno=EILSEQ;
	return -1;
}

static bool locale_alnum(char c){
	return (c>='0'&&c<='9')||(c>='a'&&c<='z')||(c>='A'&&c<='Z');
}

static bool locale_alpha(char c){
	return (c>='a'&&c<='z')||(c>='A'&&c<='Z');
}

/* BCP 47 (RFC 5646): language ["-" script] ["-" region] *("-" variant)
   *("-" extension) ["-" privateuse], every subtag 1-8 alphanumerics. States:
   0 wants the primary language, 1-4 follow language, script, region and a
   variant, 5 is inside an extension, 6 inside the private use sequence.
   Extlang and irregular grandfathered tags are unsupported and rejected. */
int bcd_locale_validate(const char*text,size_t length){
	size_t at=0,variants=0;
	unsigned state=0;
	uint64_t singletons=0;
	bool filled=false;
	if(!text||!length||length>BCD_LOCALE_MAX_LENGTH)return -(errno=EINVAL);
	for(size_t index=0;index<length;index++)
		if(!text[index]||(!locale_alnum(text[index])&&text[index]!='-'))
			return -(errno=EINVAL);
	while(at<=length){
		size_t end=at,alpha=0,digit=0,count;
		while(end<length&&text[end]!='-')end++;
		count=end-at;
		if(!count||count>8)return -(errno=EINVAL);
		for(size_t index=at;index<end;index++){
			alpha+=locale_alpha(text[index]);
			digit+=text[index]>='0'&&text[index]<='9';
		}
		if(count==1&&(text[at]=='x'||text[at]=='X')&&state!=6){
			if(state==5&&!filled)return -(errno=EINVAL);
			state=6,filled=false;
		}else if(state==0){
			if(alpha!=count||(count!=2&&count!=3&&count<5))
				return -(errno=EINVAL);
			state=1;
		}else if(state==6){
			filled=true;
		}else if(count==1){
			unsigned bit=text[at]<='9'?text[at]-'0':10+((text[at]|32)-'a');
			if((state==5&&!filled)||(singletons>>bit&1))
				return -(errno=EINVAL);
			singletons|=1ULL<<bit,state=5,filled=false;
		}else if(state==5){
			filled=true;
		}else if(count==4&&alpha==4&&state==1){
			state=2;
		}else if(((count==2&&alpha==2)||(count==3&&digit==3))&&state<=2){
			state=3;
		}else if(count>=5||(count==4&&text[at]>='0'&&text[at]<='9')){
			if(state!=4)variants=at;
			for(size_t previous=variants;previous<at;){
				size_t end_previous=previous,matched=0;
				while(end_previous<at&&text[end_previous]!='-')end_previous++;
				if(end_previous-previous==count){
					while(matched<count&&
						(text[previous+matched]|32)==(text[at+matched]|32))matched++;
					if(matched==count)return -(errno=EINVAL);
				}
				previous=end_previous+1;
			}
			state=4;
		}else return -(errno=EINVAL);
		at=end<length?end+1:length+1;
	}
	if((state==5||state==6)&&!filled)return -(errno=EINVAL);
	return 0;
}

int bcd_locale_validate_utf16(const void*data,size_t length){
	const uint8_t*input=data;
	if(!data||length<2||(length%2))return -(errno=EINVAL);
	for(size_t index=0;;index+=2){
		uint16_t unit=get_le16(input+index);
		if(index+2==length)return unit?-(errno=EINVAL):0;
		if(!unit)return -(errno=EINVAL);
	}
}

int bcd_set_value(
	bcd_store*store,hive_node_h node,const char*name,hive_type type,
	const void*data,size_t length
){
	bcd_object*object;
	hive_set_value value;
	if(!store||!store->hive||!node)return -(errno=EINVAL);
	if(length&&!data)return -(errno=EINVAL);
	if(store->test_fail_after&&
		store->test_write_count++==store->test_fail_after-1)
		return -(errno=EIO);
	value.key=(char*)(name?name:"");
	value.t=type,value.len=length,value.value=(char*)data;
	if(hivex_node_set_value(store->hive,node,&value,0)<0){store->failed=true;return -1;}
	for(object=store->object_list;object;object=object->next)
		for(bcd_element*element=object->element_list;element;element=element->next)
			if(element->node==node){
				element->value=hivex_node_get_value(store->hive,node,"Element");
				if(!element->value||hivex_value_type(store->hive,element->value,
					&element->value_type,&element->value_length)<0){store->failed=true;return -1;}
			}
	store->dirty=true;
	return 0;
}

int bcd_replace_file(bcd_store*store){
	char*temp;
	struct stat status;
	int descriptor,result=-1,saved;
	if(!store||!store->hive)return -(errno=EINVAL);
	if(!store->dirty)return 0;
	if(stat(store->path,&status)<0)return -1;
	if(!(temp=malloc(strlen(store->path)+16)))return -1;
	sprintf(temp,"%s.tmp.XXXXXX",store->path);
	if((descriptor=mkstemp(temp))<0)goto done;
	close(descriptor);
	if(hivex_commit(store->hive,temp,0)<0)goto fail;
	(void)chmod(temp,status.st_mode&0777);
	if(rename(temp,store->path)<0)goto fail;
	store->dirty=false,result=0;
	goto done;
	fail:
	saved=errno,unlink(temp),errno=saved;
	done:
	free(temp);
	return result;
}
