/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<string.h>
#include<kernel/eeprom.h>

static spinlock eeprom_lock=spinlock_initiator;
static eeprom_device*eeproms;

int eeprom_register_device(eeprom_device*eeprom){
	eeprom_device*it;
	if(unlikely(!eeprom||!eeprom->name||!eeprom->name[0]||!eeprom->ops||
		!eeprom->ops->read||!eeprom->size))RET(EINVAL);
	if(!eeprom->write_size)eeprom->write_size=1;
	spinlock_lock(&eeprom_lock);
	for(it=eeproms;it;it=it->next)if(it==eeprom||
		strcmp(it->name,eeprom->name)==0){spinlock_unlock(&eeprom_lock);RET(EEXIST);}
	mutex_init(&eeprom->lock,"eeprom");
	eeprom->next=eeproms,eeproms=eeprom,eeprom->registered=true;
	spinlock_unlock(&eeprom_lock);
	return 0;
}

int eeprom_unregister_device(eeprom_device*eeprom){
	eeprom_device**at;
	if(unlikely(!eeprom))RET(EINVAL);
	spinlock_lock(&eeprom_lock);
	for(at=&eeproms;*at&&*at!=eeprom;at=&(*at)->next);
	if(!*at){spinlock_unlock(&eeprom_lock);RET(ENOENT);}
	*at=eeprom->next,eeprom->next=NULL,eeprom->registered=false;
	spinlock_unlock(&eeprom_lock);
	return 0;
}

eeprom_device*eeprom_get(const char*name){
	eeprom_device*eeprom;
	if(unlikely(!name))return NULL;
	spinlock_lock(&eeprom_lock);
	for(eeprom=eeproms;eeprom&&strcmp(eeprom->name,name);eeprom=eeprom->next);
	spinlock_unlock(&eeprom_lock);
	return eeprom;
}

int eeprom_read(eeprom_device*eeprom,uint32_t offset,void*buf,size_t len){
	int r;
	if(unlikely(!eeprom||!eeprom->registered||(!buf&&len)||
		offset>eeprom->size||len>eeprom->size-offset))RET(EINVAL);
	if(!len)return 0;
	mutex_lock(&eeprom->lock);
	r=eeprom->ops->read(eeprom,offset,buf,len);
	mutex_unlock(&eeprom->lock);
	return r;
}

int eeprom_write(eeprom_device*eeprom,uint32_t offset,const void*buf,size_t len){
	int r;
	if(unlikely(!eeprom||!eeprom->registered||(!buf&&len)||
		offset>eeprom->size||len>eeprom->size-offset))RET(EINVAL);
	if(eeprom->read_only)RET(EROFS);
	if(!len)return 0;
	mutex_lock(&eeprom->lock);
	r=eeprom->ops->write?eeprom->ops->write(eeprom,offset,buf,len):ENOTSUP;
	mutex_unlock(&eeprom->lock);
	return r;
}
