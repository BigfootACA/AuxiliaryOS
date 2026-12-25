/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * SCSI direct-access block devices
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/of.h>
#include<kernel/storage/scsi.h>
#include<kernel/storage/block-registry.h>
#include<kernel/storage/ufs-readonly.h>
#include"scsi-internal.h"

#define SCSI_ROM_MAJOR 11U
#define SCSI_MINOR_STRIDE (BLOCK_LEGACY_PARTITIONS + 1U)

static spinlock disk_lock=spinlock_initiator;
static unsigned next_disk;
static unsigned next_rom;

static void disk_name(char*name,size_t size,unsigned index){
	char suffix[4]={0};
	if(index<26)suffix[0]=(char)('a'+index);
	else{
		index-=26;
		suffix[0]=(char)('a'+index/26);
		suffix[1]=(char)('a'+index%26);
	}
	strlcpy(name,"sd",size);
	strlcat(name,suffix,size);
}

static void rom_name(char*name,size_t size,unsigned index){
	char suffix[8];
	size_t at=sizeof(suffix)-1;
	suffix[at]=0;
	do suffix[--at]=(char)('0'+index%10U),index/=10U; while(index);
	strlcpy(name,"sr",size);
	strlcat(name,suffix+at,size);
}

static void bio_copy(bio*b,size_t offset,void*buffer,size_t length,bool to_bio){
	uint8_t*buf=buffer;
	for(size_t i=0;i<b->vec_count&&length;i++){
		size_t take;
		if(offset>=b->vecs[i].len){
			offset-=b->vecs[i].len;
			continue;
		}
		take=MIN(length,b->vecs[i].len-offset);
		if(to_bio)memcpy((uint8_t*)bio_vec_data(&b->vecs[i])+offset,buf,take);
		else memcpy(buf,(uint8_t*)bio_vec_data(&b->vecs[i])+offset,take);
		buf+=take,length-=take,offset=0;
	}
}

static int scsi_disk_submit(gendisk*disk,bio*b){
	scsi_device*d=disk?disk->private:NULL;
	size_t offset=0,max_bytes,chunk;
	bio_crypt_ctx crypt_ctx;
	uint8_t*bounce=NULL;
	uint64_t ratio,lba,logical_blocks;
	unsigned sector_size;
	int r=0;
	if(unlikely(!d||!b||!d->online||!d->host->online)){
		r=ENODEV;
		goto out;
	}
	if(unlikely(b->op==BIO_WRITE&&blk_disk_read_only(&d->disk))){
		r=EROFS;
		goto out;
	}
	sector_size=__atomic_load_n(&d->sector_size,__ATOMIC_RELAXED);
	logical_blocks=__atomic_load_n(&d->logical_blocks,__ATOMIC_RELAXED);
	ratio=sector_size/BLOCK_SECTOR_SIZE;
	if(unlikely(!ratio||b->sector%ratio||b->bytes%sector_size)){
		r=EINVAL;
		goto out;
	}
	if(unlikely((size_t)d->host->max_sectors>SIZE_MAX/BLOCK_SECTOR_SIZE)){
		r=EOVERFLOW;
		goto out;
	}
	if(b->op==BIO_DISCARD||b->op==BIO_SECURE_ERASE){
		uint64_t blocks;
		if(b->op==BIO_SECURE_ERASE||!d->discard_supported){r=ENOTSUP;goto out;}
		if(unlikely(b->sector%ratio||b->bytes%sector_size)){r=EINVAL;goto out;}
		blocks=b->bytes/sector_size;
		if(unlikely(blocks>UINT32_MAX)){r=E2BIG;goto out;}
		r=scsi_unmap(d,b->sector/ratio,(uint32_t)blocks);
		goto out;
	}
	max_bytes=(size_t)d->host->max_sectors*BLOCK_SECTOR_SIZE;
	max_bytes-=max_bytes%sector_size;
	if(b->crypt_ctx){
		unsigned unit=b->crypt_ctx->bc_key->crypto_cfg.data_unit_size;
		unsigned align;
		if(unlikely(unit%sector_size&&sector_size%unit)){
			r=EINVAL;
			goto out;
		}
		align=MAX(unit,sector_size);
		max_bytes-=max_bytes%align;
	}
	if(unlikely(!max_bytes)){
		r=E2BIG;
		goto out;
	}
	{
		uint64_t first=b->sector/ratio;
		uint64_t blocks=b->bytes/sector_size;
		if(unlikely(first>logical_blocks||blocks>logical_blocks-first)){
			r=EIO;
			goto out;
		}
	}
	if(unlikely(!(bounce=malloc(MIN(b->bytes,max_bytes))))){
		r=ENOMEM;
		goto out;
	}
	while(offset<b->bytes){
		uint32_t blocks;
		chunk=MIN(b->bytes-offset,max_bytes);
		blocks=(uint32_t)(chunk/sector_size);
		lba=b->sector/ratio+offset/sector_size;
		if(unlikely(lba>logical_blocks||blocks>logical_blocks-lba)){
			r=EIO;
			break;
		}
		if(b->crypt_ctx){
			crypt_ctx=*b->crypt_ctx;
			if(unlikely((r=bio_crypt_ctx_advance(&crypt_ctx,offset))!=0))break;
		}
		if(b->op==BIO_WRITE){
			bio_copy(b,offset,bounce,chunk,false);
			r=scsi_write_blocks_crypt(d,lba,blocks,bounce,b->crypt_ctx?&crypt_ctx:NULL,b->crypt_keyslot);
		}else{
			r=scsi_read_blocks_crypt(d,lba,blocks,bounce,b->crypt_ctx?&crypt_ctx:NULL,b->crypt_keyslot);
			if(!r)bio_copy(b,offset,bounce,chunk,true);
		}
		if(unlikely(r!=0))break;
		offset+=chunk;
	}
out:
	if(bounce&&b->crypt_ctx)explicit_bzero(bounce,MIN(b->bytes,max_bytes));
	free(bounce);
	bio_endio(b,r);
	return 0;
}

