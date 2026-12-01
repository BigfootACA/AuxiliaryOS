/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<unistd.h>
#include"../netd/netd.h"
#include"tests.h"

static int read_carrier(int bus,const char*path,bool*carrier){
	ipcbus_result result={0};
	cJSON*value=NULL,*item;
	int r=0;
	if(ipcbus_read_property(bus,path,"State",&result)<0)r=errno;
	else if(result.status<0)r=-result.status;
	else if(net_bus_to_json(result.value,&value))r=ENOMEM;
	else{
		item=cJSON_GetObjectItemCaseSensitive(value,"carrier");
		if(!cJSON_IsBool(item))r=EINVAL;
		else *carrier=cJSON_IsTrue(item);
	}
	cJSON_Delete(value);
	ipcbus_result_release(bus,&result);
	return r;
}

static unsigned events;
static void link_event(int bus,int sub,const ipcbus_message*message,void*data){
	(void)bus;(void)sub;(void)data;
	if(message->type==IPCBUS_MSG_EVENT)events++;
}
static bool snapshot_requested(netd*n){
	for(unsigned tries=0;!n->resnapshot_deadline&&tries<5;tries++)
		if(ipcbus_poll(n->bus,50)<0)break;
	return n->resnapshot_deadline!=0;
}

static int test_channel_replacement(void){
	static netd n;
	struct test_result result={0};
	const char*path="/test/netd-kernel-channel";
	char link_path[NETD_PATH_MAX];
	bool expected=false,actual=false;
	int channel;
	memset(&n,0,sizeof(n));
	n.kernel_sub=-1;
	if((n.bus=ipcbus_create())<0)return 1;
	channel=ipcbus_create_channel(n.bus,path,"Events");
	if(channel<0||netd_subscribe_kernel(&n,path)||netd_snapshot(&n)||!n.nlinks){
		test_check(&result,false,"prepare kernel event channel and snapshot");
		goto done;
	}
	netd_link*link=&n.links[0];
	snprintf(link_path,sizeof(link_path),NETD_BUS_PATH"/Links/%s",link->id);
	expected=link->carrier;
	(void)ipcbus_poll(n.bus,0);
	n.resnapshot_deadline=0;
	ipcbus_close(channel);
	test_check(&result,snapshot_requested(&n),"resnapshot when kernel Events disappears");
	if(netd_subscribe_kernel(&n,path)){
		test_check(&result,false,"restore kernel event subscription");
		goto done;
	}
	n.resnapshot_deadline=0;
	link->carrier=!expected;
	test_check(&result,!netd_link_test_publish_state(&n,link)&&
		!read_carrier(n.bus,link_path,&actual)&&actual!=expected,
		"expose stale carrier while kernel Events is absent");
	channel=ipcbus_create_channel(n.bus,path,"Events");
	test_check(&result,channel>=0&&snapshot_requested(&n)&&!netd_snapshot(&n)&&
		!read_carrier(n.bus,link_path,&actual)&&actual==expected,
		"recover carrier State when kernel Events returns without a data event");
	n.resnapshot_deadline=0;
	test_check(&result,channel>=0&&!ipcbus_send_channel(channel,NULL)&&snapshot_requested(&n),
		"receive subsequent events on the replacement channel");
done:
	for(size_t index=0;index<n.nlinks;index++){
		cJSON_Delete(n.links[index].addresses);cJSON_Delete(n.links[index].routes);
		cJSON_Delete(n.links[index].neighbours);cJSON_Delete(n.links[index].ra_dns);
	}
	ipcbus_destroy(n.bus);
	return (int)result.failed;
}

