// SPDX-License-Identifier: LGPL-3.0-or-later

#include<defines.h>
#include<assert.h>
#include<ctype.h>
#include<errno.h>
#include<inttypes.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/sysfs.h>
#include<kernel/mm/memory.h>
#include<kernel/storage/block-registry.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include"block-inventory-private.h"

#define BLOCK_LINK_RETRY_MS 1000U

typedef struct block_link_desired{
	list node;
	char path[FILE_PATH_MAX];
	char target[FILE_PATH_MAX];
	uint64_t diskseq;
	uint64_t order;
	bool directory;
}block_link_desired;

typedef struct block_link_managed{
	list node;
	char path[FILE_PATH_MAX];
	char target[FILE_PATH_MAX];
	uint64_t id;
	bool seen;
}block_link_managed;

typedef struct block_link_diskseq{
	list node;
	sysfs_attribute attribute;
	char path[FILE_PATH_MAX];
	uint64_t value;
	bool registered;
	bool seen;
}block_link_diskseq;

typedef struct block_alias{
	uint64_t id;
	char path[FILE_PATH_MAX];
}block_alias;

typedef struct block_alias_snapshot{
	unsigned refs;
	size_t count;
	block_alias aliases[];
}block_alias_snapshot;

static mutex block_links_lock=mutex_initiator("block-links");
static spinlock block_alias_lock=spinlock_initiator;
static block_alias_snapshot*block_aliases;
static list*block_link_managed_list;
static list*block_link_diskseq_list;
static void block_link_retry_work(work_struct*work);
static DECLARE_DELAYED_WORK(block_link_retry,block_link_retry_work);

static void block_link_schedule_now(void){
	if(system_wq)(void)mod_delayed_work(system_wq,&block_link_retry,0);
}

static void block_link_schedule_retry(void){
	if(system_wq&&!delayed_work_pending(&block_link_retry))
		(void)schedule_delayed_work(&block_link_retry,BLOCK_LINK_RETRY_MS);
}

static int block_link_utf8(const char*text,size_t length){
	const uint8_t*s=(const uint8_t*)text;
	uint8_t a,b,c;
	if(!length||s[0]<0x80U)return 0;
	a=s[0];
	if(a>=0xc2U&&a<=0xdfU){
		if(length<2U||(s[1]&0xc0U)!=0x80U)return 0;
		return 2;
	}
	if(a>=0xe0U&&a<=0xefU){
		if(length<3U)return 0;
		b=s[1],c=s[2];
		if((c&0xc0U)!=0x80U||(b&0xc0U)!=0x80U)return 0;
		if(a==0xe0U&&b<0xa0U)return 0;
		if(a==0xedU&&b>=0xa0U)return 0;
		return 3;
	}
	if(a>=0xf0U&&a<=0xf4U){
		if(length<4U)return 0;
		b=s[1],c=s[2];
		if((b&0xc0U)!=0x80U||(c&0xc0U)!=0x80U||(s[3]&0xc0U)!=0x80U)return 0;
		if(a==0xf0U&&b<0x90U)return 0;
		if(a==0xf4U&&b>=0x90U)return 0;
		return 4;
	}
	return 0;
}

static int block_link_escape(const char*text,char*out,size_t size,bool path){
	size_t used=0;
	if(!text||!out||!size)return EINVAL;
	for(size_t i=0;text[i];){
		unsigned char ch=(unsigned char)text[i];
		int length=block_link_utf8(text+i,strlen(text+i));
		if((path&&ch=='/')||isalnum(ch)||(ch&&strchr("#+-.:=@_",ch))){
			if(used+1U>=size)return ENAMETOOLONG;
			out[used++]=(char)ch,i++;
		}else if(length>1){
			if(used+(size_t)length>=size)return ENAMETOOLONG;
			memcpy(out+used,text+i,(size_t)length);
			used+=(size_t)length,i+=(size_t)length;
		}else{
			static const char digits[]="0123456789abcdef";
			if(used+5U>=size)return ENAMETOOLONG;
			out[used++]='\\',out[used++]='x';
			out[used++]=digits[ch>>4],out[used++]=digits[ch&0x0fU],i++;
		}
	}
	out[used]=0;
	return 0;
}

static void block_link_id_component(const char*input,char*out,size_t size){
	size_t used=0;
	bool space=false;
	if(!out||!size)return;
	for(size_t i=0;input&&input[i]&&used+1U<size;){
		unsigned char ch=(unsigned char)input[i];
		int length=block_link_utf8(input+i,strlen(input+i));
		if(isspace(ch)){
			space=used!=0,i++;
			continue;
		}
		if(space){
			if(used+2U>=size)break;
			out[used++]='_',space=false;
		}
		if(length>1){
			if(used+(size_t)length>=size)break;
			memcpy(out+used,input+i,(size_t)length);
			used+=(size_t)length,i+=(size_t)length;
		}else if(isalnum(ch)||strchr("#+-.:=@_",ch))out[used++]=(char)ch,i++;
		else out[used++]='_',i++;
	}
	out[used]=0;
}

