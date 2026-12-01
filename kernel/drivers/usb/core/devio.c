/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-compatible /dev/bus/usb/BBB/DDD character devices.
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
#include<linux/usbdevice_fs.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/context.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/driver.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/usb/usb.h>
#include"usb-internal.h"

#define USB_DEVICE_MAJOR 189
#define USBFS_XFER_MAX ((unsigned)(INT_MAX-sizeof(usb_urb)))
#define USBFS_MAX_CLAIMS (sizeof(uintn_t)*CHAR_BIT)

typedef struct usbdev_state{
	usb_device*udev;
	mutex claims_lock;
	uintn_t claimed;
	struct usbdev_state*next;
}usbdev_state;

static spinlock usbdev_lock=spinlock_initiator;
static usbdev_state*open_states;
#ifdef CONFIG_FULL_SELFTEST
static usbdev_close_test_hook close_test_hook;
static void*close_test_private;
static usbdev_close_before_read_test_hook close_before_read_test_hook;
static void*close_before_read_test_private;
static usbdev_close_retry_test_hook close_retry_test_hook;
static void*close_retry_test_private;
static usbdev_disconnect_claim_test_hook disconnect_claim_test_hook;
static void*disconnect_claim_test_private;
static usbdev_claim_test_hook claim_test_hook;
static void*claim_test_private;
void usbdev_set_close_test_hook(usbdev_close_test_hook hook,void*private){
	close_test_hook=hook;
	close_test_private=private;
}
void usbdev_set_close_before_read_test_hook(
	usbdev_close_before_read_test_hook hook,void*private
){
	close_before_read_test_hook=hook;
	close_before_read_test_private=private;
}
void usbdev_set_close_retry_test_hook(
	usbdev_close_retry_test_hook hook,void*private
){
	close_retry_test_hook=hook;
	close_retry_test_private=private;
}
void usbdev_set_disconnect_claim_test_hook(
	usbdev_disconnect_claim_test_hook hook,void*private
){
	disconnect_claim_test_hook=hook;
	disconnect_claim_test_private=private;
}
void usbdev_set_claim_test_hook(usbdev_claim_test_hook hook,void*private){
	claim_test_hook=hook;
	claim_test_private=private;
}
bool usbdev_test_global_lock_available(void){
	if(spinlock_trylock(&usbdev_lock))return false;
	spinlock_unlock(&usbdev_lock);
	return true;
}
bool usbdev_test_claim_lock_available(void*private){
	file*fo=private;
	usbdev_state*state=fo?fo->private:NULL;
	if(!state)return false;
	if(mutex_trylock(&state->claims_lock))return false;
	mutex_unlock(&state->claims_lock);
	return true;
}
#endif

static dev_t usbdev_devt(const usb_device*udev){
	unsigned value=((unsigned)udev->bus->busnum-1)*128+(udev->address-1);
	return makedev(USB_DEVICE_MAJOR,value);
}

static int usbdev_path(const usb_device*udev,char*path,size_t len){
	int used;
	if(unlikely(!udev||!udev->bus||!path||!len))RET(EINVAL);
	used=snprintf(path,len,"bus/usb/%03d/%03u",udev->bus->busnum,udev->address);
	if(unlikely(used<0||(size_t)used>=len))RET(ENAMETOOLONG);
	return 0;
}

static bool usbdev_connected(const usbdev_state*state){
	return state&&state->udev&&state->udev->registered&&
		!state->udev->unregistering;
}

static int usbdev_open(file*fo,void*data){
	usbdev_state*state;
	usb_device*udev;
	(void)data;
	if(unlikely(!fo||fo->type!=FILE_CHAR||major(fo->rdev)!=USB_DEVICE_MAJOR))
		RET(ENODEV);
	if(unlikely(!(udev=usb_get_device_by_devt(fo->rdev))))RET(ENODEV);
	if(unlikely(!(state=zalloc(sizeof(*state))))){
		usb_put_device(udev);
		RET(ENOMEM);
	}
	state->udev=udev;
	mutex_init(&state->claims_lock,"usbfs-claims");
	spinlock_lock(&usbdev_lock);
	state->next=open_states,open_states=state;
	spinlock_unlock(&usbdev_lock);
	fo->private=state;
	return 0;
}

