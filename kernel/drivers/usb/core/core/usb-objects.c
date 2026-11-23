/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "usb-objects"
#include<kernel/ns/capable.h>
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<sys/stat.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-collection.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/usb/usb.h>
#include"core-registration.h"
#include"usb-objects.h"

#define USB_OBJECT_PATH "/kernel/usb/device"
#define USB_SESSION_NAME "session"
#define USB_IO_MAX (16U*1024U*1024U)
#define USB_CONTROL_MAX PAGE_SIZE
#define USB_STRING_MAX 256

struct usb_object;
struct usb_session;

struct usb_session{
	char path[256];
	char device_path[256];
	uint32_t instance;
	uint64_t owner_bus;
	usb_device*udev;
	uint8_t interface;
	uint8_t alternate;
	unsigned refs;
	bool claimed;
	bool closed;
	bool removed;
	bool destroying;
	struct usb_object*object;
	struct usb_session*next;
	work_struct destroy_work;
	ipcbus_kwatch*watch;
	ipcbus_kproperty*device_prop;
	ipcbus_kproperty*state_prop;
	ipcbus_kproperty*capabilities_prop;
	ipcbus_kmethod*set_alternate;
	ipcbus_kmethod*control;
	ipcbus_kmethod*transfer;
	ipcbus_kmethod*clear_halt;
	ipcbus_kmethod*reset_endpoint;
	ipcbus_kmethod*close;
};

struct usb_object{
	char path[256];
	uint32_t model_id;
	uint64_t generation;
	bool removed;
	usb_device*udev;
	struct usb_session*sessions;
	struct usb_object*next;
	ipcbus_kproperty*info;
	ipcbus_kproperty*state;
	ipcbus_kproperty*descriptors;
	ipcbus_kproperty*instance_prop;
	ipcbus_kproperty*generation_prop;
	ipcbus_kproperty*capabilities;
	ipcbus_kmethod*snapshot;
	ipcbus_kmethod*reset;
	ipcbus_kmethod*set_configuration,*set_authorized;
	ipcbus_kmethod*claim_interface;
	ipcbus_kmethod*disconnect_claim;
	ipcbus_kmethod*disconnect_driver;
	ipcbus_kmethod*connect_driver;
	ipcbus_kchannel*changed;
};

struct usb_interface_view{
	uint8_t number;
	uint8_t alt;
	uint8_t class;
	uint8_t subclass;
	uint8_t protocol;
	bool bound;
	char driver[USB_NAME_SIZE];
};

struct usb_device_view{
	usb_device_descriptor descriptor;
	uint8_t configuration;
	bool authorized;
	uint8_t address;
	usb_speed speed;
	int bus_number;
	uint8_t ports[8];
	unsigned port_count;
	unsigned interface_count;
	struct usb_interface_view interfaces[USB_MAX_INTERFACES];
};

struct usb_blob{
	uint8_t*data;
	size_t length;
	size_t capacity;
};

static mutex usb_objects_lock=mutex_initiator("usb-objects");
static struct usb_object*usb_objects;
static ipcbus_collection usb_root;
static ipcbus_kproperty*usb_root_capabilities;
static ipcbus_kmethod*set_default_admission;
static bool usb_objects_ready;
static uint32_t usb_session_serial;

static const char*const usb_object_properties[]={
	"Instance","Info","State","Descriptors","Generation","Capabilities",
};
static const char*const usb_object_methods[]={
	"Snapshot","Reset","SetConfiguration","ClaimInterface","DisconnectClaim",
	"DisconnectDriver","ConnectDriver","SetAuthorized",
};
static const char*const usb_object_channels[]={"Changed"};
static const char*const usb_session_properties[]={
	"Device","State","Capabilities",
};
static const char*const usb_session_methods[]={
	"SetAlternate","Control","Transfer","ClearHalt","ResetEndpoint","Close",
};

static int usb_arg_int(ipcbus_view view,const char*name,int64_t min,
	int64_t max,int64_t*out){
	int64_t value;
	if(!ipcbus_view_int(ipcbus_view_get(view,name),&value))return EINVAL;
	if(value<min||value>max)return ERANGE;
	*out=value;
	return 0;
}

static int usb_check_keys(ipcbus_view view,const char*const*keys,
	size_t nkeys){
	for(size_t i=0;i<ipcbus_view_count(view);i++){
		const char*key=ipcbus_view_key_at(view,i,NULL);
		bool found=false;
		if(!key)return EINVAL;
		for(size_t k=0;k<nkeys;k++)if(!strcmp(key,keys[k])){
			found=true;
			break;
		}
		if(!found)return EINVAL;
	}
	return 0;
}

static int usb_check_empty_request(ipcbus_kcall*call){
	ipcbus_view request=ipcbus_kcall_request(call);
	if(!request.at)return 0;
	if(ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return EINVAL;
	return usb_check_keys(request,NULL,0);
}

static int usb_write_capabilities(ipcbus_writer*w,
	const char*const*properties,size_t nproperties,
	const char*const*methods,size_t nmethods,
	const char*const*channels,size_t nchannels){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"properties");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nproperties;i++)ipcbus_write_string(w,properties[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"writable");ipcbus_write_array_begin(w);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"methods");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nmethods;i++)ipcbus_write_string(w,methods[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"channels");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nchannels;i++)ipcbus_write_string(w,channels[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"max_transfer_bytes");ipcbus_write_int(w,USB_IO_MAX);
	ipcbus_write_map_end(w);
	return w->error;
}

static uint32_t usb_speed_mbps(usb_speed speed){
	switch(speed){
		case USB_SPEED_LOW:return 1;
		case USB_SPEED_FULL:return 12;
		case USB_SPEED_HIGH:return 480;
		case USB_SPEED_WIRELESS:return 480;
		case USB_SPEED_SUPER:return 5000;
		case USB_SPEED_SUPER_PLUS:return 10000;
		default:return 0;
	}
}

static int usb_object_view(usb_device*udev,struct usb_device_view*view){
	if(!udev||!view)return EINVAL;
	memzero(view,sizeof(*view));
	spinlock_lock(&usb_lock);
	if(!udev->registered||udev->unregistering){
		spinlock_unlock(&usb_lock);
		return ENODEV;
	}
	view->descriptor=udev->descriptor;
	view->configuration=udev->configuration_value;
	view->authorized=!udev->admission_blocked;
	view->address=udev->address;
	view->speed=udev->speed;
	view->bus_number=udev->bus?udev->bus->busnum:0;
	for(usb_device*at=udev;at&&at->port&&view->port_count<ARRAY_SIZE(view->ports);at=at->parent)
		view->ports[view->port_count++]=(uint8_t)at->port;
	view->interface_count=MIN(udev->num_interfaces,
		(unsigned)ARRAY_SIZE(view->interfaces));
	for(unsigned i=0;i<view->interface_count;i++){
		usb_interface*interface=&udev->interfaces[i];
		struct usb_interface_view*copy=&view->interfaces[i];
		usb_host_interface*alt=interface->cur_altsetting;
		copy->number=interface->number;
		copy->bound=interface->driver!=NULL;
		if(interface->driver)
			strlcpy(copy->driver,interface->driver->name,sizeof(copy->driver));
		if(alt){
			copy->alt=alt->desc.bAlternateSetting;
			copy->class=alt->desc.bInterfaceClass;
			copy->subclass=alt->desc.bInterfaceSubClass;
			copy->protocol=alt->desc.bInterfaceProtocol;
		}
	}
	spinlock_unlock(&usb_lock);
	for(unsigned i=0;i<view->port_count/2;i++){
		uint8_t swap=view->ports[i];
		view->ports[i]=view->ports[view->port_count-i-1];
		view->ports[view->port_count-i-1]=swap;
	}
	return 0;
}

