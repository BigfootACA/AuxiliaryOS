/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "gpio-bus"

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/core/system-state.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/mm/shmem.h>
#include"../gpio-internal.h"
#include"gpio-bus.h"

mutex gpio_bus_lock=mutex_initiator("gpio-bus");

static struct gpio_bus*gpio_buses;
static uint64_t gpio_root_generation=1;
static ipcbus_kproperty*gpio_root_count;
static ipcbus_kproperty*gpio_root_generation_prop;
static ipcbus_kproperty*gpio_root_capabilities;
static ipcbus_kchannel*gpio_root_changed;
static ipcbus_kmethod*gpio_root_list_page;
static mutex gpio_root_init_lock=mutex_initiator("gpio-bus-init");
static bool gpio_root_ready;

static void gpio_bus_send_name(ipcbus_kchannel*ch,const char*name){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	if(!ch||!name)return;
	ipcbus_writer_init(&w,NULL,0);
	if(!(r=ipcbus_write_string(&w,name))&&
	   !(r=ipcbus_writer_finish(&w,&data,&len)))
		(void)ipcbus_kchannel_send(ch,data,len);
	ipcbus_writer_fini(&w);
}

static void gpio_root_generation_add_locked(void){
	if(++gpio_root_generation>INT64_MAX)gpio_root_generation=1;
}

static void gpio_root_notify(bool count_changed){
	if(!gpio_root_ready)return;
	gpio_bus_send_name(gpio_root_changed,"Generation");
	if(count_changed)gpio_bus_send_name(gpio_root_changed,"Count");
}

int gpio_bus_arg_int(ipcbus_view view,const char*name,
	int64_t min,int64_t max,int64_t*out){
	int64_t value;
	if(!ipcbus_view_int(ipcbus_view_get(view,name),&value))return EINVAL;
	if(value<min||value>max)return ERANGE;
	*out=value;
	return 0;
}

bool gpio_bus_arg_bool(ipcbus_view view,const char*name,bool*out){
	ipcbus_view value=ipcbus_view_get(view,name);
	if(!value.at)return false;
	return ipcbus_view_bool(value,out);
}

const char*gpio_bus_arg_string(ipcbus_view view,const char*name){
	return ipcbus_view_string(ipcbus_view_get(view,name),NULL);
}

int gpio_bus_check_keys(ipcbus_view request,const char*const*keys,size_t nkeys){
	for(size_t i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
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

void gpio_bus_write_capabilities(ipcbus_writer*w,
	const char*const*properties,size_t nproperties,
	const char*const*writable,size_t nwritable,
	const char*const*methods,size_t nmethods,
	const char*const*channels,size_t nchannels){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"properties");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nproperties;i++)ipcbus_write_string(w,properties[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"writable");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nwritable;i++)ipcbus_write_string(w,writable[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"methods");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nmethods;i++)ipcbus_write_string(w,methods[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"channels");ipcbus_write_array_begin(w);
	for(size_t i=0;i<nchannels;i++)ipcbus_write_string(w,channels[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"max_transfer_bytes");ipcbus_write_int(w,0);
	ipcbus_write_map_end(w);
}

const char*gpio_bus_bias_name(uint64_t flags){
	if(flags&GPIO_V2_LINE_FLAG_BIAS_PULL_UP)return "pull-up";
	if(flags&GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN)return "pull-down";
	if(flags&GPIO_V2_LINE_FLAG_BIAS_DISABLED)return "disabled";
	return "none";
}

const char*gpio_bus_drive_name(uint64_t flags){
	if(flags&GPIO_V2_LINE_FLAG_OPEN_DRAIN)return "open-drain";
	if(flags&GPIO_V2_LINE_FLAG_OPEN_SOURCE)return "open-source";
	return "push-pull";
}

const char*gpio_bus_edge_name(uint64_t flags){
	bool rising=flags&GPIO_V2_LINE_FLAG_EDGE_RISING;
	bool falling=flags&GPIO_V2_LINE_FLAG_EDGE_FALLING;
	if(rising&&falling)return "both";
	if(rising)return "rising";
	if(falling)return "falling";
	return "none";
}

static const char*const gpio_chip_properties[]={
	"Device","Instance","Info","Lines","Generation","Capabilities",
};
static const char*const gpio_chip_methods[]={"Snapshot","Request"};
static const char*const gpio_chip_channels[]={"Changed"};

static int gpio_chip_device_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct gpio_bus*bus=priv;
	(void)read;
	ipcbus_write_string(w,bus->device);
	return w->error;
}

static int gpio_chip_instance_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct gpio_bus*bus=priv;
	(void)read;
	ipcbus_write_int(w,bus->instance);
	return w->error;
}

