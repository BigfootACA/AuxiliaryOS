/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Linux compatible LIRC raw-transmit character-device core. */

#define TAG "rc-core"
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
#include<linux/lirc.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/mm/vma.h>
#include<kernel/task/poll.h>
#include"rc-core.h"

#define LIRC_CHAR_MAJOR       243U
#define LIRC_MAX_DURATIONS    1024U
#define LIRC_MAX_DURATION_US  1000000U

typedef struct rc_file{
	rc_dev*rc;
	uint32_t send_mode;
}rc_file;

static spinlock rc_index_lock=spinlock_initiator;
static unsigned rc_next_index;

static int rc_fop_open(file*fo,void*data){
	rc_dev*rc=data;
	rc_file*opened;
	int r;
	if(unlikely(!fo||!rc))RET(EINVAL);
	if(unlikely(!(opened=zalloc(sizeof(*opened)))))RET(ENOMEM);
	if((r=mutex_lock(&rc->lock))!=0){
		free(opened);
		return r;
	}
	if(!rc->registered){
		mutex_unlock(&rc->lock);
		free(opened);
		RET(ENODEV);
	}
	rc->open_count++;
	opened->rc=rc;
	opened->send_mode=LIRC_MODE_PULSE;
	fo->private=opened;
	mutex_unlock(&rc->lock);
	return 0;
}

static int rc_fop_close(file*fo){
	rc_file*opened=fo?fo->private:NULL;
	int r;
	if(!opened)return 0;
	if((r=mutex_lock_uninterruptible(&opened->rc->lock))!=0)return r;
	assert(opened->rc->open_count>0);
	opened->rc->open_count--;
	mutex_unlock(&opened->rc->lock);
	fo->private=NULL;
	free(opened);
	return 0;
}

static int rc_fop_write(
	file*fo,const void*buf,size_t len,size_t*done,off_t*pos
){
	(void)pos;
	rc_file*opened=fo?fo->private:NULL;
	rc_dev*rc=opened?opened->rc:NULL;
	const uint32_t*durations=buf;
	uint64_t total=0;
	size_t count;
	int r;
	if(unlikely(!done||(!buf&&len)))RET(EINVAL);
	*done=0;
	if(unlikely(!rc||len<sizeof(*durations)||len%sizeof(*durations)))RET(EINVAL);
	count=len/sizeof(*durations);
	if(unlikely(count>LIRC_MAX_DURATIONS||!(count&1U)))RET(EINVAL);
	for(size_t i=0;i<count;i++){
		if(unlikely(!durations[i]||durations[i]>LIRC_MAX_DURATION_US-total))
			RET(EINVAL);
		total+=durations[i];
	}
	if((r=mutex_lock(&rc->lock))!=0)return r;
	if(!rc->registered)r=ENODEV;
	else if(opened->send_mode!=LIRC_MODE_PULSE||!rc->tx_ir)r=EINVAL;
	else r=rc->tx_ir(rc,durations,count);
	mutex_unlock(&rc->lock);
	if(r)return r;
	*done=len;
	return 0;
}

static int rc_copy_ioctl_u32(
	mm_struct*mm,
	uint64_t address,
	uint32_t*value,
	bool to_user
){
	int r;
	if(unlikely(!mm||!address||!value))return EINVAL;
	if(to_user)r=mm_copy_to_user(mm,(uintn_t)address,value,sizeof(*value));
	else r=mm_copy_from_user(mm,value,(uintn_t)address,sizeof(*value));
	return r?EFAULT:0;
}

