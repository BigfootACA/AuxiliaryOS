/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Generic software RF kill-switch state and registration core. */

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
#include<kernel/radio/rfkill.h>

static spinlock rfkill_devices_lock=spinlock_initiator;
static rfkill*rfkill_devices;
static unsigned rfkill_next_id=1;

static const char*const rfkill_type_names[]={
	[RFKILL_TYPE_ALL]="all",
	[RFKILL_TYPE_WLAN]="wlan",
	[RFKILL_TYPE_BLUETOOTH]="bluetooth",
	[RFKILL_TYPE_UWB]="ultrawideband",
	[RFKILL_TYPE_WIMAX]="wimax",
	[RFKILL_TYPE_WWAN]="wwan",
	[RFKILL_TYPE_GPS]="gps",
	[RFKILL_TYPE_FM]="fm",
	[RFKILL_TYPE_NFC]="nfc",
};

const char*rfkill_type_name(rfkill_type type){
	if(type>=RFKILL_TYPE_ALL&&type<RFKILL_TYPE_MAX)return rfkill_type_names[type];
	return NULL;
}

rfkill_type rfkill_find_type(const char*name){
	if(!name)return RFKILL_TYPE_ALL;
	for(unsigned i=RFKILL_TYPE_WLAN;i<RFKILL_TYPE_MAX;i++)
		if(!strcmp(name,rfkill_type_names[i]))return (rfkill_type)i;
	return RFKILL_TYPE_ALL;
}

static rfkill**rfkill_find_slot_locked(rfkill*rfk){
	rfkill**at;
	for(at=&rfkill_devices;*at&&*at!=rfk;at=&(*at)->next);
	return at;
}

int rfkill_register(rfkill*rfk){
	rfkill*it;
	rfkill**at;
	bool invalid;
	int r;
	invalid=!rfk||!rfk->name||!rfk->name[0]||!rfk->dev;
	if(!invalid)invalid=rfk->type<=RFKILL_TYPE_ALL||rfk->type>=RFKILL_TYPE_MAX||!rfk->ops||!rfk->ops->set_block;
	if(unlikely(invalid))return EINVAL;
	mutex_init(&rfk->lock,rfk->name);
	spinlock_lock(&rfkill_devices_lock);
	for(it=rfkill_devices;it;it=it->next)
		if(it==rfk||!strcmp(it->name,rfk->name))break;
	if(it||rfk->registered||rfk->registering){
		spinlock_unlock(&rfkill_devices_lock);
		return EEXIST;
	}
	rfk->registering=true,rfk->unregistering=false,rfk->users=0;
	rfk->id=rfkill_next_id++;
	if(!rfk->id)rfk->id=rfkill_next_id++;
	rfk->next=rfkill_devices,rfkill_devices=rfk;
	spinlock_unlock(&rfkill_devices_lock);
	r=mutex_lock(&rfk->lock);
	if(!r){
		r=rfk->ops->set_block(rfk,rfk->blocked||rfk->hard_blocked);
		mutex_unlock(&rfk->lock);
	}
	if(!r&&(r=rfkill_sysfs_add(rfk))!=0){
		spinlock_lock(&rfkill_devices_lock);
		at=rfkill_find_slot_locked(rfk);
		if(*at)*at=rfk->next;
		rfk->next=NULL,rfk->registering=false;
		spinlock_unlock(&rfkill_devices_lock);
		return r;
	}
	spinlock_lock(&rfkill_devices_lock);
	if(r){
		at=rfkill_find_slot_locked(rfk);
		if(*at)*at=rfk->next;
		rfk->next=NULL,rfk->registering=false;
	}else{
		rfk->registering=false;
		__atomic_store_n(&rfk->registered,true,__ATOMIC_RELEASE);
	}
	spinlock_unlock(&rfkill_devices_lock);
	if(!r)rfkill_ipcbus_register(rfk);
	return r;
}

int rfkill_unregister(rfkill*rfk){
	rfkill**at;
	int r;
	if(unlikely(!rfk))return EINVAL;
	spinlock_lock(&rfkill_devices_lock);
	at=rfkill_find_slot_locked(rfk);
	if(!*at||!rfk->registered||rfk->registering){
		spinlock_unlock(&rfkill_devices_lock);
		return ENOENT;
	}
	if(rfk->unregistering){
		spinlock_unlock(&rfkill_devices_lock);
		return EBUSY;
	}
	if(rfk->users){
		spinlock_unlock(&rfkill_devices_lock);
		return EBUSY;
	}
	rfk->unregistering=true;
	spinlock_unlock(&rfkill_devices_lock);
	if((r=rfkill_sysfs_remove(rfk))!=0){
		spinlock_lock(&rfkill_devices_lock);
		rfk->unregistering=false;
		spinlock_unlock(&rfkill_devices_lock);
		return r;
	}
	if((r=mutex_lock(&rfk->lock))!=0)goto retry;
	if(rfk->blocked||rfk->hard_blocked)r=0;
	else r=rfk->ops->set_block(rfk,true);
	if(!r)rfk->blocked=true;
	mutex_unlock(&rfk->lock);
	if(r)goto retry;
	spinlock_lock(&rfkill_devices_lock);
	at=rfkill_find_slot_locked(rfk);
	if(*at)*at=rfk->next;
	rfk->next=NULL,rfk->unregistering=false;
	__atomic_store_n(&rfk->registered,false,__ATOMIC_RELEASE);
	spinlock_unlock(&rfkill_devices_lock);
	rfkill_ipcbus_unregister(rfk);
	return 0;
retry:
	(void)rfkill_sysfs_add(rfk);
	spinlock_lock(&rfkill_devices_lock);
	rfk->unregistering=false;
	spinlock_unlock(&rfkill_devices_lock);
	return r;
}

