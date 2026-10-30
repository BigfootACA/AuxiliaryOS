/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-compatible /dev/i2c-N character devices
 */

#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<list.h>
#include<libfdt.h>
#include<linux/i2c-dev.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/context.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/connections/i2c.h>
#include"i2c-internal.h"

#define I2C_MAJOR 89
#define I2C_DEV_MAX_RW 8192

static int i2cdev_open(file*fo,void*data){
	i2c_client*client;
	i2c_adapter*adap;
	(void)data;
	if(unlikely(!fo))RET(EINVAL);
	if(unlikely(!(adap=i2c_get_adapter((int)minor(fo->rdev)))))RET(ENODEV);
	if(unlikely(!(client=zalloc(sizeof(*client))))){
		i2c_put_adapter(adap);
		RET(ENOMEM);
	}
	strlcpy(client->name,"i2c-dev",sizeof(client->name));
	client->adapter=adap;
	fo->private=client;
	return 0;
}

static int i2cdev_close(file*fo){
	i2c_client*client;
	if(unlikely(!fo||!(client=fo->private)))RET(EINVAL);
	fo->private=NULL;
	i2c_put_adapter(client->adapter);
	free(client);
	return 0;
}

static int i2cdev_read(
	file*fo,void*buf,size_t len,size_t*done,off_t*pos
){
	(void)pos;
	i2c_client*client=fo?fo->private:NULL;
	i2c_msg msg;
	int messages=0,r;
	if(unlikely(!client||!done||(!buf&&len)))RET(EINVAL);
	*done=0;
	len=MIN(len,(size_t)I2C_DEV_MAX_RW);
	if(unlikely(!(i2c_get_functionality(client->adapter)&I2C_FUNC_I2C)))
		RET(ENOTSUP);
	memzero(buf,len);
	msg=(i2c_msg){
		.addr=client->addr,
		.flags=(client->flags&I2C_M_TEN)|I2C_M_RD,
		.len=(uint16_t)len,
		.buf=buf,
	};
	r=i2c_transfer(client->adapter,&msg,1,&messages);
	if(unlikely(r))return r;
	if(unlikely(messages!=1))RET(EIO);
	*done=len;
	return 0;
}

static int i2cdev_write(
	file*fo,const void*buf,size_t len,size_t*done,off_t*pos
){
	(void)pos;
	i2c_client*client=fo?fo->private:NULL;
	i2c_msg msg;
	int messages=0,r;
	if(unlikely(!client||!done||(!buf&&len)))RET(EINVAL);
	*done=0;
	len=MIN(len,(size_t)I2C_DEV_MAX_RW);
	if(unlikely(!(i2c_get_functionality(client->adapter)&I2C_FUNC_I2C)))
		RET(ENOTSUP);
	msg=(i2c_msg){
		.addr=client->addr,
		.flags=client->flags&I2C_M_TEN,
		.len=(uint16_t)len,
		.buf=(uint8_t*)buf,
	};
	r=i2c_transfer(client->adapter,&msg,1,&messages);
	if(unlikely(r))return r;
	if(unlikely(messages!=1))RET(EIO);
	*done=len;
	return 0;
}

static int i2cdev_read_user(
	file*fo,mm_struct*mm,uintn_t buf,size_t len,size_t*done
){
	void*tmp;
	size_t count=MIN(len,(size_t)I2C_DEV_MAX_RW),read=0;
	int r;
	if(unlikely(!fo||!mm||!buf||!done))RET(EINVAL);
	*done=0;
	if(unlikely(!(tmp=zalloc(count))))RET(ENOMEM);
	r=i2cdev_read(fo,tmp,count,&read,NULL);
	if(!r&&read&&unlikely(mm_copy_to_user(mm,buf,tmp,read)!=0))r=EFAULT;
	free(tmp);
	if(!r)*done=read;
	return r;
}

static int i2cdev_write_user(
	file*fo,mm_struct*mm,uintn_t buf,size_t len,size_t*done
){
	void*tmp;
	size_t count=MIN(len,(size_t)I2C_DEV_MAX_RW),written=0;
	int r;
	if(unlikely(!fo||!mm||!buf||!done))RET(EINVAL);
	*done=0;
	if(unlikely(!(tmp=malloc(count))))RET(ENOMEM);
	if(unlikely(mm_copy_from_user(mm,tmp,buf,count)!=0))r=EFAULT;
	else r=i2cdev_write(fo,tmp,count,&written,NULL);
	free(tmp);
	if(!r)*done=written;
	return r;
}

static int i2cdev_set_pos(file*fo,off_t pos){
	(void)fo;(void)pos;
	RET(ESPIPE);
}

static int i2cdev_get_pos(file*fo,off_t*pos){
	(void)fo;(void)pos;
	RET(ESPIPE);
}

