/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/interaction/input/input.h>

static int input_scancode_to_scalar(const input_keymap_entry*entry,unsigned*scancode){
	if(!entry||!scancode||
		(entry->len!=sizeof(uint8_t)&&entry->len!=sizeof(uint16_t)&&entry->len!=sizeof(uint32_t)))return EINVAL;
	*scancode=0;
	memcpy(scancode,entry->scancode,entry->len);
	return 0;
}

static unsigned input_fetch_keycode(const input_dev*dev,unsigned index){
	switch(dev->keycodesize){
		case 1:return ((const uint8_t*)dev->keycode)[index];
		case 2:return ((const uint16_t*)dev->keycode)[index];
		default:return ((const uint32_t*)dev->keycode)[index];
	}
}

static int input_default_get_keycode(input_dev*dev,input_keymap_entry*entry){
	unsigned index;
	int r;
	if(!dev->keycode||!dev->keycodemax||
		(dev->keycodesize!=1&&dev->keycodesize!=2&&dev->keycodesize!=4))return EINVAL;
	if(entry->flags&~INPUT_KEYMAP_BY_INDEX)return EINVAL;
	if(entry->flags&INPUT_KEYMAP_BY_INDEX)index=entry->index;
	else if((r=input_scancode_to_scalar(entry,&index))!=0)return r;
	if(index>=dev->keycodemax)return EINVAL;
	entry->keycode=input_fetch_keycode(dev,index);
	entry->index=(uint16_t)index;
	entry->len=sizeof(index);
	memcpy(entry->scancode,&index,sizeof(index));
	return 0;
}

static int input_default_set_keycode(
	input_dev*dev,const input_keymap_entry*entry,unsigned*old_keycode
){
	unsigned index;
	int r;
	if(!dev->keycode||!dev->keycodemax||!old_keycode||
		(dev->keycodesize!=1&&dev->keycodesize!=2&&dev->keycodesize!=4))return EINVAL;
	if(entry->flags&~INPUT_KEYMAP_BY_INDEX)return EINVAL;
	if(entry->flags&INPUT_KEYMAP_BY_INDEX)index=entry->index;
	else if((r=input_scancode_to_scalar(entry,&index))!=0)return r;
	if(index>=dev->keycodemax)return EINVAL;
	if(dev->keycodesize<sizeof(entry->keycode)&&entry->keycode>>(dev->keycodesize*8U))return EINVAL;
	*old_keycode=input_fetch_keycode(dev,index);
	switch(dev->keycodesize){
		case 1:((uint8_t*)dev->keycode)[index]=(uint8_t)entry->keycode;break;
		case 2:((uint16_t*)dev->keycode)[index]=(uint16_t)entry->keycode;break;
		default:((uint32_t*)dev->keycode)[index]=entry->keycode;break;
	}
	return 0;
}

static bool input_keycode_mapped(const input_dev*dev,unsigned keycode){
	if(!dev->keycode)return false;
	for(unsigned index=0;index<dev->keycodemax;index++)
		if(input_fetch_keycode(dev,index)==keycode)return true;
	return false;
}

int input_keymap_prepare(input_dev*dev){
	uint16_t*keycodes;
	if(!dev)return EINVAL;
	if(!dev->keycode&&!dev->getkeycode&&!dev->setkeycode){
		if(!(dev->evbit[EV_KEY/64U]&BIT(EV_KEY%64U)))return 0;
		if(!(keycodes=zalloc((KEY_MAX+1U)*sizeof(*keycodes))))return ENOMEM;
		for(unsigned code=1;code<=KEY_MAX;code++)
			if(dev->keybit[code/64U]&BIT(code%64U))keycodes[code]=(uint16_t)code;
		dev->keycode=keycodes;
		dev->keycodesize=sizeof(*keycodes);
		dev->keycodemax=KEY_MAX+1U;
		dev->keymap_owned=true;
	}
	if(!dev->keycode&&(dev->getkeycode||dev->setkeycode))return 0;
	if(!dev->keycode||!dev->keycodemax||
		(dev->keycodesize!=1&&dev->keycodesize!=2&&dev->keycodesize!=4))return EINVAL;
	for(unsigned index=0;index<dev->keycodemax;index++){
		unsigned keycode=input_fetch_keycode(dev,index);
		if(keycode>KEY_MAX)return EINVAL;
		if(keycode!=KEY_RESERVED)dev->keybit[keycode/64U]|=BIT(keycode%64U);
	}
	dev->keybit[KEY_RESERVED/64U]&=~BIT(KEY_RESERVED%64U);
	dev->evbit[EV_KEY/64U]|=BIT(EV_KEY%64U);
	return 0;
}

void input_keymap_release(input_dev*dev){
	if(!dev)return;
	if(dev->keymap_owned){
		free(dev->keycode);
		dev->keycode=NULL;
		dev->keycodesize=dev->keycodemax=0;
		dev->keymap_owned=false;
	}
}

int input_get_keycode(input_dev*dev,input_keymap_entry*entry){
	input_get_keycode_fn callback;
	uintn_t flags;
	int r;
	if(!dev||!entry||entry->len>sizeof(entry->scancode))return EINVAL;
	flags=spinlock_lock_irqsave(&dev->event_lock);
	if(!dev->registered){
		spinlock_unlock_irqrestore(&dev->event_lock,flags);
		return ENODEV;
	}
	callback=dev->getkeycode?:input_default_get_keycode;
	r=callback(dev,entry);
	spinlock_unlock_irqrestore(&dev->event_lock,flags);
	return r;
}

int input_set_keycode(input_dev*dev,const input_keymap_entry*entry){
	input_set_keycode_fn callback;
	unsigned old_keycode=KEY_RESERVED;
	bool release=false,clear_old=false;
	uintn_t flags;
	int r;
	if(!dev||!entry||entry->keycode>KEY_MAX||entry->len>sizeof(entry->scancode))return EINVAL;
	flags=spinlock_lock_irqsave(&dev->event_lock);
	if(!dev->registered){
		spinlock_unlock_irqrestore(&dev->event_lock,flags);
		return ENODEV;
	}
	callback=dev->setkeycode?:input_default_set_keycode;
	if((r=callback(dev,entry,&old_keycode))!=0){
		spinlock_unlock_irqrestore(&dev->event_lock,flags);
		return r;
	}
	dev->keybit[KEY_RESERVED/64U]&=~BIT(KEY_RESERVED%64U);
	if(entry->keycode!=KEY_RESERVED)
		dev->keybit[entry->keycode/64U]|=BIT(entry->keycode%64U);
	if(old_keycode<=KEY_MAX&&old_keycode!=KEY_RESERVED&&
		callback==input_default_set_keycode&&!input_keycode_mapped(dev,old_keycode)){
		release=!!(dev->keystate[old_keycode/64U]&BIT(old_keycode%64U));
		clear_old=true;
		if(!release)dev->keybit[old_keycode/64U]&=~BIT(old_keycode%64U);
	}
	spinlock_unlock_irqrestore(&dev->event_lock,flags);
	if(release){
		input_event(dev,EV_KEY,old_keycode,0);
		flags=spinlock_lock_irqsave(&dev->event_lock);
		if(clear_old&&!input_keycode_mapped(dev,old_keycode))
			dev->keybit[old_keycode/64U]&=~BIT(old_keycode%64U);
		spinlock_unlock_irqrestore(&dev->event_lock,flags);
		input_sync(dev);
	}
	return 0;
}