static int usbdev_close(file*fo){
	usbdev_state*state,**at;
	int read_guard;
	if(unlikely(!fo||!(state=fo->private)))RET(EINVAL);
	spinlock_lock(&usbdev_lock);
	for(at=&open_states;*at&&*at!=state;at=&(*at)->next);
	if(*at)*at=state->next;
	spinlock_unlock(&usbdev_lock);
	mutex_lock_uninterruptible(&state->claims_lock);
#ifdef CONFIG_FULL_SELFTEST
	if(close_before_read_test_hook)
		close_before_read_test_hook(state->udev,close_before_read_test_private);
#endif
	read_guard=usb_device_begin_configuration_read(state->udev);
	mutex_unlock(&state->claims_lock);
	while(read_guard==EBUSY){
#ifdef CONFIG_FULL_SELFTEST
		if(close_retry_test_hook)
			close_retry_test_hook(state->udev,close_retry_test_private);
#endif
		task_yield();
		read_guard=usb_device_begin_configuration_read(state->udev);
	}
	mutex_lock_uninterruptible(&state->claims_lock);
#ifdef CONFIG_FULL_SELFTEST
	if(close_test_hook)close_test_hook(state->udev,close_test_private);
#endif
	for(unsigned int n=0;n<state->udev->num_interfaces;n++)
		if(
			state->udev->interfaces[n].number<USBFS_MAX_CLAIMS&&
			(state->claimed&BIT(state->udev->interfaces[n].number))
		)
			usb_release_interface_claim(&state->udev->interfaces[n],state);
	if(!read_guard)
		usb_device_end_configuration_read(state->udev);
	mutex_unlock(&state->claims_lock);
	fo->private=NULL;
	usb_put_device(state->udev);
	free(state);
	return 0;
}

static int usbdev_descriptor_stream(usb_device*udev,uint8_t**out,size_t*length){
	uint8_t*stream;
	const uint8_t*configurations;
	size_t configuration_length,size;
	if(unlikely(!udev||!out||!length))RET(EINVAL);
	configurations=udev->raw_configurations?:udev->config_blob;
	configuration_length=udev->raw_configurations?
		udev->raw_configurations_length:udev->config_length;
	if(unlikely(configuration_length>SIZE_MAX-sizeof(udev->descriptor)))RET(EOVERFLOW);
	size=sizeof(udev->descriptor)+configuration_length;
	if(unlikely(!(stream=malloc(size))))RET(ENOMEM);
	memcpy(stream,&udev->descriptor,sizeof(udev->descriptor));
	if(configuration_length)memcpy(stream+sizeof(udev->descriptor),configurations,configuration_length);
	*out=stream,*length=size;
	return 0;
}

static int usbdev_read_common(file*fo,mm_struct*mm,uintn_t user,void*kernel,size_t len,size_t*done){
	usbdev_state*state=fo?fo->private:NULL;
	uint8_t*stream=NULL;
	size_t size=0,offset,count;
	int r;
	if(unlikely(!state||!done||(!user&&!kernel)))RET(EINVAL);
	*done=0;
	if(unlikely(!usbdev_connected(state)))RET(ENODEV);
	if(unlikely(fo->pos<0))RET(EINVAL);
	if(unlikely((r=usbdev_descriptor_stream(state->udev,&stream,&size))!=0))return r;
	offset=(size_t)fo->pos;
	if(offset>=size){
		free(stream);
		return 0;
	}
	count=MIN(len,size-offset);
	if(user)r=mm_copy_to_user(mm,user,stream+offset,count);
	else memcpy(kernel,stream+offset,count),r=0;
	free(stream);
	if(unlikely(r!=0))RET(EFAULT);
	fo->pos+=(off_t)count,*done=count;
	return 0;
}