static int block_link_desired_add(
	list**links,const char*path,const char*target,
	uint64_t diskseq,uint64_t order
){
	block_link_desired*found=NULL;
	if(!links||!path||!path[0]||!target||!target[0])return EINVAL;
	for(list*at=list_first(*links);at;at=list_next(at)){
		container_val(item,at,block_link_desired,node);
		if(!strcmp(item->path,path)){
			found=item;
			break;
		}
	}
	if(found){
		if(diskseq<found->diskseq||(diskseq==found->diskseq&&order<=found->order))return 0;
		strlcpy(found->target,target,sizeof(found->target));
		found->diskseq=diskseq,found->order=order;
		return 0;
	}
	if(!(found=zalloc(sizeof(*found))))return ENOMEM;
	strlcpy(found->path,path,sizeof(found->path));
	strlcpy(found->target,target,sizeof(found->target));
	found->diskseq=diskseq,found->order=order;
	list_obj_insert(links,&found->node);
	return 0;
}

static int block_link_desired_dir_add(list**links,const char*path){
	block_link_desired*found=NULL;
	if(!links||!path||!path[0])return EINVAL;
	for(list*at=list_first(*links);at;at=list_next(at)){
		container_val(item,at,block_link_desired,node);
		if(!strcmp(item->path,path))return 0;
	}
	if(!(found=zalloc(sizeof(*found))))return ENOMEM;
	strlcpy(found->path,path,sizeof(found->path));
	found->directory=true;
	list_obj_insert(links,&found->node);
	return 0;
}

static int block_link_snapshot(blk_disk_record**records,size_t*count){
	blk_disk_record*buffer=NULL;
	size_t capacity=0,written=0,total=0;
	int r;
	if(!records||!count)return EINVAL;
	*records=NULL,*count=0;
	for(unsigned attempt=0;attempt<8U;attempt++){
		r=blk_registry_snapshot(buffer,capacity,&written,&total);
		if(r){
			kvfree(buffer);
			return r;
		}
		if(written==total){
			*records=buffer,*count=written;
			return 0;
		}
		// the last attempt keeps what it read
		if(total<=capacity||attempt==7U)break;
		kvfree(buffer);
		if(!(buffer=kvmalloc(total*sizeof(*buffer))))return ENOMEM;
		capacity=total;
	}
	*records=buffer,*count=written;
	return 0;
}

static const blk_disk_record*block_link_record_by_id(
	const blk_disk_record*records,size_t count,uint64_t id
){
	for(size_t i=0;i<count;i++)if(records[i].id==id)return &records[i];
	return NULL;
}

static bool block_link_partition(const blk_disk_record*record){
	return record&&record->parent_id&&record->partition.number;
}

static int block_link_suffix(const blk_disk_record*record,char*out,size_t size){
	int used;
	if(!out||!size)return EINVAL;
	out[0]=0;
	if(!block_link_partition(record))return 0;
	used=snprintf(out,size,"-part%u",record->partition.number);
	return used<0||(size_t)used>=size?ENAMETOOLONG:0;
}

static int block_link_mkdirs(const char*path){
	char copy[FILE_PATH_MAX],*at;
	int r;
	if(!path||!path[0]||strlen(path)>=sizeof(copy))return EINVAL;
	strlcpy(copy,path,sizeof(copy));
	for(at=copy;*at;at++)if(*at=='/'){
		*at=0;
		if(copy[0]&&(r=devfs_mkdir(copy))!=0)return r;
		*at='/';
	}
	return devfs_mkdir(copy);
}

static int block_link_mkdir_parent(const char*path){
	char copy[FILE_PATH_MAX],*slash;
	if(!path||strlen(path)>=sizeof(copy))return EINVAL;
	strlcpy(copy,path,sizeof(copy));
	if(!(slash=strrchr(copy,'/')))return 0;
	*slash=0;
	return block_link_mkdirs(copy);
}

static int block_link_target(const char*name,char*out,size_t size){
	int used;
	if(!name||!name[0]||!out||!size)return EINVAL;
	used=snprintf(out,size,"/dev/%s",name);
	return used<0||(size_t)used>=size?ENAMETOOLONG:0;
}

static int block_link_controller_component(
	const char*input,char*out,size_t size
){
	if(!input||!input[0]||!strcmp(input,".")||!strcmp(input,".."))
		return strlcpy(out,"_",size)>=size?ENAMETOOLONG:0;
	return block_link_escape(input,out,size,false);
}

/* Android controller paths are slash separated, but every component is still
 * a device name and must not be able to leave the platform directory. */
static int block_link_controller_path(const char*input,char*out,size_t size){
	char component[FILE_PATH_MAX],escaped[FILE_PATH_MAX],*copy,*at;
	size_t used=0;
	int r;
	if(!out||!size)return EINVAL;
	out[0]=0;
	if(!input||!input[0]||strlen(input)>=sizeof(component))return EINVAL;
	strlcpy(component,input,sizeof(component));
	copy=component;
	while(*copy=='/')copy++;
	for(at=copy;;at++){
		char saved;
		if(*at!='/'&&*at)continue;
		saved=*at,*at=0;
		if(copy[0]){
			if((r=block_link_controller_component(copy,escaped,sizeof(escaped)))!=0)
				return r;
			if(used&&used+1U>=size)return ENAMETOOLONG;
			if(used)out[used++]='/';
			if(used+strlen(escaped)>=size)return ENAMETOOLONG;
			memcpy(out+used,escaped,strlen(escaped));
			used+=strlen(escaped),out[used]=0;
		}
		if(!saved)break;
		copy=at+1;
	}
	return out[0]?0:EINVAL;
}