static void usb_write_optional_string(ipcbus_writer*w,usb_device*udev,
	uint8_t index,bool allowed){
	char text[USB_STRING_MAX];
	if(!allowed||!index||usb_string(udev,index,text,sizeof(text)))
		ipcbus_write_null(w);
	else ipcbus_write_string(w,text);
}

static bool usb_serial_allowed(const ipcbus_kread *read)
{
	return !read || read->kernel ||
		(read->ptrace.effective&(1ULL<<NS_CAP_SYS_ADMIN));
}

static int usb_object_write_info(ipcbus_writer*w,usb_device*udev,
	const ipcbus_kread*read){
	struct usb_device_view view;
	bool serial = usb_serial_allowed(read);
	int r;
	if((r=usb_object_view(udev,&view)))return r;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"vendor_id");
	ipcbus_write_int(w,usb_get_le16(&view.descriptor.idVendor));
	ipcbus_write_key(w,"product_id");
	ipcbus_write_int(w,usb_get_le16(&view.descriptor.idProduct));
	ipcbus_write_key(w,"bcd_device");
	ipcbus_write_int(w,usb_get_le16(&view.descriptor.bcdDevice));
	ipcbus_write_key(w,"class");ipcbus_write_int(w,view.descriptor.bDeviceClass);
	ipcbus_write_key(w,"subclass");
	ipcbus_write_int(w,view.descriptor.bDeviceSubClass);
	ipcbus_write_key(w,"protocol");
	ipcbus_write_int(w,view.descriptor.bDeviceProtocol);
	ipcbus_write_key(w,"speed_mbps");ipcbus_write_int(w,usb_speed_mbps(view.speed));
	ipcbus_write_key(w,"bus_number");ipcbus_write_int(w,view.bus_number);
	ipcbus_write_key(w,"device_number");ipcbus_write_int(w,view.address);
	ipcbus_write_key(w,"port_chain");ipcbus_write_array_begin(w);
	for(unsigned i=0;i<view.port_count;i++)ipcbus_write_int(w,view.ports[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"manufacturer");
	usb_write_optional_string(w,udev,view.descriptor.iManufacturer,true);
	ipcbus_write_key(w,"product");
	usb_write_optional_string(w,udev,view.descriptor.iProduct,true);
	ipcbus_write_key(w,"serial");
	usb_write_optional_string(w, udev, view.descriptor.iSerialNumber, serial);
	ipcbus_write_key(w,"interfaces");ipcbus_write_array_begin(w);
	for(unsigned i=0;i<view.interface_count;i++){
		struct usb_interface_view*interface=&view.interfaces[i];
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"number");ipcbus_write_int(w,interface->number);
		ipcbus_write_key(w,"alternate");ipcbus_write_int(w,interface->alt);
		ipcbus_write_key(w,"class");ipcbus_write_int(w,interface->class);
		ipcbus_write_key(w,"subclass");ipcbus_write_int(w,interface->subclass);
		ipcbus_write_key(w,"protocol");ipcbus_write_int(w,interface->protocol);
		ipcbus_write_key(w,"driver");
		if(interface->bound)ipcbus_write_string(w,interface->driver);
		else ipcbus_write_null(w);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	return w->error;
}

static int usb_object_write_state(ipcbus_writer*w,usb_device*udev){
	struct usb_device_view view;
	int r;
	if((r=usb_object_view(udev,&view)))return r;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"configuration");ipcbus_write_int(w,view.configuration);
	ipcbus_write_key(w,"authorized");ipcbus_write_bool(w,view.authorized);
	ipcbus_write_key(w,"suspended");ipcbus_write_bool(w,false);
	ipcbus_write_key(w,"bound_interfaces");ipcbus_write_array_begin(w);
	for(unsigned i=0;i<view.interface_count;i++)
		if(view.interfaces[i].bound)
			ipcbus_write_int(w,view.interfaces[i].number);
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	return w->error;
}

static int usb_object_config_snapshot(usb_device*udev,uint8_t**out,
	size_t*length){
	const uint8_t*data;
	size_t len;
	uint8_t*copy=NULL;
	if(!udev||!out||!length)return EINVAL;
	spinlock_lock(&usb_lock);
	if(!udev->registered||udev->unregistering){
		spinlock_unlock(&usb_lock);
		return ENODEV;
	}
	data=udev->raw_configurations?:udev->config_blob;
	len=udev->raw_configurations?udev->raw_configurations_length:udev->config_length;
	if(len){
		if(!(copy=malloc(len))){
			spinlock_unlock(&usb_lock);
			return ENOMEM;
		}
		memcpy(copy,data,len);
	}
	spinlock_unlock(&usb_lock);
	*out=copy,*length=len;
	return 0;
}

static int usb_object_bos_snapshot(usb_device*udev,uint8_t**out,
	size_t*length){
	uint8_t*copy=NULL;
	if(!udev||!out||!length)return EINVAL;
	spinlock_lock(&usb_lock);
	if(!udev->registered||udev->unregistering){
		spinlock_unlock(&usb_lock);
		return ENODEV;
	}
	if(udev->bos_length){
		if(!(copy=malloc(udev->bos_length))){
			spinlock_unlock(&usb_lock);
			return ENOMEM;
		}
		memcpy(copy,udev->bos_blob,udev->bos_length);
	}
	*length=udev->bos_length;
	spinlock_unlock(&usb_lock);
	*out=copy;
	return 0;
}

static int usb_config_summary_write(ipcbus_writer*w,const uint8_t*data,
	size_t length){
	size_t offset=0;
	ipcbus_write_array_begin(w);
	while(offset<length){
		const usb_config_descriptor*config;
		size_t total,at,interfaces=0,endpoints=0;
		if(length-offset<sizeof(*config))return EPROTO;
		config=(const void*)(data+offset);
		total=usb_get_le16(&config->wTotalLength);
		if(config->bLength<sizeof(*config)||config->bDescriptorType!=USB_DT_CONFIG||
		   total<config->bLength||total>length-offset)return EPROTO;
		for(at=config->bLength;at+sizeof(usb_descriptor_header)<=total;){
			const usb_descriptor_header*header=(const void*)(data+offset+at);
			if(header->bLength<sizeof(*header)||header->bLength>total-at)return EPROTO;
			if(header->bDescriptorType==USB_DT_INTERFACE)interfaces++;
			else if(header->bDescriptorType==USB_DT_ENDPOINT)endpoints++;
			at+=header->bLength;
		}
		if(at!=total)return EPROTO;
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"value");ipcbus_write_int(w,config->bConfigurationValue);
		ipcbus_write_key(w,"index");ipcbus_write_int(w,config->iConfiguration);
		ipcbus_write_key(w,"total_bytes");ipcbus_write_int(w,total);
		ipcbus_write_key(w,"interfaces");ipcbus_write_int(w,interfaces);
		ipcbus_write_key(w,"endpoints");ipcbus_write_int(w,endpoints);
		ipcbus_write_map_end(w);
		offset+=total;
	}
	ipcbus_write_array_end(w);
	return w->error;
}

