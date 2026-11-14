/* SPDX-License-Identifier: GPL-2.0-only */
#include<errno.h>
#include<kernel/bluetooth/hci_core.h>
#include<kernel/bluetooth/smp.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/ns/capable.h>
#include<kernel/radio/rfkill.h>
#include<kernel/time/timer.h>

struct hci_bus{
	ipcbus_kproperty*powered,*address,*discovering,*monitor_header,*blocked,*connectable;
	ipcbus_kproperty*device_prop,*instance_prop,*rfkill_prop;
	ipcbus_kproperty*default_address;
	ipcbus_kmethod*set_powered,*start,*stop,*set_blocked,*set_connectable;
	ipcbus_kmethod*set_public_address;
	ipcbus_kmethod*set_local_name;
	ipcbus_kchannel*found,*monitor;
};

static const uint8_t snoop_header[]={
	'b','t','s','n','o','o','p',0,0,0,0,1,0,0,3,0xea,
};

static int power_call(ipcbus_kcall*call,void*priv){
	bool powered;
	if (!ipcbus_kcall_capable(call, NS_CAP_NET_ADMIN))
		return -EACCES;
	if(!ipcbus_view_bool(ipcbus_kcall_request(call),&powered))return -EINVAL;
	return -hci_set_powered(priv,powered);
}

static int blocked_call(ipcbus_kcall*call,void*priv){
	struct hci_dev*hdev=priv;bool blocked;
	if (!ipcbus_kcall_capable(call, NS_CAP_NET_ADMIN))
		return -EACCES;
	if(!ipcbus_view_bool(ipcbus_kcall_request(call),&blocked))return -EINVAL;
	return -rfkill_set_block(&hdev->radio,blocked);
}

static int connectable_call(ipcbus_kcall*call,void*priv){
	bool enabled;
	if (!ipcbus_kcall_capable(call, NS_CAP_NET_ADMIN))
		return -EACCES;
	if(!ipcbus_view_bool(ipcbus_kcall_request(call),&enabled))return -EINVAL;
	return -hci_set_connectable(priv,enabled);
}

static int public_address_call(ipcbus_kcall*call,void*priv){
	bdaddr_t addr;
	const char*text=ipcbus_view_string(ipcbus_kcall_request(call),NULL);
	if(!str2ba(text,&addr))return -EINVAL;
	return -hci_set_public_addr(priv,&addr);
}

static int local_name_call(ipcbus_kcall*call,void*priv){
	const char*text=ipcbus_view_string(ipcbus_kcall_request(call),NULL);
	if(!text)return -EINVAL;
	return -hci_set_local_name(priv,text);
}

static int start_call(ipcbus_kcall*call,void*priv){
	if (!ipcbus_kcall_capable(call, NS_CAP_NET_ADMIN))
		return -EACCES;
	return -hci_start_discovery_sync(priv);
}

static int stop_call(ipcbus_kcall*call,void*priv){
	if (!ipcbus_kcall_capable(call, NS_CAP_NET_ADMIN))
		return -EACCES;
	return -hci_stop_discovery_sync(priv);
}

static int property(struct hci_dev*hdev,const char*name,ipcbus_writer*w,ipcbus_kproperty**out){
	const void*data;
	size_t length;
	int r=ipcbus_writer_finish(w,&data,&length);
	if(!r)r=ipcbus_kproperty_create(hdev->path,name,IPCBUS_PROP_READONLY,data,length,NULL,NULL,out);
	return r;
}

static int method(struct hci_dev*hdev,const char*name,ipcbus_kmethod_fn fn,ipcbus_kmethod**out){
	int r=ipcbus_kmethod_create_group(hdev->path,name,0,0,0700,fn,hdev,out);
	return r;
}

static int hci_device_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct hci_dev*hdev=priv;
	char path[192];
	(void)read;
	if(!hdev->dev.parent||!hdev->dev.parent->id[0]||
	   kobject_bus_path(path,sizeof(path),"/kernel/device",
	   hdev->dev.parent->id))return ipcbus_write_null(w);
	return ipcbus_write_string(w,path);
}

static int hci_instance_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct hci_dev*hdev=priv;
	(void)read;
	return ipcbus_write_int(w,hdev->instance);
}

static int hci_rfkill_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct hci_dev*hdev=priv;
	char path[RFKILL_IPCBUS_PATH_MAX];
	(void)read;
	if(rfkill_ipcbus_path(&hdev->radio,path,sizeof(path)))
		return ipcbus_write_null(w);
	return ipcbus_write_string(w,path);
}