static __attribute__((noinline)) int block_link_record_controller(
	const blk_disk_record*records,size_t count,
	const blk_disk_record*record,char*out,size_t size
){
	const blk_disk_record*parent=NULL;
	const char*name=record?record->name:"disk";
	char escaped[FILE_NAME_MAX],fallback[FILE_PATH_MAX];
	if(!record||!out||!size)return EINVAL;
	if(record->identity.controller[0]&&
		block_link_controller_path(record->identity.controller,out,size)==0)return 0;
	if(record->parent_id)parent=block_link_record_by_id(records,count,record->parent_id);
	if(parent&&parent->name[0])name=parent->name;
	if(block_link_escape(name,escaped,sizeof(escaped),false)!=0)return ENAMETOOLONG;
	if(snprintf(fallback,sizeof(fallback),"virtual/%s",escaped)<0)return ENAMETOOLONG;
	return block_link_controller_path(fallback,out,size);
}

static __attribute__((noinline)) const blk_disk_record*block_link_boot_match(
	const blk_disk_record*records,size_t count,const char*text
){
	static const char*const prefixes[]={
		NULL,
		"/dev/block/platform/",
		"/dev/block/",
		"/dev/",
		"platform/",
	};
	char value[FILE_PATH_MAX],controller[FILE_NAME_MAX],*at;
	if(!text||!text[0]||strlen(text)>=sizeof(value))return NULL;
	strlcpy(value,text,sizeof(value));
	if((at=strrchr(value,'/'))&&!strcmp(at,"/by-name"))*at=0;
	if((at=strrchr(value,'/'))&&!at[1])*at=0;
	for(size_t pass=0;pass<ARRAYLEN(prefixes);pass++){
		const char*prefix=prefixes[pass];
		const char*candidate=prefix&&!strncmp(value,prefix,strlen(prefix))?
			value+strlen(prefix):value;
		if(!candidate[0])continue;
		for(size_t i=0;i<count;i++){
			const blk_disk_record*record=&records[i];
			if(record->parent_id)continue;
			if(block_link_record_controller(records,count,record,
				controller,sizeof(controller))==0&&!strcmp(candidate,controller))return record;
			if(record->identity.controller[0]&&
				!strcmp(candidate,record->identity.controller))return record;
			if(record->identity.path[0]&&
				!strcmp(candidate,record->identity.path))return record;
			if(!strcmp(candidate,record->name))return record;
		}
	}
	/* androidboot.bootdevice names the platform device without its parent path. */
	if(!strchr(value,'/')){
		const blk_disk_record*match=NULL;
		char matched[FILE_NAME_MAX];
		for(size_t i=0;i<count;i++){
			const blk_disk_record*record=&records[i];
			const char*base;
			if(record->parent_id)continue;
			if(block_link_record_controller(records,count,record,
				controller,sizeof(controller))!=0)continue;
			base=strrchr(controller,'/');
			if(strcmp(value,base?base+1:controller))continue;
			if(match&&strcmp(matched,controller))return NULL;
			match=record;
			strlcpy(matched,controller,sizeof(matched));
		}
		if(match)return match;
	}
	return NULL;
}

static __attribute__((noinline)) const blk_disk_record*block_link_boot_fallback(
	const blk_disk_record*records,size_t count
){
	blk_boot_partition boot;
	const blk_boot_partition*hint=&boot;
	const blk_disk_record*parent,*match=NULL;
	char controller[FILE_NAME_MAX],matched[FILE_NAME_MAX];
	const void*prop;
	uint32_t mbr;
	int chosen,length;
	if(!fdt_address||(chosen=of_path_offset(fdt_address,"/chosen"))<0)return NULL;
	prop=fdt_getprop(fdt_address,chosen,BLK_BOOT_PARTITION_PROP,&length);
	if(!prop||length!=(int)sizeof(*hint))return NULL;
	memcpy(&boot,prop,sizeof(boot));
	if(!hint->scheme||hint->scheme>BLK_PARTITION_ELTORITO||
		hint->signature_type>BLK_BOOT_SIGNATURE_GUID)return NULL;
	for(size_t i=0;i<count;i++){
		const blk_disk_record*record=&records[i];
		if(!record->parent_id||record->partition.scheme==BLK_PARTITION_NONE)continue;
		if(record->partition.start_lba!=hint->start_lba||
			record->partition.size_lba!=hint->size_lba)continue;
		if(hint->scheme&&record->partition.scheme!=hint->scheme)continue;
		if(hint->scheme==BLK_PARTITION_ELTORITO&&
			record->partition.boot_entry!=hint->boot_entry)continue;
		if(!(parent=block_link_record_by_id(records,count,record->parent_id)))continue;
		switch(hint->signature_type){
			case BLK_BOOT_SIGNATURE_GUID:
				if(memcmp(record->partition.unique_guid,
					hint->signature,sizeof(hint->signature)))continue;
				break;
			case BLK_BOOT_SIGNATURE_MBR:
				memcpy(&mbr,hint->signature,sizeof(mbr));
				if(parent->partition.mbr_disk_signature!=mbr)continue;
				break;
			default:break;
		}
		if(block_link_record_controller(records,count,parent,
			controller,sizeof(controller))!=0)return NULL;
		if(match&&strcmp(matched,controller))return NULL;
		match=parent;
		strlcpy(matched,controller,sizeof(matched));
	}
	return match;
}