static int usbdev_read(
	file*fo,void*buf,size_t len,size_t*done,off_t*pos
){
	(void)pos;
	return usbdev_read_common(fo,NULL,0,buf,len,done);
}

static int usbdev_read_user(file*fo,mm_struct*mm,uintn_t buf,size_t len,size_t*done){
	if(unlikely(!mm||!buf))RET(EFAULT);
	return usbdev_read_common(fo,mm,buf,NULL,len,done);
}

static usb_interface*usbdev_interface(usb_device*udev,unsigned number){
	if(number>UINT8_MAX)return NULL;
	return usb_find_interface(udev,(uint8_t)number);
}

static int usbdev_claim(usbdev_state*state,unsigned number){
	usb_interface*interface;
	uintn_t bit;
	int r;
	if(unlikely(!state||number>=USBFS_MAX_CLAIMS))RET(EINVAL);
	if(unlikely(!(interface=usbdev_interface(state->udev,number))))RET(ENOENT);
	bit=BIT(number);
#ifdef CONFIG_FULL_SELFTEST
	if(claim_test_hook)claim_test_hook(state->udev,claim_test_private);
#endif
	mutex_lock_uninterruptible(&state->claims_lock);
	if(state->claimed&bit){
		mutex_unlock(&state->claims_lock);
		return 0;
	}
	if(unlikely((r=usb_claim_interface(interface,state))!=0)){
		mutex_unlock(&state->claims_lock);
		return r;
	}
	state->claimed|=bit;
	mutex_unlock(&state->claims_lock);
	return 0;
}

static int usbdev_release(usbdev_state*state,unsigned number){
	uintn_t bit;
	if(unlikely(!state||number>=USBFS_MAX_CLAIMS))RET(EINVAL);
	if(unlikely(!usbdev_interface(state->udev,number)))RET(ENOENT);
	bit=BIT(number);
#ifdef CONFIG_FULL_SELFTEST
	if(claim_test_hook)claim_test_hook(state->udev,claim_test_private);
#endif
	mutex_lock_uninterruptible(&state->claims_lock);
	if(!(state->claimed&bit)){
		mutex_unlock(&state->claims_lock);
		RET(EINVAL);
	}
	if(unlikely(usb_release_interface_claim(usbdev_interface(state->udev,number),state)!=0)){
		mutex_unlock(&state->claims_lock);
		RET(EINVAL);
	}
	state->claimed&=~bit;
	mutex_unlock(&state->claims_lock);
	return 0;
}

static int usbdev_endpoint_interface(usb_device*udev,uint8_t address,usb_endpoint**found,unsigned*number){
	usb_endpoint*endpoint;
	if(unlikely(!udev||!udev->configuration_value))RET(ESRCH);
	endpoint=usb_find_endpoint(udev,address);
	if(unlikely(!endpoint||!endpoint->interface))RET(ENOENT);
	if(found)*found=endpoint;
	if(number)*number=endpoint->interface->number;
	return 0;
}

static int usbdev_ensure_interface(usbdev_state*state,unsigned number){
	uintn_t bit;
	if(unlikely(number>=USBFS_MAX_CLAIMS))RET(EINVAL);
	if(unlikely(!state->udev->configuration_value))RET(EHOSTUNREACH);
	bit=BIT(number);
	mutex_lock_uninterruptible(&state->claims_lock);
	if(state->claimed&bit){
		mutex_unlock(&state->claims_lock);
		return 0;
	}
	mutex_unlock(&state->claims_lock);
	return usbdev_claim(state,number);
}

