/* SPDX-License-Identifier: GPL-2.0-or-later */
/* HID raw device support adapted from Linux drivers/hid/hidraw.c. */

#define TAG "hidraw"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<linux/hidraw.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/restart.h>
#include<kernel/task/poll.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include <kernel/fs/sysfs.h>
#include<kernel/mm/vma.h>
#include<kernel/usb/usb.h>
#include<kernel/video/kiosk-guard.h>
#include"hid.h"

#define HIDRAW_MAJOR 245U
#define HIDRAW_MAX_DEVICES 64U
#define HIDRAW_BUFFER_SIZE 64U

typedef struct hidraw_packet{
	size_t length;
	unsigned refs;
	uint8_t data[];
}hidraw_packet;

typedef struct hidraw_client hidraw_client;

struct hidraw_device{
	hid_device*hid;
	spinlock lock;
	mutex io_lock;
	wait_queue wait;
	hidraw_client*clients;
	unsigned minor;
	unsigned refs;
	unsigned guard_refs;
	char name[FILE_NAME_MAX];
	char path[64];
	bool connected;
	bool registered;
	/* Linux-compatible sysfs copy of the report descriptor. */
	uint8_t *descriptor;
	size_t descriptor_length;
	sysfs_attribute descriptor_file;
	sysfs_attribute class_descriptor_file;
	char descriptor_path[96];
	char class_descriptor_path[96];
	bool descriptor_published;
	bool class_descriptor_published;
};

struct hidraw_client{
	hidraw_device*device;
	hidraw_client*next;
	mutex read_lock;
	wait_queue ops_wait;
	hidraw_packet*packets[HIDRAW_BUFFER_SIZE];
	unsigned head;
	unsigned tail;
	unsigned ops;
	bool revoked;
	bool closing;
};

static spinlock hidraw_lock=spinlock_initiator;
static hidraw_device*hidraw_devices[HIDRAW_MAX_DEVICES];

static hidraw_packet*hidraw_packet_create(const uint8_t*data,size_t length){
	hidraw_packet*packet;
	if(unlikely(!data||!length||length>SIZE_MAX-sizeof(*packet)))return NULL;
	if(unlikely(!(packet=malloc(sizeof(*packet)+length))))return NULL;
	packet->length=length;
	packet->refs=1;
	memcpy(packet->data,data,length);
	return packet;
}

static void hidraw_packet_put(hidraw_packet*packet){
	if(packet&&__atomic_sub_fetch(&packet->refs,1,__ATOMIC_ACQ_REL)==0)free(packet);
}

static bool hidraw_packet_get(hidraw_packet*packet){
	unsigned refs;
	if(!packet)return false;
	refs=__atomic_load_n(&packet->refs,__ATOMIC_RELAXED);
	while(refs!=UINT_MAX&&!__atomic_compare_exchange_n(&packet->refs,&refs,
		refs+1,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED));
	return refs!=UINT_MAX;
}

static void hidraw_client_release(hidraw_client*client){
	if(!client)return;
	for(unsigned i=0;i<HIDRAW_BUFFER_SIZE;i++)hidraw_packet_put(client->packets[i]);
}

static void hidraw_device_hold(hidraw_device*device){
	spinlock_lock(&hidraw_lock);
	spinlock_lock(&device->lock);
	device->guard_refs++;
	spinlock_unlock(&device->lock);
	spinlock_unlock(&hidraw_lock);
}

static void hidraw_device_put(hidraw_device*device){
	bool release=false;
	spinlock_lock(&hidraw_lock);
	spinlock_lock(&device->lock);
	if(device->guard_refs)device->guard_refs--;
	if(!device->connected&&!device->refs&&!device->guard_refs&&
	   !device->registered&&device->minor<HIDRAW_MAX_DEVICES&&
	   hidraw_devices[device->minor]==device){
		hidraw_devices[device->minor]=NULL;
		release=true;
	}
	spinlock_unlock(&device->lock);
	if(release)free(device);
	spinlock_unlock(&hidraw_lock);
}