static __attribute__((noinline)) const blk_disk_record*block_link_boot_record(
	const blk_disk_record*records,size_t count
){
	static const char*const keys[]={
		"androidboot.bootdevice",
		"androidboot.boot_devices",
	};
	const blk_disk_record*boot=NULL;
	char value[CMDLINE_VALUE_MAX];
	for(size_t pass=0;pass<ARRAYLEN(keys)&&!boot;pass++){
		const char*at;
		if(!cmdline_get_value(value,sizeof(value),keys[pass])||!value[0])continue;
		for(at=value;;){
			char item[FILE_PATH_MAX],*comma;
			strlcpy(item,at,sizeof(item));
			comma=strchr(item,',');
			if(comma)*comma=0;
			if((boot=block_link_boot_match(records,count,item)))break;
			if(!comma)break;
			at+=comma-item+1;
			if(!*at)break;
		}
	}
	if(!boot)boot=block_link_boot_fallback(records,count);
	return boot;
}

static int block_link_add(
	list**links,const char*path,const char*target,const blk_disk_record*record
){
	if(!record)return EINVAL;
	return block_link_desired_add(links,path,target,record->diskseq,record->id);
}

static __attribute__((noinline)) int block_link_add_android(
	list**links,const blk_disk_record*records,size_t count,
	const blk_disk_record*record
){
	char target[FILE_NAME_MAX+8],path[FILE_PATH_MAX];
	char controller[FILE_NAME_MAX],component[FILE_NAME_MAX];
	char platform[FILE_PATH_MAX],boot[FILE_NAME_MAX];
	const blk_disk_record*bootrecord;
	int r;
	if((r=block_link_target(record->name,target,sizeof(target)))!=0)return r;
	if(snprintf(path,sizeof(path),"block/%s",record->name)<0)return ENAMETOOLONG;
	if((r=block_link_add(links,path,target,record))!=0)return r;
	if((r=block_link_record_controller(records,count,record,controller,sizeof(controller)))!=0)
		return r;
	if(snprintf(platform,sizeof(platform),"block/platform/%s/by-name",controller)<0)
		return ENAMETOOLONG;
	if((r=block_link_desired_dir_add(links,platform))!=0)return r;
	if(block_link_partition(record)&&record->part_label[0]){
		if((r=block_link_escape(record->part_label,component,sizeof(component),false))!=0)
			return r;
		if(snprintf(path,sizeof(path),"%s/%s",platform,component)<0)return ENAMETOOLONG;
		if((r=block_link_add(links,path,target,record))!=0)return r;
	}
	if(!(bootrecord=block_link_boot_record(records,count)))return 0;
	if(bootrecord->id!=record->id&&!record->parent_id)return 0;
	if(record->parent_id&&record->parent_id!=bootrecord->id)return 0;
	if((r=block_link_record_controller(records,count,bootrecord,boot,sizeof(boot)))!=0)
		return r;
	if(snprintf(path,sizeof(path),"/dev/block/platform/%s",boot)<0)return ENAMETOOLONG;
	if((r=block_link_add(links,"block/bootdevice",path,bootrecord))!=0)return r;
	if(snprintf(path,sizeof(path),"/dev/block/platform/%s/by-name",boot)<0)
		return ENAMETOOLONG;
	return block_link_add(links,"block/by-name",path,bootrecord);
}

static int block_link_usb_revision_path(
	const char*path,unsigned revision,char*out,size_t size
){
	const char*at;
	int used;
	if(!path||!revision||!out||!size||!(at=strstr(path,"usb-")))return ENOENT;
	used=snprintf(out,size,"%.*susbv%u-%s",(int)(at-path),path,revision,at+4);
	return used<0||(size_t)used>=size?ENAMETOOLONG:0;
}

