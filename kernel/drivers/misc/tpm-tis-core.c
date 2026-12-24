/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Transport-neutral TPM TIS command core.
 *
 * MMIO and I2C transports hand raw TPM commands to this core. It owns the
 * Linux-compatible character device, the shared device index, and the ipcbus
 * Command and State objects, so both transports have the same ABI.
 */

#define TAG "tpm-tis"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<sys/stat.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/devfs-acl.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/mm/vma.h>
#include<kernel/task/poll.h>
#include<kernel/task/perm.h>
#include<kernel/task/sync.h>
#include"tpm-tis.h"

typedef struct tpm_tis_file{
	tpm_tis*tpm;
	mutex lock;
	uint8_t response[TPM_TIS_MAX_BUFFER];
	size_t response_len;
	size_t response_pos;
}tpm_tis_file;

static spinlock tpm_tis_index_lock=spinlock_initiator;
static uint32_t tpm_tis_index_map;
static uint64_t tpm_tis_next_identity;

static void tpm_tis_changed(void){
	FOREACH_INITDATA(INITDATA_TPM_OBSERVER,item){
		tpm_tis_observer observer=item.data->value;
		if(observer)observer();
	}
}

static int tpm_tis_alloc_index(unsigned*index){
	uintn_t flags;
	if(unlikely(!index))RET(EINVAL);
	flags=spinlock_lock_irqsave(&tpm_tis_index_lock);
	for(unsigned candidate=0;candidate<32U;candidate++){
		uint32_t mask=(uint32_t)BIT(candidate);
		if(tpm_tis_index_map&mask)continue;
		tpm_tis_index_map|=mask;
		*index=candidate;
		spinlock_unlock_irqrestore(&tpm_tis_index_lock,flags);
		return 0;
	}
	spinlock_unlock_irqrestore(&tpm_tis_index_lock,flags);
	return ENOSPC;
}

static void tpm_tis_free_index(unsigned index){
	uintn_t flags;
	if(unlikely(index>=32U))return;
	flags=spinlock_lock_irqsave(&tpm_tis_index_lock);
	tpm_tis_index_map&=~(uint32_t)BIT(index);
	spinlock_unlock_irqrestore(&tpm_tis_index_lock,flags);
}

static int tpm_tis_command_valid(const uint8_t*command,size_t length){
	size_t declared;
	if(!command||length<10U||length>TPM_TIS_MAX_BUFFER)return EINVAL;
	declared=((size_t)command[2]<<8U)|command[3];
	declared=(declared<<16U)|((size_t)command[4]<<8U)|command[5];
	return declared==length?0:EINVAL;
}

int tpm_tis_execute(tpm_tis*tpm,const uint8_t*command,size_t command_len,
	uint8_t*response,size_t*response_len){
	int r;
	if(unlikely(!tpm||!tpm->submit||!response||!response_len))return EINVAL;
	if((r=tpm_tis_command_valid(command,command_len))!=0)return r;
	*response_len=0;
	if((r=mutex_lock(&tpm->command_lock))!=0)return r;
	if(!tpm->online)r=ENODEV;
	else r=tpm->submit(tpm->transport_data,command,command_len,response,response_len);
	mutex_unlock(&tpm->command_lock);
	return r;
}

static int tpm_tis_state_read(ipcbus_writer*w,const ipcbus_kread*read,void*data){
	tpm_tis*tpm=data;
	(void)read;
	const char*transport;
	uint32_t did_vid;
	unsigned index;
	bool online;
	int r;
	if((r=mutex_lock(&tpm->command_lock))!=0)return r;
	online=tpm->online;
	transport=tpm->transport;
	did_vid=tpm->did_vid;
	index=tpm->index;
	mutex_unlock(&tpm->command_lock);
	if((r=ipcbus_write_map_begin(w))!=0)return r;
	if((r=ipcbus_write_key(w,"index"))!=0)return r;
	if((r=ipcbus_write_int(w,index))!=0)return r;
	if((r=ipcbus_write_key(w,"online"))!=0)return r;
	if((r=ipcbus_write_bool(w,online))!=0)return r;
	if((r=ipcbus_write_key(w,"transport"))!=0)return r;
	if((r=ipcbus_write_string(w,transport?:""))!=0)return r;
	if((r=ipcbus_write_key(w,"vendor_id"))!=0)return r;
	if((r=ipcbus_write_int(w,did_vid&0xffffU))!=0)return r;
	if((r=ipcbus_write_key(w,"device_id"))!=0)return r;
	if((r=ipcbus_write_int(w,did_vid>>16U))!=0)return r;
	if((r=ipcbus_write_key(w,"buffer_size"))!=0)return r;
	if((r=ipcbus_write_int(w,TPM_TIS_MAX_BUFFER))!=0)return r;
	return ipcbus_write_map_end(w);
}