static int usbdev_control_access(usbdev_state*state,const struct usbdevfs_ctrltransfer*ctrl){
	unsigned recipient=ctrl->bRequestType&USB_RECIP_MASK;
	unsigned number=0;
	if((ctrl->bRequestType&USB_TYPE_MASK)==USB_TYPE_VENDOR)return 0;
	if(recipient==USB_RECIP_INTERFACE)
		return usbdev_ensure_interface(state,ctrl->wIndex&0xff);
	if(recipient!=USB_RECIP_ENDPOINT||(ctrl->wIndex&0x7f)==0)return 0;
	CHKRET(usbdev_endpoint_interface(state->udev,(uint8_t)ctrl->wIndex,NULL,&number));
	return usbdev_ensure_interface(state,number);
}

static int copy_from_arg(mm_struct*mm,uintn_t arg,void*data,size_t len){
	if(unlikely(!mm||!arg))RET(EFAULT);
	if(unlikely(mm_copy_from_user(mm,data,arg,len)!=0))RET(EFAULT);
	return 0;
}

static int copy_to_arg(mm_struct*mm,uintn_t arg,const void*data,size_t len){
	if(unlikely(!mm||!arg))RET(EFAULT);
	if(unlikely(mm_copy_to_user(mm,arg,data,len)!=0))RET(EFAULT);
	return 0;
}

static int usbdev_control(usbdev_state*state,uintn_t arg,mm_struct*mm,intn_t*result){
	struct usbdevfs_ctrltransfer ctrl;
	usb_ctrlrequest setup;
	usb_urb urb;
	void*buffer=NULL;
	size_t actual;
	int r;
	CHKRET(copy_from_arg(mm,arg,&ctrl,sizeof(ctrl)));
	if(unlikely(ctrl.wLength>PAGE_SIZE))RET(EINVAL);
	CHKRET(usbdev_control_access(state,&ctrl));
	if(ctrl.wLength&&unlikely(!(buffer=malloc(ctrl.wLength))))RET(ENOMEM);
	if(
		ctrl.wLength&&!(ctrl.bRequestType&USB_DIR_IN)&&
		unlikely(mm_copy_from_user(mm,buffer,(uintn_t)ctrl.data,ctrl.wLength)!=0)
	){
		free(buffer);
		RET(EFAULT);
	}
	setup=(usb_ctrlrequest){
		.bRequestType=ctrl.bRequestType,
		.bRequest=ctrl.bRequest,
		.wValue=usb_cpu_to_le16(ctrl.wValue),
		.wIndex=usb_cpu_to_le16(ctrl.wIndex),
		.wLength=usb_cpu_to_le16(ctrl.wLength),
	};
	usb_init_urb(&urb);
	usb_fill_control_urb(&urb,state->udev,&setup,buffer,ctrl.wLength,NULL,NULL);
	urb.timeout_ms=ctrl.timeout;
	r=usb_submit_urb(&urb),actual=urb.actual_length;
	if(
		!r&&actual&&(ctrl.bRequestType&USB_DIR_IN)&&
		unlikely(mm_copy_to_user(mm,(uintn_t)ctrl.data,buffer,actual)!=0)
	)r=EFAULT;
	free(buffer);
	if(unlikely(r!=0))return r;
	*result=(intn_t)actual;
	return 0;
}