static int gpio_chip_info_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct gpio_bus*bus=priv;
	(void)read;
	if(bus->removed)return ENODEV;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"label");
	ipcbus_write_string(w,bus->chip->label?:"");
	ipcbus_write_key(w,"line_count");ipcbus_write_int(w,bus->chip->ngpio);
	ipcbus_write_map_end(w);
	return w->error;
}

static int gpio_chip_lines_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct gpio_bus*bus=priv;
	uint64_t generation;
	(void)read;
	mutex_lock_uninterruptible(&gpio_bus_lock);
	generation=bus->generation;
	mutex_unlock(&gpio_bus_lock);
	if(bus->removed)return ENODEV;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"generation");ipcbus_write_int(w,generation);
	ipcbus_write_key(w,"count");ipcbus_write_int(w,bus->chip->ngpio);
	ipcbus_write_key(w,"bytes");
	ipcbus_write_int(w,MIN((size_t)bus->chip->ngpio*128U,
		(size_t)INT64_MAX));
	ipcbus_write_map_end(w);
	return w->error;
}

static int gpio_chip_generation_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct gpio_bus*bus=priv;
	uint64_t generation;
	(void)read;
	mutex_lock_uninterruptible(&gpio_bus_lock);
	generation=bus->generation;
	mutex_unlock(&gpio_bus_lock);
	ipcbus_write_int(w,generation);
	return w->error;
}

static int gpio_chip_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	(void)read;(void)priv;
	gpio_bus_write_capabilities(w,gpio_chip_properties,
		ARRAY_SIZE(gpio_chip_properties),NULL,0,gpio_chip_methods,
		ARRAY_SIZE(gpio_chip_methods),gpio_chip_channels,
		ARRAY_SIZE(gpio_chip_channels));
	return w->error;
}

static void gpio_chip_write_lines(ipcbus_writer*w,struct gpio_bus*bus){
	struct gpio_line_snapshot snapshot;
	char name[GPIO_LINE_LABEL_SIZE];
	uint64_t flags;
	unsigned offset;
	ipcbus_write_array_begin(w);
	for(offset=0;offset<bus->chip->ngpio;offset++){
		if(gpio_line_snapshot(bus->chip,offset,&snapshot))continue;
		(void)gpio_line_name(bus->chip,offset,name,sizeof(name));
		flags=snapshot.flags_are_v2?snapshot.flags:
			gpio_flags_from_internal((unsigned)snapshot.flags);
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"offset");ipcbus_write_int(w,offset);
		ipcbus_write_key(w,"name");ipcbus_write_string(w,name);
		ipcbus_write_key(w,"consumer");
		if(snapshot.consumer[0])ipcbus_write_string(w,snapshot.consumer);
		else ipcbus_write_null(w);
		ipcbus_write_key(w,"direction");
		ipcbus_write_string(w,snapshot.direction==GPIO_DIRECTION_OUTPUT?
			"out":"in");
		ipcbus_write_key(w,"active_low");
		ipcbus_write_bool(w,!!(flags&GPIO_V2_LINE_FLAG_ACTIVE_LOW));
		ipcbus_write_key(w,"used");ipcbus_write_bool(w,snapshot.requested);
		ipcbus_write_key(w,"bias");ipcbus_write_string(w,
			gpio_bus_bias_name(flags));
		ipcbus_write_key(w,"drive");ipcbus_write_string(w,
			gpio_bus_drive_name(flags));
		ipcbus_write_key(w,"edge");ipcbus_write_string(w,
			gpio_bus_edge_name(flags));
		ipcbus_write_key(w,"debounce_us");
		ipcbus_write_int(w,snapshot.debounce_us);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
}