static int rc_fop_ioctl(
	file*fo,
	uint64_t action,
	uint64_t value,
	mm_struct*mm,
	intn_t*result
){
	rc_file*opened=fo?fo->private:NULL;
	rc_dev*rc=opened?opened->rc:NULL;
	uint32_t argument=0;
	bool readback=false;
	int r;
	if(result)*result=0;
	if(unlikely(!rc))RET(EBADF);
	switch(action){
		case LIRC_SET_SEND_MODE:
		case LIRC_SET_SEND_CARRIER:
		case LIRC_SET_SEND_DUTY_CYCLE:
		case LIRC_SET_TRANSMITTER_MASK:
			if((r=rc_copy_ioctl_u32(mm,value,&argument,false))!=0)return r;
			break;
		case LIRC_GET_FEATURES:
		case LIRC_GET_SEND_MODE:
			readback=true;
			break;
		default:RET(ENOTTY);
	}
	if((r=mutex_lock(&rc->lock))!=0)return r;
	if(!rc->registered)r=ENODEV;
	else switch(action){
		case LIRC_GET_FEATURES:
			argument=rc->tx_ir?LIRC_CAN_SEND_PULSE:0;
			if(rc->set_tx_carrier)argument|=LIRC_CAN_SET_SEND_CARRIER;
			if(rc->set_tx_duty_cycle)argument|=LIRC_CAN_SET_SEND_DUTY_CYCLE;
			if(rc->set_tx_mask)argument|=LIRC_CAN_SET_TRANSMITTER_MASK;
			r=0;
			break;
		case LIRC_GET_SEND_MODE:
			argument=opened->send_mode;
			r=0;
			break;
		case LIRC_SET_SEND_MODE:
			if(argument!=LIRC_MODE_PULSE)r=EINVAL;
			else{
				opened->send_mode=argument;
				r=0;
			}
			break;
		case LIRC_SET_SEND_CARRIER:
			if(rc->set_tx_carrier)r=rc->set_tx_carrier(rc,argument);
			else r=ENOTTY;
			break;
		case LIRC_SET_SEND_DUTY_CYCLE:
			if(argument==0||argument>=100)r=EINVAL;
			else if(rc->set_tx_duty_cycle)
				r=rc->set_tx_duty_cycle(rc,argument);
			else r=ENOTTY;
			break;
		case LIRC_SET_TRANSMITTER_MASK:
			if(rc->set_tx_mask)r=rc->set_tx_mask(rc,argument);
			else r=ENOTTY;
			break;
		default:r=ENOTTY;break;
	}
	mutex_unlock(&rc->lock);
	if(!r&&readback)r=rc_copy_ioctl_u32(mm,value,&argument,true);
	return r;
}

static uint32_t rc_fop_poll(file*fo,poll_table*table){
	rc_file*opened=fo?fo->private:NULL;
	rc_dev*rc=opened?opened->rc:NULL;
	uint32_t events;
	(void)table;
	if(!rc)return POLLNVAL;
	if(mutex_lock_uninterruptible(&rc->lock)!=0)return POLLERR;
	events=rc->registered?(POLLOUT|POLLWRNORM):(POLLHUP|POLLERR);
	mutex_unlock(&rc->lock);
	return events;
}

static int rc_fop_set_pos(file*fo,off_t pos){
	(void)fo;
	(void)pos;
	RET(ESPIPE);
}

static int rc_fop_get_pos(file*fo,off_t*pos){
	(void)fo;
	(void)pos;
	RET(ESPIPE);
}

static const file_operations rc_fops={
	.open=rc_fop_open,
	.close=rc_fop_close,
	.write=rc_fop_write,
	.ioctl=rc_fop_ioctl,
	.poll=rc_fop_poll,
	.set_pos=rc_fop_set_pos,
	.get_pos=rc_fop_get_pos,
};

int rc_register_device(rc_dev*rc){
	int written,r;
	if(unlikely(!rc||!rc->dev||!rc->device_name||!rc->driver_name||!rc->tx_ir||rc->published))RET(EINVAL);
	mutex_init(&rc->lock,"rc-device");
	spinlock_lock(&rc_index_lock);
	rc->index=rc_next_index++;
	spinlock_unlock(&rc_index_lock);
	written=snprintf(rc->cdev_name,sizeof(rc->cdev_name),"lirc%u",rc->index);
	if(written<=0||(size_t)written>=sizeof(rc->cdev_name))RET(ENAMETOOLONG);
	rc->open_count=0;
	rc->registered=true;
	r=devfs_register(
		rc->cdev_name,
		FILE_CHAR,
		makedev(LIRC_CHAR_MAJOR,rc->index),
		S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP,
		&rc_fops,
		rc
	);
	if(r){
		rc->registered=false;
		return r;
	}
	rc->published=true;
	return 0;
}

int rc_unregister_device(rc_dev*rc){
	int r;
	if(unlikely(!rc))RET(EINVAL);
	if((r=mutex_lock_uninterruptible(&rc->lock))!=0)return r;
	if(rc->open_count){
		mutex_unlock(&rc->lock);
		return EBUSY;
	}
	if(rc->published)rc->registered=false;
	mutex_unlock(&rc->lock);
	if(rc->published){
		r=devfs_unregister(
			rc->cdev_name,
			FILE_CHAR,
			makedev(LIRC_CHAR_MAJOR,rc->index)
		);
		if(r){
			(void)mutex_lock_uninterruptible(&rc->lock);
			rc->registered=true;
			mutex_unlock(&rc->lock);
			return r;
		}
		rc->published=false;
	}
	return 0;
}
