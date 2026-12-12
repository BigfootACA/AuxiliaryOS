/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include"evdev-private.h"
#include<kernel/mm/vma.h>
#include<kernel/video/kiosk-guard.h>

static_assert(sizeof(evdev_ff_effect)==sizeof(input_ff_effect),"evdev force-feedback ABI mismatch");
static_assert(offsetof(evdev_ff_effect,u)==offsetof(input_ff_effect,u),"evdev force-feedback union mismatch");

static bool evdev_variable_read(uint64_t action,unsigned nr){
	return _IOC_TYPE(action)=='E'&&_IOC_NR(action)==nr&&_IOC_DIR(action)==_IOC_READ;
}

static int evdev_copy_to_user(struct mm_struct*mm,uint64_t address,const void*data,size_t length){
	if(!length)return 0;
	if(!mm||!address||address>UINTN_MAX||length-1U>UINTN_MAX-(uintn_t)address||
		mm_copy_to_user(mm,(uintn_t)address,data,length)!=0)return EFAULT;
	return 0;
}

static int evdev_copy_from_user(struct mm_struct*mm,void*data,uint64_t address,size_t length){
	if(!length)return 0;
	if(!mm||!address||address>UINTN_MAX||length-1U>UINTN_MAX-(uintn_t)address||
		mm_copy_from_user(mm,data,(uintn_t)address,length)!=0)return EFAULT;
	return 0;
}

/*
 * Zeros copied out as any answer is, a chunk at a time: mm_zero_user is
 * the kernel's own, and writes where the caller may not, a read-only
 * mapping among them.
 */
static int evdev_zero_user(struct mm_struct*mm,uint64_t address,size_t length){
	static const uint8_t zeros[256];
	if(!length)return 0;
	if(!mm||!address||address>UINTN_MAX||length-1U>UINTN_MAX-(uintn_t)address)return EFAULT;
	for(size_t done=0;done<length;){
		size_t chunk=MIN(length-done,sizeof(zeros));
		if(mm_copy_to_user(mm,(uintn_t)address+done,zeros,chunk)!=0)return EFAULT;
		done+=chunk;
	}
	return 0;
}

static const uint64_t*evdev_capabilities(input_dev*input,unsigned type,unsigned*maximum){
	if(!input||!maximum)return NULL;
	switch(type){
		case EV_SYN:*maximum=EV_MAX;return input->evbit;
		case EV_KEY:*maximum=KEY_MAX;return input->keybit;
		case EV_REL:*maximum=REL_MAX;return input->relbit;
		case EV_ABS:*maximum=ABS_MAX;return input->absbit;
		case EV_MSC:*maximum=MSC_MAX;return input->mscbit;
		case EV_SW:*maximum=SW_MAX;return input->swbit;
		case EV_LED:*maximum=LED_MAX;return input->ledbit;
		case EV_SND:*maximum=SND_MAX;return input->sndbit;
		case EV_FF:*maximum=FF_MAX;return input->ffbit;
		default:return NULL;
	}
}

static size_t evdev_bitmap_bytes(unsigned maximum){
	unsigned bits=maximum+1U;
	return ((bits+sizeof(uintn_t)*8U-1U)/(sizeof(uintn_t)*8U))*sizeof(uintn_t);
}

static int evdev_get_string(
	evdev_client*client,input_dev*input,const char*string,unsigned requested,
	uint64_t value,struct mm_struct*mm,intn_t*result,uintn_t device_flags
){
	size_t length;
	int r;
	if(!string){
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return ENOENT;
	}
	if((r=input_device_get(input))!=0){
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return r;
	}
	spinlock_unlock_irqrestore(&client->device->lock,device_flags);
	length=MIN((size_t)requested,strlen(string)+1U);
	r=evdev_copy_to_user(mm,value,string,length);
	input_device_put(input);
	if(!r&&result)*result=(intn_t)length;
	return r;
}

