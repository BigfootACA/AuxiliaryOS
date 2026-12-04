/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "net-bus-expiry-test"
#include<defines.h>
#include<kernel/core/log.h>
#include<kernel/net/ipv4.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>
#include<netinet/in.h>
#include"network-bus.h"

static int expiry_call(ipcbus_kconn*c,const char*path,const char*name,
	ipcbus_writer*w,void*reply,size_t cap,size_t*len){
	const void*request;
	size_t length;
	int status=0,r=ipcbus_writer_finish(w,&request,&length);
	if(!r)r=ipcbus_kconn_call(c,path,name,request,length,reply,cap,len,&status,1000);
	ipcbus_writer_fini(w);
	return r?r:status<0?-status:status;
}

static int expiry_apply(ipcbus_kconn*c,net_device*dev,const char*path,
	const char*owner,uint64_t valid){
	ipcbus_writer w;
	uint64_t reply[16];
	size_t len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"owner");ipcbus_write_string(&w,owner);
	ipcbus_write_key(&w,"expected_generation");
	ipcbus_write_int(&w,__atomic_load_n(&net_bus_generation,__ATOMIC_ACQUIRE));
	ipcbus_write_key(&w,"kernel");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"ifindex");ipcbus_write_int(&w,dev->ifindex);
	ipcbus_write_key(&w,"incarnation");ipcbus_write_int(&w,dev->incarnation);
	ipcbus_write_map_end(&w);
	ipcbus_write_key(&w,"addresses");ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"family");ipcbus_write_int(&w,4);
	ipcbus_write_key(&w,"address");ipcbus_write_string(&w,"192.0.2.10");
	ipcbus_write_key(&w,"prefix");ipcbus_write_int(&w,24);
	ipcbus_write_key(&w,"valid_until_ms");ipcbus_write_int(&w,valid);
	ipcbus_write_map_end(&w);ipcbus_write_array_end(&w);
	ipcbus_write_key(&w,"routes");ipcbus_write_array_begin(&w);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"family");ipcbus_write_int(&w,4);
	ipcbus_write_key(&w,"metric");ipcbus_write_int(&w,0);
	ipcbus_write_key(&w,"destination");ipcbus_write_string(&w,"198.51.100.0/24");
	ipcbus_write_key(&w,"valid_until_ms");ipcbus_write_int(&w,valid);
	ipcbus_write_map_end(&w);ipcbus_write_array_end(&w);
	ipcbus_write_map_end(&w);
	return expiry_call(c,path,"Apply",&w,reply,sizeof(reply),&len);
}

static unsigned expiry_resources(net_device*dev){
	ipv4_address_info address;
	ipv4_route_info routes[16];
	size_t count=0;
	unsigned found=!ipv4_address_get_exact(dev,htonl(0xc000020a),&address)?1:0;
	if(!ipv4_route_snapshot(routes,ARRAY_SIZE(routes),&count,NULL))
		for(size_t i=0;i<count;i++)
			if(routes[i].ifindex==dev->ifindex&&routes[i].destination==htonl(0xc6336400))
				found|=2;
	return found;
}

static int net_bus_expiry_selftest(void){
	ipcbus_kconn*c=NULL;
	ipcbus_writer w;
	net_device*dev=NULL;
	uint64_t reply[32],now;
	size_t len;
	char owner[41],path[IPCBUS_PATH_MAX]={0};
	const char*token;
	unsigned failures=0;
	int r=ipcbus_kconn_create(65536,&c);
	if(r)return r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"label");ipcbus_write_string(&w,"expiry-selftest");
	ipcbus_write_map_end(&w);
	r=expiry_call(c,NET_BUS_PATH,"AcquireOwner",&w,reply,sizeof(reply),&len);
	if(r)goto out;
	token=ipcbus_view_string(ipcbus_view_get(ipcbus_view_root(reply,len,NULL),"owner"),NULL);
	if(!token){r=EINVAL;goto out;}
	strlcpy(owner,token,sizeof(owner));
	dev=netdev_get_loopback();
	if(!dev){r=ENODEV;goto out;}
	mutex_lock_uninterruptible(&net_bus_lock);
	for(struct net_bus_link*l=net_bus_links;l;l=l->next)
		if(l->dev==dev){strlcpy(path,l->path,sizeof(path));break;}
	mutex_unlock(&net_bus_lock);
	if(!path[0]){r=ENODEV;goto out;}
	#define check_expiry(expr,desc) do{ \
		if(!(expr)){log_error("FAIL: %s",desc);failures++;} \
	}while(0)
	if((r=expiry_apply(c,dev,path,owner,0)))goto out;
	check_expiry(!net_bus_expiry_pending(),"infinite IPCBUS resources leave expiry work idle");
	task_msleep(1100);
	check_expiry(expiry_resources(dev)==3,"infinite IPCBUS resources survive an expiry interval");
	for(unsigned i=0;i<2;i++){
		if(!net_bus_boot_time_ms(&now)){r=EIO;goto out;}
		if((r=expiry_apply(c,dev,path,owner,now+200)))goto out;
		check_expiry(expiry_resources(dev)==3&&net_bus_expiry_pending(),
			"finite IPCBUS Apply arms address and route expiration");
		for(unsigned j=0;j<100&&expiry_resources(dev);j++)task_msleep(10);
		check_expiry(!expiry_resources(dev),"finite IPCBUS address and route expire");
		check_expiry(!net_bus_expiry_pending(),"IPCBUS expiry returns to idle after finite resources");
	}
	#undef check_expiry
out:
	if(dev)netdev_put(dev);
	ipcbus_kconn_destroy(c);
	return r?r:failures?EIO:0;
}

REGISTER_DRIVER_SELFTEST(net_bus_expiry,"net-bus-expiry","Network IPCBUS expiry self test",
	net_bus_expiry_selftest,SELFTEST_EXPLICIT);