static int tpm_tis_command_method(ipcbus_kcall*call,void*data){
	tpm_tis*tpm=data;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view value=ipcbus_view_get(request,"Command");
	const uint8_t*command;
	uint8_t*response=NULL;
	ipcbus_writer w;
	const void*reply;
	size_t command_len,response_len,reply_len;
	int r;
	if(!value.at)value=request;
	if(!(command=ipcbus_view_blob(value,&command_len)))return -EINVAL;
	if(!(response=malloc(TPM_TIS_MAX_BUFFER)))return -ENOMEM;
	r=tpm_tis_execute(tpm,command,command_len,response,&response_len);
	if(!r){
		ipcbus_writer_init(&w,NULL,0);
		r=ipcbus_write_blob(&w,response,response_len);
		if(!r)r=ipcbus_writer_finish(&w,&reply,&reply_len);
		if(!r)r=ipcbus_kcall_reply(call,reply,reply_len);
		ipcbus_writer_fini(&w);
	}
	free(response);
	return -r;
}

static int tpm_tis_open(file*fo,void*argument){
	tpm_tis*tpm=argument;
	tpm_tis_file*opened;
	int r;
	if(unlikely(!fo||!tpm))RET(EINVAL);
	if(unlikely(!(opened=zalloc(sizeof(*opened)))))RET(ENOMEM);
	mutex_init(&opened->lock,"tpm-tis-file");
	if((r=mutex_lock(&tpm->command_lock))!=0){free(opened);return r;}
	if(!tpm->online){
		mutex_unlock(&tpm->command_lock);
		free(opened);
		RET(ENODEV);
	}
	tpm->open_count++;
	opened->tpm=tpm;
	fo->private=opened;
	mutex_unlock(&tpm->command_lock);
	return 0;
}

static int tpm_tis_close(file*fo){
	tpm_tis_file*opened=fo?fo->private:NULL;
	if(!opened)return 0;
	mutex_lock_uninterruptible(&opened->tpm->command_lock);
	fo->private=NULL;
	if(opened->tpm->open_count)opened->tpm->open_count--;
	mutex_unlock(&opened->tpm->command_lock);
	free(opened);
	return 0;
}

static int tpm_tis_write_common(tpm_tis_file*opened,const uint8_t*command,
	size_t length,size_t*writes){
	int r;
	if(writes)*writes=0;
	if(unlikely(!opened||(!command&&length)))RET(EINVAL);
	if((r=tpm_tis_command_valid(command,length))!=0)return r;
	if((r=mutex_lock(&opened->lock))!=0)return r;
	if(opened->response_pos<opened->response_len){
		mutex_unlock(&opened->lock);
		return EBUSY;
	}
	opened->response_len=0;
	opened->response_pos=0;
	r=tpm_tis_execute(opened->tpm,command,length,opened->response,&opened->response_len);
	if(!r&&writes)*writes=length;
	mutex_unlock(&opened->lock);
	return r;
}

static int tpm_tis_write(
	file*fo,const void*buffer,size_t length,size_t*writes,off_t*pos
){
	(void)pos;
	return tpm_tis_write_common(fo?fo->private:NULL,buffer,length,writes);
}

static int tpm_tis_write_user(file*fo,mm_struct*mm,uintn_t buffer,size_t length,size_t*writes){
	uint8_t*command;
	int r;
	if(unlikely(!mm||(!buffer&&length)))RET(EFAULT);
	if(unlikely(length<10U||length>TPM_TIS_MAX_BUFFER))RET(EINVAL);
	if(unlikely(!(command=malloc(length))))RET(ENOMEM);
	if(mm_copy_from_user(mm,command,buffer,length)!=0){
		free(command);
		RET(EFAULT);
	}
	r=tpm_tis_write_common(fo?fo->private:NULL,command,length,writes);
	free(command);
	return r;
}