static int evdev_get_capabilities(
	evdev_client*client,input_dev*input,unsigned type,unsigned requested,
	uint64_t value,struct mm_struct*mm,intn_t*result,uintn_t device_flags
){
	uint64_t bits[INPUT_BITMAP_WORDS(KEY_MAX)];
	const uint64_t*source;
	unsigned maximum;
	size_t length;
	int r;
	memzero(bits,sizeof(bits));
	if(!(source=evdev_capabilities(input,type,&maximum))){
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return EINVAL;
	}
	length=MIN((size_t)requested,evdev_bitmap_bytes(maximum));
	memcpy(bits,source,MIN(length,(size_t)INPUT_BITMAP_WORDS(maximum)*sizeof(uint64_t)));
	spinlock_unlock_irqrestore(&client->device->lock,device_flags);
	r=evdev_copy_to_user(mm,value,bits,length);
	if(!r&&result)*result=(intn_t)length;
	return r;
}

static int evdev_get_properties(
	evdev_client*client,input_dev*input,unsigned requested,
	uint64_t value,struct mm_struct*mm,intn_t*result,uintn_t device_flags
){
	uint64_t properties=input->properties;
	size_t length=MIN((size_t)requested,sizeof(uintn_t));
	int r;
	spinlock_unlock_irqrestore(&client->device->lock,device_flags);
	r=evdev_copy_to_user(mm,value,&properties,length);
	if(!r&&result)*result=(intn_t)length;
	return r;
}

static int evdev_get_state(
	evdev_client*client,input_dev*input,unsigned type,unsigned requested,
	uint64_t value,struct mm_struct*mm,intn_t*result,uintn_t device_flags
){
	uint64_t bits[INPUT_BITMAP_WORDS(KEY_MAX)];
	const uint64_t*source;
	unsigned maximum;
	size_t length;
	uintn_t input_flags,client_flags;
	int r;
	memzero(bits,sizeof(bits));
	switch(type){
		case EV_KEY:source=input->keystate,maximum=KEY_MAX;break;
		case EV_SW:source=input->swstate,maximum=SW_MAX;break;
		case EV_LED:source=input->ledstate,maximum=LED_MAX;break;
		case EV_SND:source=input->sndstate,maximum=SND_MAX;break;
		default:
			spinlock_unlock_irqrestore(&client->device->lock,device_flags);
			return EINVAL;
	}
	length=MIN((size_t)requested,evdev_bitmap_bytes(maximum));
	input_flags=spinlock_lock_irqsave(&input->event_lock);
	client_flags=spinlock_lock_irqsave(&client->lock);
	memcpy(bits,source,MIN(length,(size_t)INPUT_BITMAP_WORDS(maximum)*sizeof(uint64_t)));
	evdev_client_flush_type_locked(client,type);
	spinlock_unlock_irqrestore(&client->lock,client_flags);
	spinlock_unlock_irqrestore(&input->event_lock,input_flags);
	spinlock_unlock_irqrestore(&client->device->lock,device_flags);
	r=evdev_copy_to_user(mm,value,bits,length);
	if(r){
		evdev_event dropped;
		evdev_event_init(client,&dropped,EV_SYN,SYN_DROPPED,0);
		device_flags=spinlock_lock_irqsave(&client->device->lock);
		client_flags=spinlock_lock_irqsave(&client->lock);
		evdev_client_queue_dropped_locked(client,&dropped);
		spinlock_unlock_irqrestore(&client->lock,client_flags);
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return r;
	}
	if(result)*result=(intn_t)length;
	return 0;
}

static int evdev_get_abs(
	evdev_client*client,input_dev*input,unsigned code,unsigned length,
	uint64_t value,struct mm_struct*mm,uintn_t device_flags
){
	evdev_absinfo snapshot;
	uintn_t input_flags;
	int r;
	if(code>ABS_MAX||!(input->evbit[EV_ABS/64U]&BIT(EV_ABS%64U))){
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return EINVAL;
	}
	input_flags=spinlock_lock_irqsave(&input->event_lock);
	snapshot=(evdev_absinfo){
		.value=input->absinfo[code].value,
		.minimum=input->absinfo[code].minimum,
		.maximum=input->absinfo[code].maximum,
		.fuzz=input->absinfo[code].fuzz,
		.flat=input->absinfo[code].flat,
		.resolution=input->absinfo[code].resolution,
	};
	spinlock_unlock_irqrestore(&input->event_lock,input_flags);
	spinlock_unlock_irqrestore(&client->device->lock,device_flags);
	r=evdev_copy_to_user(mm,value,&snapshot,MIN((size_t)length,sizeof(snapshot)));
	return r;
}