static int usb_object_write_descriptors(ipcbus_writer*w,usb_device*udev,
	const ipcbus_kread*read){
	struct usb_device_view view;
	uint8_t*configurations=NULL,*bos=NULL;
	size_t configuration_length=0,bos_length=0;
	bool serial = usb_serial_allowed(read);
	int r;
	if((r=usb_object_view(udev,&view)))return r;
	r=usb_object_config_snapshot(udev,&configurations,&configuration_length);
	if(!r)r=usb_object_bos_snapshot(udev,&bos,&bos_length);
	if(r)goto out;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"device");ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"length_bytes");ipcbus_write_int(w,view.descriptor.bLength);
	ipcbus_write_key(w,"descriptor_type");
	ipcbus_write_int(w,view.descriptor.bDescriptorType);
	ipcbus_write_key(w,"configurations");
	ipcbus_write_int(w,view.descriptor.bNumConfigurations);
	ipcbus_write_key(w,"strings");ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"manufacturer");
	ipcbus_write_int(w,view.descriptor.iManufacturer);
	ipcbus_write_key(w,"product");ipcbus_write_int(w,view.descriptor.iProduct);
	ipcbus_write_key(w,"serial");
	ipcbus_write_int(w, serial?view.descriptor.iSerialNumber:0);
	ipcbus_write_map_end(w);
	ipcbus_write_map_end(w);
	ipcbus_write_key(w,"configurations");
	if((r=usb_config_summary_write(w,configurations,configuration_length)))goto out;
	ipcbus_write_key(w,"bos");ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"present");ipcbus_write_bool(w,bos_length!=0);
	ipcbus_write_key(w,"length_bytes");ipcbus_write_int(w,bos_length);
	ipcbus_write_map_end(w);
	ipcbus_write_key(w,"string_descriptors");ipcbus_write_array_begin(w);
	for(unsigned index=1;index<=3;index++){
		const char*kind=NULL;
		char buffer[USB_STRING_MAX];
		if(index==view.descriptor.iManufacturer)kind="manufacturer";
		else if(index==view.descriptor.iProduct)kind="product";
		else if (index == view.descriptor.iSerialNumber && serial)
			kind = "serial";
		if(!kind||usb_string(udev,(uint8_t)index,buffer,sizeof(buffer)))continue;
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"index");ipcbus_write_int(w,index);
		ipcbus_write_key(w,"kind");ipcbus_write_string(w,kind);
		ipcbus_write_key(w,"text");ipcbus_write_string(w,buffer);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	r=w->error;
out:
	free(configurations);free(bos);
	return r;
}

static int usb_blob_append(struct usb_blob*blob,const void*data,size_t length){
	uint8_t*grown;
	size_t wanted;
	if(!length)return 0;
	if(!data||length>SIZE_MAX-blob->length)return EOVERFLOW;
	wanted=blob->length+length;
	if(wanted>blob->capacity){
		size_t capacity=blob->capacity?:256;
		while(capacity<wanted){
			if(capacity>SIZE_MAX/2)return EOVERFLOW;
			capacity*=2;
		}
		if(!(grown=realloc(blob->data,capacity)))return ENOMEM;
		blob->data=grown,blob->capacity=capacity;
	}
	memcpy(blob->data+blob->length,data,length);
	blob->length=wanted;
	return 0;
}

static void usb_blob_append_string(usb_device*udev,uint8_t index,
	struct usb_blob*blob){
	uint8_t raw[USB_STRING_MAX];
	size_t actual=0,length;
	if(!index)return;
	if(usb_get_descriptor(udev,USB_DT_STRING,index,raw,sizeof(raw),&actual))
		return;
	if(actual<2||raw[0]<2||raw[1]!=USB_DT_STRING)return;
	length=MIN(actual,(size_t)raw[0]);
	(void)usb_blob_append(blob,raw,length);
}

static int usb_leaf_snapshot_call(ipcbus_kcall*call,void*priv){
	struct usb_object*object=priv;
	struct usb_blob blob={0};
	uint8_t*configurations=NULL,*bos=NULL;
	size_t configuration_length=0,bos_length=0;
	usb_device_descriptor descriptor;
	bool serial = ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN);
	ipcbus_writer w;
	const void*data;
	size_t len;
	bool live;
	int r;
	if((r=usb_check_empty_request(call)))return -r;
	spinlock_lock(&usb_lock);
	live=object->udev->registered&&!object->udev->unregistering;
	if(live)descriptor=object->udev->descriptor;
	spinlock_unlock(&usb_lock);
	if(!live)return -ENODEV;
	if (!serial)
		descriptor.iSerialNumber = 0;
	if((r=usb_object_config_snapshot(object->udev,&configurations,
	   &configuration_length)))return -r;
	if((r=usb_object_bos_snapshot(object->udev,&bos,&bos_length)))goto out;
	if((r=usb_blob_append(&blob,&descriptor,sizeof(descriptor))))goto out;
	if((r=usb_blob_append(&blob,configurations,configuration_length)))goto out;
	if((r=usb_blob_append(&blob,bos,bos_length)))goto out;
	usb_blob_append_string(object->udev,0,&blob);
	usb_blob_append_string(object->udev,descriptor.iManufacturer,&blob);
	usb_blob_append_string(object->udev,descriptor.iProduct,&blob);
	if (serial)
		usb_blob_append_string(object->udev, descriptor.iSerialNumber, &blob);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_blob(&w,blob.data,blob.length);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
out:
	free(configurations);free(bos);free(blob.data);
	return r?-r:0;
}

static void usb_object_changed(struct usb_object*object,const char*name){
	ipcbus_writer w;
	const void*data;
	size_t len;
	if(!object||!object->changed||!name)return;
	ipcbus_writer_init(&w,NULL,0);
	if(!ipcbus_write_string(&w,name)&&!ipcbus_writer_finish(&w,&data,&len))
		(void)ipcbus_kchannel_send(object->changed,data,len);
	ipcbus_writer_fini(&w);
}

static bool usb_object_live(usb_device*udev){
	bool live;
	if(!udev)return false;
	spinlock_lock(&usb_lock);
	live=udev->registered&&!udev->unregistering;
	spinlock_unlock(&usb_lock);
	return live;
}

static bool usb_object_reserved(usb_device*udev){
	bool busy=true;
	if(!udev)return true;
	spinlock_lock(&usb_lock);
	if(!udev->registered||udev->unregistering||udev->configuring)goto out;
	if(udev->submitters)goto out;
	busy=false;
	for(unsigned i=0;i<udev->num_interfaces&&!busy;i++){
		usb_interface*interface=&udev->interfaces[i];
		usb_host_interface*alt=interface->cur_altsetting;
		if(interface->driver||interface->claim_owner||interface->probing){
			busy=true;
			break;
		}
		if(alt)for(unsigned n=0;n<alt->num_endpoints;n++)
			if(alt->endpoints[n].streams){
				busy=true;
				break;
			}
	}
out:
	spinlock_unlock(&usb_lock);
	return busy;
}

static int usb_leaf_reset_call(ipcbus_kcall*call,void*priv){
	struct usb_object*object=priv;
	int r;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
		return -EACCES;
	if((r=usb_check_empty_request(call)))return -r;
	if(!usb_object_live(object->udev))return -ENODEV;
	if(usb_object_reserved(object->udev))return -EBUSY;
	if((r=usb_reset_device(object->udev)))return -r;
	__atomic_add_fetch(&object->generation,1,__ATOMIC_ACQ_REL);
	usb_object_changed(object,"Info");
	usb_object_changed(object,"State");
	usb_object_changed(object,"Generation");
	return 0;
}

