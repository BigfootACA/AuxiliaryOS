/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Direct-mode Industrial I/O registry and character interface. */

#define TAG "iio"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/mm/vma.h>
#include<kernel/core/log.h>
#include<kernel/task/poll.h>
#include<kernel/sensors/iio.h>

#define IIO_CHAR_MAJOR 242U
#define IIO_MAX_READ_CHANNELS 64U

static spinlock iio_lock=spinlock_initiator;
static iio_device*iio_devices;
static unsigned iio_next_index;

#ifdef CONFIG_SELFTEST
void(*iio_selftest_unregister_window)(void);
#endif

static iio_device*iio_from_file(file*fo){
	return fo?fo->private:NULL;
}

static int iio_open(file*fo,void*argument){
	iio_device*device=argument;
	if(unlikely(!fo||!device))RET(EINVAL);
	spinlock_lock(&iio_lock);
	if(!device->registered||device->unregistering){
		spinlock_unlock(&iio_lock);
		RET(ENODEV);
	}
	if(device->users==UINT_MAX){
		spinlock_unlock(&iio_lock);
		RET(EOVERFLOW);
	}
	device->users++;
	spinlock_unlock(&iio_lock);
	fo->private=device;
	return 0;
}

static int iio_close(file*fo){
	iio_device*device=iio_from_file(fo);
	if(!device)return 0;
	spinlock_lock(&iio_lock);
	if(device->users)device->users--;
	spinlock_unlock(&iio_lock);
	fo->private=NULL;
	return 0;
}

static int iio_read(
	file*fo,void*buffer,size_t length,size_t*done,off_t*pos
){
	iio_device*device=iio_from_file(fo);
	unsigned channel;
	int value,value2,r;
	off_t at=file_io_offset(fo,pos);
	if(unlikely(!device||!buffer||!done))RET(EINVAL);
	*done=0;
	if(!length)return 0;
	if(length<sizeof(int32_t))RET(EINVAL);
	if(at<0||(uint64_t)at>=UINT_MAX)RET(EINVAL);
	channel=(unsigned int)at%device->num_channels;
	if((r=iio_read_raw(device,channel,&value,&value2,IIO_CHAN_INFO_RAW))!=0)return r;
	(void)value2;
	memcpy(buffer,&value,sizeof(value));
	*done=sizeof(value);
	file_io_advance(fo,pos,1);
	return 0;
}

static int iio_read_user(
	file*fo,mm_struct*mm,uintn_t buffer,size_t length,size_t*done
){
	int32_t value;
	size_t read=0;
	int r;
	if(unlikely(!fo||!mm||!buffer||!done))RET(EINVAL);
	r=iio_read(fo,&value,MIN(length,sizeof(value)),&read,NULL);
	if(!r&&read&&mm_copy_to_user(mm,buffer,&value,read)!=0)r=EFAULT;
	if(!r)*done=read;
	return r;
}

static int iio_set_pos(file*fo,off_t position){
	iio_device*device=iio_from_file(fo);
	if(unlikely(!device||position<0))RET(EINVAL);
	fo->pos=position;
	return 0;
}

static int iio_get_pos(file*fo,off_t*position){
	if(unlikely(!fo||!position))RET(EINVAL);
	*position=fo->pos;
	return 0;
}

static int iio_get_size(file*fo,size_t*size){
	if(unlikely(!fo||!size))RET(EINVAL);
	*size=0;
	return 0;
}

static uint32_t iio_poll(file*fo,poll_table*table){
	(void)fo;
	(void)table;
	return POLLIN|POLLRDNORM;
}

static const file_operations iio_file_operations={
	.open=iio_open,
	.close=iio_close,
	.read=iio_read,
	.read_user=iio_read_user,
	.poll=iio_poll,
	.positional_io=true,
	.set_pos=iio_set_pos,
	.get_pos=iio_get_pos,
	.get_size=iio_get_size,
};