static int evdev_set_abs(
	evdev_client*client,unsigned code,unsigned length,
	uint64_t value,struct mm_struct*mm
){
	evdev_absinfo update={0};
	input_dev*input;
	uintn_t device_flags,input_flags;
	int r;
	if(code>ABS_MAX||code==ABS_MT_SLOT||length<sizeof(update)-sizeof(update.resolution))return EINVAL;
	if((r=evdev_copy_from_user(mm,&update,value,MIN((size_t)length,sizeof(update))))!=0)return r;
	device_flags=spinlock_lock_irqsave(&client->device->lock);
	if(client->revoked||client->device->disconnected||!(input=client->device->input)){
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return ENODEV;
	}
	if(!(input->evbit[EV_ABS/64U]&BIT(EV_ABS%64U))){
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return EINVAL;
	}
	if(!evdev_input_mutable(input)){
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return EPERM;
	}
	input_flags=spinlock_lock_irqsave(&input->event_lock);
	input->absinfo[code]=(input_absinfo){
		.value=update.value,
		.minimum=update.minimum,
		.maximum=update.maximum,
		.fuzz=update.fuzz,
		.flat=update.flat,
		.resolution=update.resolution,
	};
	spinlock_unlock_irqrestore(&input->event_lock,input_flags);
	spinlock_unlock_irqrestore(&client->device->lock,device_flags);
	return 0;
}

static int evdev_get_repeat(
	evdev_client*client,input_dev*input,uint64_t value,
	struct mm_struct*mm,uintn_t device_flags
){
	unsigned repeat[2];
	uintn_t input_flags=spinlock_lock_irqsave(&input->event_lock);
	if(!input_test_capability(input,EV_REP,REP_DELAY)||
		!input_test_capability(input,EV_REP,REP_PERIOD)){
		spinlock_unlock_irqrestore(&input->event_lock,input_flags);
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return ENOSYS;
	}
	repeat[0]=input->rep[REP_DELAY],repeat[1]=input->rep[REP_PERIOD];
	spinlock_unlock_irqrestore(&input->event_lock,input_flags);
	spinlock_unlock_irqrestore(&client->device->lock,device_flags);
	return evdev_copy_to_user(mm,value,repeat,sizeof(repeat));
}

static int evdev_set_repeat(
	evdev_client*client,input_dev*input,uint64_t value,
	struct mm_struct*mm,uintn_t device_flags
){
	unsigned repeat[2];
	int r;
	if(!input_test_capability(input,EV_REP,REP_DELAY)||
		!input_test_capability(input,EV_REP,REP_PERIOD)){
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return ENOSYS;
	}
	if((r=input_device_get(input))!=0){
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return r;
	}
	if(!evdev_input_mutable(input)){
		input_device_put(input);
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return EPERM;
	}
	spinlock_unlock_irqrestore(&client->device->lock,device_flags);
	if((r=evdev_copy_from_user(mm,repeat,value,sizeof(repeat)))!=0){
		input_device_put(input);
		return r;
	}
	input_inject_event(input,&evdev_handler,EV_REP,REP_DELAY,(int)repeat[0]);
	input_inject_event(input,&evdev_handler,EV_REP,REP_PERIOD,(int)repeat[1]);
	r=0;
	input_device_put(input);
	return r;
}

static int evdev_keycode_get(
	evdev_client*client,input_dev*input,uint64_t value,
	struct mm_struct*mm,bool legacy,uintn_t device_flags
){
	input_keymap_entry entry={0};
	uint32_t legacy_data[2];
	int r;
	if((r=input_device_get(input))!=0){
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return r;
	}
	spinlock_unlock_irqrestore(&client->device->lock,device_flags);
	if(legacy){
		if((r=evdev_copy_from_user(mm,legacy_data,value,sizeof(legacy_data)))!=0){
			input_device_put(input);
			return r;
		}
		entry.len=sizeof(legacy_data[0]);
		memcpy(entry.scancode,&legacy_data[0],sizeof(legacy_data[0]));
	}else if((r=evdev_copy_from_user(mm,&entry,value,sizeof(entry)))!=0){
		input_device_put(input);
		return r;
	}
	r=input_get_keycode(input,&entry);
	input_device_put(input);
	if(r)return r;
	if(legacy){
		legacy_data[1]=entry.keycode;
		return evdev_copy_to_user(mm,value,legacy_data,sizeof(legacy_data));
	}
	return evdev_copy_to_user(mm,value,&entry,sizeof(entry));
}