static int test_link_object_retry(void){
	static netd n;
	netd_link link={0};
	struct test_result result={0};
	int collection=-1;
	memset(&n,0,sizeof(n));
	link.info_prop=link.state_prop=link.events=-1;
	link.set_link=link.neighbours_call=link.set_neighbour=-1;
	link.delete_neighbour=-1;
	strlcpy(link.id,"retry_1",sizeof(link.id));
	strlcpy(link.name,"eth0",sizeof(link.name));
	strlcpy(link.kind,"ethernet",sizeof(link.kind));
	link.admin_up=true;link.carrier=true;link.mtu=1500;
	n.bus=ipcbus_create();
	test_check(&result,n.bus>=0,"create a bus for link object retry");
	if(n.bus<0)return (int)result.failed;
	collection=ipcbus_create_channel(n.bus,NETD_BUS_PATH,"Links");
	test_check(&result,collection>=0,"create a link collection for object retry");
	netd_link_test_fail_state_create(true);
	test_check(&result,netd_link_create_objects(&n,&link)==EIO&&
		link.info_prop<0&&link.state_prop<0&&link.events<0&&
		link.set_link<0&&link.neighbours_call<0&&link.set_neighbour<0&&
		link.delete_neighbour<0,
		"roll back every link object after a partial creation failure");
	netd_link_test_fail_state_create(false);
	test_check(&result,netd_link_create_objects(&n,&link)==0&&
		link.info_prop>=0&&link.state_prop>=0&&link.events>=0&&
		link.set_link>=0&&link.neighbours_call>=0&&link.set_neighbour>=0&&
		link.delete_neighbour>=0,
		"rebuild all link objects on the next snapshot");
	if(link.set_link>=0)close(link.set_link);
	if(link.neighbours_call>=0)close(link.neighbours_call);
	if(link.set_neighbour>=0)close(link.set_neighbour);
	if(link.delete_neighbour>=0)close(link.delete_neighbour);
	if(link.info_prop>=0)close(link.info_prop);
	if(link.state_prop>=0)close(link.state_prop);
	if(link.events>=0)close(link.events);
	if(collection>=0)close(collection);
	ipcbus_destroy(n.bus);
	return (int)result.failed;
}

/* One kernel link entry as the snapshot lists it. */
static bool kernel_link(ipcbus_writer*w,const char*id,const char*name,int64_t ifindex){
	const void*data=NULL;
	size_t length=0;
	ipcbus_writer_init(w,NULL,0);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"info");ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"id");ipcbus_write_string(w,id);
	ipcbus_write_key(w,"name");ipcbus_write_string(w,name);
	ipcbus_write_key(w,"kind");ipcbus_write_string(w,"ethernet");
	ipcbus_write_key(w,"kernel");ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"ifindex");ipcbus_write_int(w,ifindex);
	ipcbus_write_key(w,"incarnation");ipcbus_write_int(w,1);
	ipcbus_write_map_end(w);
	ipcbus_write_map_end(w);
	ipcbus_write_key(w,"state");ipcbus_write_map_begin(w);ipcbus_write_map_end(w);
	ipcbus_write_map_end(w);
	return !ipcbus_writer_finish(w,&data,&length);
}

/* The kernel reports a wireless link as ethernet; a radio on it keeps it wifi. */
static int test_link_radio_kind(void){
	static netd n;
	struct test_result r={0};
	ipcbus_writer w;
	memset(&n,0,sizeof(n));
	n.wifi[0].present=true;
	strlcpy(n.wifi[0].link,"l-wlan",sizeof(n.wifi[0].link));
	n.nwifi=1;
	test_check(&r,kernel_link(&w,"l-wlan","wlan0",3)&&
		!netd_link_test_parse(&n,ipcbus_view_root(w.buf,w.len,NULL))&&
		n.nlinks==1&&!strcmp(n.links[0].kind,"wifi"),
		"a link a radio drives stays wifi when the kernel says ethernet");
	ipcbus_writer_fini(&w);
	test_check(&r,kernel_link(&w,"l-eth","eth0",4)&&
		!netd_link_test_parse(&n,ipcbus_view_root(w.buf,w.len,NULL))&&
		n.nlinks==2&&!strcmp(n.links[1].kind,"ethernet"),
		"a link without a radio keeps the kernel's kind");
	ipcbus_writer_fini(&w);
	return (int)r.failed;
}

static bool read_kind(int bus,const char*path,const char*name,char*kind,size_t size){
	ipcbus_result result={0};
	const char*value;
	bool ok;
	if(ipcbus_read_property(bus,path,name,&result)<0)return false;
	value=result.status>=0?ipcbus_view_string(ipcbus_view_get(result.value,"kind"),NULL):NULL;
	ok=value&&strlcpy(kind,value,size)<size;
	ipcbus_result_release(bus,&result);
	return ok;
}