int iio_device_register(iio_device*device){
	char name[FILE_NAME_MAX];
	iio_device*it;
	int r;
	if(unlikely(!device||!device->name||!*device->name||!device->dev||
		!device->info||!device->info->read_raw||!device->channels||
		!device->num_channels||device->num_channels>IIO_MAX_READ_CHANNELS))
		RET(EINVAL);
	mutex_init(&device->lock,device->name);
	spinlock_lock(&iio_lock);
	for(it=iio_devices;it;it=it->next)
		if(it==device||it->dev==device->dev||!strcmp(it->name,device->name))break;
	if(it){
		spinlock_unlock(&iio_lock);
		RET(EEXIST);
	}
	if(iio_next_index==UINT_MAX){
		spinlock_unlock(&iio_lock);
		RET(ENOSPC);
	}
	device->index=iio_next_index++;
	device->users=0;
	device->registered=true;
	device->unregistering=false;
	device->next=iio_devices;
	iio_devices=device;
	spinlock_unlock(&iio_lock);
	snprintf(name,sizeof(name),"iio:device%u",device->index);
	r=devfs_register(name,FILE_CHAR,makedev(IIO_CHAR_MAJOR,device->index),
		0600,&iio_file_operations,device);
	if(r){
		spinlock_lock(&iio_lock);
		device->registered=false;
		if(iio_devices==device)iio_devices=device->next;
		else for(it=iio_devices;it&&it->next!=device;it=it->next);
		if(it)it->next=device->next;
		device->next=NULL;
		spinlock_unlock(&iio_lock);
		return r;
	}
	device->devfs_registered=true;
	dev_info(device->dev,"registered direct-mode IIO device %s",name);
	return 0;
}

int iio_device_unregister(iio_device*device){
	iio_device**at;
	char name[FILE_NAME_MAX];
	int r=0;
	if(unlikely(!device))RET(EINVAL);
	spinlock_lock(&iio_lock);
	for(at=&iio_devices;*at&&*at!=device;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&iio_lock);
		RET(ENOENT);
	}
	if(device->users){
		spinlock_unlock(&iio_lock);
		RET(EBUSY);
	}
	device->unregistering=true;
	spinlock_unlock(&iio_lock);
	snprintf(name,sizeof(name),"iio:device%u",device->index);
	if(device->devfs_registered){
		r=devfs_unregister(name,FILE_CHAR,makedev(IIO_CHAR_MAJOR,device->index));
		if(r){
			spinlock_lock(&iio_lock);
			device->unregistering=false;
			spinlock_unlock(&iio_lock);
			return r;
		}
		device->devfs_registered=false;
	}
#ifdef CONFIG_SELFTEST
	if(iio_selftest_unregister_window)iio_selftest_unregister_window();
#endif
	spinlock_lock(&iio_lock);
	/* The list may have changed while it was not held. */
	for(at=&iio_devices;*at&&*at!=device;at=&(*at)->next);
	if(*at)*at=device->next;
	device->next=NULL;
	device->registered=false;
	device->unregistering=false;
	spinlock_unlock(&iio_lock);
	return 0;
}

int iio_read_raw(
	iio_device*device,unsigned channel,int*value,int*value2,long mask
){
	int r;
	if(unlikely(!device||!value||channel>=device->num_channels||
		!device->info||!device->info->read_raw))RET(EINVAL);
	if((r=mutex_lock(&device->lock))!=0)return r;
	if(!device->registered||device->unregistering)r=ENODEV;
	else r=device->info->read_raw(device,&device->channels[channel],value,value2,mask);
	mutex_unlock(&device->lock);
	return r;
}

int iio_write_raw(
	iio_device*device,unsigned channel,int value,int value2,long mask
){
	int r;
	if(unlikely(!device||channel>=device->num_channels||!device->info||
		!device->info->write_raw))RET(EINVAL);
	if((r=mutex_lock(&device->lock))!=0)return r;
	if(!device->registered||device->unregistering)r=ENODEV;
	else r=device->info->write_raw(
		device,&device->channels[channel],value,value2,mask
	);
	mutex_unlock(&device->lock);
	return r;
}