static int scsi_disk_flush(gendisk*disk){
	scsi_device*d=disk?disk->private:NULL;
	if(unlikely(!d||!d->online||!d->host->online))RET(ENODEV);
	if(d->host->readonly_policy&&blk_readonly_window_open(d->host->readonly_policy)&&
		!qcom_ufs_readonly_window_allows(disk))RET(EROFS);
	return scsi_synchronize_cache(d);
}

static int scsi_disk_boot_lun_read(gendisk*disk,uint8_t*value){
	scsi_device*d=disk?disk->private:NULL;
	if(!d||!d->host||!d->host->template||
		!d->host->template->boot_lun_read)return ENOTSUP;
	return d->host->template->boot_lun_read(d->host,value);
}

static int scsi_disk_boot_lun_write(gendisk*disk,uint8_t value){
	scsi_device*d=disk?disk->private:NULL;
	if(!d||!d->host||!d->host->template||
		!d->host->template->boot_lun_write)return ENOTSUP;
	return d->host->template->boot_lun_write(d->host,value);
}

static const block_device_operations scsi_disk_ops={
	.submit=scsi_disk_submit,
	.flush=scsi_disk_flush,
	.boot_lun_read=scsi_disk_boot_lun_read,
	.boot_lun_write=scsi_disk_boot_lun_write,
};

scsi_device*scsi_disk_device(gendisk*disk){
	if(!disk||disk->ops!=&scsi_disk_ops)return NULL;
	scsi_device*device=disk->private;
	if(!device||&device->disk!=disk)return NULL;
	return device;
}

static void scsi_controller_name(device*dev,char*out,size_t size){
	char*path=NULL,*base,*at,*next,*parent;
	char component[FILE_NAME_MAX];
	size_t used=0;
	if(!out||!size)return;
	out[0]=0;
	if(dev&&(path=of_get_path(&dev->of,NULL))){
		parent=path;
		while(*parent=='/')parent++;
		for(base=parent;;base=next+1){
			bool last=!(next=strchr(base,'/'));
			if(next)*next=0;
			if((at=strchr(base,'@'))&&last&&at[1])
				snprintf(component,sizeof(component),"%s.%.*s",
					at+1,(int)(at-base),base);
			else{
				if(at)*at=0;
				strlcpy(component,base,sizeof(component));
			}
			if(component[0]){
				if(used&&used+1U>=size)break;
				if(used)out[used++]='/';
				used+=strlcpy(out+used,component,size-used);
				if(used>=size)break;
			}
			if(last)break;
		}
		free(path);
	}
	if(!out[0]&&dev)strlcpy(out,dev->id,size);
}

static size_t scsi_field_length(const uint8_t*data,size_t length){
	while(length&&(data[length-1]==' '||!data[length-1]))length--;
	return length;
}