static int gpio_chip_snapshot_call(ipcbus_kcall*call,void*priv){
	struct gpio_bus*bus=priv;
	static const char*const keys[]={"instance","property","generation"};
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*property;
	int64_t requested=-1,generation;
	ipcbus_writer value,reply;
	const void*data,*reply_data;
	size_t len,reply_len;
	shmem_kmapping*map=NULL;
	struct file*file=NULL;
	void*address;
	int r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if((r=gpio_bus_check_keys(request,keys,ARRAY_SIZE(keys))))return -r;
	if(!(property=gpio_bus_arg_string(request,"property")))return -EINVAL;
	if(strcmp(property,"Lines"))return -EOPNOTSUPP;
	if(ipcbus_view_get(request,"generation").at&&
	   (r=gpio_bus_arg_int(request,"generation",0,INT64_MAX,&requested)))
		return -r;
	mutex_lock_uninterruptible(&gpio_bus_lock);
	generation=(int64_t)bus->generation;
	r=bus->removed?ENODEV:0;
	mutex_unlock(&gpio_bus_lock);
	if(!r&&ipcbus_view_get(request,"instance").at){
		int64_t instance;
		if((r=gpio_bus_arg_int(request,"instance",1,INT64_MAX,
		   &instance)))return -r;
		if((uint32_t)instance!=bus->instance)return -ESTALE;
	}
	if(!r&&requested>=0&&requested!=generation)r=EAGAIN;
	if(r)return -r;
	ipcbus_writer_init(&value,NULL,0);
	gpio_chip_write_lines(&value,bus);
	if(!(r=value.error))r=ipcbus_writer_finish(&value,&data,&len);
	if(r)goto out;
	if((r=shmem_file_create("gpio-lines",len,FILE_READ|FILE_WRITE,&file)))
		goto out;
	shmem_allow_sealing(file);
	if((r=shmem_add_seals(file,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW|
	   SHMEM_SEAL_SEAL))||(r=shmem_kmap(file,0,len,true,&map,&address)))
		goto out;
	memcpy(address,data,len);
	shmem_kunmap(map);map=NULL;
	ipcbus_writer_init(&reply,NULL,0);
	ipcbus_write_map_begin(&reply);
	ipcbus_write_key(&reply,"schema_version");ipcbus_write_int(&reply,1);
	ipcbus_write_key(&reply,"instance");ipcbus_write_int(&reply,bus->instance);
	ipcbus_write_key(&reply,"generation");ipcbus_write_int(&reply,generation);
	ipcbus_write_key(&reply,"sample_ns");
	ipcbus_write_int(&reply,system_sample_ns());
	ipcbus_write_key(&reply,"encoding");
	ipcbus_write_string(&reply,"ipcbus-value");
	ipcbus_write_key(&reply,"value");ipcbus_write_shm(&reply,0,0,len,false);
	ipcbus_write_map_end(&reply);
	if(!(r=reply.error)&&
	   !(r=ipcbus_writer_finish(&reply,&reply_data,&reply_len)))
		r=ipcbus_kcall_reply_files(call,reply_data,reply_len,&file,1);
	ipcbus_writer_fini(&reply);
out:
	ipcbus_writer_fini(&value);
	if(map)shmem_kunmap(map);
	if(file)file_unref(file);
	return r?-r:0;
}

static int gpio_chip_request_call(ipcbus_kcall*call,void*priv){
	struct gpio_bus*bus=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t instance;
	int r;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	mutex_lock_uninterruptible(&gpio_bus_lock);
	r=bus->removed?ENODEV:0;
	mutex_unlock(&gpio_bus_lock);
	if(r)return -r;
	if(!ipcbus_view_get(request,"instance").at)return -EINVAL;
	if((r=gpio_bus_arg_int(request,"instance",1,INT64_MAX,&instance)))
		return -r;
	if((uint32_t)instance!=bus->instance)return -ESTALE;
	return gpio_bus_session_request(call,bus);
}

static int gpio_chip_members_add(struct gpio_bus*bus){
	int r;
#define GPIO_CHIP_PROP(_field,_name,_read) do{ \
	if((r=ipcbus_kproperty_create_lazy(bus->path,_name, \
		IPCBUS_PROP_READONLY,0444,NULL,_read,bus,&bus->_field)))goto fail; \
}while(0)
	GPIO_CHIP_PROP(device_prop,"Device",gpio_chip_device_read);
	GPIO_CHIP_PROP(instance_prop,"Instance",gpio_chip_instance_read);
	GPIO_CHIP_PROP(info,"Info",gpio_chip_info_read);
	GPIO_CHIP_PROP(lines,"Lines",gpio_chip_lines_read);
	GPIO_CHIP_PROP(generation_prop,"Generation",
		gpio_chip_generation_read);
	GPIO_CHIP_PROP(capabilities,"Capabilities",
		gpio_chip_capabilities_read);