static bool i2cdev_function(i2c_client*client,uint32_t function){
	return (i2c_get_functionality(client->adapter)&function)==function;
}

static int i2cdev_rdwr(
	i2c_client*client,uintn_t arg,mm_struct*mm,intn_t*result
){
	struct i2c_rdwr_ioctl_data request;
	i2c_msg*msgs=NULL;
	uintn_t*user_buffers=NULL;
	unsigned i,allocated=0;
	int done=0,r=0;
	if(unlikely(mm_copy_from_user(mm,&request,arg,sizeof(request))!=0))RET(EFAULT);
	if(unlikely(!request.nmsgs||request.nmsgs>I2C_RDWR_IOCTL_MAX_MSGS))RET(EINVAL);
	if(unlikely(!request.msgs))RET(EINVAL);
	msgs=zalloc(sizeof(*msgs)*request.nmsgs);
	user_buffers=zalloc(sizeof(*user_buffers)*request.nmsgs);
	if(unlikely(!msgs||!user_buffers)){
		r=ENOMEM;
		goto out;
	}
	if(unlikely(mm_copy_from_user(
		mm,
		msgs,
		(uintn_t)request.msgs,
		sizeof(*msgs)*request.nmsgs
	)!=0)){
		r=EFAULT;
		goto out;
	}
	if(unlikely(!i2cdev_function(client,I2C_FUNC_I2C))){
		r=ENOTSUP;
		goto out;
	}
	for(i=0;i<request.nmsgs;i++){
		user_buffers[i]=(uintn_t)msgs[i].buf;
		msgs[i].flags&=~I2C_M_DMA_SAFE;
		if(unlikely(msgs[i].len>I2C_DEV_MAX_RW)){
			r=EINVAL;
			goto out;
		}
		if(!msgs[i].len){
			if(unlikely(msgs[i].flags&I2C_M_RECV_LEN)){
				r=EINVAL;
				goto out;
			}
			msgs[i].buf=NULL,allocated++;
			continue;
		}
		if(unlikely(!user_buffers[i])){
			r=EFAULT;
			goto out;
		}
		if(unlikely(!(msgs[i].buf=zalloc(msgs[i].len)))){
			r=ENOMEM;
			goto out;
		}
		allocated++;
		if(unlikely(mm_copy_from_user(
			mm,msgs[i].buf,user_buffers[i],msgs[i].len
		)!=0)){
			r=EFAULT;
			goto out;
		}
		msgs[i].flags|=I2C_M_DMA_SAFE;
		if(msgs[i].flags&I2C_M_RECV_LEN){
			bool invalid=!(msgs[i].flags&I2C_M_RD)||msgs[i].len<1||msgs[i].buf[0]<1;
			if(!invalid)invalid=msgs[i].len<(uint16_t)(msgs[i].buf[0]+I2C_SMBUS_BLOCK_MAX);
			if(unlikely(invalid)){
				r=EINVAL;
				goto out;
			}
			msgs[i].len=msgs[i].buf[0];
		}
	}
	r=i2c_transfer(client->adapter,msgs,(int)request.nmsgs,&done);
	if(unlikely(r))goto out;
	for(i=0;i<request.nmsgs;i++)if((msgs[i].flags&I2C_M_RD)&&msgs[i].len&&unlikely(mm_copy_to_user(mm,user_buffers[i],msgs[i].buf,msgs[i].len)!=0)){
		r=EFAULT;
		goto out;
	}
	*result=done;
out:
	for(i=0;i<allocated;i++)free(msgs?msgs[i].buf:NULL);
	free(user_buffers),free(msgs);
	return r;
}