/* Serialize access to file->private with close and hold the client lifetime. */
static int hidraw_client_get(file*fo,hidraw_client**out){
	hidraw_client*client;
	hidraw_device*device;
	int r=0;
	if(!fo||!out)return EINVAL;
	*out=NULL;
	(void)mutex_lock_uninterruptible(&fo->pos_lock);
	client=fo->private;
	device=client?client->device:NULL;
	if(!client||!device)r=EINVAL;
	else{
		spinlock_lock(&device->lock);
	if(client->closing)r=ENODEV;
		else client->ops++,*out=client;
		spinlock_unlock(&device->lock);
	}
	mutex_unlock(&fo->pos_lock);
	return r;
}

static void hidraw_client_put(hidraw_client*client){
	hidraw_device*device=client?client->device:NULL;
	if(!client||!device)return;
	spinlock_lock(&device->lock);
	if(client->ops&&!--client->ops)wait_queue_wake_all(&client->ops_wait);
	spinlock_unlock(&device->lock);
}

static int hidraw_open(file*fo,void*data){
	hidraw_device*device=data;
	hidraw_client*client;
	if(unlikely(!fo||!device))return EINVAL;
	if(kiosk_guard_input_check(false))return EPERM;
	if(unlikely(!(client=zalloc(sizeof(*client)))))return ENOMEM;
	mutex_init(&client->read_lock,"hidraw-read");
	client->ops_wait=wait_queue_initiator("hidraw-client-ops");
	spinlock_lock(&device->lock);
	if(!device->connected){
		spinlock_unlock(&device->lock),free(client);
		return ENODEV;
	}
	client->device=device,client->next=device->clients,device->clients=client,device->refs++;
	spinlock_unlock(&device->lock);
	fo->private=client;
	return 0;
}

static int hidraw_close(file*fo){
	hidraw_client*client;
	hidraw_device*device;
	hidraw_client**at;
	if(!fo)return EINVAL;
	(void)mutex_lock_uninterruptible(&fo->pos_lock);
	client=fo->private;
	if(!client||!(device=client->device)){
		mutex_unlock(&fo->pos_lock);
		return EINVAL;
	}
	hidraw_device_hold(device);
	spinlock_lock(&device->lock);
	client->closing=true;
	for(at=&device->clients;*at&&*at!=client;at=&(*at)->next);
	if(*at)*at=client->next;
	fo->private=NULL;
	wait_queue_wake_all(&device->wait);
	spinlock_unlock(&device->lock);
	mutex_unlock(&fo->pos_lock);
	spinlock_lock(&device->lock);
	while(client->ops)
		(void)wait_queue_wait_guarded_uninterruptible(&client->ops_wait,
			&device->lock);
	hidraw_client_release(client);
	if(device->refs)device->refs--;
	spinlock_unlock(&device->lock);
	free(client);
	hidraw_device_put(device);
	return 0;
}

static int hidraw_dequeue(file*fo,hidraw_client*client,hidraw_packet**packet){
	hidraw_device*device=client?client->device:NULL;
	int r;
	if(unlikely(!client||!device||!packet))return EINVAL;
	spinlock_lock(&device->lock);
	for(;;){
		if(client->closing||client->revoked){
			spinlock_unlock(&device->lock);
			return ENODEV;
		}
		if(client->head!=client->tail)break;
		if(!device->connected||!device->hid){
			spinlock_unlock(&device->lock);
			return ENODEV;
		}
		if(has_bit(fo->flags,FILE_NONBLOCK)||!sched_is_enabled()){
			spinlock_unlock(&device->lock);
			return EAGAIN;
		}
		r=wait_queue_wait_guarded(&device->wait,&device->lock);
		if(r){
			spinlock_unlock(&device->lock);
			return r;
		}
	}
	*packet=client->packets[client->tail];
	client->packets[client->tail]=NULL;
	client->tail=(client->tail+1U)%HIDRAW_BUFFER_SIZE;
	spinlock_unlock(&device->lock);
	return 0;
}