static int evdev_keycode_set(
	evdev_client*client,input_dev*input,uint64_t value,
	struct mm_struct*mm,bool legacy,uintn_t device_flags
){
	input_keymap_entry entry={0};
	uint32_t legacy_data[2];
	int r;
	if((r=input_device_get(input))!=0){
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return r;
	}
	if(!evdev_input_mutable(input)){
		input_device_put(input);
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return EPERM;
	}
	spinlock_unlock_irqrestore(&client->device->lock,device_flags);
	if(legacy){
		if((r=evdev_copy_from_user(mm,legacy_data,value,sizeof(legacy_data)))!=0){
			input_device_put(input);
			return r;
		}
		entry.len=sizeof(legacy_data[0]);
		entry.keycode=legacy_data[1];
		memcpy(entry.scancode,&legacy_data[0],sizeof(legacy_data[0]));
	}else if((r=evdev_copy_from_user(mm,&entry,value,sizeof(entry)))!=0){
		input_device_put(input);
		return r;
	}
	if(entry.len>sizeof(entry.scancode)){
		input_device_put(input);
		return EINVAL;
	}
	r=input_set_keycode(input,&entry);
	input_device_put(input);
	return r;
}

static int evdev_get_mt_slots(
	evdev_client*client,input_dev*input,unsigned length,uint64_t value,
	struct mm_struct*mm,uintn_t device_flags
){
	uint32_t code;
	int values[INPUT_MT_MAX_SLOTS];
	unsigned count,copied;
	int r;
	if(length<sizeof(code)){
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return EINVAL;
	}
	if((r=input_device_get(input))!=0){
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return r;
	}
	spinlock_unlock_irqrestore(&client->device->lock,device_flags);
	if((r=evdev_copy_from_user(mm,&code,value,sizeof(code)))!=0){
		input_device_put(input);
		return r;
	}
	count=MIN((length-sizeof(code))/sizeof(values[0]),(unsigned)INPUT_MT_MAX_SLOTS);
	r=input_mt_get_slots(input,code,values,count,&copied);
	input_device_put(input);
	if(r)return r;
	if(value>UINT64_MAX-sizeof(code))return EFAULT;
	if((r=evdev_copy_to_user(mm,value+sizeof(code),values,(size_t)copied*sizeof(values[0])))!=0)return r;
	return 0;
}

int evdev_client_set_clock(evdev_client*client,clockid_t clock){
	evdev_event dropped;
	bool wake=false;
	uintn_t device_flags,client_flags;
	int clock_status;
	if(!client||!client->device)return EINVAL;
	if(clock!=CLOCK_REALTIME&&clock!=CLOCK_MONOTONIC&&clock!=CLOCK_BOOTTIME)return EINVAL;
	clock_status=evdev_event_init_clock(clock,&dropped,EV_SYN,SYN_DROPPED,0);
	device_flags=spinlock_lock_irqsave(&client->device->lock);
	client_flags=spinlock_lock_irqsave(&client->lock);
	if(client->revoked||client->disconnected||client->device->disconnected){
		spinlock_unlock_irqrestore(&client->lock,client_flags);
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return ENODEV;
	}
	client->clock_available=clock_status==0;
	if(client->clock_id!=clock){
		client->clock_id=clock;
		client->frame_started=false;
		if(client->count){
			client->tail=0;
			client->count=client->ready_count=0;
			evdev_client_queue_dropped_locked(client,&dropped);
			wake=true;
		}
	}
	spinlock_unlock_irqrestore(&client->lock,client_flags);
	spinlock_unlock_irqrestore(&client->device->lock,device_flags);
	if(wake)wait_queue_wake(&client->wait);
	return 0;
}