static __attribute__((noinline)) int block_link_add_id(
	list**links,const blk_disk_record*record,const char*suffix
){
	const blk_disk_identity*id=&record->identity;
	char path[FILE_PATH_MAX],target[FILE_PATH_MAX];
	char model[128],vendor[128],serial[160],part[FILE_NAME_MAX];
	char buffer[FILE_PATH_MAX];
	int used,r;
	if((r=block_link_target(record->name,target,sizeof(target)))!=0)return r;
	if(!strcmp(id->bus,"virtio")&&id->serial[0]){
		block_link_id_component(id->serial,part,sizeof(part));
		if((used=snprintf(path,sizeof(path),"disk/by-id/virtio-%s%s",part,suffix))<0||
			(size_t)used>=sizeof(path))return ENAMETOOLONG;
		return block_link_add(links,path,target,record);
	}
	if(!strcmp(id->bus,"nvme")){
		if(id->designator[0]){
			if((r=block_link_escape(id->designator,part,
				sizeof(part),false))!=0)return r;
			if((used=snprintf(path,sizeof(path),"disk/by-id/nvme-%s%s",part,suffix))<0||
				(size_t)used>=sizeof(path))return ENAMETOOLONG;
			if((r=block_link_add(links,path,target,record))!=0)return r;
		}
		if(id->model[0]||id->serial[0]){
			block_link_id_component(id->model,model,sizeof(model));
			block_link_id_component(id->serial,serial,sizeof(serial));
			if(model[0]&&serial[0])
				used=snprintf(buffer,sizeof(buffer),"%s_%s",model,serial);
			else strlcpy(buffer,model[0]?model:serial,sizeof(buffer));
			if(id->namespace_valid&&id->namespace_id==1){
				if((used=snprintf(path,sizeof(path),"disk/by-id/nvme-%s%s",
					buffer,suffix))<0||
					(size_t)used>=sizeof(path))return ENAMETOOLONG;
				if((r=block_link_add(links,path,target,record))!=0)return r;
			}
			if(id->namespace_valid){
				if((used=snprintf(path,sizeof(path),"disk/by-id/nvme-%s_%u%s",
					buffer,id->namespace_id,suffix))<0||
					(size_t)used>=sizeof(path))
					return ENAMETOOLONG;
				if((r=block_link_add(links,path,target,record))!=0)return r;
			}
		}
		return 0;
	}
	if(id->usb_serial[0]||id->usb_product[0]){
		const char*usbvendor=id->vendor[0]?id->vendor:id->usb_vendor;
		const char*usbmodel=id->model[0]?id->model:id->usb_product;
		block_link_id_component(usbvendor,vendor,sizeof(vendor));
		block_link_id_component(usbmodel,model,sizeof(model));
		block_link_id_component(id->usb_serial,serial,sizeof(serial));
		used=snprintf(buffer,sizeof(buffer),"%s%s%s%s%s",
			vendor,vendor[0]&&model[0]?"_":"",model,
			(vendor[0]||model[0])&&serial[0]?"_":"",serial);
		if(used<0||(size_t)used>=sizeof(buffer))return ENAMETOOLONG;
		if(id->scsi_valid&&
			(used=snprintf(buffer+used,sizeof(buffer)-used,"-%u:%u",
			id->scsi_target,id->scsi_lun))<0)return ENAMETOOLONG;
		if((size_t)used>=sizeof(buffer))return ENAMETOOLONG;
		if((used=snprintf(path,sizeof(path),"disk/by-id/usb-%s%s",buffer,suffix))<0||
			(size_t)used>=sizeof(path))return ENAMETOOLONG;
		return block_link_add(links,path,target,record);
	}
	if(id->scsi_id[0]){
		block_link_id_component(id->scsi_id,part,sizeof(part));
		if((used=snprintf(path,sizeof(path),"disk/by-id/scsi-%s%s",part,suffix))<0||
			(size_t)used>=sizeof(path))return ENAMETOOLONG;
		return block_link_add(links,path,target,record);
	}
	return 0;
}

static __attribute__((noinline)) int block_link_add_path(
	list**links,const blk_disk_record*record,const char*suffix
){
	const blk_disk_identity*id=&record->identity;
	char path[FILE_PATH_MAX],target[FILE_NAME_MAX+8],component[FILE_NAME_MAX];
	char revised[FILE_NAME_MAX];
	int used,r;
	if(!id->path[0])return 0;
	if((r=block_link_escape(id->path,component,sizeof(component),false))!=0)return r;
	if((r=block_link_target(record->name,target,sizeof(target)))!=0)return r;
	if((used=snprintf(path,sizeof(path),"disk/by-path/%s%s",component,suffix))<0||
		(size_t)used>=sizeof(path))return ENAMETOOLONG;
	if((r=block_link_add(links,path,target,record))!=0)return r;
	if(!strcmp(id->bus,"virtio")&&!strncmp(id->path,"pci-",4)){
		if((used=snprintf(path,sizeof(path),"disk/by-path/virtio-%s%s",
			component,suffix))<0||
			(size_t)used>=sizeof(path))return ENAMETOOLONG;
		if((r=block_link_add(links,path,target,record))!=0)return r;
	}
	if(block_link_usb_revision_path(id->path,id->usb_revision,revised,sizeof(revised))==0&&
		strcmp(revised,id->path)){
		if((r=block_link_escape(revised,component,sizeof(component),false))!=0)return r;
		if((used=snprintf(path,sizeof(path),"disk/by-path/%s%s",component,suffix))<0||
			(size_t)used>=sizeof(path))return ENAMETOOLONG;
		if((r=block_link_add(links,path,target,record))!=0)return r;
	}
	return 0;
}

static void block_link_guid(const uint8_t*guid,char*out,size_t size){
	snprintf(out,size,
		"%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
		guid[3],guid[2],guid[1],guid[0],guid[5],guid[4],guid[7],guid[6],
		guid[8],guid[9],guid[10],guid[11],guid[12],guid[13],guid[14],guid[15]);
}

static bool block_link_retryable(int error){
	switch(error){
		case EAGAIN:case EBUSY:case ENODEV:case ENOMEM:case ESTALE:return true;
		default:return false;
	}
}

static void block_link_build_error(int error,int*result,bool*retry){
	if(!error)return;
	if(!*result)*result=error;
	if(block_link_retryable(error))*retry=true;
}