/* True while the controller's own address is a placeholder shared by many units. */
static int hci_default_address_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct hci_dev*hdev=priv;
	(void)read;
	return ipcbus_write_bool(w,__atomic_load_n(&hdev->bdaddr_default,__ATOMIC_ACQUIRE));
}

static int link_property(struct hci_dev*hdev,const char*name,
	ipcbus_kproperty_read_fn read,ipcbus_kproperty**out){
	return ipcbus_kproperty_create_lazy(hdev->path,name,IPCBUS_PROP_READONLY,
		0444,NULL,read,hdev,out);
}

int hci_bus_register(struct hci_dev*hdev){
	struct hci_bus*bus=zalloc(sizeof(*bus));
	uint64_t buffer[16];
	ipcbus_writer w;
	int r;
	if(!bus)return ENOMEM;
	hdev->bus=bus;
	ipcbus_writer_init(&w,buffer,sizeof(buffer));
	ipcbus_write_bool(&w,false);
	if((r=property(hdev,"Powered",&w,&bus->powered)))goto fail;
	if((r=property(hdev,"Discovering",&w,&bus->discovering)))goto fail;
	if((r=property(hdev,"Blocked",&w,&bus->blocked)))goto fail;
	if((r=property(hdev,"Connectable",&w,&bus->connectable)))goto fail;
	ipcbus_writer_reset(&w);
	ipcbus_write_string(&w,"00:00:00:00:00:00");
	if((r=property(hdev,"Address",&w,&bus->address)))goto fail;
	ipcbus_writer_reset(&w);
	ipcbus_write_blob(&w,snoop_header,sizeof(snoop_header));
	if((r=property(hdev,"MonitorHeader",&w,&bus->monitor_header)))goto fail;
	if((r=link_property(hdev,"Device",hci_device_read,&bus->device_prop)))
		goto fail;
	if((r=link_property(hdev,"Instance",hci_instance_read,
	   &bus->instance_prop)))goto fail;
	if((r=link_property(hdev,"Rfkill",hci_rfkill_read,&bus->rfkill_prop)))
		goto fail;
	if((r=link_property(hdev,"DefaultAddress",hci_default_address_read,
	   &bus->default_address)))goto fail;
	if((r=ipcbus_kchannel_create(hdev->path,"DeviceFound",&bus->found)))goto fail;
	if((r=ipcbus_kchannel_create(hdev->path,"Monitor",&bus->monitor)))goto fail;
	if((r=ipcbus_kchannel_set_perm(bus->monitor,0,0,0600,NULL,0)))goto fail;
	if((r=method(hdev,"SetPowered",power_call,&bus->set_powered)))goto fail;
	if((r=method(hdev,"StartDiscovery",start_call,&bus->start)))goto fail;
	if((r=method(hdev,"StopDiscovery",stop_call,&bus->stop)))goto fail;
	if((r=method(hdev,"SetBlocked",blocked_call,&bus->set_blocked)))goto fail;
	if((r=method(hdev,"SetConnectable",connectable_call,&bus->set_connectable)))goto fail;
	if((r=method(hdev,"SetPublicAddress",public_address_call,&bus->set_public_address)))
		goto fail;
	if((r=method(hdev,"SetLocalName",local_name_call,&bus->set_local_name)))
		goto fail;
	if((r=hci_mgmt_init(hdev)))goto fail;
	ipcbus_writer_fini(&w);
	return 0;
fail:
	ipcbus_writer_fini(&w);
	hci_bus_unregister(hdev);
	return r;
}

void hci_bus_disable(struct hci_dev*hdev){
	struct hci_bus*b=hdev->bus;
	if(!b)return;
	hci_mgmt_disable(hdev);
	ipcbus_kmethod_destroy(b->set_powered);b->set_powered=NULL;
	ipcbus_kmethod_destroy(b->start);b->start=NULL;
	ipcbus_kmethod_destroy(b->stop);b->stop=NULL;
	ipcbus_kmethod_destroy(b->set_blocked);b->set_blocked=NULL;
	ipcbus_kmethod_destroy(b->set_connectable);b->set_connectable=NULL;
	ipcbus_kmethod_destroy(b->set_public_address);
	b->set_public_address=NULL;
	ipcbus_kmethod_destroy(b->set_local_name);
	b->set_local_name=NULL;
}