static int evdev_set_clock(
	evdev_client*client,uint64_t value,struct mm_struct*mm
){
	int32_t clock;
	int r;
	if((r=evdev_copy_from_user(mm,&clock,value,sizeof(clock)))!=0)return r;
	return evdev_client_set_clock(client,(clockid_t)clock);
}

static int evdev_get_mask(
	evdev_client*client,uint64_t value,struct mm_struct*mm,bool set
){
	evdev_mask mask;
	uint64_t bits[INPUT_BITMAP_WORDS(KEY_MAX)];
	uint64_t*replacement=NULL,*old;
	unsigned count,words;
	size_t storage_bytes,wire_bytes,copy;
	uintn_t flags;
	int r;
	if((r=evdev_copy_from_user(mm,&mask,value,sizeof(mask)))!=0)return r;
	flags=spinlock_lock_irqsave(&client->lock);
	if(client->revoked||client->disconnected){
		spinlock_unlock_irqrestore(&client->lock,flags);
		return ENODEV;
	}
	spinlock_unlock_irqrestore(&client->lock,flags);
	count=evdev_mask_count(mask.type);
	if(!set){
		memzero(bits,sizeof(bits));
		wire_bytes=0;
		if(count){
			words=(count+63U)/64U;
			storage_bytes=(size_t)words*sizeof(bits[0]);
			wire_bytes=evdev_bitmap_bytes(count-1U);
			flags=spinlock_lock_irqsave(&client->lock);
			if(client->masks[mask.type])memcpy(bits,client->masks[mask.type],storage_bytes);
			else for(unsigned i=0;i<words;i++)bits[i]=UINT64_MAX;
			spinlock_unlock_irqrestore(&client->lock,flags);
		}
		copy=MIN((size_t)mask.codes_size,wire_bytes);
		if(copy&&mask.codes_ptr==0)return EFAULT;
		if((r=evdev_copy_to_user(mm,mask.codes_ptr,bits,copy))!=0)return r;
		if(mask.codes_size>copy){
			if(mask.codes_ptr==0)return EFAULT;
			if(mask.codes_ptr>UINT64_MAX-copy)return EFAULT;
			return evdev_zero_user(mm,mask.codes_ptr+copy,mask.codes_size-copy);
		}
		return 0;
	}
	if(!count)return 0;
	words=(count+63U)/64U;
	storage_bytes=(size_t)words*sizeof(*replacement);
	wire_bytes=evdev_bitmap_bytes(count-1U);
	if(!(replacement=zalloc(storage_bytes)))return ENOMEM;
	copy=MIN((size_t)mask.codes_size,wire_bytes);
	if(copy&&(r=evdev_copy_from_user(mm,replacement,mask.codes_ptr,copy))!=0){
		free(replacement);
		return r;
	}
	flags=spinlock_lock_irqsave(&client->lock);
	old=client->masks[mask.type];
	client->masks[mask.type]=replacement;
	spinlock_unlock_irqrestore(&client->lock,flags);
	free(old);
	return 0;
}