static __attribute__((noinline)) int block_link_metadata(
	const blk_disk_record*record,fs_volume_metadata*metadata,bool*retry
){
	fs_driver**drivers=NULL;
	gendisk*disk=NULL;
	size_t written=0,total=0;
	int r=0;
	if(!record||!metadata||!retry)return EINVAL;
	memzero(metadata,sizeof(*metadata));
	if(!record->media_present)return 0;
	if(!(disk=blk_disk_probe_get_by_id(record->id)))return 0;
	if((r=fs_driver_snapshot(NULL,0,&written,&total))!=0)goto out;
	if(total>SIZE_MAX/sizeof(*drivers)){
		r=EOVERFLOW;
		goto out;
	}
	if(total&&!(drivers=calloc(total,sizeof(*drivers)))){
		r=ENOMEM;
		goto out;
	}
	if((r=fs_driver_snapshot(drivers,total,&written,&total))!=0)goto out;
	for(size_t i=0;i<written;i++){
		fs_driver*driver=drivers[i];
		bool alias=false;
		if(!driver||!driver->fs_probe_metadata)continue;
		for(size_t before=0;before<i;before++)
			if(drivers[before]->fs_probe_metadata==driver->fs_probe_metadata){
				alias=true;
				break;
			}
		if(alias)continue;
		fs_volume_metadata candidate;
		memzero(&candidate,sizeof(candidate));
		r=driver->fs_probe_metadata(disk,&candidate);
		if(!r){
			if(candidate.uuid[0]||candidate.label[0]){
				*metadata=candidate;
				break;
			}
			r=0;
			continue;
		}
		if(block_link_retryable(r)){
			*retry=true;
			r=0;
			break;
		}
		if(r==ENOMEM)break;
		r=0;
	}
out:
	free(drivers);
	if(disk)blk_disk_probe_put(disk);
	return r;
}

static __attribute__((noinline)) int block_link_add_metadata(
	list**links,const blk_disk_record*record,const fs_volume_metadata*metadata
){
	char path[FILE_PATH_MAX],target[FILE_PATH_MAX],component[FILE_PATH_MAX];
	int used,r;
	if(!metadata->uuid[0]&&!metadata->label[0])return 0;
	if((r=block_link_target(record->name,target,sizeof(target)))!=0)return r;
	if(metadata->uuid[0]){
		if((r=block_link_escape(metadata->uuid,component,sizeof(component),false))!=0)
			return r;
		if((used=snprintf(path,sizeof(path),"disk/by-uuid/%s",component))<0||
			(size_t)used>=sizeof(path))return ENAMETOOLONG;
		if((r=block_link_add(links,path,target,record))!=0)return r;
	}
	if(metadata->label[0]){
		if((r=block_link_escape(metadata->label,component,sizeof(component),false))!=0)
			return r;
		if((used=snprintf(path,sizeof(path),"disk/by-label/%s",component))<0||
			(size_t)used>=sizeof(path))return ENAMETOOLONG;
		if((r=block_link_add(links,path,target,record))!=0)return r;
	}
	return 0;
}

static __attribute__((noinline)) int block_link_add_partition(
	list**links,const blk_disk_record*record
){
	char target[FILE_PATH_MAX],path[FILE_PATH_MAX],value[FILE_NAME_MAX];
	int used,r;
	if((r=block_link_target(record->name,target,sizeof(target)))!=0)return r;
	if(record->partition.scheme==BLK_PARTITION_GPT){
		static const uint8_t zero[16]={0};
		if(memcmp(record->partition.unique_guid,zero,sizeof(zero))){
			block_link_guid(record->partition.unique_guid,value,sizeof(value));
			if((used=snprintf(path,sizeof(path),"disk/by-partuuid/%s",value))<0||
				(size_t)used>=sizeof(path))return ENAMETOOLONG;
			if((r=block_link_add(links,path,target,record))!=0)return r;
		}
		if(record->part_label[0]){
			if((r=block_link_escape(record->part_label,value,sizeof(value),false))!=0)
				return r;
			if((used=snprintf(path,sizeof(path),"disk/by-partlabel/%s",value))<0||
				(size_t)used>=sizeof(path))return ENAMETOOLONG;
			if((r=block_link_add(links,path,target,record))!=0)return r;
		}
	}else if(record->partition.scheme==BLK_PARTITION_MBR&&
		record->partition.mbr_disk_signature&&record->partition.number){
		snprintf(value,sizeof(value),"%08x-%02x",
			record->partition.mbr_disk_signature,record->partition.number);
		if((used=snprintf(path,sizeof(path),"disk/by-partuuid/%s",value))<0||
			(size_t)used>=sizeof(path))return ENAMETOOLONG;
		if((r=block_link_add(links,path,target,record))!=0)return r;
	}
	if(!record->parent_id&&record->identity.designator[0]){
		if((r=block_link_escape(record->identity.designator,value,sizeof(value),false))!=0)
			return r;
		if((used=snprintf(path,sizeof(path),"disk/by-designator/%s",value))<0||
			(size_t)used>=sizeof(path))return ENAMETOOLONG;
		if((r=block_link_add(links,path,target,record))!=0)return r;
	}
	return 0;
}

static int block_link_desired_build(
	blk_disk_record*records,size_t count,list**links,bool*retry
){
	char suffix[32],target[FILE_PATH_MAX],path[FILE_PATH_MAX];
	int result=0,r;
	for(size_t i=0;i<count;i++){
		blk_disk_record*record=&records[i];
		fs_volume_metadata metadata;
		if((r=block_link_suffix(record,suffix,sizeof(suffix)))!=0){
			block_link_build_error(r,&result,retry);
			continue;
		}
		block_link_build_error(
			block_link_add_android(links,records,count,record),&result,retry);
		block_link_build_error(block_link_add_id(links,record,suffix),&result,retry);
		block_link_build_error(block_link_add_path(links,record,suffix),&result,retry);
		block_link_build_error(block_link_add_partition(links,record),&result,retry);
		if(!(r=block_link_target(record->name,target,sizeof(target)))){
			if(snprintf(path,sizeof(path),"disk/by-diskseq/%"FMT_U64"%s",
				record->diskseq,suffix)<0)r=ENAMETOOLONG;
			else r=block_link_add(links,path,target,record);
		}
		block_link_build_error(r,&result,retry);
		if((r=block_link_metadata(record,&metadata,retry))!=0)
			block_link_build_error(r,&result,retry);
		else block_link_build_error(
			block_link_add_metadata(links,record,&metadata),&result,retry);
	}
	return result;
}