static int usb_admission(ipcbus_kcall*call,void*priv){
	struct usb_object*object=priv;
	bool allowed;
	if(!ipcbus_view_bool(ipcbus_kcall_request(call),&allowed))return -EINVAL;
	if(!object){
		spinlock_lock(&usb_lock);
		usb_block_new_devices=!allowed;
		spinlock_unlock(&usb_lock);
		return 0;
	}
	if(!usb_object_live(object->udev))return -ENODEV;
	int r=usb_set_authorized(object->udev,allowed);
	if(!r){
		__atomic_add_fetch(&object->generation,1,__ATOMIC_ACQ_REL);
		usb_object_changed(object,"State");
		usb_object_changed(object,"Generation");
	}
	return -r;
}

static int usb_leaf_set_configuration_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"value"};
	struct usb_object*object=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t value;
	int r;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
		return -EACCES;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=usb_check_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if((r=usb_arg_int(request,"value",0,UINT8_MAX,&value)))return -r;
	if(!usb_object_live(object->udev))return -ENODEV;
	if(usb_object_reserved(object->udev))return -EBUSY;
	if((r=usb_set_configuration(object->udev,(uint8_t)value)))return -r;
	__atomic_add_fetch(&object->generation,1,__ATOMIC_ACQ_REL);
	usb_object_changed(object,"Info");
	usb_object_changed(object,"State");
	usb_object_changed(object,"Descriptors");
	usb_object_changed(object,"Generation");
	return 0;
}

static void usb_session_unlink_locked(struct usb_session*session){
	struct usb_object*object=session->object;
	struct usb_session**link;
	if(!object)return;
	link=&object->sessions;
	while(*link&&*link!=session)link=&(*link)->next;
	if(*link)*link=session->next;
	session->next=NULL,session->object=NULL;
}

static void usb_session_destroy_work(work_struct*work);
static void usb_session_queue_destroy(struct usb_session*session);

static void usb_session_close_locked(struct usb_session*session){
	if(session->closed)return;
	session->closed=true;
	usb_session_unlink_locked(session);
	if(!session->refs)usb_session_queue_destroy(session);
}

static int usb_session_enter(struct usb_session*session){
	int r=0;
	mutex_lock_uninterruptible(&usb_objects_lock);
	if(session->closed)r=ESTALE;
	else if(session->removed)r=ENODEV;
	else session->refs++;
	mutex_unlock(&usb_objects_lock);
	return r;
}

static void usb_session_leave(struct usb_session*session){
	bool drop;
	mutex_lock_uninterruptible(&usb_objects_lock);
	if(session->refs)session->refs--;
	drop=session->closed&&!session->refs;
	if(drop)usb_session_queue_destroy(session);
	mutex_unlock(&usb_objects_lock);
}

static void usb_session_gone(uint64_t bus,void*priv){
	struct usb_session*session=priv;
	(void)bus;
	mutex_lock_uninterruptible(&usb_objects_lock);
	usb_session_close_locked(session);
	mutex_unlock(&usb_objects_lock);
}

static void usb_session_destroy(struct usb_session*session){
	ipcbus_kwatch_cancel(session->watch);session->watch=NULL;
	ipcbus_kmethod_destroy(session->close);session->close=NULL;
	ipcbus_kmethod_destroy(session->reset_endpoint);
	session->reset_endpoint=NULL;
	ipcbus_kmethod_destroy(session->clear_halt);session->clear_halt=NULL;
	ipcbus_kmethod_destroy(session->transfer);session->transfer=NULL;
	ipcbus_kmethod_destroy(session->control);session->control=NULL;
	ipcbus_kmethod_destroy(session->set_alternate);
	session->set_alternate=NULL;
	ipcbus_kproperty_destroy(session->capabilities_prop);
	session->capabilities_prop=NULL;
	ipcbus_kproperty_destroy(session->state_prop);session->state_prop=NULL;
	ipcbus_kproperty_destroy(session->device_prop);session->device_prop=NULL;
	if(session->udev)usb_put_device(session->udev);
	free(session);
}

static void usb_session_destroy_work(work_struct*work){
	usb_session_destroy(container_of_work(work,struct usb_session,
		destroy_work));
}

static void usb_session_queue_destroy(struct usb_session*session){
	if(!session||__atomic_exchange_n(&session->destroying,true,
	   __ATOMIC_ACQ_REL))return;
	INIT_WORK(&session->destroy_work,usb_session_destroy_work);
	if(!queue_work(system_wq,&session->destroy_work))
		log_error("cannot queue USB session destruction");
}

static int usb_session_device_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct usb_session*session=priv;
	(void)read;
	return ipcbus_write_string(w,session->device_path);
}

static int usb_session_state_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct usb_session*session=priv;
	(void)read;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"interface");ipcbus_write_int(w,session->interface);
	ipcbus_write_key(w,"alternate");ipcbus_write_int(w,session->alternate);
	ipcbus_write_key(w,"claimed");ipcbus_write_bool(w,session->claimed);
	ipcbus_write_key(w,"removed");ipcbus_write_bool(w,session->removed);
	ipcbus_write_map_end(w);
	return w->error;
}

static int usb_session_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	(void)read;(void)priv;
	return usb_write_capabilities(w,usb_session_properties,
		ARRAY_SIZE(usb_session_properties),usb_session_methods,
		ARRAY_SIZE(usb_session_methods),NULL,0);
}

static int usb_session_objects_methods_create(struct usb_session*session);

static int usb_session_objects_create(struct usb_session*session){
	int r;
	if((r=ipcbus_kproperty_create_lazy_bus(session->path,"Device",
	   IPCBUS_PROP_READONLY,0444,session->owner_bus,NULL,
	   usb_session_device_read,session,&session->device_prop)))return r;
	if((r=ipcbus_kproperty_create_lazy_bus(session->path,"State",
	   IPCBUS_PROP_READONLY,0444,session->owner_bus,NULL,
	   usb_session_state_read,session,&session->state_prop)))return r;
	if((r=ipcbus_kproperty_create_lazy_bus(session->path,"Capabilities",
	   IPCBUS_PROP_READONLY,0444,session->owner_bus,NULL,
	   usb_session_capabilities_read,session,&session->capabilities_prop)))
		return r;
	return usb_session_objects_methods_create(session);
}

static int usb_session_interface_live(struct usb_session*session,
	usb_interface**out){
	usb_interface*interface;
	int r=0;
	if(out)*out=NULL;
	spinlock_lock(&usb_lock);
	if(!session->udev||!session->udev->registered||
	   session->udev->unregistering||
	   !(interface=usb_find_interface(session->udev,session->interface)))
		r=ENODEV;
	else if(interface->claim_owner!=session)r=EBUSY;
	else if(out)*out=interface;
	spinlock_unlock(&usb_lock);
	return r;
}