static int hidraw_read(
	file*fo,void*buffer,size_t length,size_t*read_count,off_t*pos
){
	hidraw_client*client;
	hidraw_packet*packet=NULL;
	int r;
	(void)pos;
	if(unlikely(!read_count||(!buffer&&length)))return EINVAL;
	if(kiosk_guard_input_check(false))return EPERM;
	if((r=hidraw_client_get(fo,&client))!=0)return r;
	*read_count=0;
	if((r=mutex_lock(&client->read_lock))!=0){
		if(r==EINTR)syscall_restart_mark(SYSCALL_RESTART_SYS);
		hidraw_client_put(client);
		return r;
	}
	if((r=hidraw_dequeue(fo,client,&packet))!=0){
		if(r==EINTR)syscall_restart_mark(SYSCALL_RESTART_SYS);
		mutex_unlock(&client->read_lock);
		hidraw_client_put(client);
		return r;
	}
	if(length){
		*read_count=MIN(length,packet->length);
		memcpy(buffer,packet->data,*read_count);
	}
	hidraw_packet_put(packet);
	mutex_unlock(&client->read_lock);
	hidraw_client_put(client);
	return 0;
}

static int hidraw_read_user(file*fo,struct mm_struct*mm,uintn_t buffer,size_t length,size_t*read_count){
	hidraw_client*client;
	hidraw_device*device;
	hidraw_packet*packet=NULL;
	hidraw_packet*queued=NULL;
	unsigned tail;
	int r;
	if(unlikely(!mm||!buffer||!read_count))return EINVAL;
	if(kiosk_guard_input_check(false))return EPERM;
	if((r=hidraw_client_get(fo,&client))!=0)return r;
	device=client->device;
	*read_count=0;
	if((r=mutex_lock(&client->read_lock))!=0){
		if(r==EINTR)syscall_restart_mark(SYSCALL_RESTART_SYS);
		hidraw_client_put(client);
		return r;
	}
	spinlock_lock(&device->lock);
	for(;;){
		if(client->closing||client->revoked){
			r=ENODEV;
			goto unlock;
		}
		if(client->head!=client->tail)break;
		if(!device->connected||!device->hid){
			r=ENODEV;
			goto unlock;
		}
		if(has_bit(fo->flags,FILE_NONBLOCK)||!sched_is_enabled()){
			r=EAGAIN;
			goto unlock;
		}
		if((r=wait_queue_wait_guarded(&device->wait,&device->lock))!=0)goto unlock;
	}
	tail=client->tail;
	queued=client->packets[tail];
	if(!hidraw_packet_get(queued)){
		r=EIO;
		goto unlock;
	}
	*read_count=MIN(length,queued->length);
	spinlock_unlock(&device->lock);
	if(*read_count&&mm_copy_to_user(mm,buffer,queued->data,*read_count)!=0){
		*read_count=0;
		r=EFAULT;
		goto out;
	}
	spinlock_lock(&device->lock);
	if(!client->revoked&&client->tail==tail&&client->packets[tail]==queued){
		packet=queued;
		client->packets[tail]=NULL;
		client->tail=(client->tail+1U)%HIDRAW_BUFFER_SIZE;
		r=0;
	}else r=ENODEV;
	spinlock_unlock(&device->lock);
	goto out;
	unlock:
		spinlock_unlock(&device->lock);
		if(r==EINTR)syscall_restart_mark(SYSCALL_RESTART_SYS);
	out:
	hidraw_packet_put(packet);
	if(queued&&r!=EIO)hidraw_packet_put(queued);
	mutex_unlock(&client->read_lock);
	hidraw_client_put(client);
	return r;
}

static int hidraw_send_report(hidraw_client*client,uint8_t*copy,size_t length,size_t*writes){
	hidraw_device*device=client?client->device:NULL;
	int r;
	if(unlikely(!client||!device||!copy||!writes))return EINVAL;
	*writes=0;
	if(length<2U||length>HID_MAX_BUFFER_SIZE)return EINVAL;
	if((r=mutex_lock(&device->io_lock))!=0)return r;
	spinlock_lock(&device->lock);
	if(client->revoked||!device->connected||!device->hid)r=ENODEV;
	else r=0;
	spinlock_unlock(&device->lock);
	if(!r){
		size_t actual=0;
		r=hid_raw_request(device->hid,copy[0],copy,length,HID_OUTPUT_REPORT,false,&actual);
		if(!r)*writes=actual;
	}
	mutex_unlock(&device->io_lock);
	return r;
}