/* A radio found after its link was published turns Info and State to wifi. */
static int test_link_kind_published(void){
	static netd n;
	netd_link link={0};
	struct test_result r={0};
	char path[NETD_PATH_MAX],info[16]="",state[16]="";
	int collection=-1;
	memset(&n,0,sizeof(n));
	link.info_prop=link.state_prop=link.events=-1;
	link.set_link=link.neighbours_call=link.set_neighbour=-1;
	link.delete_neighbour=-1;
	strlcpy(link.id,"kind_1",sizeof(link.id));
	strlcpy(link.name,"wlan0",sizeof(link.name));
	strlcpy(link.kind,"ethernet",sizeof(link.kind));
	n.bus=ipcbus_create();
	if(n.bus>=0)collection=ipcbus_create_channel(n.bus,NETD_BUS_PATH,"Links");
	test_check(&r,n.bus>=0&&collection>=0&&!netd_link_create_objects(&n,&link),
		"publish a link the kernel calls ethernet");
	snprintf(path,sizeof(path),NETD_BUS_PATH"/Links/%s",link.id);
	netd_link_test_fail_state_writes(true);
	test_check(&r,netd_link_set_kind(&n,&link,"wifi")==EIO&&!strcmp(link.kind,"ethernet"),
		"a failed republish keeps the old kind so the next probe retries");
	netd_link_test_fail_state_writes(false);
	test_check(&r,!netd_link_set_kind(&n,&link,"wifi")&&
		read_kind(n.bus,path,"Info",info,sizeof(info))&&!strcmp(info,"wifi")&&
		read_kind(n.bus,path,"State",state,sizeof(state))&&!strcmp(state,"wifi"),
		"a radio found later republishes the link as wifi");
	if(link.set_link>=0)close(link.set_link);
	if(link.neighbours_call>=0)close(link.neighbours_call);
	if(link.set_neighbour>=0)close(link.set_neighbour);
	if(link.delete_neighbour>=0)close(link.delete_neighbour);
	if(link.info_prop>=0)close(link.info_prop);
	if(link.state_prop>=0)close(link.state_prop);
	if(link.events>=0)close(link.events);
	if(collection>=0)close(collection);
	if(n.bus>=0)ipcbus_destroy(n.bus);
	return (int)r.failed;
}

int test_link(void){
	static netd n;
	netd_link link={0};
	struct test_result r={0};
	cJSON*empty=NULL;
	const char*path="/test/netd-link-state";
	bool carrier=false;
	int bus=-1,prop=-1,subscription=-1;
	memset(&n,0,sizeof(n));
	strlcpy(n.epoch,"0123456789abcdef0123456789abcdef",sizeof(n.epoch));
	n.generation=7;
	link.info_prop=link.state_prop=link.events=-1;
	link.set_link=link.neighbours_call=link.set_neighbour=-1;
	link.delete_neighbour=-1;
	strlcpy(link.id,"l1_1",sizeof(link.id));
	strlcpy(link.name,"eth0",sizeof(link.name));
	strlcpy(link.kind,"ethernet",sizeof(link.kind));
	link.admin_up=true;
	link.carrier=true;
	link.mtu=1500;
	bus=ipcbus_create();
	test_check(&r,bus>=0,"create a bus for link state publication");
	if(bus>=0)empty=cJSON_CreateObject();
	if(empty){
		prop=net_bus_property(bus,path,"State",empty);
		cJSON_Delete(empty);
	}
	test_check(&r,prop>=0,"create the link State property");
	if(bus>=0){
		link.events=ipcbus_create_channel(bus,path,"Events");
		subscription=ipcbus_subscribe(bus,path,"Events",link_event,NULL);
	}
	test_check(&r,link.events>=0&&subscription>=0,
		"subscribe to link State events");
	if(prop>=0){
		link.state_prop=prop;
		test_check(&r,netd_link_test_publish_state(&n,&link)==0&&
			read_carrier(bus,path,&carrier)==0&&carrier,
			"publish the initial link State");
		for(unsigned tries=0;!events&&tries<20;tries++)
			if(ipcbus_poll(bus,100)<0)break;
		test_check(&r,events==1,"publish the link State event");
		netd_link_test_fail_state_writes(true);
		link.carrier=false;
		test_check(&r,netd_link_test_publish_state(&n,&link)==EIO,
			"report a failed link State write");
		carrier=true;
		test_check(&r,read_carrier(bus,path,&carrier)==0&&carrier,
			"keep the last complete State when a write fails");
		netd_link_test_fail_state_writes(false);
		test_check(&r,netd_link_test_publish_state(&n,&link)==0&&
			read_carrier(bus,path,&carrier)==0&&!carrier,
			"publish the recovered link State");
	}
	netd_link_test_fail_state_writes(false);
	if(subscription>=0)ipcbus_close(subscription);
	if(link.events>=0)close(link.events);
	if(prop>=0)close(prop);
	if(bus>=0)ipcbus_destroy(bus);
	return (int)r.failed+test_channel_replacement()+test_link_object_retry()+test_link_radio_kind()+
		test_link_kind_published();
}
