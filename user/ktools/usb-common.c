/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"usb-common.h"

typedef struct linux_dirent64{
	uint64_t ino;
	int64_t off;
	uint16_t reclen;
	uint8_t type;
	char name[];
}linux_dirent64;

static_assert(offsetof(linux_dirent64,name)==19,
	"Linux getdents64 name offset mismatch");

typedef struct usb_path_list{
	char(*items)[64];
	size_t count;
	size_t capacity;
}usb_path_list;

uint16_t ktool_usb_u16(const void*value){
	const uint8_t*bytes=value;
	return (uint16_t)bytes[0]|(uint16_t)bytes[1]<<8;
}

const char*ktool_usb_class_name(unsigned value){
	switch(value){
		case USB_CLASS_PER_INTERFACE:return "Per Interface";
		case USB_CLASS_AUDIO:return "Audio";
		case USB_CLASS_COMM:return "Communications";
		case USB_CLASS_HID:return "Human Interface Device";
		case USB_CLASS_PHYSICAL:return "Physical";
		case USB_CLASS_STILL_IMAGE:return "Imaging";
		case USB_CLASS_PRINTER:return "Printer";
		case USB_CLASS_MASS_STORAGE:return "Mass Storage";
		case USB_CLASS_HUB:return "Hub";
		case USB_CLASS_CDC_DATA:return "CDC Data";
		case USB_CLASS_SMART_CARD:return "Smart Card";
		case USB_CLASS_VIDEO:return "Video";
		case USB_CLASS_WIRELESS_CONTROLLER:return "Wireless";
		case USB_CLASS_MISC:return "Miscellaneous";
		case USB_CLASS_VENDOR_SPEC:return "Vendor Specific";
		default:return "Unknown";
	}
}

const char*ktool_usb_speed_name(int speed){
	switch(speed){
		case USB_SPEED_LOW:return "low-speed";
		case USB_SPEED_FULL:return "full-speed";
		case USB_SPEED_HIGH:return "high-speed";
		case USB_SPEED_WIRELESS:return "wireless";
		case USB_SPEED_SUPER:return "SuperSpeed";
		case USB_SPEED_SUPER_PLUS:return "SuperSpeedPlus";
		default:return "unknown-speed";
	}
}