static int hidraw_write(
	file*fo,const void*buffer,size_t length,size_t*writes,off_t*pos
){
	hidraw_client*client;
	uint8_t*copy;
	int r;
	(void)pos;
	if(unlikely(!writes||(!buffer&&length)))return EINVAL;
	if(kiosk_guard_input_check(true))return EPERM;
	if((r=hidraw_client_get(fo,&client))!=0)return r;
	*writes=0;
	if(length<2U||length>HID_MAX_BUFFER_SIZE){
		hidraw_client_put(client);
		return EINVAL;
	}
	if(!(copy=malloc(length))){
		hidraw_client_put(client);
		return ENOMEM;
	}
	memcpy(copy,buffer,length);
	r=hidraw_send_report(client,copy,length,writes);
	free(copy);
	hidraw_client_put(client);
	return r;
}

static int hidraw_write_user(file*fo,struct mm_struct*mm,uintn_t buffer,size_t length,size_t*writes){
	hidraw_client*client;
	uint8_t*copy;
	int r;
	if(unlikely(!mm||!buffer||!writes))return EINVAL;
	if(kiosk_guard_input_check(true))return EPERM;
	if((r=hidraw_client_get(fo,&client))!=0)return r;
	*writes=0;
	if(length<2U||length>HID_MAX_BUFFER_SIZE){
		hidraw_client_put(client);
		return EINVAL;
	}
	if(!(copy=malloc(length))){
		hidraw_client_put(client);
		return ENOMEM;
	}
	if(mm_copy_from_user(mm,copy,buffer,length)!=0)r=EFAULT;
	else r=hidraw_send_report(client,copy,length,writes);
	free(copy);
	hidraw_client_put(client);
	return r;
}

static uint32_t hidraw_poll(file*fo,poll_table*table){
	hidraw_client*client;
	hidraw_device*device;
	uint32_t mask=POLLOUT|POLLWRNORM;
	if(hidraw_client_get(fo,&client))return POLLNVAL;
	device=client->device;
	if(kiosk_guard_input_check(false)){
		hidraw_client_put(client);
		return POLLERR|POLLHUP;
	}
	poll_wait_key(fo,&device->wait,table,POLLIN|POLLRDNORM|POLLERR|POLLHUP);
	spinlock_lock(&device->lock);
	if(client->head!=client->tail)mask|=POLLIN|POLLRDNORM;
	if(client->revoked||!device->connected)mask|=POLLERR|POLLHUP;
	spinlock_unlock(&device->lock);
	hidraw_client_put(client);
	return mask;
}

static int hidraw_copy_string(
	hid_device*hid,uint64_t action,uint64_t value,
	struct mm_struct*mm,intn_t*result
){
	const char*string;
	size_t available;
	size_t length=_IOC_SIZE(action);
	switch(_IOC_NR(action)){
		case 0x04U:string=hid->name;break;
		case 0x05U:string=hid->phys;break;
		case 0x08U:string="";break;
		default:return EINVAL;
	}
	available=strlen(string)+1U;
	length=MIN(length,available);
	if(length&&(!mm||!value||mm_copy_to_user(mm,(uintn_t)value,string,length)!=0))return EFAULT;
	if(result)*result=(intn_t)length;
	return 0;
}

static int hidraw_report_ioctl(
	hid_device*hid,uint64_t action,uint64_t value,
	struct mm_struct*mm,intn_t*result
){
	unsigned number=_IOC_NR(action);
	unsigned report_type;
	size_t length=_IOC_SIZE(action);
	size_t actual=0;
	uint8_t*buffer;
	bool get;
	int r;
	if(length<2U||length>HID_MAX_BUFFER_SIZE)return EINVAL;
	if(!mm||!value)return EFAULT;
	switch(number){
		case 0x06U:report_type=HID_FEATURE_REPORT,get=false;break;
		case 0x07U:report_type=HID_FEATURE_REPORT,get=true;break;
		case 0x09U:report_type=HID_INPUT_REPORT,get=false;break;
		case 0x0aU:report_type=HID_INPUT_REPORT,get=true;break;
		case 0x0bU:report_type=HID_OUTPUT_REPORT,get=false;break;
		case 0x0cU:report_type=HID_OUTPUT_REPORT,get=true;break;
		default:return EINVAL;
	}
	if(!(buffer=zalloc(length)))return ENOMEM;
	if(get)r=mm_copy_from_user(mm,buffer,value,1U);
	else r=mm_copy_from_user(mm,buffer,value,length);
	if(r){
		r=EFAULT;
		goto out;
	}
	r=hid_raw_request(hid,buffer[0],buffer,length,report_type,get,&actual);
	if(r)goto out;
	actual=MIN(actual,length);
	if(get&&actual&&mm_copy_to_user(mm,value,buffer,actual)!=0){
		r=EFAULT;
		goto out;
	}
	if(result)*result=(intn_t)actual;
out:
	free(buffer);
	return r;
}