static int usbdev_bulk(usbdev_state*state,uintn_t arg,mm_struct*mm,intn_t*result){
	struct usbdevfs_bulktransfer bulk;
	usb_endpoint*endpoint=NULL;
	usb_urb urb;
	void*buffer=NULL;
	size_t actual;
	unsigned number=0;
	int r;
	CHKRET(copy_from_arg(mm,arg,&bulk,sizeof(bulk)));
	if(unlikely(bulk.ep&~(USB_DIR_IN|USB_ENDPOINT_NUMBER_MASK)))RET(EINVAL);
	CHKRET(usbdev_endpoint_interface(state->udev,(uint8_t)bulk.ep,&endpoint,&number));
	CHKRET(usbdev_ensure_interface(state,number));
	if(unlikely(bulk.len>=USBFS_XFER_MAX))RET(EINVAL);
	if(
		unlikely(
			usb_endpoint_type(endpoint)!=USB_ENDPOINT_XFER_BULK&&
			usb_endpoint_type(endpoint)!=USB_ENDPOINT_XFER_INT
		)
	)RET(EINVAL);
	if(bulk.len&&unlikely(!(buffer=malloc(bulk.len))))RET(ENOMEM);
	if(bulk.len&&!(bulk.ep&USB_DIR_IN)&&unlikely(mm_copy_from_user(mm,buffer,(uintn_t)bulk.data,bulk.len)!=0)){
		free(buffer);
		RET(EFAULT);
	}
	usb_init_urb(&urb);
	if(usb_endpoint_type(endpoint)==USB_ENDPOINT_XFER_INT)
		usb_fill_int_urb(&urb,state->udev,(uint8_t)bulk.ep,buffer,bulk.len,endpoint->desc.bInterval,NULL,NULL);
	else usb_fill_bulk_urb(&urb,state->udev,(uint8_t)bulk.ep,buffer,bulk.len,NULL,NULL);
	urb.timeout_ms=bulk.timeout;
	r=usb_submit_urb(&urb),actual=urb.actual_length;
	if(!r&&actual&&(bulk.ep&USB_DIR_IN)&&unlikely(mm_copy_to_user(mm,(uintn_t)bulk.data,buffer,actual)!=0))r=EFAULT;
	free(buffer);
	if(unlikely(r!=0))return r;
	*result=(intn_t)actual;
	return 0;
}

static int usbdev_getdriver(usbdev_state*state,uintn_t arg,mm_struct*mm){
	struct usbdevfs_getdriver request;
	usb_interface*interface;
	CHKRET(copy_from_arg(mm,arg,&request,sizeof(request)));
	interface=usbdev_interface(state->udev,request.interface);
	if(unlikely(!interface||!interface->driver))RET(ENODATA);
	memzero(request.driver,sizeof(request.driver));
	strlcpy(request.driver,interface->driver->name,sizeof(request.driver));
	return copy_to_arg(mm,arg,&request,sizeof(request));
}

static int usbdev_disconnect_claim(usbdev_state*state,uintn_t arg,mm_struct*mm){
	struct usbdevfs_disconnect_claim request;
	usb_interface*interface;
	uintn_t bit;
	int r;
	CHKRET(copy_from_arg(mm,arg,&request,sizeof(request)));
	if(unlikely(!state->udev->configuration_value))RET(EINVAL);
	if(request.interface>=USBFS_MAX_CLAIMS||!(interface=usbdev_interface(state->udev,request.interface)))RET(EINVAL);
	bit=BIT(request.interface);
	mutex_lock_uninterruptible(&state->claims_lock);
#ifdef CONFIG_FULL_SELFTEST
	if(disconnect_claim_test_hook)
		disconnect_claim_test_hook(state->udev,disconnect_claim_test_private);
#endif
	r=usb_disconnect_claim_interface(
		interface,state,request.flags&USBDEVFS_DISCONNECT_CLAIM_IF_DRIVER,
		request.flags&USBDEVFS_DISCONNECT_CLAIM_EXCEPT_DRIVER,
		request.driver,sizeof(request.driver)
	);
	if(r){
		mutex_unlock(&state->claims_lock);
		return r;
	}
	state->claimed|=bit;
	mutex_unlock(&state->claims_lock);
	return 0;
}

static int usbdev_driver_ioctl(usbdev_state*state,uintn_t arg,mm_struct*mm,intn_t*result){
	struct usbdevfs_ioctl request;
	usb_interface*interface;
	int r;
	CHKRET(copy_from_arg(mm,arg,&request,sizeof(request)));
	if(unlikely(!state->udev->configuration_value))RET(EHOSTUNREACH);
	if(
		request.ifno<0||request.ifno>UINT8_MAX||
		!(interface=usbdev_interface(state->udev,(unsigned)request.ifno))
	)RET(EINVAL);
	switch((unsigned)request.ioctl_code){
		case USBDEVFS_DISCONNECT:
			return usb_disconnect_interface(interface);
		case USBDEVFS_CONNECT:
			if(interface->driver||interface->claim_owner)RET(EBUSY);
			r=usb_bind_interface(interface);
			if(r)return r;
			*result=interface->driver?1:0;
			return 0;
		default:RET(ENOTTY);
	}
}