unsigned ktool_usb_speed_mbps(int speed){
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

int ktool_usb_parse_pair(const char*value,int base,unsigned maximum,
	unsigned*first,bool*have_first,unsigned*second,bool*have_second
){
	char left[32],right[32];
	const char*colon;
	uint64_t number;
	size_t length;
	if(!value||!first||!have_first||!second||!have_second)return -1;
	*have_first=*have_second=false;
	colon=strchr(value,':');
	if(!colon){
		if(!ktool_parse_u64(value,&number,base)||number>maximum)return -1;
		*first=(unsigned)number,*have_first=true;
		return 0;
	}
	length=(size_t)(colon-value);
	if(length>=sizeof(left)||strlen(colon+1)>=sizeof(right))return -1;
	memzero(left,sizeof(left)),memzero(right,sizeof(right));
	memcpy(left,value,length),strlcpy(right,colon+1,sizeof(right));
	if(left[0]){
		if(!ktool_parse_u64(left,&number,base)||number>maximum)return -1;
		*first=(unsigned)number,*have_first=true;
	}
	if(right[0]){
		if(!ktool_parse_u64(right,&number,base)||number>maximum)return -1;
		*second=(unsigned)number,*have_second=true;
	}
	return *have_first||*have_second?0:-1;
}

static int append_path(usb_path_list*list,const char*path){
	char(*items)[64];
	size_t capacity;
	if(list->count==list->capacity){
		capacity=list->capacity?list->capacity*2:16;
		if(capacity<list->capacity||capacity>(size_t)-1/sizeof(*items)){
			errno=ENOMEM;return -1;
		}
		if(!(items=realloc(list->items,capacity*sizeof(*items))))return -1;
		list->items=items,list->capacity=capacity;
	}
	strlcpy(list->items[list->count++],path,sizeof(*list->items));
	return 0;
}

static void free_paths(usb_path_list*list){
	free(list->items);
}

static void sort_paths(usb_path_list*list){
	for(size_t i=1;i<list->count;i++){
		char item[64];
		size_t at=i;
		memcpy(item,list->items[i],sizeof(item));
		while(at&&strcmp(list->items[at-1],item)>0){
			memcpy(list->items[at],list->items[at-1],sizeof(item)),at--;
		}
		memcpy(list->items[at],item,sizeof(item));
	}
}

static bool numeric_name(const char*name,unsigned maximum,unsigned*number){
	uint64_t value;
	if(!name||!*name||!ktool_parse_u64(name,&value,10)||!value||value>maximum)
		return false;
	if(number)*number=(unsigned)value;
	return true;
}

static int collect_devices(const char*bus_path,usb_path_list*list){
	linux_dirent64*entry;
	union{uint64_t alignment;char bytes[1024];}buffer;
	char path[64];
	ssize_t length,offset;
	unsigned number;
	int fd,status=0,used;
	if((fd=open(bus_path,O_RDONLY|O_DIRECTORY))<0)return -1;
	while((length=getdents64(fd,buffer.bytes,sizeof(buffer.bytes)))>0)
		for(offset=0;offset<length;){
			if((size_t)(length-offset)<offsetof(linux_dirent64,name)){
				status=-1,errno=EIO;goto out;
			}
			entry=(linux_dirent64*)(buffer.bytes+offset);
			if(entry->reclen<offsetof(linux_dirent64,name)+1||
			   entry->reclen>(size_t)(length-offset)||(entry->reclen&7)||
			   !memchr(entry->name,0,
			   entry->reclen-offsetof(linux_dirent64,name))){
				status=-1,errno=EIO;goto out;
			}
			offset+=entry->reclen;
			if(!numeric_name(entry->name,127,&number))continue;
			used=snprintf(path,sizeof(path),"%s/%03u",bus_path,number);
			if(used<0||(size_t)used>=sizeof(path)||
			   append_path(list,path)<0){status=-1;goto out;}
		}
	if(length<0)status=-1;
	out:close(fd);return status;
}

static int collect_paths(usb_path_list*list){
	linux_dirent64*entry;
	union{uint64_t alignment;char bytes[1024];}buffer;
	char path[64];
	ssize_t length,offset;
	unsigned number;
	int fd,status=0,used;
	if((fd=open("/dev/bus/usb",O_RDONLY|O_DIRECTORY))<0)return -1;
	while((length=getdents64(fd,buffer.bytes,sizeof(buffer.bytes)))>0)
		for(offset=0;offset<length;){
			if((size_t)(length-offset)<offsetof(linux_dirent64,name)){
				status=-1,errno=EIO;goto out;
			}
			entry=(linux_dirent64*)(buffer.bytes+offset);
			if(entry->reclen<offsetof(linux_dirent64,name)+1||
			   entry->reclen>(size_t)(length-offset)||(entry->reclen&7)||
			   !memchr(entry->name,0,
			   entry->reclen-offsetof(linux_dirent64,name))){
				status=-1,errno=EIO;goto out;
			}
			offset+=entry->reclen;
			if(!numeric_name(entry->name,63,&number))continue;
			used=snprintf(path,sizeof(path),"/dev/bus/usb/%03u",number);
			if(used<0||(size_t)used>=sizeof(path)||
			   collect_devices(path,list)<0){status=-1;goto out;}
		}
	if(length<0)status=-1;
	out:close(fd);return status;
}

static int read_descriptors(int fd,uint8_t**out,size_t*length){
	uint8_t*data=NULL,*grown;
	const size_t maximum=sizeof(struct usb_device_descriptor)+
		(size_t)0xff*0xffff;
	size_t used=0,capacity=512;
	ssize_t got;
	if(lseek(fd,0,SEEK_SET)<0)return -1;
	if(!(data=malloc(capacity)))return -1;
	for(;;){
		if(used==capacity){
			if(capacity>=maximum){errno=EOVERFLOW;goto fail;}
			capacity=MIN(capacity*2,maximum);
			if(!(grown=realloc(data,capacity)))goto fail;
			data=grown;
		}
		got=read(fd,data+used,capacity-used);
		if(got<0){if(errno==EINTR)continue;goto fail;}
		if(!got)break;
		used+=(size_t)got;
	}
	if(used<sizeof(struct usb_device_descriptor)){errno=EPROTO;goto fail;}
	*out=data,*length=used;
	return 0;
	fail:free(data);return -1;
}

static int path_numbers(const char*path,unsigned*bus,unsigned*device){
	const char*slash=strrchr(path,'/'),*start;
	char bus_name[16];
	uint64_t value;
	if(!slash||!slash[1]||!ktool_parse_u64(slash+1,&value,10)||!value||value>127)
		return -1;
	*device=(unsigned)value;
	start=slash;
	while(start>path&&start[-1]!='/')start--;
	if(start==slash||(size_t)(slash-start)>=sizeof(bus_name))return -1;
	memzero(bus_name,sizeof(bus_name));
	memcpy(bus_name,start,(size_t)(slash-start));
	if(!ktool_parse_u64(bus_name,&value,10)||!value||value>63)return -1;
	*bus=(unsigned)value;
	return 0;
}

int ktool_usb_open(const char*path,ktool_usb_device*device){
	int saved;
	if(!path||!device){errno=EINVAL;return -1;}
	memzero(device,sizeof(*device)),device->fd=-1;
	if(path_numbers(path,&device->busnum,&device->devnum)<0){errno=EINVAL;return -1;}
	strlcpy(device->path,path,sizeof(device->path));
	if((device->fd=open(path,O_RDWR))<0){
		saved=errno;
		if((device->fd=open(path,O_RDONLY))<0){errno=saved;return -1;}
	}
	if(read_descriptors(device->fd,&device->descriptors,
	   &device->descriptor_length)<0)goto fail;
	device->device=(struct usb_device_descriptor*)device->descriptors;
	device->configuration=device->descriptors+sizeof(*device->device);
	device->configuration_length=device->descriptor_length-sizeof(*device->device);
	device->speed=ioctl(device->fd,USBDEVFS_GET_SPEED,0);
	if(device->speed<0)device->speed=USB_SPEED_UNKNOWN;
	memzero(&device->connection,sizeof(device->connection));
	if(ioctl(device->fd,USBDEVFS_CONNINFO_EX(sizeof(device->connection)),
	   &device->connection)<0){
		device->connection.busnum=device->busnum;
		device->connection.devnum=device->devnum;
		device->connection.speed=(uint32_t)device->speed;
	}
	return 0;
	fail:saved=errno;ktool_usb_close(device);errno=saved;return -1;
}

void ktool_usb_close(ktool_usb_device*device){
	if(!device)return;
	if(device->fd>=0)close(device->fd);
	free(device->descriptors);
	memzero(device,sizeof(*device)),device->fd=-1;
}

int ktool_usb_scan(ktool_usb_visit_fn visit,void*data){
	usb_path_list paths={0};
	ktool_usb_device device;
	int r=0,saved;
	if(!visit){errno=EINVAL;return -1;}
	if(collect_paths(&paths)<0){
		saved=errno,free_paths(&paths),errno=saved;
		return -1;
	}
	sort_paths(&paths);
	for(size_t i=0;i<paths.count;i++){
		if(ktool_usb_open(paths.items[i],&device)<0)continue;
		r=visit(&device,data);
		ktool_usb_close(&device);
		if(r)break;
	}
	free_paths(&paths);
	return r;
}

int ktool_usb_string(ktool_usb_device*device,uint8_t index,char*out,size_t len){
	struct usbdevfs_ctrltransfer control;
	uint8_t descriptor[255],languages[4];
	uint16_t language=0x0409;
	int got;
	size_t used=0;
	if(!device||device->fd<0||!out||!len){errno=EINVAL;return -1;}
	out[0]=0;
	if(!index){errno=ENOENT;return -1;}
	control=(struct usbdevfs_ctrltransfer){
		.bRequestType=USB_DIR_IN|USB_TYPE_STANDARD|USB_RECIP_DEVICE,
		.bRequest=USB_REQ_GET_DESCRIPTOR,.wValue=(uint16_t)USB_DT_STRING<<8,
		.wLength=sizeof(languages),.timeout=1000,.data=languages,
	};
	got=ioctl(device->fd,USBDEVFS_CONTROL,&control);
	if(got>=4&&languages[1]==USB_DT_STRING)
		language=(uint16_t)languages[2]|(uint16_t)languages[3]<<8;
	control.wValue=(uint16_t)((uint16_t)USB_DT_STRING<<8|index);
	control.wIndex=language,control.wLength=sizeof(descriptor),control.data=descriptor;
	got=ioctl(device->fd,USBDEVFS_CONTROL,&control);
	if(got<2||descriptor[1]!=USB_DT_STRING){if(got>=0)errno=EPROTO;return -1;}
	got=MIN(got,(int)descriptor[0]);
	for(int i=2;i+1<got&&used+1<len;i+=2){
		uint16_t code=(uint16_t)descriptor[i]|(uint16_t)descriptor[i+1]<<8;
		out[used++]=(code>=0x20&&code<0x7f)?(char)code:'?';
	}
	out[used]=0;
	return 0;
}