void scsi_host_set_usb_path(scsi_host*host,const char*ports,unsigned config,unsigned interface){
	char controller[FILE_NAME_MAX],name[FILE_PATH_MAX];
	const char*base;
	if(!host||!host->dev||!ports)return;
	if(strchr(host->dev->id,':'))
		snprintf(controller,sizeof(controller),"pci-%s",host->dev->id);
	else{
		scsi_controller_name(host->dev,name,sizeof(name));
		base=strrchr(name,'/');
		snprintf(controller,sizeof(controller),"platform-%s",base?base+1:name);
	}
	if(config)snprintf(host->disk_path,sizeof(host->disk_path),
		"%s-usb-0:%s:%u.%u",controller,ports,config,interface);
	else snprintf(host->disk_path,sizeof(host->disk_path),"%s-usb-0:%s",controller,ports);
}

static int scsi_vpd_read(scsi_device*d,uint8_t page,uint8_t*buffer,size_t size,size_t*actual){
	if(!d||!buffer||!size||size>UINT8_MAX||!actual)return EINVAL;
	*actual=0;
	return scsi_inquiry_vpd(d,page,buffer,size,actual);
}

static unsigned scsi_id_rank(const uint8_t*data,size_t length){
	unsigned code,type;
	if(length<4U||(data[1]&0x30U)||!data[3])return 0;
	code=data[0]&0x0fU,type=data[1]&0x0fU;
	if(code!=1U&&code!=2U)return 0;
	switch(type){
		case 3:
			if(code==1U&&data[3]&&(data[4]>>4)==6U)return 1;
			if(code==2U&&data[3]&&(data[4]>>4)==6U)return 2;
			if(code==1U&&data[3]&&(data[4]>>4)==5U)return 3;
			if(code==2U&&data[3]&&(data[4]>>4)==5U)return 4;
			return code==1U?5:6;
		case 2:return code==1U?7:8;
		case 1:return code==1U?9:10;
		case 0:return code==1U?11:12;
		default:return 0;
	}
}

static const uint8_t*scsi_id_descriptor(
	const uint8_t*page,size_t actual,unsigned*best_rank
){
	const uint8_t*best=NULL;
	unsigned rank,best_score=UINT_MAX;
	for(size_t offset=4;offset+4U<=actual;){
		size_t length=page[offset+3];
		if(!length||offset+4U+length>actual)break;
		rank=scsi_id_rank(page+offset,length);
		if(rank&&rank<best_score)best=page+offset,best_score=rank;
		offset+=4U+length;
	}
	if(best_rank)*best_rank=best_score;
	return best;
}

static uint8_t scsi_designator_score(const uint8_t*data,size_t length){
	uint8_t type,score=0;
	if(length<4U||(data[1]&0x30U)||!data[3])return 0;
	type=data[1]&0x0fU;
	switch(type){
		case 8:score=9;break;
		case 3:
			switch(data[4]>>4){
				case 6:score=8;break;
				case 5:score=5;break;
				case 4:score=4;break;
				case 3:score=1;break;
			}
			break;
		case 2:
			if(data[3]==16)score=7;
			else if(data[3]==12)score=6;
			else if(data[3]==8)score=3;
			break;
		case 1:score=1;break;
	}
	return score;
}

static void scsi_hex(char*out,size_t size,const uint8_t*data,size_t length){
	static const char digits[]="0123456789abcdef";
	size_t used=0;
	for(size_t i=0;i<length&&used+2U<size;i++){
		out[used++]=digits[data[i]>>4];
		out[used++]=digits[data[i]&0x0fU];
	}
	out[used]=0;
}

static bool scsi_fixed_string(
	char*out,size_t size,size_t*used,const char*source,size_t width
){
	size_t length=source?strnlen(source,width):0;
	if(*used+width>=size)return false;
	memcpy(out+*used,source,length);
	memset(out+*used+length,' ',width-length);
	*used+=width,out[*used]=0;
	return true;
}

static bool scsi_page80_id(
	scsi_device*d,const uint8_t*page,size_t actual,char*out,size_t size
){
	size_t used=1,length;
	if(!size)return false;
	out[0]='S',out[1]=0;
	if(!scsi_fixed_string(out,size,&used,d->vendor,8U)||
		!scsi_fixed_string(out,size,&used,d->model,16U))return false;
	length=MIN(actual-4U,size-used-1U);
	memcpy(out+used,page+4,length),used+=length,out[used]=0;
	return true;
}