static int usb_session_endpoint(struct usb_session*session,uint8_t address,
	usb_endpoint**out){
	usb_interface*interface=NULL;
	usb_endpoint*endpoint;
	int r;
	if(out)*out=NULL;
	if(!address||(address&~(USB_DIR_IN|USB_ENDPOINT_NUMBER_MASK)))return EINVAL;
	if((r=usb_session_interface_live(session,&interface)))return r;
	spinlock_lock(&usb_lock);
	if(!(endpoint=usb_find_endpoint(session->udev,address)))r=ENOENT;
	else if(endpoint->interface!=interface)r=EACCES;
	else if(out)*out=endpoint;
	spinlock_unlock(&usb_lock);
	return r;
}

static int usb_session_create(struct usb_object*object,ipcbus_kcall*call,
	unsigned number,bool disconnect,bool if_driver,bool except_driver,
	const char*driver,size_t driver_length){
	struct usb_session*session=NULL;
	usb_interface*interface;
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	if(!object||number>UINT8_MAX)return EINVAL;
	if(!(session=zalloc(sizeof(*session))))return ENOMEM;
	if(!(session->udev=usb_get_device(object->udev))){
		r=errno?:ENODEV;
		goto fail;
	}
	session->interface=(uint8_t)number;
	session->owner_bus=ipcbus_kcall_bus(call);
	strlcpy(session->device_path,object->path,sizeof(session->device_path));
	session->instance=++usb_session_serial;
	if(!session->instance)session->instance=++usb_session_serial;
	if(snprintf(session->path,sizeof(session->path),"%s/"USB_SESSION_NAME"/%x",
	   object->path,session->instance)>=(int)sizeof(session->path)){
		r=ENAMETOOLONG;
		goto fail;
	}
	spinlock_lock(&usb_lock);
	interface=usb_find_interface(session->udev,session->interface);
	spinlock_unlock(&usb_lock);
	if(!interface){
		r=ENOENT;
		goto fail;
	}
	if(disconnect)r=usb_disconnect_claim_interface(interface,session,
		if_driver,except_driver,driver?: "",driver_length);
	else r=usb_claim_interface(interface,session);
	if(r)goto fail;
	session->claimed=true;
	if((r=usb_session_objects_create(session)))goto fail;
	mutex_lock_uninterruptible(&usb_objects_lock);
	if(object->removed){
		mutex_unlock(&usb_objects_lock);
		r=ENODEV;
		goto fail;
	}
	session->object=object;
	session->next=object->sessions;
	object->sessions=session;
	mutex_unlock(&usb_objects_lock);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,session->path);
	ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,session->instance);
	ipcbus_write_map_end(&w);
	r=w.error||ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply(call,data,len);
	if(!r)r=ipcbus_kcall_watch_bus(call,usb_session_gone,session,
		&session->watch);
	ipcbus_writer_fini(&w);
	if(r==EINVAL)r=0;
	if(r)goto fail;
	return 0;
fail:
	if(session){
		mutex_lock_uninterruptible(&usb_objects_lock);
		usb_session_close_locked(session);
		mutex_unlock(&usb_objects_lock);
		if(session->udev){
			spinlock_lock(&usb_lock);
			interface=usb_find_interface(session->udev,session->interface);
			spinlock_unlock(&usb_lock);
			if(interface)usb_release_interface_claim(interface,session);
		}
		usb_session_queue_destroy(session);
	}
	return r;
}

static int usb_leaf_claim_interface_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"interface"};
	struct usb_object*object=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t interface;
	int r;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
		return -EACCES;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=usb_check_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if((r=usb_arg_int(request,"interface",0,UINT8_MAX,&interface)))return -r;
	if(!usb_object_live(object->udev))return -ENODEV;
	if((r=usb_session_create(object,call,(unsigned)interface,false,false,
	   false,NULL,0)))return -r;
	return 0;
}

static int usb_leaf_disconnect_claim_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"interface","driver_filter","filter_mode"};
	struct usb_object*object=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view filter=ipcbus_view_get(request,"driver_filter");
	const char*mode="any",*driver=NULL;
	bool if_driver=false,except_driver=false;
	size_t driver_length=0;
	int64_t interface;
	int r;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
		return -EACCES;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=usb_check_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if((r=usb_arg_int(request,"interface",0,UINT8_MAX,&interface)))return -r;
	if(ipcbus_view_get(request,"filter_mode").at){
		if(!(mode=ipcbus_view_string(ipcbus_view_get(request,"filter_mode"),
		   NULL)))return -EINVAL;
	}
	if(filter.at){
		if(!(driver=ipcbus_view_string(filter,&driver_length)))return -EINVAL;
		if(driver_length>=USB_NAME_SIZE)return -EINVAL;
	}
	if(!strcmp(mode,"only"))if_driver=true;
	else if(!strcmp(mode,"except"))except_driver=true;
	else if(strcmp(mode,"any"))return -EINVAL;
	if((if_driver||except_driver)&&!driver_length)return -EINVAL;
	if(!usb_object_live(object->udev))return -ENODEV;
	if((r=usb_session_create(object,call,(unsigned)interface,true,if_driver,
	   except_driver,driver,driver_length)))return -r;
	__atomic_add_fetch(&object->generation,1,__ATOMIC_ACQ_REL);
	usb_object_changed(object,"Info");
	usb_object_changed(object,"State");
	usb_object_changed(object,"Generation");
	return 0;
}

static int usb_leaf_disconnect_driver_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"interface"};
	struct usb_object*object=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t number;
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
		return -EACCES;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=usb_check_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if((r=usb_arg_int(request,"interface",0,UINT8_MAX,&number)))return -r;
	if(!usb_object_live(object->udev))return -ENODEV;
	spinlock_lock(&usb_lock);
	usb_interface*interface=usb_find_interface(object->udev,(uint8_t)number);
	spinlock_unlock(&usb_lock);
	if(!interface)return -ENOENT;
	r=usb_disconnect_interface(interface);
	if(r&&r!=ENODATA)return -r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"bound");ipcbus_write_bool(&w,false);
	ipcbus_write_map_end(&w);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
	if(r)return -r;
	__atomic_add_fetch(&object->generation,1,__ATOMIC_ACQ_REL);
	usb_object_changed(object,"Info");
	usb_object_changed(object,"State");
	usb_object_changed(object,"Generation");
	return 0;
}

static int usb_leaf_connect_driver_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"interface"};
	struct usb_object*object=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t number;
	ipcbus_writer w;
	const void*data;
	size_t len;
	bool bound=false;
	int r;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
		return -EACCES;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=usb_check_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if((r=usb_arg_int(request,"interface",0,UINT8_MAX,&number)))return -r;
	if(!usb_object_live(object->udev))return -ENODEV;
	spinlock_lock(&usb_lock);
	usb_interface*interface=usb_find_interface(object->udev,(uint8_t)number);
	if(!interface)r=ENOENT;
	else if(interface->claim_owner)r=EBUSY;
	else if(interface->driver)bound=true,r=0;
	spinlock_unlock(&usb_lock);
	if(r)return -r;
	if(!bound){
		if((r=usb_bind_interface(interface)))return -r;
		spinlock_lock(&usb_lock);
		bound=interface->driver!=NULL;
		spinlock_unlock(&usb_lock);
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"bound");ipcbus_write_bool(&w,bound);
	ipcbus_write_map_end(&w);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
	if(r)return -r;
	__atomic_add_fetch(&object->generation,1,__ATOMIC_ACQ_REL);
	usb_object_changed(object,"Info");
	usb_object_changed(object,"State");
	usb_object_changed(object,"Generation");
	return 0;
}