static block_link_managed*block_link_find_managed(const char*path){
	for(list*at=list_first(block_link_managed_list);at;at=list_next(at)){
		container_val(managed,at,block_link_managed,node);
		if(!strcmp(managed->path,path))return managed;
	}
	return NULL;
}

static int block_link_remove(const char*path,const char*target){
	char current[FILE_PATH_MAX];
	size_t used=0;
	int r;
	if(!path||!target)return EINVAL;
	r=devfs_unlink(path,target);
	if(!r||r==ENOENT)return 0;
	if(r!=ENODEV)return r;
	r=devfs_readlink(path,current,sizeof(current),&used);
	if(r==ENOENT||r==ENODEV)return 0;
	if(r)return r;
	if(used>=sizeof(current))return ENAMETOOLONG;
	current[used]=0;
	return devfs_unlink(path,current);
}

static int block_link_create(const char*path,const char*target){
	char current[FILE_PATH_MAX];
	size_t used=0;
	int r;
	if((r=block_link_mkdir_parent(path))!=0)return r;
	r=devfs_symlink(path,target);
	if(r!=EEXIST)return r;
	if((r=devfs_readlink(path,current,sizeof(current),&used))!=0)return r;
	if(used>=sizeof(current))return ENAMETOOLONG;
	current[used]=0;
	if(!strcmp(current,target))return 0;
	if((r=devfs_unlink(path,current))!=0)return r;
	return devfs_symlink(path,target);
}

static int block_link_managed_add(const char*path,const char*target,uint64_t id){
	block_link_managed*managed;
	if(!(managed=zalloc(sizeof(*managed))))return ENOMEM;
	strlcpy(managed->path,path,sizeof(managed->path));
	strlcpy(managed->target,target,sizeof(managed->target));
	managed->id=id;
	managed->seen=true;
	return list_obj_insert(&block_link_managed_list,&managed->node);
}

static int block_link_apply(list*desired){
	int result=0,r;
	for(list*at=list_first(block_link_managed_list);at;at=list_next(at)){
		container_val(managed,at,block_link_managed,node);
		managed->seen=false;
	}
	for(list*at=list_first(desired);at;at=list_next(at)){
		container_val(want,at,block_link_desired,node);
		block_link_managed*managed=block_link_find_managed(want->path);
		if(want->directory){
			if((r=block_link_mkdirs(want->path))!=0&&!result)result=r;
			continue;
		}
		if(managed&&!strcmp(managed->target,want->target)){
			managed->id=want->order;
			managed->seen=true;
			continue;
		}
		if(managed){
			if((r=block_link_remove(managed->path,managed->target))!=0){
				if(!result)result=r;
				continue;
			}
			list_obj_strip(&block_link_managed_list,&managed->node);
			free(managed),managed=NULL;
		}
		if((r=block_link_create(want->path,want->target))!=0){
			if(!result)result=r;
			continue;
		}
		if((r=block_link_managed_add(want->path,want->target,want->order))!=0&&!result)
			result=r;
	}
	for(list*at=list_first(block_link_managed_list),*next;at;at=next){
		container_val(managed,at,block_link_managed,node);
		next=list_next(at);
		if(managed->seen)continue;
		if((r=block_link_remove(managed->path,managed->target))!=0){
			if(!result)result=r;
			continue;
		}
		list_obj_strip(&block_link_managed_list,&managed->node);
		free(managed);
	}
	return result;
}

void block_links_foreach_alias(uint64_t id,block_alias_fn fn,void*priv){
	block_alias_snapshot*snapshot;
	if(!fn)return;
	spinlock_lock(&block_alias_lock);
	snapshot=block_aliases;
	if(snapshot)snapshot->refs++;
	spinlock_unlock(&block_alias_lock);
	if(!snapshot)return;
	for(size_t i=0;i<snapshot->count;i++)
		if(snapshot->aliases[i].id==id)fn(priv,snapshot->aliases[i].path);
	spinlock_lock(&block_alias_lock);
	bool last=!--snapshot->refs;
	spinlock_unlock(&block_alias_lock);
	if(last)kvfree(snapshot);
}

/* Publish completed links without making readers join filesystem probes. */
static int block_alias_publish(void){
	block_alias_snapshot*snapshot,*old;
	size_t count=0,index=0;
	for(list*at=list_first(block_link_managed_list);at;at=list_next(at))count++;
	if(count>(SIZE_MAX-sizeof(*snapshot))/sizeof(block_alias))return EOVERFLOW;
	if(!(snapshot=kvmalloc(sizeof(*snapshot)+count*sizeof(block_alias))))return ENOMEM;
	snapshot->count=count,snapshot->refs=1;
	for(list*at=list_first(block_link_managed_list);at;at=list_next(at)){
		container_val(managed,at,block_link_managed,node);
		snapshot->aliases[index].id=managed->id;
		strlcpy(snapshot->aliases[index++].path,managed->path,FILE_PATH_MAX);
	}
	spinlock_lock(&block_alias_lock);
	old=block_aliases;
	block_aliases=snapshot;
	bool last=old&&!--old->refs;
	spinlock_unlock(&block_alias_lock);
	if(last)kvfree(old);
	return 0;
}