static int i2cdev_smbus(
	i2c_client*client,uintn_t arg,mm_struct*mm
){
	struct i2c_smbus_ioctl_data request;
	union i2c_smbus_data data;
	bool copy_in,copy_out,uses_data;
	size_t data_size;
	int r;
	if(unlikely(mm_copy_from_user(mm,&request,arg,sizeof(request))!=0))RET(EFAULT);
	switch(request.size){
		case I2C_SMBUS_QUICK:data_size=0;break;
		case I2C_SMBUS_BYTE:
		case I2C_SMBUS_BYTE_DATA:data_size=sizeof(data.byte);break;
		case I2C_SMBUS_WORD_DATA:
		case I2C_SMBUS_PROC_CALL:data_size=sizeof(data.word);break;
		case I2C_SMBUS_BLOCK_DATA:
		case I2C_SMBUS_I2C_BLOCK_BROKEN:
		case I2C_SMBUS_BLOCK_PROC_CALL:
		case I2C_SMBUS_I2C_BLOCK_DATA:data_size=sizeof(data.block);break;
		default:RET(EINVAL);
	}
	if(unlikely(request.read_write!=I2C_SMBUS_READ&&request.read_write!=I2C_SMBUS_WRITE))RET(EINVAL);
	uses_data=request.size!=I2C_SMBUS_QUICK&&
		(request.read_write==I2C_SMBUS_READ||request.size!=I2C_SMBUS_BYTE);
	if(unlikely(uses_data&&!request.data))RET(EINVAL);
	copy_in=request.size==I2C_SMBUS_PROC_CALL||
		request.size==I2C_SMBUS_BLOCK_PROC_CALL||
		request.size==I2C_SMBUS_I2C_BLOCK_DATA||
		request.read_write==I2C_SMBUS_WRITE;
	copy_out=request.size==I2C_SMBUS_PROC_CALL||
		request.size==I2C_SMBUS_BLOCK_PROC_CALL||
		request.read_write==I2C_SMBUS_READ;
	memzero(&data,sizeof(data));
	if(copy_in&&uses_data&&unlikely(mm_copy_from_user(
		mm,&data,(uintn_t)request.data,data_size
	)!=0))RET(EFAULT);
	if(request.size==I2C_SMBUS_I2C_BLOCK_BROKEN){
		request.size=I2C_SMBUS_I2C_BLOCK_DATA;
		if(request.read_write==I2C_SMBUS_READ)
			data.block[0]=I2C_SMBUS_BLOCK_MAX;
	}
	if(unlikely((r=i2c_smbus_xfer(
		client->adapter,client->addr,client->flags,request.read_write,
		request.command,request.size,uses_data?&data:NULL
	))!=0))return r;
	if(copy_out&&uses_data&&unlikely(mm_copy_to_user(
		mm,(uintn_t)request.data,&data,data_size
	)!=0))RET(EFAULT);
	return 0;
}

static int i2cdev_ioctl(
	file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result
){
	i2c_client*client=fo?fo->private:NULL;
	unsigned long functions;
	uint16_t address;
	if(unlikely(!client||!mm||!result))RET(EINVAL);
	switch(action){
		case I2C_SLAVE:
		case I2C_SLAVE_FORCE:
			if(unlikely(value>0x3ff||(!(client->flags&I2C_M_TEN)&&value>0x7f)))RET(EINVAL);
			address=(uint16_t)value;
			if(action==I2C_SLAVE&&i2c_addr_busy(client->adapter,address))
				RET(EBUSY);
			client->addr=address;
			return 0;
		case I2C_TENBIT:
			if(value)client->flags|=I2C_M_TEN;
			else client->flags&=~I2C_M_TEN;
			return 0;
		case I2C_PEC:
			if(value)client->flags|=I2C_CLIENT_PEC;
			else client->flags&=~I2C_CLIENT_PEC;
			return 0;
		case I2C_FUNCS:
			functions=i2c_get_functionality(client->adapter);
			return mm_copy_to_user(mm,value,&functions,sizeof(functions));
		case I2C_RDWR:
			return i2cdev_rdwr(client,value,mm,result);
		case I2C_SMBUS:return i2cdev_smbus(client,value,mm);
		case I2C_RETRIES:
			if(unlikely(value>INT_MAX))RET(EINVAL);
			client->adapter->retries=(int)value;
			return 0;
		case I2C_TIMEOUT:
			if(unlikely(value>(uint64_t)INT_MAX/10))RET(EINVAL);
			client->adapter->timeout_ms=(unsigned)value*10;
			return 0;
		default:RET(ENOTTY);
	}
}

static const file_operations i2cdev_fops={
	.open=i2cdev_open,
	.close=i2cdev_close,
	.read=i2cdev_read,
	.write=i2cdev_write,
	.read_user=i2cdev_read_user,
	.write_user=i2cdev_write_user,
	.ioctl=i2cdev_ioctl,
	.set_pos=i2cdev_set_pos,
	.get_pos=i2cdev_get_pos,
};

int i2c_dev_add_adapter(i2c_adapter*adap){
	char name[32];
	if(unlikely(!adap||adap->nr<0||adap->nr>0xfffff))RET(EINVAL);
	if(unlikely(snprintf(name,sizeof(name),"i2c-%d",adap->nr)<=0))RET(EINVAL);
	return devfs_register(
		name,
		FILE_CHAR,
		makedev(I2C_MAJOR,adap->nr),
		S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP,
		&i2cdev_fops,
		NULL
	);
}

int i2c_dev_remove_adapter(i2c_adapter*adap){
	char name[32];
	if(unlikely(!adap||adap->nr<0||adap->nr>0xfffff))RET(EINVAL);
	if(unlikely(snprintf(name,sizeof(name),"i2c-%d",adap->nr)<=0))RET(EINVAL);
	return devfs_unregister(name,FILE_CHAR,makedev(I2C_MAJOR,adap->nr));
}