static int usb_session_set_alternate_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"value"};
	struct usb_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	usb_interface*interface=NULL;
	int64_t value;
	int r;
	if((r=usb_session_enter(session)))return -r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP){r=EINVAL;goto out;}
	if((r=usb_check_keys(request,keys,ARRAY_SIZE(keys))))goto out;
	if((r=usb_arg_int(request,"value",0,UINT8_MAX,&value)))goto out;
	if((r=usb_session_interface_live(session,&interface)))goto out;
	if((r=usb_set_interface(interface,(uint8_t)value)))goto out;
	session->alternate=(uint8_t)value;
out:
	usb_session_leave(session);
	return r?-r:0;
}

static int usb_session_control_access(struct usb_session*session,
	uint8_t request_type,uint8_t request,uint16_t index,usb_endpoint**endpoint){
	unsigned type=request_type&USB_TYPE_MASK;
	unsigned recipient=request_type&USB_RECIP_MASK;
	usb_interface*interface=NULL;
	usb_endpoint*found;
	int r;
	if(type!=USB_TYPE_STANDARD&&type!=USB_TYPE_CLASS&&type!=USB_TYPE_VENDOR)
		return EINVAL;
	if(recipient>USB_RECIP_OTHER)return EINVAL;
	if(type==USB_TYPE_STANDARD){
		if(request==USB_REQ_SET_CONFIGURATION||request==USB_REQ_SET_INTERFACE||
		   request==USB_REQ_SET_ADDRESS)return EACCES;
	}
	if(recipient==USB_RECIP_INTERFACE){
		if((index&0xffU)!=session->interface)return EACCES;
		if((r=usb_session_interface_live(session,&interface)))return r;
	}
	if(recipient==USB_RECIP_ENDPOINT){
		if((r=usb_session_endpoint(session,(uint8_t)(index&0xffU),&found)))
			return r;
		if(endpoint)*endpoint=found;
	}
	return 0;
}

static int usb_session_control_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"request_type","request","value","index",
		"data","length","timeout_ms"};
	struct usb_session*session=priv;
	ipcbus_view request_view=ipcbus_kcall_request(call);
	ipcbus_view data_view=ipcbus_view_get(request_view,"data");
	const void*input=NULL;
	uint8_t*buffer=NULL;
	usb_ctrlrequest setup;
	usb_urb urb;
	ipcbus_writer w;
	const void*out;
	size_t input_length=0,length=0,out_length=0;
	size_t actual=0;
	int64_t request_type,request,value,index,timeout;
	bool in;
	int r,status;
	if((r=usb_session_enter(session)))return -r;
	if(!request_view.at||ipcbus_view_type(request_view)!=IPCBUS_TYPE_MAP){
		r=EINVAL;goto out;
	}
	if((r=usb_check_keys(request_view,keys,ARRAY_SIZE(keys))))goto out;
	if((r=usb_arg_int(request_view,"request_type",0,UINT8_MAX,&request_type)))
		goto out;
	if((r=usb_arg_int(request_view,"request",0,UINT8_MAX,&request)))goto out;
	if((r=usb_arg_int(request_view,"value",0,UINT16_MAX,&value)))goto out;
	if((r=usb_arg_int(request_view,"index",0,UINT16_MAX,&index)))goto out;
	if((r=usb_arg_int(request_view,"timeout_ms",0,INT_MAX,&timeout)))goto out;
	if(data_view.at&&!(input=ipcbus_view_blob(data_view,&input_length))){
		r=EINVAL;goto out;
	}
	if(ipcbus_view_get(request_view,"length").at){
		int64_t size;
		if((r=usb_arg_int(request_view,"length",0,USB_CONTROL_MAX,&size)))
			goto out;
		length=(size_t)size;
	}else length=input_length;
	if(length>USB_CONTROL_MAX||input_length>length){r=EINVAL;goto out;}
	in=request_type&USB_DIR_IN;
	if(!in&&input_length!=length){r=EINVAL;goto out;}
	if((r=usb_session_control_access(session,(uint8_t)request_type,
	   (uint8_t)request,(uint16_t)index,NULL)))goto out;
	if(length&&!(buffer=malloc(length))){r=ENOMEM;goto out;}
	if(!in&&length)memcpy(buffer,input,length);
	setup=(usb_ctrlrequest){
		.bRequestType=(uint8_t)request_type,
		.bRequest=(uint8_t)request,
		.wValue=usb_cpu_to_le16((uint16_t)value),
		.wIndex=usb_cpu_to_le16((uint16_t)index),
		.wLength=usb_cpu_to_le16((uint16_t)length),
	};
	usb_init_urb(&urb);
	usb_fill_control_urb(&urb,session->udev,&setup,buffer,length,NULL,NULL);
	urb.timeout_ms=(unsigned)timeout;
	r=usb_submit_urb(&urb),actual=urb.actual_length;
	status=r?-r:0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"data");
	ipcbus_write_blob(&w,in?buffer:NULL,in?MIN(actual,length):0);
	ipcbus_write_key(&w,"actual_length");ipcbus_write_int(&w,actual);
	ipcbus_write_key(&w,"status");ipcbus_write_int(&w,status);
	ipcbus_write_map_end(&w);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&out,&out_length);
	if(!r)r=ipcbus_kcall_reply(call,out,out_length);
	ipcbus_writer_fini(&w);
out:
	free(buffer);
	usb_session_leave(session);
	return r?-r:0;
}

static int usb_session_transfer_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"endpoint","data","length","timeout_ms"};
	struct usb_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view data_view=ipcbus_view_get(request,"data");
	const void*input=NULL;
	uint8_t*buffer=NULL;
	usb_endpoint*endpoint=NULL;
	usb_urb urb;
	ipcbus_writer w;
	const void*out;
	size_t input_length=0,length=0,out_length=0,actual=0;
	int64_t number,timeout;
	bool in,interrupt;
	int r,status;
	if((r=usb_session_enter(session)))return -r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP){
		r=EINVAL;goto out;
	}
	if((r=usb_check_keys(request,keys,ARRAY_SIZE(keys))))goto out;
	if((r=usb_arg_int(request,"endpoint",0,UINT8_MAX,&number)))goto out;
	if((r=usb_arg_int(request,"timeout_ms",0,INT_MAX,&timeout)))goto out;
	if(data_view.at&&!(input=ipcbus_view_blob(data_view,&input_length))){
		r=EINVAL;goto out;
	}
	if(ipcbus_view_get(request,"length").at){
		int64_t size;
		if((r=usb_arg_int(request,"length",0,USB_IO_MAX,&size)))goto out;
		length=(size_t)size;
	}else length=input_length;
	if(length>USB_IO_MAX||input_length>length){r=EINVAL;goto out;}
	if((r=usb_session_endpoint(session,(uint8_t)number,&endpoint)))goto out;
	switch(usb_endpoint_type(endpoint)){
		case USB_ENDPOINT_XFER_BULK:interrupt=false;break;
		case USB_ENDPOINT_XFER_INT:interrupt=true;break;
		case USB_ENDPOINT_XFER_ISOC:r=EOPNOTSUPP;goto out;
		default:r=EINVAL;goto out;
	}
	in=usb_endpoint_dir_in(endpoint);
	if(!in&&input_length!=length){r=EINVAL;goto out;}
	if(length&&!(buffer=malloc(length))){r=ENOMEM;goto out;}
	if(!in&&length)memcpy(buffer,input,length);
	usb_init_urb(&urb);
	if(interrupt)
		usb_fill_int_urb(&urb,session->udev,(uint8_t)number,buffer,length,
			endpoint->desc.bInterval,NULL,NULL);
	else usb_fill_bulk_urb(&urb,session->udev,(uint8_t)number,buffer,length,
		NULL,NULL);
	urb.timeout_ms=(unsigned)timeout;
	r=usb_submit_urb(&urb),actual=urb.actual_length;
	status=r?-r:0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"data");
	ipcbus_write_blob(&w,in?buffer:NULL,in?MIN(actual,length):0);
	ipcbus_write_key(&w,"actual_length");ipcbus_write_int(&w,actual);
	ipcbus_write_key(&w,"status");ipcbus_write_int(&w,status);
	ipcbus_write_map_end(&w);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&out,&out_length);
	if(!r)r=ipcbus_kcall_reply(call,out,out_length);
	ipcbus_writer_fini(&w);