#undef GPIO_CHIP_PROP
	if((r=ipcbus_kchannel_create_mode(bus->path,"Changed",0444,
	   &bus->changed)))goto fail;
	r=ipcbus_kmethod_create_group(bus->path,"Snapshot",0,0,0555,gpio_chip_snapshot_call,bus,&bus->snapshot);
	if(r)goto fail;
	r=ipcbus_kmethod_create_group(bus->path,"Request",0,0,0700,gpio_chip_request_call,bus,&bus->request);
	if(r)goto fail;
	return 0;
fail:
	return r;
}

static void gpio_chip_members_remove(struct gpio_bus*bus){
	ipcbus_kmethod_destroy(bus->request);bus->request=NULL;
	ipcbus_kmethod_destroy(bus->snapshot);bus->snapshot=NULL;
	ipcbus_kchannel_destroy(bus->changed);bus->changed=NULL;
	ipcbus_kproperty_destroy(bus->capabilities);bus->capabilities=NULL;
	ipcbus_kproperty_destroy(bus->generation_prop);
	bus->generation_prop=NULL;
	ipcbus_kproperty_destroy(bus->lines);bus->lines=NULL;
	ipcbus_kproperty_destroy(bus->info);bus->info=NULL;
	ipcbus_kproperty_destroy(bus->instance_prop);bus->instance_prop=NULL;
	ipcbus_kproperty_destroy(bus->device_prop);bus->device_prop=NULL;
}

int gpio_bus_publish(gpio_chip*chip){
	struct gpio_core_data*core=gpio_chip_core(chip);
	struct gpio_bus*bus,*it;
	int r;
	if(!chip||!chip->dev||!chip->dev->bus_registered||
	   !chip->dev->bus_instance||!core)return 0;
	mutex_lock_uninterruptible(&gpio_bus_lock);
	if(core->bus){
		mutex_unlock(&gpio_bus_lock);
		return 0;
	}
	mutex_unlock(&gpio_bus_lock);
	if(!(bus=zalloc(sizeof(*bus))))return ENOMEM;
	bus->chip=chip;
	bus->instance=chip->dev->bus_instance;
	bus->generation=1;
	if(kobject_bus_path(bus->path,sizeof(bus->path),GPIO_BUS_PATH,
	   chip->dev->id)||
	   kobject_bus_path(bus->device,sizeof(bus->device),"/kernel/device",
	   chip->dev->id)){
		free(bus);
		return ENAMETOOLONG;
	}
	if((r=gpio_chip_members_add(bus)))goto fail;
	mutex_lock_uninterruptible(&gpio_bus_lock);
	for(it=gpio_buses;it;it=it->next)if(!strcmp(it->path,bus->path)){
		mutex_unlock(&gpio_bus_lock);
		r=EEXIST;
		goto fail;
	}
	if(core->bus){
		mutex_unlock(&gpio_bus_lock);
		r=0;
		goto fail;
	}
	bus->next=gpio_buses;
	gpio_buses=bus;
	core->bus=bus;
	gpio_root_generation_add_locked();
	mutex_unlock(&gpio_bus_lock);
	gpio_root_notify(true);
	return 0;
fail:
	gpio_chip_members_remove(bus);
	free(bus);
	return r;
}

void gpio_bus_remove(gpio_chip*chip){
	struct gpio_core_data*core=gpio_chip_core(chip);
	struct gpio_bus**at,*bus;
	struct gpio_bus_session*session;
	if(!core)return;
	mutex_lock_uninterruptible(&gpio_bus_lock);
	for(at=&gpio_buses;*at&&*at!=core->bus;at=&(*at)->next);
	if(!(bus=*at)){
		mutex_unlock(&gpio_bus_lock);
		return;
	}
	*at=bus->next;
	bus->removed=true;
	core->bus=NULL;
	session=bus->sessions;
	bus->sessions=NULL;
	for(struct gpio_bus_session*it=session;it;it=it->next)it->linked=false;
	gpio_root_generation_add_locked();
	mutex_unlock(&gpio_bus_lock);
	gpio_root_notify(true);
	while(session){
		struct gpio_bus_session*next=session->next;
		gpio_bus_session_destroy(session);
		session=next;
	}
	gpio_bus_send_name(bus->changed,"Lines");
	gpio_bus_send_name(bus->changed,"Generation");
	gpio_chip_members_remove(bus);
	free(bus);
}

