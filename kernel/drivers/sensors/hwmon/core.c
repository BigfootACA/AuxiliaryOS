/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Generic hardware-monitor provider registry. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/sensors/hwmon.h>

static spinlock hwmon_lock=spinlock_initiator;
static hwmon_device*hwmon_devices;

int hwmon_device_register(hwmon_device*hwmon){
	hwmon_device*iter;
	bool invalid=!hwmon||!hwmon->name||!*hwmon->name||!hwmon->dev;
	if(!invalid)invalid=!hwmon->ops||!hwmon->ops->read||!hwmon->channel_info||!hwmon->channel_count;
	if(unlikely(invalid))return EINVAL;
	mutex_init(&hwmon->lock,hwmon->name);
	spinlock_lock(&hwmon_lock);
	for(iter=hwmon_devices;iter;iter=iter->next)
		if(iter==hwmon||iter->dev==hwmon->dev||!strcmp(iter->name,hwmon->name))break;
	if(iter||hwmon->registered){
		spinlock_unlock(&hwmon_lock);
		return EEXIST;
	}
	hwmon->next=hwmon_devices;
	hwmon_devices=hwmon;
	hwmon->registered=true;
	hwmon->unregistering=false;
	spinlock_unlock(&hwmon_lock);
	return 0;
}

int hwmon_device_unregister(hwmon_device*hwmon){
	hwmon_device**at;
	if(unlikely(!hwmon))return EINVAL;
	spinlock_lock(&hwmon_lock);
	for(at=&hwmon_devices;*at&&*at!=hwmon;at=&(*at)->next);
	if(!*at||!hwmon->registered){
		spinlock_unlock(&hwmon_lock);
		return ENOENT;
	}
	if(hwmon->users){
		spinlock_unlock(&hwmon_lock);
		return EBUSY;
	}
	hwmon->unregistering=true;
	*at=hwmon->next;
	hwmon->next=NULL;
	hwmon->registered=false;
	hwmon->unregistering=false;
	spinlock_unlock(&hwmon_lock);
	return 0;
}

hwmon_device*hwmon_device_get(const char*name){
	hwmon_device*hwmon;
	if(unlikely(!name))EPRET(EINVAL);
	spinlock_lock(&hwmon_lock);
	for(hwmon=hwmon_devices;hwmon&&strcmp(hwmon->name,name);hwmon=hwmon->next);
	if(hwmon&&hwmon->registered&&!hwmon->unregistering){
		if(hwmon->users==UINT_MAX){
			hwmon=NULL;
			errno=EOVERFLOW;
		}
		else hwmon->users++;
	}else{
		hwmon=NULL;
		errno=ENOENT;
	}
	spinlock_unlock(&hwmon_lock);
	return hwmon;
}

int hwmon_device_put(hwmon_device*hwmon){
	if(unlikely(!hwmon))return EINVAL;
	spinlock_lock(&hwmon_lock);
	if(!hwmon->registered||!hwmon->users){
		spinlock_unlock(&hwmon_lock);
		return ENOENT;
	}
	hwmon->users--;
	spinlock_unlock(&hwmon_lock);
	return 0;
}

int hwmon_read(hwmon_device*hwmon,unsigned channel,int64_t*value){
	int r;
	if(unlikely(!hwmon||!value||channel>=hwmon->channel_count))return EINVAL;
	if((r=mutex_lock(&hwmon->lock))!=0)return r;
	if(!hwmon->registered||hwmon->unregistering)r=ENODEV;
	else r=hwmon->ops->read(hwmon,channel,value);
	mutex_unlock(&hwmon->lock);
	return r;
}

int hwmon_channel_get_info(hwmon_device*hwmon,unsigned channel,hwmon_channel_info*info){
	if(unlikely(!hwmon||!info||channel>=hwmon->channel_count||!hwmon->registered))return EINVAL;
	*info=hwmon->channel_info[channel];
	return 0;
}