void hci_bus_unregister(struct hci_dev*hdev){
	struct hci_bus*b=hdev->bus;
	if(!b)return;
	hci_bus_disable(hdev);
	hci_mgmt_cleanup(hdev);
	ipcbus_kchannel_destroy(b->found);
	ipcbus_kchannel_destroy(b->monitor);
	ipcbus_kproperty_destroy(b->powered);
	ipcbus_kproperty_destroy(b->address);
	ipcbus_kproperty_destroy(b->discovering);
	ipcbus_kproperty_destroy(b->monitor_header);
	ipcbus_kproperty_destroy(b->blocked);
	ipcbus_kproperty_destroy(b->connectable);
	ipcbus_kproperty_destroy(b->device_prop);
	ipcbus_kproperty_destroy(b->instance_prop);
	ipcbus_kproperty_destroy(b->rfkill_prop);
	ipcbus_kproperty_destroy(b->default_address);
	hdev->bus=NULL;
	free(b);
}

int hci_bus_update(struct hci_dev*hdev){
	struct hci_bus*b=hdev->bus;
	if(!b)return 0;
	uint64_t buffer[5][16];
	const void*values[5];
	size_t lengths[5];
	ipcbus_writer writer;
	char address[18];
	uintn_t flags=spinlock_lock_irqsave(&hdev->lock);
	bool powered=hdev->powered,discovering=hdev->le_scanning||hdev->inquiry;
	ba2str(&hdev->bdaddr,address);
	spinlock_unlock_irqrestore(&hdev->lock,flags);
	int r=0;
	bool states[]={powered,discovering,false,hdev->blocked,hdev->connectable};
	for(unsigned i=0;i<5;i++){
		ipcbus_writer_init(&writer,buffer[i],sizeof(buffer[i]));
		if(i==2)ipcbus_write_string(&writer,address);
		else ipcbus_write_bool(&writer,states[i]);
		r=ipcbus_writer_finish(&writer,&values[i],&lengths[i]);
		ipcbus_writer_fini(&writer);
		if(r)break;
	}
	ipcbus_kproperty*props[]={b->powered,b->discovering,b->address,b->blocked,b->connectable};
	if(!r)r=ipcbus_kproperty_set_many(props,values,lengths,5);
	return r;
}

void hci_device_found(struct hci_dev*hdev,const bdaddr_t*addr,uint8_t addr_type,bool le,
	int rssi,uint32_t dev_class,const uint8_t*data,unsigned length){
	if(!hdev->bus)return;
	ipcbus_writer w;
	const void*value;
	size_t size;
	char address[18];
	ba2str(addr,address);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"Address");ipcbus_write_string(&w,address);
	ipcbus_write_key(&w,"AddressType");ipcbus_write_int(&w,addr_type);
	ipcbus_write_key(&w,"Transport");ipcbus_write_string(&w,le?"le":"bredr");
	ipcbus_write_key(&w,"RSSI");ipcbus_write_int(&w,rssi);
	ipcbus_write_key(&w,"Class");ipcbus_write_int(&w,dev_class);
	ipcbus_write_key(&w,"Data");ipcbus_write_blob(&w,data,length);
	ipcbus_write_key(&w,"Sequence");ipcbus_write_int(&w,++hdev->found_seq);
	ipcbus_write_map_end(&w);
	if(!ipcbus_writer_finish(&w,&value,&size))ipcbus_kchannel_send(hdev->bus->found,value,size);
	ipcbus_writer_fini(&w);
}

static void put_be32(uint8_t*p,uint32_t value){
	p[0]=value>>24;p[1]=value>>16;p[2]=value>>8;p[3]=value;
}

void hci_monitor_packet(struct hci_dev*hdev,const struct sk_buff*skb,bool incoming){
	if(!hdev->bus)return;
	unsigned length=skb->len+1;
	uint8_t*record=malloc(24U+length);
	int r=ENOMEM;
	if(record){
		timespec now={0};
		kernel_clock_gettime(CLOCK_REALTIME,&now);
		uint64_t stamp=UINT64_C(0x00dcddb30f2f8000)+(uint64_t)now.tv_sec*1000000U+now.tv_nsec/1000U;
		uint8_t type=hci_skb_pkt_type(skb);
		put_be32(record,length);
		put_be32(record+4,length);
		put_be32(record+8,(incoming?1U:0U)|((type==HCI_COMMAND_PKT||type==HCI_EVENT_PKT)?2U:0U));
		put_be32(record+12,__atomic_load_n(&hdev->monitor_drops,__ATOMIC_RELAXED));
		put_be32(record+16,stamp>>32);
		put_be32(record+20,stamp);
		record[24]=type;
		memcpy(record+25,skb->data,skb->len);
		ipcbus_writer w;
		const void*value;
		size_t size;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_blob(&w,record,24U+length);
		if(!(r=ipcbus_writer_finish(&w,&value,&size)))r=ipcbus_kchannel_send(hdev->bus->monitor,value,size);
		ipcbus_writer_fini(&w);
		free(record);
	}
	if(r)__atomic_add_fetch(&hdev->monitor_drops,1,__ATOMIC_RELAXED);
}