static int hidraw_ioctl(file*fo,uint64_t action,uint64_t value,struct mm_struct*mm,intn_t*result){
	hidraw_client*client;
	hidraw_device*device;
	hid_device*hid;
	int r=0;
	if(result)*result=0;
	if((r=hidraw_client_get(fo,&client))!=0)return r;
	device=client->device;
	if(kiosk_guard_input_check(false)){
		hidraw_client_put(client);
		return EPERM;
	}
	if((r=mutex_lock(&device->io_lock))!=0){
		hidraw_client_put(client);
		return r;
	}
	spinlock_lock(&device->lock);
	hid=device->hid;
	if(client->revoked||!hid){
		spinlock_unlock(&device->lock);
		r=ENODEV;
		goto out;
	}
	spinlock_unlock(&device->lock);
	if(_IOC_TYPE(action)!='H'){
		r=EINVAL;
		goto out;
	}
	if(_IOC_NR(action)==0||_IOC_NR(action)>HIDIOCTL_LAST){
		r=ENOTTY;
		goto out;
	}
	if(action==HIDIOCGRDESCSIZE){
		uint32_t size=(uint32_t)hid->report_descriptor_length;
		if(!mm||!value){
			r=EFAULT;
			goto out;
		}
		r=mm_copy_to_user(mm,(uintn_t)value,&size,sizeof(size))?EFAULT:0;
		goto out;
	}
	if(action==HIDIOCGRDESC){
		uint32_t descriptor_size;
		if(!mm||!value){
			r=EFAULT;
			goto out;
		}
		if(mm_copy_from_user(mm,&descriptor_size,value,sizeof(descriptor_size))!=0){
			r=EFAULT;
			goto out;
		}
		if(descriptor_size>HID_MAX_DESCRIPTOR_SIZE-1U){
			r=EINVAL;
			goto out;
		}
		descriptor_size=MIN(descriptor_size,(uint32_t)hid->report_descriptor_length);
		r=mm_copy_to_user(
			mm,(uintn_t)value+offsetof(struct hidraw_report_descriptor,value),
			hid->report_descriptor,descriptor_size
		);
		if(r)r=EFAULT;
		goto out;
	}
	if(action==HIDIOCGRAWINFO){
		input_id id=hid_get_id(hid);
		struct hidraw_devinfo info={
			.bustype=id.bustype,
			.vendor=(int16_t)id.vendor,
			.product=(int16_t)id.product,
		};
		if(!mm||!value){
			r=EFAULT;
			goto out;
		}
		r=mm_copy_to_user(mm,(uintn_t)value,&info,sizeof(info))?EFAULT:0;
		goto out;
	}
	if(action==HIDIOCREVOKE){
		if(value){
			r=EINVAL;
			goto out;
		}
		spinlock_lock(&device->lock);
		client->revoked=true;
		spinlock_unlock(&device->lock);
		wait_queue_wake(&device->wait);
		r=0;
		goto out;
	}
	if(_IOC_DIR(action)==_IOC_READ)r=hidraw_copy_string(hid,action,value,mm,result);
	else if(_IOC_DIR(action)==(_IOC_READ|_IOC_WRITE))r=hidraw_report_ioctl(hid,action,value,mm,result);
	else r=EINVAL;
out:
	mutex_unlock(&device->io_lock);
	hidraw_client_put(client);
	return r;
}

static const file_operations hidraw_ops={
	.open=hidraw_open,
	.close=hidraw_close,
	.read=hidraw_read,
	.write=hidraw_write,
	.read_user=hidraw_read_user,
	.write_user=hidraw_write_user,
	.ioctl=hidraw_ioctl,
	.poll=hidraw_poll,
};