static int usbdev_set_configuration(usbdev_state*state,uintn_t arg,mm_struct*mm){
	int configuration;
	CHKRET(copy_from_arg(mm,arg,&configuration,sizeof(configuration)));
	if(unlikely(configuration< -1||configuration>UINT8_MAX))RET(EINVAL);
	return usb_set_configuration_unclaimed(
		state->udev,configuration<0?0:(uint8_t)configuration
	);
}

static int usbdev_conninfo_ex(usbdev_state*state,uintn_t arg,mm_struct*mm,size_t length){
	struct usbdevfs_conninfo_ex info;
	usb_device*at;
	uint8_t reverse[7];
	size_t count=0,copy;
	if(unlikely(length<sizeof(info.size)))RET(EINVAL);
	memzero(&info,sizeof(info)),memzero(reverse,sizeof(reverse));
	info.size=sizeof(info),info.busnum=(uint32_t)state->udev->bus->busnum;
	info.devnum=state->udev->address,info.speed=(uint32_t)state->udev->speed;
	for(at=state->udev;at&&at->port;at=at->parent){
		if(count<ARRAYLEN(reverse))reverse[count]=at->port;
		count++;
	}
	info.num_ports=(uint8_t)MIN(count,(size_t)UINT8_MAX);
	copy=MIN(count,ARRAYLEN(reverse));
	for(size_t i=0;i<copy;i++)info.ports[i]=reverse[copy-i-1];
	return copy_to_arg(mm,arg,&info,MIN(length,sizeof(info)));
}

static int usbdev_ioctl_inner(file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result){
	usbdev_state*state=fo?fo->private:NULL;
	uintn_t arg=(uintn_t)value;
	unsigned number;
	int r;
	if(unlikely(!state||!result))RET(EINVAL);
	if(unlikely(!file_has_flag(fo,FILE_WRITE)))RET(EPERM);
	if(unlikely(!usbdev_connected(state)))RET(ENODEV);
	if((action&~((uint64_t)_IOC_SIZEMASK<<_IOC_SIZESHIFT))==USBDEVFS_CONNINFO_EX(0))
		return usbdev_conninfo_ex(state,arg,mm,(size_t)_IOC_SIZE(action));
	switch(action){
		case USBDEVFS_CONTROL:
			return usbdev_control(state,arg,mm,result);
		case USBDEVFS_BULK:
			return usbdev_bulk(state,arg,mm,result);
		case USBDEVFS_GETDRIVER:
			return usbdev_getdriver(state,arg,mm);
		case USBDEVFS_DISCONNECT_CLAIM:
			return usbdev_disconnect_claim(state,arg,mm);
		case USBDEVFS_IOCTL:
			return usbdev_driver_ioctl(state,arg,mm,result);
		case USBDEVFS_CLAIMINTERFACE:
			CHKRET(copy_from_arg(mm,arg,&number,sizeof(number)));
			return usbdev_claim(state,number);
		case USBDEVFS_RELEASEINTERFACE:
			CHKRET(copy_from_arg(mm,arg,&number,sizeof(number)));
			return usbdev_release(state,number);
		case USBDEVFS_SETINTERFACE:{
			struct usbdevfs_setinterface set;
			usb_interface*interface;
			CHKRET(copy_from_arg(mm,arg,&set,sizeof(set)));
			if(unlikely(set.altsetting>UINT8_MAX))RET(EINVAL);
			CHKRET(usbdev_ensure_interface(state,set.interface));
			if(unlikely(!(interface=usbdev_interface(state->udev,set.interface))))
				RET(ENOENT);
			return usb_set_interface(interface,(uint8_t)set.altsetting);
		}
		case USBDEVFS_SETCONFIGURATION:
			return usbdev_set_configuration(state,arg,mm);
		case USBDEVFS_CONNECTINFO:{
			struct usbdevfs_connectinfo info={.devnum=state->udev->address,.slow=state->udev->speed==USB_SPEED_LOW};
			return copy_to_arg(mm,arg,&info,sizeof(info));
		}
		case USBDEVFS_GET_CAPABILITIES:{
			uint32_t capabilities=USBDEVFS_CAP_CONNINFO_EX;
			return copy_to_arg(mm,arg,&capabilities,sizeof(capabilities));
		}
		case USBDEVFS_GET_SPEED:
			*result=(intn_t)state->udev->speed;
			return 0;
		case USBDEVFS_RESET:
			return usb_reset_device(state->udev);
		case USBDEVFS_RESETEP:
		case USBDEVFS_CLEAR_HALT:{
			unsigned interface;
			CHKRET(copy_from_arg(mm,arg,&number,sizeof(number)));
			if(unlikely(number&~(USB_DIR_IN|USB_ENDPOINT_NUMBER_MASK)))RET(EINVAL);
			CHKRET(usbdev_endpoint_interface(state->udev,(uint8_t)number,NULL,&interface));
			CHKRET(usbdev_ensure_interface(state,interface));
			if(action==USBDEVFS_CLEAR_HALT)
				return usb_clear_halt(state->udev,(uint8_t)number);
			return 0;
		}
		default:
			r=ENOTTY;
			break;
	}
	return r;
}