static int evdev_ff_upload(
	evdev_client*client,input_dev*input,uint64_t value,unsigned length,
	struct mm_struct*mm,uintn_t device_flags
){
	evdev_ff_effect wire;
	input_ff_effect effect;
	int16_t*samples=NULL;
	int r;
	if(length!=sizeof(wire)){
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return EINVAL;
	}
	if((r=input_device_get(input))!=0){
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return r;
	}
	if(!evdev_input_mutable(input)){
		input_device_put(input);
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		return EPERM;
	}
	spinlock_unlock_irqrestore(&client->device->lock,device_flags);
	if((r=mutex_lock_uninterruptible(&client->operation_lock))!=0){
		input_device_put(input);
		return r;
	}
	device_flags=spinlock_lock_irqsave(&client->device->lock);
	if(client->revoked||client->device->disconnected||client->device->input!=input){
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		mutex_unlock(&client->operation_lock);
		input_device_put(input);
		return ENODEV;
	}
	spinlock_unlock_irqrestore(&client->device->lock,device_flags);
	if((r=evdev_copy_from_user(mm,&wire,value,sizeof(wire)))!=0){
		mutex_unlock(&client->operation_lock);
		input_device_put(input);
		return r;
	}
	memcpy(&effect,&wire,sizeof(effect));
	if(effect.type==FF_PERIODIC&&effect.u.periodic.waveform==FF_CUSTOM&&effect.u.periodic.custom_len){
		if((size_t)effect.u.periodic.custom_len>SIZE_MAX/sizeof(*samples)){
			mutex_unlock(&client->operation_lock);
			input_device_put(input);
			return EOVERFLOW;
		}
		if(!(samples=zalloc(effect.u.periodic.custom_len*sizeof(*samples)))){
			mutex_unlock(&client->operation_lock);
			input_device_put(input);
			return ENOMEM;
		}
		if((r=evdev_copy_from_user(
			mm,samples,(uint64_t)(uintptr_t)wire.u.periodic.custom_data,
			effect.u.periodic.custom_len*sizeof(*samples)
		))!=0){
			free(samples);
			mutex_unlock(&client->operation_lock);
			input_device_put(input);
			return r;
		}
		effect.u.periodic.custom_data=samples;
	}
	r=input_ff_upload(input,&effect,client);
	free(samples);
	input_device_put(input);
	mutex_unlock(&client->operation_lock);
	if(r)return r;
	if(value>UINT64_MAX-offsetof(evdev_ff_effect,id))return EFAULT;
	return evdev_copy_to_user(mm,value+offsetof(evdev_ff_effect,id),&effect.id,sizeof(effect.id));
}