static int hidraw_descriptor_size(void *context, size_t *size)
{
	hidraw_device *device = context;

	*size = device->descriptor_length;
	return 0;
}

static int hidraw_descriptor_read(void *context, uint64_t offset, void *buffer, size_t size,
				  size_t *done)
{
	hidraw_device *device = context;

	*done = 0;
	if (offset >= device->descriptor_length)
		return 0;
	*done = MIN(size, device->descriptor_length - (size_t)offset);
	memcpy(buffer, device->descriptor + offset, *done);
	return 0;
}

static void hidraw_publish_descriptor(hidraw_device *device, hid_device *hid)
{
	static unsigned int sequence;
	input_id identity = hid_get_id(hid);
	unsigned int id = __atomic_fetch_add(&sequence, 1, __ATOMIC_RELAXED) & 0xffffU;

	if (!hid->report_descriptor || !hid->report_descriptor_length)
		return;
	device->descriptor = malloc(hid->report_descriptor_length);
	if (!device->descriptor)
		return;
	memcpy(device->descriptor, hid->report_descriptor, hid->report_descriptor_length);
	device->descriptor_length = hid->report_descriptor_length;
	snprintf(device->descriptor_path, sizeof(device->descriptor_path),
		 "/bus/hid/devices/%04X:%04X:%04X.%04X/report_descriptor",
		 identity.bustype, identity.vendor, identity.product, id);
	snprintf(device->class_descriptor_path, sizeof(device->class_descriptor_path),
			 "/class/hidraw/%s/device/report_descriptor", device->name);
	device->descriptor_file = (sysfs_attribute) {
		.path = device->descriptor_path, .mode = 0444, .context = device,
		.read = hidraw_descriptor_read, .get_size = hidraw_descriptor_size,
	};
	device->class_descriptor_file = (sysfs_attribute) {
		.path = device->class_descriptor_path, .mode = 0444, .context = device,
		.read = hidraw_descriptor_read, .get_size = hidraw_descriptor_size,
	};
	int r = sysfs_register_attribute(&device->descriptor_file);
	if (!r) {
		device->descriptor_published = true;
		r = sysfs_register_attribute(&device->class_descriptor_file);
		if (!r)
			device->class_descriptor_published = true;
		else {
			(void)sysfs_unregister_attribute(&device->descriptor_file);
			device->descriptor_published = false;
		}
	}
	if (r)
		log_warn("%s: publish %s failed: %s", hid->name,
			 device->descriptor_path, strerror(r));
}

static void hidraw_retire_descriptor(hidraw_device *device)
{
	if (!device->descriptor_published)
		goto class_alias;
	/* Retirement fences open readers and waits for active callbacks. */
	(void)sysfs_unregister_attribute(&device->descriptor_file);
	device->descriptor_published = false;
	class_alias:
	if (device->class_descriptor_published) {
		(void)sysfs_unregister_attribute(&device->class_descriptor_file);
		device->class_descriptor_published = false;
	}
	free(device->descriptor);
	device->descriptor = NULL;
	device->descriptor_length = 0;
}

int hidraw_connect(hid_device*hid){
	hidraw_device*device;
	int r=ENOSPC;
	if(unlikely(!hid||(!hid->interface&&!hid->ll_driver)))return EINVAL;
	if(unlikely(!(device=zalloc(sizeof(*device)))))return ENOMEM;
	spinlock_init(&device->lock),mutex_init(&device->io_lock,"hidraw-io");
	device->wait=wait_queue_initiator("hidraw");
	device->hid=hid,device->connected=true;
	spinlock_lock(&hidraw_lock);
	for(unsigned i=0;i<HIDRAW_MAX_DEVICES;i++)if(!hidraw_devices[i]){
		device->minor=i,hidraw_devices[i]=device,r=0;
		break;
	}
	spinlock_unlock(&hidraw_lock);
	if(r){
		free(device);
		return r;
	}
	snprintf(device->path,sizeof(device->path),"hidraw%u",device->minor);
	strlcpy(device->name,device->path,sizeof(device->name));
	r=devfs_register(
		device->path,FILE_CHAR,makedev(HIDRAW_MAJOR,device->minor),
		S_IRUSR|S_IWUSR,&hidraw_ops,device
	);
	if(r){
		spinlock_lock(&hidraw_lock),hidraw_devices[device->minor]=NULL,spinlock_unlock(&hidraw_lock);
		free(device);
		return r;
	}
	device->registered=true;
	hid->hidraw=device;
	hidraw_publish_descriptor(device, hid);
	return 0;
}