static bool scsi_page83_id(
	scsi_device*d,const uint8_t*page,size_t actual,char*out,size_t size
){
	static const char digits[]="0123456789abcdef";
	unsigned rank=UINT_MAX;
	const uint8_t*best=scsi_id_descriptor(page,actual,&rank);
	unsigned code;
	size_t used=1,length;
	if(!best||!size)return false;
	out[0]=digits[best[1]&0x0fU],out[1]=0;
	if((best[1]&0x0fU)==0U&&
		(!scsi_fixed_string(out,size,&used,d->vendor,8U)||
		!scsi_fixed_string(out,size,&used,d->model,16U)))return false;
	code=best[0]&0x0fU,length=best[3];
	if(code==2U){
		if(used+length>=size)return false;
		memcpy(out+used,best+4,length),used+=length,out[used]=0;
	}else{
		if(used+length*2U>=size)return false;
		for(size_t i=0;i<length;i++){
			out[used++]=digits[best[4+i]>>4];
			out[used++]=digits[best[4+i]&0x0fU];
		}
		out[used]=0;
	}
	return true;
}

static void scsi_designator(
	const uint8_t*buffer,size_t actual,char*out,size_t size
){
	const uint8_t*best=NULL;
	uint8_t score=0;
	if(!out||!size)return;
	out[0]=0;
	for(size_t offset=4;offset+4U<=actual;){
		size_t length=buffer[offset+3];
		uint8_t candidate;
		if(!length||offset+4U+length>actual)break;
		candidate=scsi_designator_score(buffer+offset,length);
		if(candidate>score)best=buffer+offset,score=candidate;
		offset+=4U+length;
	}
	if(!best)return;
	switch(best[1]&0x0fU){
		case 8:{
			size_t length=scsi_field_length(best+4,best[3]);
			if(length>=size)length=size-1U;
			memcpy(out,best+4,length),out[length]=0;
			break;
		}
		case 3:
			if(size<5)break;
			strlcpy(out,"naa.",size);
			scsi_hex(out+4,size-4,best+4,best[3]);
			break;
		case 2:
			if(size<5)break;
			strlcpy(out,"eui.",size);
			scsi_hex(out+4,size-4,best+4,best[3]);
			break;
		default:{
			size_t length=scsi_field_length(best+4,best[3]);
			if(length>=size)length=size-1U;
			memcpy(out,best+4,length),out[length]=0;
			break;
		}
	}
}

static void scsi_disk_identity(scsi_device*d){
	blk_disk_identity*id=blk_disk_identity_get(&d->disk);
	scsi_host*host=d->host;
	uint8_t buffer[255];
	char controller[FILE_PATH_MAX],page83[FILE_NAME_MAX];
	size_t actual=0,length;
	const char*base;
	if(!id)return;
	memzero(id,sizeof(*id));
	strlcpy(id->bus,"scsi",sizeof(id->bus));
	strlcpy(id->vendor,d->vendor,sizeof(id->vendor));
	strlcpy(id->model,d->model,sizeof(id->model));
	strlcpy(id->revision,d->revision,sizeof(id->revision));
	strlcpy(id->usb_serial,host->usb_serial,sizeof(id->usb_serial));
	strlcpy(id->usb_vendor,host->usb_vendor,sizeof(id->usb_vendor));
	strlcpy(id->usb_product,host->usb_product,sizeof(id->usb_product));
	id->usb_revision=host->usb_revision;
	id->scsi_target=d->target,id->scsi_lun=d->lun,id->scsi_valid=true;
	scsi_controller_name(host->dev,controller,sizeof(controller));
	if(host->disk_controller[0])
		strlcpy(id->controller,host->disk_controller,sizeof(id->controller));
	else strlcpy(id->controller,controller,sizeof(id->controller));
	if(scsi_vpd_read(d,0x80,buffer,sizeof(buffer),&actual)==0){
		length=scsi_field_length(buffer+4,actual-4U);
		if(length>=sizeof(id->serial))length=sizeof(id->serial)-1U;
		memcpy(id->serial,buffer+4,length),id->serial[length]=0;
		(void)scsi_page80_id(d,buffer,actual,id->scsi_id,sizeof(id->scsi_id));
	}
	if(!id->serial[0])strlcpy(id->serial,host->usb_serial,sizeof(id->serial));
	if(scsi_vpd_read(d,0x83,buffer,sizeof(buffer),&actual)==0){
		scsi_designator(buffer,actual,id->designator,sizeof(id->designator));
		if(scsi_page83_id(d,buffer,actual,page83,sizeof(page83)))
			strlcpy(id->scsi_id,page83,sizeof(id->scsi_id));
	}
	if(host->disk_path[0])strlcpy(id->path,host->disk_path,sizeof(id->path));
	else if(host->dev&&strchr(host->dev->id,':'))
		snprintf(id->path,sizeof(id->path),"pci-%s",host->dev->id);
	else{
		base=strrchr(controller,'/');
		base=base?base+1:controller;
		if(base[0])snprintf(id->path,sizeof(id->path),"platform-%s",base);
	}
	length=strlen(id->path);
	if(length<sizeof(id->path))snprintf(
		id->path+length,sizeof(id->path)-length,"-scsi-%u:0:%u:%u",
		host->local_no,d->target,d->lun
	);
}