static int tpm_tis_read(
	file*fo,void*buffer,size_t length,size_t*reads,off_t*pos
){
	tpm_tis_file*opened=fo?fo->private:NULL;
	size_t count,start;
	int r;
	if(reads)*reads=0;
	if(unlikely(!opened||(!buffer&&length)))RET(EINVAL);
	if((r=mutex_lock(&opened->lock))!=0)return r;
	if(pos&&unlikely(*pos<0)){
		mutex_unlock(&opened->lock);
		RET(EINVAL);
	}
	start=pos?(size_t)*pos:opened->response_pos;
	count=start<opened->response_len?MIN(length,opened->response_len-start):0;
	if(count)memcpy(buffer,opened->response+start,count);
	if(pos)*pos+=(off_t)count;
	else opened->response_pos+=count;
	if(reads)*reads=count;
	mutex_unlock(&opened->lock);
	return 0;
}

static int tpm_tis_read_user(file*fo,mm_struct*mm,uintn_t buffer,size_t length,size_t*reads){
	tpm_tis_file*opened=fo?fo->private:NULL;
	size_t count;
	int r=0;
	if(reads)*reads=0;
	if(unlikely(!mm||!opened||(!buffer&&length)))RET(EFAULT);
	if((r=mutex_lock(&opened->lock))!=0)return r;
	count=opened->response_pos<opened->response_len?
		MIN(length,opened->response_len-opened->response_pos):0;
	if(count&&mm_copy_to_user(mm,buffer,opened->response+opened->response_pos,count)!=0)
		r=EFAULT;
	else opened->response_pos+=count;
	if(reads&&!r)*reads=count;
	mutex_unlock(&opened->lock);
	return r;
}

static uint32_t tpm_tis_poll(file*fo,poll_table*table){
	tpm_tis_file*opened=fo?fo->private:NULL;
	uint32_t events;
	(void)table;
	if(!opened||!opened->tpm)return POLLNVAL;
	mutex_lock_uninterruptible(&opened->lock);
	events=opened->response_pos<opened->response_len?POLLIN|POLLRDNORM:POLLOUT;
	mutex_unlock(&opened->lock);
	return events;
}

static int tpm_tis_set_pos(file*fo,off_t position){
	tpm_tis_file*opened=fo?fo->private:NULL;
	int r=0;
	if(unlikely(!opened||position<0))RET(EINVAL);
	if((r=mutex_lock(&opened->lock))!=0)return r;
	if((uint64_t)position>opened->response_len)r=EINVAL;
	else opened->response_pos=(size_t)position;
	mutex_unlock(&opened->lock);
	return r;
}

static int tpm_tis_get_pos(file*fo,off_t*position){
	tpm_tis_file*opened=fo?fo->private:NULL;
	int r;
	if(unlikely(!opened||!position))RET(EINVAL);
	if((r=mutex_lock(&opened->lock))!=0)return r;
	*position=(off_t)opened->response_pos;
	mutex_unlock(&opened->lock);
	return 0;
}

static int tpm_tis_get_size(file*fo,size_t*size){
	tpm_tis_file*opened=fo?fo->private:NULL;
	int r;
	if(unlikely(!opened||!size))RET(EINVAL);
	if((r=mutex_lock(&opened->lock))!=0)return r;
	*size=opened->response_len;
	mutex_unlock(&opened->lock);
	return 0;
}

static const file_operations tpm_tis_fops={
	.open=tpm_tis_open,
	.close=tpm_tis_close,
	.read=tpm_tis_read,
	.write=tpm_tis_write,
	.read_user=tpm_tis_read_user,
	.write_user=tpm_tis_write_user,
	.poll=tpm_tis_poll,
	.positional_io=true,
	.set_pos=tpm_tis_set_pos,
	.get_pos=tpm_tis_get_pos,
	.get_size=tpm_tis_get_size,
};

bool tpm_tis_is_file(const file*fo){
	return fo&&fo->type==FILE_CHAR&&fo->ops==&tpm_tis_fops&&fo->private;
}

uint64_t tpm_tis_file_identity(const file*fo){
	if(!tpm_tis_is_file(fo))return 0;
	const tpm_tis_file*opened=fo->private;
	return opened->tpm->identity;
}