void hidraw_disconnect(hid_device*hid){
	hidraw_device*device=hid?hid->hidraw:NULL;
	int r;
	if(!device)return;
	hidraw_device_hold(device);
	hidraw_retire_descriptor(device);
	if(mutex_lock_uninterruptible(&device->io_lock)!=0){
		hidraw_device_put(device);
		return;
	}
	spinlock_lock(&device->lock);
	device->connected=false,device->hid=NULL;
	wait_queue_wake(&device->wait);
	spinlock_unlock(&device->lock);
	do{
		r=devfs_unregister(device->path,FILE_CHAR,makedev(HIDRAW_MAJOR,device->minor));
		if(r==EBUSY)task_yield();
	}while(r==EBUSY);
	spinlock_lock(&device->lock);
	device->registered=r!=0&&r!=ENODEV;
	spinlock_unlock(&device->lock);
	mutex_unlock(&device->io_lock);
	hid->hidraw=NULL;
	if(r&&r!=ENODEV)log_warn("%s: hidraw unregister failed: %s",hid->name,strerror(r));
	hidraw_device_put(device);
}

void hidraw_report_event(hid_device*hid,const uint8_t*data,size_t length){
	hidraw_device*device=hid?hid->hidraw:NULL;
	hidraw_packet*packet;
	bool queued=false;
	if(!device||!data||!length)return;
	if(kiosk_guard_input_check(false))return;
	if(!(packet=hidraw_packet_create(data,length)))return;
	spinlock_lock(&device->lock);
	if(kiosk_guard_input_check(false)){
		spinlock_unlock(&device->lock);
		hidraw_packet_put(packet);
		return;
	}
	for(hidraw_client*client=device->clients;client;client=client->next){
		unsigned next=(client->head+1U)%HIDRAW_BUFFER_SIZE;
		if(client->revoked||next==client->tail)continue;
		if(__atomic_load_n(&packet->refs,__ATOMIC_RELAXED)==UINT_MAX)continue;
		__atomic_add_fetch(&packet->refs,1,__ATOMIC_RELAXED);
		client->packets[client->head]=packet;
		client->head=next;
		queued=true;
	}
	if(queued)wait_queue_wake(&device->wait);
	spinlock_unlock(&device->lock);
	hidraw_packet_put(packet);
}

void hidraw_kiosk_guard_transition(void){
	spinlock_lock(&hidraw_lock);
	for(unsigned i=0;i<HIDRAW_MAX_DEVICES;i++){
		hidraw_device*device=hidraw_devices[i];
		if(!device)continue;
		spinlock_lock(&device->lock);
		device->guard_refs++;
		spinlock_unlock(&device->lock);
	}
	for(unsigned i=0;i<HIDRAW_MAX_DEVICES;i++){
		hidraw_device*device=hidraw_devices[i];
		if(!device)continue;
		spinlock_lock(&device->lock);
		for(hidraw_client*client=device->clients;client;client=client->next){
			client->revoked=true;
			for(unsigned n=0;n<HIDRAW_BUFFER_SIZE;n++){
				hidraw_packet_put(client->packets[n]);
				client->packets[n]=NULL;
			}
			client->head=client->tail=0;
		}
		spinlock_unlock(&device->lock);
		wait_queue_wake_all(&device->wait);
		spinlock_lock(&device->lock);
		if(device->guard_refs)device->guard_refs--;
		bool release=!device->connected&&!device->refs&&!device->guard_refs&&
			!device->registered;
		spinlock_unlock(&device->lock);
		if(release&&hidraw_devices[device->minor]==device){
			hidraw_devices[device->minor]=NULL;
			free(device);
		}
	}
	spinlock_unlock(&hidraw_lock);
}