int evdev_ioctl(file*fo,uint64_t action,uint64_t value,struct mm_struct*mm,intn_t*result){
	evdev_client*client=fo?fo->private:NULL;
	evdev_device*device;
	input_dev*input;
	unsigned nr,length;
	uintn_t device_flags;
	int version=EV_VERSION;
	evdev_id id;
	if(result)*result=0;
	if(!client||!(device=client->device))return EBADF;
	if(kiosk_guard_input_check(false))return EPERM;
	if(action==EVIOCGRAB)return evdev_client_set_grab(client,value!=0);
	if(action==EVIOCREVOKE)return evdev_client_revoke(client,value);
	if(action==EVIOCSCLOCKID)return evdev_set_clock(client,value,mm);
	if(action==EVIOCGMASK)return evdev_get_mask(client,value,mm,false);
	if(action==EVIOCSMASK)return evdev_get_mask(client,value,mm,true);
	nr=_IOC_NR(action),length=_IOC_SIZE(action);
	if(_IOC_TYPE(action)=='E'&&_IOC_DIR(action)==_IOC_WRITE&&nr>=0xc0U&&nr<=0xc0U+ABS_MAX)
		return evdev_set_abs(client,nr-0xc0U,length,value,mm);
	device_flags=spinlock_lock_irqsave(&device->lock);
	if(client->revoked||device->disconnected||!(input=device->input)){
		spinlock_unlock_irqrestore(&device->lock,device_flags);
		return ENODEV;
	}
	if(action==EVIOCGREP)return evdev_get_repeat(client,input,value,mm,device_flags);
	if(action==EVIOCSREP)return evdev_set_repeat(client,input,value,mm,device_flags);
	if(_IOC_TYPE(action)=='E'&&_IOC_NR(action)==0x04U&&_IOC_DIR(action)==_IOC_READ){
		if(length!=sizeof(uint32_t[2])&&length!=sizeof(input_keymap_entry)){
			spinlock_unlock_irqrestore(&device->lock,device_flags);
			return EINVAL;
		}
		return evdev_keycode_get(client,input,value,mm,length!=sizeof(uint32_t[2]),device_flags);
	}
	if(_IOC_TYPE(action)=='E'&&_IOC_NR(action)==0x04U&&_IOC_DIR(action)==_IOC_WRITE){
		if(length!=sizeof(uint32_t[2])&&length!=sizeof(input_keymap_entry)){
			spinlock_unlock_irqrestore(&device->lock,device_flags);
			return EINVAL;
		}
		return evdev_keycode_set(client,input,value,mm,length!=sizeof(uint32_t[2]),device_flags);
	}
	if(_IOC_TYPE(action)=='E'&&_IOC_NR(action)==0x0aU&&_IOC_DIR(action)==_IOC_READ)
		return evdev_get_mt_slots(client,input,length,value,mm,device_flags);
	if(action==EVIOCGEFFECTS){
		int effects=input->ff?(int)input->ff->max_effects:0;
		spinlock_unlock_irqrestore(&device->lock,device_flags);
		return evdev_copy_to_user(mm,value,&effects,sizeof(effects));
	}
	if(action==EVIOCRMFF){
		int r;
		if((r=input_device_get(input))!=0){
			spinlock_unlock_irqrestore(&device->lock,device_flags);
			return r;
		}
		if(!evdev_input_mutable(input)){
			input_device_put(input);
			spinlock_unlock_irqrestore(&device->lock,device_flags);
			return EPERM;
		}
		spinlock_unlock_irqrestore(&device->lock,device_flags);
		if((r=mutex_lock_uninterruptible(&client->operation_lock))!=0){
			input_device_put(input);
			return r;
		}
		device_flags=spinlock_lock_irqsave(&device->lock);
		if(client->revoked||device->disconnected||device->input!=input){
			spinlock_unlock_irqrestore(&device->lock,device_flags);
			mutex_unlock(&client->operation_lock);
			input_device_put(input);
			return ENODEV;
		}
		spinlock_unlock_irqrestore(&device->lock,device_flags);
		r=input_ff_erase(input,(int)value,client);
		mutex_unlock(&client->operation_lock);
		input_device_put(input);
		return r;
	}
	if(_IOC_TYPE(action)=='E'&&_IOC_NR(action)==0x80U&&_IOC_DIR(action)==_IOC_WRITE)
		return evdev_ff_upload(client,input,value,length,mm,device_flags);
	if(action==EVIOCGVERSION){
		spinlock_unlock_irqrestore(&device->lock,device_flags);
		return evdev_copy_to_user(mm,value,&version,sizeof(version));
	}
	if(action==EVIOCGID){
		id=(evdev_id){
			.bustype=input->id.bustype,
			.vendor=input->id.vendor,
			.product=input->id.product,
			.version=input->id.version,
		};
		spinlock_unlock_irqrestore(&device->lock,device_flags);
		return evdev_copy_to_user(mm,value,&id,sizeof(id));
	}
	if(evdev_variable_read(action,0x06))
		return evdev_get_string(client,input,input->name,length,value,mm,result,device_flags);
	if(evdev_variable_read(action,0x07))
		return evdev_get_string(client,input,input->phys,length,value,mm,result,device_flags);
	if(evdev_variable_read(action,0x08))
		return evdev_get_string(client,input,input->uniq,length,value,mm,result,device_flags);
	if(evdev_variable_read(action,0x09))
		return evdev_get_properties(client,input,length,value,mm,result,device_flags);
	if(evdev_variable_read(action,0x18))
		return evdev_get_state(client,input,EV_KEY,length,value,mm,result,device_flags);
	if(evdev_variable_read(action,0x19))
		return evdev_get_state(client,input,EV_LED,length,value,mm,result,device_flags);
	if(evdev_variable_read(action,0x1a))
		return evdev_get_state(client,input,EV_SND,length,value,mm,result,device_flags);
	if(evdev_variable_read(action,0x1b))
		return evdev_get_state(client,input,EV_SW,length,value,mm,result,device_flags);
	if(_IOC_TYPE(action)=='E'&&_IOC_DIR(action)==_IOC_READ&&nr>=0x20U&&nr<=0x20U+EV_MAX)
		return evdev_get_capabilities(client,input,nr-0x20U,length,value,mm,result,device_flags);
	if(_IOC_TYPE(action)=='E'&&_IOC_DIR(action)==_IOC_READ&&nr>=0x40U&&nr<=0x40U+ABS_MAX)
		return evdev_get_abs(client,input,nr-0x40U,length,value,mm,device_flags);
	spinlock_unlock_irqrestore(&device->lock,device_flags);
	return EINVAL;
}