static bool usbdev_ioctl_needs_configuration_read(uint64_t action){
	switch(action){
		case USBDEVFS_CONTROL:
		case USBDEVFS_BULK:
		case USBDEVFS_GETDRIVER:
		case USBDEVFS_DISCONNECT_CLAIM:
		case USBDEVFS_IOCTL:
		case USBDEVFS_CLAIMINTERFACE:
		case USBDEVFS_RELEASEINTERFACE:
		case USBDEVFS_SETINTERFACE:
		case USBDEVFS_RESETEP:
		case USBDEVFS_CLEAR_HALT:
			return true;
		default:
			return false;
	}
}

static int usbdev_ioctl(file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result){
	usbdev_state*state=fo?fo->private:NULL;
	int r;
	if(unlikely(!state||!result))RET(EINVAL);
	if(unlikely(!file_has_flag(fo,FILE_WRITE)))RET(EPERM);
	if(unlikely(!usbdev_connected(state)))RET(ENODEV);
	if(!usbdev_ioctl_needs_configuration_read(action))
		return usbdev_ioctl_inner(fo,action,value,mm,result);
	r=usb_device_begin_configuration_read(state->udev);
	if(r!=0)return r;
	r=usbdev_ioctl_inner(fo,action,value,mm,result);
	usb_device_end_configuration_read(state->udev);
	return r;
}

static const file_operations usbdev_fops={
	.open=usbdev_open,
	.close=usbdev_close,
	.read=usbdev_read,
	.read_user=usbdev_read_user,
	.ioctl=usbdev_ioctl,
};

int usbdev_register_device(usb_device*udev){
	char path[FILE_NAME_MAX];
	mode_t mode=S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP|S_IROTH|S_IWOTH;
	if(
		unlikely(
			!udev||!udev->bus||udev->bus->busnum<=0||udev->bus->busnum>=USB_MAX_BUSES||
			!udev->address||udev->address>USB_MAX_ADDRESS
		)
	)RET(EINVAL);
	CHKRET(usbdev_path(udev,path,sizeof(path)));
	return devfs_register(path,FILE_CHAR,usbdev_devt(udev),mode,&usbdev_fops,NULL);
}

int usbdev_unregister_device(usb_device*udev){
	char path[FILE_NAME_MAX];
	if(unlikely(!udev))RET(EINVAL);
	CHKRET(usbdev_path(udev,path,sizeof(path)));
	return devfs_unregister(path,FILE_CHAR,usbdev_devt(udev));
}