out:
	free(buffer);
	usb_session_leave(session);
	return r?-r:0;
}

static int usb_session_endpoint_call(ipcbus_kcall*call,void*priv,
	bool toggle_reset){
	static const char*const keys[]={"endpoint"};
	struct usb_session*session=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	usb_endpoint*endpoint=NULL;
	int64_t number;
	int r;
	if((r=usb_session_enter(session)))return -r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP){r=EINVAL;goto out;}
	if((r=usb_check_keys(request,keys,ARRAY_SIZE(keys))))goto out;
	if((r=usb_arg_int(request,"endpoint",0,UINT8_MAX,&number)))goto out;
	if((r=usb_session_endpoint(session,(uint8_t)number,&endpoint)))goto out;
	if(toggle_reset){
		/* The host core has no per-endpoint toggle reset callback.  usbfs
		 * validates the same endpoint and leaves the toggle to the HCD. */
		r=0;
		goto out;
	}
	r=usb_clear_halt(session->udev,(uint8_t)number);
out:
	usb_session_leave(session);
	return r?-r:0;
}

static int usb_session_clear_halt_call(ipcbus_kcall*call,void*priv){
	return usb_session_endpoint_call(call,priv,false);
}

static int usb_session_reset_endpoint_call(ipcbus_kcall*call,void*priv){
	return usb_session_endpoint_call(call,priv,true);
}

static int usb_session_close_call(ipcbus_kcall*call,void*priv){
	struct usb_session*session=priv;
	usb_interface*interface=NULL;
	int r;
	if((r=usb_check_empty_request(call)))return -r;
	mutex_lock_uninterruptible(&usb_objects_lock);
	usb_session_close_locked(session);
	mutex_unlock(&usb_objects_lock);
	if(session->claimed){
		if((r=usb_session_interface_live(session,&interface))==0)
			(void)usb_release_interface_claim(interface,session);
		mutex_lock_uninterruptible(&usb_objects_lock);
		session->claimed=false;
		mutex_unlock(&usb_objects_lock);
	}
	return 0;
}

static int usb_session_objects_methods_create(struct usb_session*session){
	int r;
	r=ipcbus_kmethod_create_group_bus(session->path,"SetAlternate",0,0,0555,session->owner_bus,
		usb_session_set_alternate_call,session,&session->set_alternate);
	if(r)return r;
	r=ipcbus_kmethod_create_group_bus(session->path,"Control",0,0,0555,session->owner_bus,
		usb_session_control_call,session,&session->control);
	if(r)return r;
	r=ipcbus_kmethod_create_group_bus(session->path,"Transfer",0,0,0555,session->owner_bus,
		usb_session_transfer_call,session,&session->transfer);
	if(r)return r;
	r=ipcbus_kmethod_create_group_bus(session->path,"ClearHalt",0,0,0555,session->owner_bus,
		usb_session_clear_halt_call,session,&session->clear_halt);
	if(r)return r;
	r=ipcbus_kmethod_create_group_bus(session->path,"ResetEndpoint",0,0,0555,session->owner_bus,
		usb_session_reset_endpoint_call,session,&session->reset_endpoint);
	if(r)return r;
	return ipcbus_kmethod_create_group_bus(session->path,"Close",0,0,0555,session->owner_bus,
		usb_session_close_call,session,&session->close);
}

static int usb_object_instance_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct usb_object*object=priv;
	(void)read;
	return ipcbus_write_int(w,object->model_id);
}

static int usb_object_generation_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct usb_object*object=priv;
	(void)read;
	return ipcbus_write_int(w,__atomic_load_n(&object->generation,
		__ATOMIC_ACQUIRE));
}

static int usb_object_info_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct usb_object*object=priv;
	return usb_object_write_info(w,object->udev,read);
}

static int usb_object_state_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct usb_object*object=priv;
	(void)read;
	return usb_object_write_state(w,object->udev);
}

static int usb_object_descriptors_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	struct usb_object*object=priv;
	return usb_object_write_descriptors(w,object->udev,read);
}

static int usb_object_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	(void)read;(void)priv;
	return usb_write_capabilities(w,usb_object_properties,
		ARRAY_SIZE(usb_object_properties),usb_object_methods,
		ARRAY_SIZE(usb_object_methods),usb_object_channels,
		ARRAY_SIZE(usb_object_channels));
}

static void usb_object_destroy_props(struct usb_object*object){
	ipcbus_kchannel_destroy(object->changed);object->changed=NULL;
	ipcbus_kmethod_destroy(object->connect_driver);
	object->connect_driver=NULL;
	ipcbus_kmethod_destroy(object->disconnect_driver);
	object->disconnect_driver=NULL;
	ipcbus_kmethod_destroy(object->disconnect_claim);
	object->disconnect_claim=NULL;
	ipcbus_kmethod_destroy(object->claim_interface);
	object->claim_interface=NULL;
	ipcbus_kmethod_destroy(object->set_authorized);object->set_authorized=NULL;
	ipcbus_kmethod_destroy(object->set_configuration);
	object->set_configuration=NULL;
	ipcbus_kmethod_destroy(object->reset);object->reset=NULL;
	ipcbus_kmethod_destroy(object->snapshot);object->snapshot=NULL;
	ipcbus_kproperty_destroy(object->capabilities);object->capabilities=NULL;
	ipcbus_kproperty_destroy(object->generation_prop);
	object->generation_prop=NULL;
	ipcbus_kproperty_destroy(object->instance_prop);
	object->instance_prop=NULL;
	ipcbus_kproperty_destroy(object->descriptors);object->descriptors=NULL;
	ipcbus_kproperty_destroy(object->state);object->state=NULL;
	ipcbus_kproperty_destroy(object->info);object->info=NULL;
}

#define USB_OBJECT_CREATE(_what,_call) do{ \
	if((r=(_call))){ \
		log_error("usb ipcbus: %s: %s",_what,strerror(r)); \
		goto fail; \
	} \
}while(0)