int scsi_disk_add(scsi_device*d){
	unsigned int index, *next_index;
	uint64_t ratio;
	int r;
	if(unlikely(!d||(d->type!=SCSI_TYPE_DISK&&d->type!=SCSI_TYPE_ROM)||
		!d->logical_blocks||!d->sector_size||d->sector_size%BLOCK_SECTOR_SIZE))RET(EINVAL);
	if (d->disk.registered || d->disk.registry_registered)
		RET(EEXIST);
	ratio=d->sector_size/BLOCK_SECTOR_SIZE;
	if(unlikely(d->logical_blocks>UINT64_MAX/ratio))RET(EOVERFLOW);
	spinlock_lock(&disk_lock);
	next_index = d->type == SCSI_TYPE_ROM ? &next_rom : &next_disk;
	if (unlikely(*next_index >= 26U + 26U * 26U)) {
		spinlock_unlock(&disk_lock);
		RET(ENOSPC);
	}
	index = (*next_index)++;
	spinlock_unlock(&disk_lock);
	blk_queue_init(&d->queue);
	d->queue.crypto_profile=d->host?d->host->crypto_profile:NULL;
	if(d->type==SCSI_TYPE_ROM)rom_name(d->disk.name,sizeof(d->disk.name),index);
	else disk_name(d->disk.name,sizeof(d->disk.name),index);
	d->disk.dev=makedev(d->type==SCSI_TYPE_ROM?SCSI_ROM_MAJOR:SCSI_DISK_MAJOR,index*SCSI_MINOR_STRIDE);
	d->disk.capacity=d->logical_blocks*ratio;
	d->disk.logical_block_size=d->sector_size;
	d->disk.physical_block_size=d->physical_block_size?:d->sector_size;
	d->disk.max_discard_sectors=d->discard_supported?d->discard_max_blocks*ratio:0;
	{
		uint64_t granularity=(uint64_t)(d->discard_granularity?:1U)*d->sector_size;
		d->disk.discard_granularity=granularity>UINT_MAX?UINT_MAX:(unsigned)granularity;
	}
	d->disk.discard_zeroes=d->discard_zeroes;
	d->disk.protection_valid=d->write_protected_known||d->ufs_info_valid;
	d->disk.write_protected=d->write_protected;
	d->disk.boot_lun_valid=d->ufs_info_valid;
	d->disk.boot_lun_enabled=d->ufs_boot_enabled;
	d->disk.boot_lun=d->ufs_boot_lun;
	d->disk.ufs_device_descriptor_crc = d->ufs_device_descriptor_crc;
	d->disk.ufs_unit_descriptor_crc = d->ufs_unit_descriptor_crc;
	d->disk.lun_valid=d->ufs_info_valid;
	d->disk.lun=(uint8_t)d->lun;
	d->disk.read_only=d->type==SCSI_TYPE_ROM||d->write_protected;
	/* The inquiry told the bus that the medium can be taken away. */
	d->disk.removable=d->removable;
	d->disk.readonly_policy=d->host?d->host->readonly_policy:NULL;
	if(d->disk.readonly_policy&&d->disk.readonly_policy->enabled)
		d->disk.read_only=d->disk.hardware_read_only=true;
	d->disk.queue=&d->queue,d->disk.ops=&scsi_disk_ops,d->disk.private=d;
	d->disk.controller=d->host?d->host->dev:NULL;
	scsi_disk_identity(d);
	if((r=add_disk(&d->disk))!=0)blk_disk_identity_put(&d->disk);
	return r;
}

int scsi_disk_remove(scsi_device*d){
	if(unlikely(!d))RET(EINVAL);
	d->online=false;
	if(d->type!=SCSI_TYPE_DISK&&d->type!=SCSI_TYPE_ROM)return 0;
	/* The device takes no command from here on. */
	blk_disk_gone(&d->disk);
	return del_disk(&d->disk);
}