int tpm_tis_register(tpm_tis*tpm,device*dev,const char*transport,
	uint32_t did_vid,tpm_tis_submit_fn submit,void*transport_data){
	int n,r;
	devfs_acl*acl=NULL;
	if(unlikely(!tpm||!transport||!submit))return EINVAL;
	tpm->dev=dev;
	tpm->transport=transport;
	tpm->did_vid=did_vid;
	tpm->submit=submit;
	tpm->transport_data=transport_data;
	tpm->open_count=0;
	tpm->online=false;
	tpm->indexed=false;
	tpm->published=false;
	mutex_init(&tpm->command_lock,"tpm-tis-command");
	if((r=tpm_tis_alloc_index(&tpm->index))!=0)return r;
	tpm->indexed=true;
	tpm->identity=__atomic_add_fetch(&tpm_tis_next_identity,1,__ATOMIC_RELAXED);
	if(!tpm->identity){r=EOVERFLOW;goto fail;}
	n=snprintf(tpm->name,sizeof(tpm->name),"tpm%u",tpm->index);
	if(n<0||(size_t)n>=sizeof(tpm->name)){
		r=EOVERFLOW;
		goto fail;
	}
	n=snprintf(tpm->path,sizeof(tpm->path),"/kernel/tpm/%u",tpm->index);
	if(n<0||(size_t)n>=sizeof(tpm->path)){
		r=EOVERFLOW;
		goto fail;
	}
	if((r=devfs_register(tpm->name,FILE_CHAR,makedev(TPM_TIS_CHAR_MAJOR,tpm->index),
		S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP,&tpm_tis_fops,tpm))!=0)goto fail;
	tpm->published=true;
	if(!(acl=devfs_acl_find(tpm->name))){
		r=ENODEV;
		goto fail;
	}
	if((r=ipcbus_kproperty_create_lazy(tpm->path,"State",IPCBUS_PROP_READONLY,
		0000,NULL,tpm_tis_state_read,tpm,&tpm->state))!=0)goto fail;
	if((r=ipcbus_kproperty_bind_devfs_acl(tpm->state,acl))!=0)goto fail;
	r=ipcbus_kmethod_create_group(tpm->path,"Command",0,0,0000,tpm_tis_command_method,tpm,&tpm->command);
	if(r!=0)goto fail;
	if((r=ipcbus_kmethod_bind_devfs_acl(tpm->command,acl,PERM_READ|PERM_WRITE))!=0)goto fail;
	devfs_acl_put(acl);
	acl=NULL;
	tpm->online=true;
	if(dev)dev_info(dev,"TCG TIS %s TPM 0x%08x as /dev/%s at %s",transport,did_vid,
		tpm->name,tpm->path);
	else log_info("TCG TIS %s TPM 0x%08x as /dev/%s at %s",transport,did_vid,
		tpm->name,tpm->path);
	tpm_tis_changed();
	return 0;
fail:
	devfs_acl_put(acl);
	ipcbus_kmethod_destroy(tpm->command);
	ipcbus_kproperty_destroy(tpm->state);
	tpm->command=NULL;
	tpm->state=NULL;
	if(tpm->published){
		(void)devfs_unregister(tpm->name,FILE_CHAR,
			makedev(TPM_TIS_CHAR_MAJOR,tpm->index));
		tpm->published=false;
	}
	if(tpm->indexed){
		tpm_tis_free_index(tpm->index);
		tpm->indexed=false;
	}
	return r;
}

int tpm_tis_unregister(tpm_tis*tpm){
	int r=0;
	if(!tpm)return 0;
	mutex_lock_uninterruptible(&tpm->command_lock);
	if(tpm->open_count){
		mutex_unlock(&tpm->command_lock);
		return EBUSY;
	}
	tpm->online=false;
	mutex_unlock(&tpm->command_lock);
	ipcbus_kmethod_destroy(tpm->command);
	ipcbus_kproperty_destroy(tpm->state);
	tpm->command=NULL;
	tpm->state=NULL;
	if(tpm->published){
		r=devfs_unregister(tpm->name,FILE_CHAR,makedev(TPM_TIS_CHAR_MAJOR,tpm->index));
		if(r&&r!=ENODEV)return r;
		tpm->published=false;
	}
	if(tpm->indexed){
		tpm_tis_free_index(tpm->index);
		tpm->indexed=false;
	}
	tpm_tis_changed();
	return 0;
}