static int usb_object_create(struct usb_object*object){
	int r;
	USB_OBJECT_CREATE("Instance",ipcbus_kproperty_create_lazy(object->path,
		"Instance",IPCBUS_PROP_READONLY,0444,NULL,usb_object_instance_read,
		object,&object->instance_prop));
	USB_OBJECT_CREATE("Info",ipcbus_kproperty_create_lazy(object->path,
		"Info",IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,usb_object_info_read,object,
		&object->info));
	USB_OBJECT_CREATE("State",ipcbus_kproperty_create_lazy(object->path,
		"State",IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,usb_object_state_read,object,
		&object->state));
	USB_OBJECT_CREATE("Descriptors",ipcbus_kproperty_create_lazy(
		object->path,"Descriptors",IPCBUS_PROP_READONLY,0444,NULL,
		usb_object_descriptors_read,object,&object->descriptors));
	USB_OBJECT_CREATE("Generation",ipcbus_kproperty_create_lazy(
		object->path,"Generation",IPCBUS_PROP_READONLY,0444,NULL,
		usb_object_generation_read,object,&object->generation_prop));
	USB_OBJECT_CREATE("Capabilities",ipcbus_kproperty_create_lazy(
		object->path,"Capabilities",IPCBUS_PROP_READONLY,0444,NULL,
		usb_object_capabilities_read,object,&object->capabilities));
	USB_OBJECT_CREATE("Snapshot",ipcbus_kmethod_create_group(object->path,"Snapshot",0,0,0555,
		usb_leaf_snapshot_call,object,&object->snapshot));
	USB_OBJECT_CREATE("Reset",ipcbus_kmethod_create_group(object->path,"Reset",0,0,0700,
		usb_leaf_reset_call,object,&object->reset));
	USB_OBJECT_CREATE("SetAuthorized",ipcbus_kmethod_create_service(object->path,"SetAuthorized","usbd",
		usb_admission,object,&object->set_authorized));
	USB_OBJECT_CREATE("SetConfiguration",ipcbus_kmethod_create_group(object->path,"SetConfiguration",0,0,0700,
		usb_leaf_set_configuration_call,object,&object->set_configuration));
	USB_OBJECT_CREATE("ClaimInterface",ipcbus_kmethod_create_group(object->path,"ClaimInterface",0,0,0700,
		usb_leaf_claim_interface_call,object,&object->claim_interface));
	USB_OBJECT_CREATE("DisconnectClaim",ipcbus_kmethod_create_group(object->path,"DisconnectClaim",0,0,0700,
		usb_leaf_disconnect_claim_call,object,&object->disconnect_claim));
	USB_OBJECT_CREATE("DisconnectDriver",ipcbus_kmethod_create_group(object->path,"DisconnectDriver",0,0,0700,
		usb_leaf_disconnect_driver_call,object,&object->disconnect_driver));
	USB_OBJECT_CREATE("ConnectDriver",ipcbus_kmethod_create_group(object->path,"ConnectDriver",0,0,0700,
		usb_leaf_connect_driver_call,object,&object->connect_driver));
	USB_OBJECT_CREATE("Changed",ipcbus_kchannel_create_mode(object->path,
		"Changed",0444,&object->changed));
	return 0;
fail:
	usb_object_destroy_props(object);
	return r;
}

static int usb_root_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	static const char*const properties[]={"Count","Generation"};
	static const char*const methods[]={"ListPage","SetDefaultAuthorized"};
	(void)read;(void)priv;
	return usb_write_capabilities(w,properties,ARRAY_SIZE(properties),
		methods,ARRAY_SIZE(methods),NULL,0);
}

static int usb_objects_init(void){
	int r=0;
	mutex_lock_uninterruptible(&usb_objects_lock);
	if(usb_objects_ready)goto out;
	if((r=ipcbus_kproperty_create_lazy(USB_OBJECT_PATH,"Capabilities",
	   IPCBUS_PROP_READONLY,0444,NULL,usb_root_capabilities_read,NULL,
	   &usb_root_capabilities)))goto fail;
	if((r=ipcbus_kmethod_create_service(USB_OBJECT_PATH,"SetDefaultAuthorized","usbd",
	   usb_admission,NULL,&set_default_admission)))goto fail;
	if((r=ipcbus_collection_init_system(&usb_root,USB_OBJECT_PATH)))goto fail;
	usb_objects_ready=true;
out:
	mutex_unlock(&usb_objects_lock);
	return r;
fail:
	ipcbus_kmethod_destroy(set_default_admission);set_default_admission=NULL;
	if(usb_root_capabilities)
		ipcbus_kproperty_destroy(usb_root_capabilities);
	usb_root_capabilities=NULL;
	ipcbus_collection_destroy(&usb_root);
	mutex_unlock(&usb_objects_lock);
	return r;
}

void usb_objects_added(usb_device*udev){
	static const char*const changed[]={"Info","State","Descriptors","Generation"};
	struct usb_object*object;
	char id[16];
	bool found=false;
	int r;
	if(!udev||!udev->model_id)return;
	if((r=usb_objects_init())){
		log_error("usb ipcbus namespace unavailable: %s",strerror(r));
		return;
	}
	if(!(object=zalloc(sizeof(*object)))){
		log_error("cannot allocate USB object");
		return;
	}
	if(!usb_get_device(udev)){
		free(object);
		return;
	}
	object->udev=udev;
	object->model_id=udev->model_id;
	object->generation=1;
	snprintf(id,sizeof(id),"%x",object->model_id);
	if(kobject_bus_path(object->path,sizeof(object->path),USB_OBJECT_PATH,id)){
		usb_put_device(udev);
		free(object);
		return;
	}
	if((r=usb_object_create(object))){
		usb_put_device(udev);
		free(object);
		return;
	}
	mutex_lock_uninterruptible(&usb_objects_lock);
	for(struct usb_object*it=usb_objects;it;it=it->next)
		if(it->udev==udev){
			found=true;
			break;
		}
	if(!found){
		object->next=usb_objects;
		usb_objects=object;
	}
	mutex_unlock(&usb_objects_lock);
	if(found){
		usb_object_destroy_props(object);
		usb_put_device(udev);
		free(object);
		return;
	}
	if((r=ipcbus_collection_add(&usb_root,object->path,object->model_id))){
		mutex_lock_uninterruptible(&usb_objects_lock);
		struct usb_object**link=&usb_objects;
		while(*link&&*link!=object)link=&(*link)->next;
		if(*link)*link=object->next;
		mutex_unlock(&usb_objects_lock);
		usb_object_destroy_props(object);
		usb_put_device(udev);
		free(object);
		return;
	}
	for(size_t i=0;i<ARRAY_SIZE(changed);i++)
		usb_object_changed(object,changed[i]);
}

void usb_objects_removed(usb_device*udev){
	static const char*const changed[]={"Info","State","Descriptors","Generation"};
	struct usb_object*object=NULL,**link;
	if(!udev||!usb_objects_ready)return;
	mutex_lock_uninterruptible(&usb_objects_lock);
	link=&usb_objects;
	while(*link&&(*link)->udev!=udev)link=&(*link)->next;
	if(*link){
		object=*link;
		*link=object->next;
		object->removed=true;
		for(struct usb_session*session=object->sessions;session;
		    session=session->next){
			session->removed=true;
			session->object=NULL;
		}
		object->sessions=NULL;
	}
	mutex_unlock(&usb_objects_lock);
	if(!object)return;
	for(size_t i=0;i<ARRAY_SIZE(changed);i++)
		usb_object_changed(object,changed[i]);
	ipcbus_collection_remove(&usb_root,object->path);
	usb_object_destroy_props(object);
	usb_put_device(object->udev);
	free(object);
}

static int usb_objects_prepare(void){
	return usb_objects_init();
}
REGISTER_IPCBUS_NAMESPACE(usb_objects,USB_OBJECT_PATH,usb_objects_prepare);