void gpio_bus_notify(gpio_chip*chip,unsigned offset,unsigned event){
	struct gpio_core_data*core=gpio_chip_core(chip);
	struct gpio_bus*bus;
	(void)offset;(void)event;
	if(!core)return;
	mutex_lock_uninterruptible(&gpio_bus_lock);
	bus=core->bus;
	if(bus&&!bus->removed){
		bus->generation++;
		if(!bus->generation||bus->generation>INT64_MAX)bus->generation=1;
		gpio_bus_send_name(bus->changed,"Lines");
		gpio_bus_send_name(bus->changed,"Generation");
	}
	mutex_unlock(&gpio_bus_lock);
}

void gpio_line_changed(gpio_chip*chip,unsigned offset,unsigned event){
	gpio_cdev_notify(chip,offset,event);
	gpio_bus_notify(chip,offset,event);
}

static int gpio_root_count_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	size_t count=0;
	(void)read;(void)priv;
	mutex_lock_uninterruptible(&gpio_bus_lock);
	for(struct gpio_bus*bus=gpio_buses;bus;bus=bus->next)count++;
	mutex_unlock(&gpio_bus_lock);
	ipcbus_write_int(w,count);
	return w->error;
}

static int gpio_root_generation_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	(void)read;(void)priv;
	ipcbus_write_int(w,gpio_root_generation);
	return w->error;
}

static int gpio_root_capabilities_read(ipcbus_writer*w,
	const ipcbus_kread*read,void*priv){
	static const char*const properties[]={"Count","Generation","Capabilities"};
	static const char*const methods[]={"ListPage"};
	static const char*const channels[]={"Changed"};
	(void)read;(void)priv;
	gpio_bus_write_capabilities(w,properties,ARRAY_SIZE(properties),
		NULL,0,methods,ARRAY_SIZE(methods),channels,ARRAY_SIZE(channels));
	return w->error;
}

struct gpio_root_row{
	char path[256];
	char device[256];
	uint32_t instance;
};

static void gpio_root_sort(struct gpio_root_row*rows,size_t count){
	for(size_t i=1;i<count;i++){
		struct gpio_root_row row=rows[i];
		size_t j=i;
		while(j&&strcmp(rows[j-1].path,row.path)>0){
			rows[j]=rows[j-1];
			j--;
		}
		rows[j]=row;
	}
}