static block_link_diskseq*block_link_find_diskseq(const char*path){
	for(list*at=list_first(block_link_diskseq_list);at;at=list_next(at)){
		container_val(item,at,block_link_diskseq,node);
		if(!strcmp(item->path,path))return item;
	}
	return NULL;
}

static int block_link_diskseq_get_size(void*context,size_t*size){
	block_link_diskseq*item=context;
	char value[32];
	int used;
	if(!item||!size)return EINVAL;
	used=snprintf(value,sizeof(value),"%"FMT_U64"\n",
		__atomic_load_n(&item->value,__ATOMIC_ACQUIRE));
	if(used<0||(size_t)used>=sizeof(value))return EOVERFLOW;
	*size=(size_t)used;
	return 0;
}

static int block_link_diskseq_read(
	void*context,uint64_t offset,void*buffer,size_t size,size_t*done
){
	block_link_diskseq*item=context;
	char value[32];
	size_t total;
	int used,r;
	if(!item||!buffer||!done)return EINVAL;
	*done=0;
	if((r=block_link_diskseq_get_size(item,&total))!=0)return r;
	used=snprintf(value,sizeof(value),"%"FMT_U64"\n",
		__atomic_load_n(&item->value,__ATOMIC_ACQUIRE));
	if(used<0||(size_t)used>=sizeof(value))return EOVERFLOW;
	if(offset<total){
		*done=MIN(size,total-(size_t)offset);
		memcpy(buffer,value+(size_t)offset,*done);
	}
	return 0;
}

static block_link_diskseq*block_link_diskseq_new(const char*path,uint64_t value){
	block_link_diskseq*item;
	int r;
	if(!(item=zalloc(sizeof(*item))))return NULL;
	strlcpy(item->path,path,sizeof(item->path));
	item->value=value;
	item->attribute.path=item->path;
	item->attribute.mode=0444;
	item->attribute.context=item;
	item->attribute.read=block_link_diskseq_read;
	item->attribute.get_size=block_link_diskseq_get_size;
	if((r=sysfs_register_attribute(&item->attribute))!=0){
		free(item);
		errno=r;
		return NULL;
	}
	item->registered=true;
	list_obj_insert(&block_link_diskseq_list,&item->node);
	return item;
}

static int block_link_diskseq_sync(blk_disk_record*records,size_t count){
	int result=0,r;
	for(list*at=list_first(block_link_diskseq_list);at;at=list_next(at)){
		container_val(item,at,block_link_diskseq,node);
		item->seen=false;
	}
	for(size_t i=0;i<count;i++){
		blk_disk_record*record=&records[i];
		char path[FILE_PATH_MAX];
		block_link_diskseq*item;
		if(record->parent_id)continue;
		if(snprintf(path,sizeof(path),"/block/%s/diskseq",record->name)<0)
			return ENAMETOOLONG;
		if((item=block_link_find_diskseq(path))){
			__atomic_store_n(&item->value,record->diskseq,__ATOMIC_RELEASE);
			item->seen=true;
			continue;
		}
		if(!(item=block_link_diskseq_new(path,record->diskseq))){
			if(!result)result=errno?:ENOMEM;
			continue;
		}
		item->seen=true;
	}
	for(list*at=list_first(block_link_diskseq_list),*next;at;at=next){
		container_val(item,at,block_link_diskseq,node);
		next=list_next(at);
		if(item->seen)continue;
		if((r=sysfs_unregister_attribute(&item->attribute))!=0){
			if(!result)result=r;
			continue;
		}
		item->registered=false;
		list_obj_strip(&block_link_diskseq_list,&item->node);
		free(item);
	}
	return result;
}

static void block_link_desired_free(list*desired){
	for(list*at=list_first(desired),*next;at;at=next){
		container_val(want,at,block_link_desired,node);
		next=list_next(at);
		list_obj_strip(&desired,&want->node);
		free(want);
	}
}

static int block_link_reconcile(void){
	blk_disk_record*records=NULL;
	list*desired=NULL;
	size_t count=0;
	bool retry=false;
	int first=0,r;
	if((r=block_link_snapshot(&records,&count))!=0)goto out;
	first=block_link_diskseq_sync(records,count);
	block_link_build_error(
		block_link_desired_build(records,count,&desired,&retry),&first,&retry);
	block_link_build_error(block_link_apply(desired),&first,&retry);
	block_link_build_error(block_alias_publish(),&first,&retry);
	r=first?:retry?EAGAIN:0;
out:
	block_link_desired_free(desired);
	kvfree(records);
	return r;
}

static void block_link_retry_work(work_struct*work){
	int r;
	(void)work;
	mutex_lock_uninterruptible(&block_links_lock);
	r=block_link_reconcile();
	mutex_unlock(&block_links_lock);
	if(r&&block_link_retryable(r))block_link_schedule_retry();
	else if(r)log_warn("block links: %s",strerror(r));
}

static void block_links_changed(uint64_t generation,uint64_t id,blk_registry_event event){
	(void)generation;
	(void)id;
	(void)event;
	block_link_schedule_now();
}

static void block_links_initialize(void){
	block_link_schedule_now();
}

REGISTER_BLOCK_OBSERVER(block_links,block_links_changed);
REGISTER_TASK_INIT(block_links_initialize);