int rfkill_set_block(rfkill*rfk,bool blocked){
	int r;
	if(unlikely(!rfk))return EINVAL;
	if(!__atomic_load_n(&rfk->registered,__ATOMIC_ACQUIRE))return ENODEV;
	if((r=mutex_lock(&rfk->lock))!=0)return r;
	if(!rfk->registered||rfk->unregistering)r=ENODEV;
	else if(rfk->blocked==blocked)r=0;
	else{
		bool changed;
		r=rfk->ops->set_block(rfk,blocked||rfk->hard_blocked);
		changed=!r&&rfk->blocked!=blocked;
		if(!r)rfk->blocked=blocked;
		mutex_unlock(&rfk->lock);
		if(changed)rfkill_ipcbus_changed(rfk);
		return r;
	}
	mutex_unlock(&rfk->lock);
	return r;
}

int rfkill_get_blocked(rfkill*rfk,bool*blocked){
	int r;
	if(unlikely(!rfk||!blocked))return EINVAL;
	if(!__atomic_load_n(&rfk->registered,__ATOMIC_ACQUIRE))return ENODEV;
	if((r=mutex_lock(&rfk->lock))!=0)return r;
	if(!rfk->registered||rfk->unregistering)r=ENODEV;
	else *blocked=rfk->blocked||rfk->hard_blocked,r=0;
	mutex_unlock(&rfk->lock);
	return r;
}

int rfkill_get_soft_blocked(rfkill*rfk,bool*blocked){
	int r;
	if(unlikely(!rfk||!blocked))return EINVAL;
	if(!__atomic_load_n(&rfk->registered,__ATOMIC_ACQUIRE))return ENODEV;
	if((r=mutex_lock(&rfk->lock))!=0)return r;
	if(!rfk->registered||rfk->unregistering)r=ENODEV;
	else *blocked=rfk->blocked,r=0;
	mutex_unlock(&rfk->lock);
	return r;
}

int rfkill_get_hard_blocked(rfkill*rfk,bool*blocked){
	int r;
	if(unlikely(!rfk||!blocked))return EINVAL;
	if(!__atomic_load_n(&rfk->registered,__ATOMIC_ACQUIRE))return ENODEV;
	if((r=mutex_lock(&rfk->lock))!=0)return r;
	if(!rfk->registered||rfk->unregistering)r=ENODEV;
	else *blocked=rfk->hard_blocked,r=0;
	mutex_unlock(&rfk->lock);
	return r;
}

int rfkill_set_hard_blocked(rfkill*rfk,bool blocked){
	bool changed=false;
	int r;
	if(unlikely(!rfk))return EINVAL;
	if(!__atomic_load_n(&rfk->registered,__ATOMIC_ACQUIRE))return ENODEV;
	if((r=mutex_lock(&rfk->lock))!=0)return r;
	if(!rfk->registered||rfk->unregistering)r=ENODEV;
	else if(rfk->hard_blocked==blocked)r=0;
	else if((r=rfk->ops->set_block(rfk,rfk->blocked||blocked)))goto out;
	else rfk->hard_blocked=blocked,changed=true;
	mutex_unlock(&rfk->lock);
	if(!r&&changed)rfkill_ipcbus_changed(rfk);
	return r;
out:
	mutex_unlock(&rfk->lock);
	return r;
}

rfkill*rfkill_find_by_name(const char*name){
	rfkill*rfk;
	if(unlikely(!name))return NULL;
	spinlock_lock(&rfkill_devices_lock);
	for(rfk=rfkill_devices;rfk;rfk=rfk->next)
		if(rfk->registered&&!rfk->unregistering&&!strcmp(rfk->name,name))break;
	if(rfk){
		if(rfk->users==UINT_MAX){
			rfk=NULL;
			errno=EOVERFLOW;
		}else rfk->users++;
	}
	spinlock_unlock(&rfkill_devices_lock);
	return rfk;
}

rfkill*rfkill_find_by_id(unsigned id){
	rfkill*rfk;
	spinlock_lock(&rfkill_devices_lock);
	for(rfk=rfkill_devices;rfk;rfk=rfk->next)
		if(rfk->registered&&!rfk->unregistering&&rfk->id==id)break;
	if(rfk){
		if(rfk->users==UINT_MAX){
			rfk=NULL;
			errno=EOVERFLOW;
		}else rfk->users++;
	}
	spinlock_unlock(&rfkill_devices_lock);
	return rfk;
}

size_t rfkill_snapshot(rfkill_info*items,size_t capacity){
	size_t count=0;
	spinlock_lock(&rfkill_devices_lock);
	for(rfkill*rfk=rfkill_devices;rfk;rfk=rfk->next){
		if(!rfk->registered||rfk->unregistering)continue;
		if(count==capacity){
			count++;
			break;
		}
		items[count++]=(rfkill_info){
			.id=rfk->id,.name=rfk->name,.type=rfk->type,
			.blocked=rfk->blocked||rfk->hard_blocked,
			.hard=rfk->hard_blocked
		};
	}
	spinlock_unlock(&rfkill_devices_lock);
	return count;
}

int rfkill_put(rfkill*rfk){
	if(unlikely(!rfk))return EINVAL;
	spinlock_lock(&rfkill_devices_lock);
	if(!rfk->registered||!rfk->users){
		spinlock_unlock(&rfkill_devices_lock);
		return ENOENT;
	}
	rfk->users--;
	spinlock_unlock(&rfkill_devices_lock);
	return 0;
}