static int gpio_root_list_page_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"cursor","limit"};
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view cursor=ipcbus_view_get(request,"cursor");
	struct gpio_root_row*rows;
	const char*after=NULL;
	int64_t limit=64,generation;
	uint64_t wanted=0;
	size_t count=0,n=0,first=0,written=0;
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r=0;
	(void)priv;
	if(request.at&&ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if(request.at&&(r=gpio_bus_check_keys(request,keys,ARRAY_SIZE(keys))))
		return -r;
	if(ipcbus_view_get(request,"limit").at&&
	   (r=gpio_bus_arg_int(request,"limit",1,64,&limit)))return -r;
	if(cursor.at&&!ipcbus_view_is_null(cursor)){
		static const char*const cursor_keys[]={"after","generation"};
		if(ipcbus_view_type(cursor)!=IPCBUS_TYPE_MAP)return -EINVAL;
		if((r=gpio_bus_check_keys(cursor,cursor_keys,
		   ARRAY_SIZE(cursor_keys))))return -r;
		if(!(after=gpio_bus_arg_string(cursor,"after")))return -EINVAL;
		if((r=gpio_bus_arg_int(cursor,"generation",0,INT64_MAX,
		   &generation)))return -r;
		wanted=(uint64_t)generation;
	}
	mutex_lock_uninterruptible(&gpio_bus_lock);
	generation=(int64_t)gpio_root_generation;
	for(struct gpio_bus*bus=gpio_buses;bus;bus=bus->next)count++;
	mutex_unlock(&gpio_bus_lock);
	if(cursor.at&&!ipcbus_view_is_null(cursor)&&wanted!=(uint64_t)generation)
		return -EAGAIN;
	if(!(rows=calloc(count?count:1,sizeof(*rows))))return -ENOMEM;
	mutex_lock_uninterruptible(&gpio_bus_lock);
	if(generation!=(int64_t)gpio_root_generation){
		mutex_unlock(&gpio_bus_lock);
		free(rows);
		return -EAGAIN;
	}
	n=0;
	for(struct gpio_bus*bus=gpio_buses;bus&&n<count;bus=bus->next){
		strlcpy(rows[n].path,bus->path,sizeof(rows[n].path));
		strlcpy(rows[n].device,bus->device,sizeof(rows[n].device));
		rows[n].instance=bus->instance;
		n++;
	}
	mutex_unlock(&gpio_bus_lock);
	gpio_root_sort(rows,n);
	if(after)while(first<n&&strcmp(rows[first].path,after)<=0)first++;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation);
	ipcbus_write_key(&w,"entries");ipcbus_write_array_begin(&w);
	for(size_t i=first;i<n&&written<(size_t)limit;i++,written++){
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"path");ipcbus_write_string(&w,rows[i].path);
		ipcbus_write_key(&w,"device");ipcbus_write_string(&w,rows[i].device);
		ipcbus_write_key(&w,"instance");ipcbus_write_int(&w,rows[i].instance);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);
	ipcbus_write_key(&w,"next");
	if(first+written<n&&written){
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"after");
		ipcbus_write_string(&w,rows[first+written-1].path);
		ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation);
		ipcbus_write_map_end(&w);
	}else ipcbus_write_null(&w);
	ipcbus_write_map_end(&w);
	if(!(r=w.error)&&!(r=ipcbus_writer_finish(&w,&data,&len))&&
	   len>16U*1024U)r=EMSGSIZE;
	if(!r)r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
	free(rows);
	return r?-r:(int)written;
}

static int gpio_root_init(void){
	int r=0;
	mutex_lock_uninterruptible(&gpio_root_init_lock);
	if(gpio_root_ready)goto done;
#define GPIO_ROOT_CREATE(_what,_call) do{ \
	if((r=(_call))){ \
		log_error("gpio ipcbus: %s: %s",_what,strerror(r)); \
		goto fail; \
	} \
}while(0)
	GPIO_ROOT_CREATE("Count",ipcbus_kproperty_create_lazy(GPIO_BUS_PATH,
		"Count",IPCBUS_PROP_READONLY,0444,NULL,gpio_root_count_read,NULL,
		&gpio_root_count));
	GPIO_ROOT_CREATE("Generation",ipcbus_kproperty_create_lazy(GPIO_BUS_PATH,
		"Generation",IPCBUS_PROP_READONLY,0444,NULL,
		gpio_root_generation_read,NULL,&gpio_root_generation_prop));
	GPIO_ROOT_CREATE("Capabilities",ipcbus_kproperty_create_lazy(
		GPIO_BUS_PATH,"Capabilities",IPCBUS_PROP_READONLY,0444,NULL,
		gpio_root_capabilities_read,NULL,&gpio_root_capabilities));
	GPIO_ROOT_CREATE("Changed",ipcbus_kchannel_create_mode(GPIO_BUS_PATH,
		"Changed",0444,&gpio_root_changed));
	GPIO_ROOT_CREATE("ListPage",ipcbus_kmethod_create_group(GPIO_BUS_PATH,"ListPage",0,0,0555,
		gpio_root_list_page_call,NULL,&gpio_root_list_page));
	gpio_root_ready=true;
done:
	mutex_unlock(&gpio_root_init_lock);
	return 0;
fail:
	ipcbus_kmethod_destroy(gpio_root_list_page);gpio_root_list_page=NULL;
	ipcbus_kchannel_destroy(gpio_root_changed);gpio_root_changed=NULL;
	ipcbus_kproperty_destroy(gpio_root_capabilities);
	gpio_root_capabilities=NULL;
	ipcbus_kproperty_destroy(gpio_root_generation_prop);
	gpio_root_generation_prop=NULL;
	ipcbus_kproperty_destroy(gpio_root_count);gpio_root_count=NULL;
	mutex_unlock(&gpio_root_init_lock);
#undef GPIO_ROOT_CREATE
	return r;
}
REGISTER_IPCBUS_NAMESPACE(gpio,GPIO_BUS_PATH,gpio_root_init);
