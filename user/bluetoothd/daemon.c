/* SPDX-License-Identifier: GPL-2.0-only */
#include"bluetoothd.h"
#include<pkgd/builtin.h>
#include<aux-log.h>
#include<conf.h>
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/utsname.h>
#include<time.h>
#include<unistd.h>

struct adapter{char path[64],address[18];bool powered,blocked,connectable;};
struct device_state{
	char adapter[64],address[18],identity[18],prompt[24];
	unsigned type,identity_type,handle,value;
	uint64_t connection;
	bool le,connected,paired,ready,wanted;
	time_t retry;
};
struct manager;
struct proxy_method{struct manager*manager;const char*name;};
struct manager{
	int bus,client,state,events;
	int storage_error;
	time_t storage_retry;
	bool persistence_warned;
	struct bt_store store;
	struct adapter adapters[BLUETOOTH_ADAPTERS];unsigned adapters_count;
	struct device_state devices[BLUETOOTH_DEVICES];unsigned devices_count;
	struct proxy_method methods[10];
};
static volatile sig_atomic_t stopping;
static void stop(int signal){(void)signal;stopping=1;}

static void memory_only(struct manager*m,int error){
	m->store.secret=false;m->storage_error=error?:ENOKEY;
	if(!m->persistence_warned){
		if(m->storage_error==ENOKEY)
			aux_log(AUX_LOG_WARN,"bluetoothd","secret backend is not open; bonds stay in memory until persistence is available");
		else aux_log(AUX_LOG_ERR,"bluetoothd","secret store unavailable: %s; bonds stay in memory",strerror(m->storage_error));
		m->persistence_warned=true;
	}
}

static void defer_store(struct manager*m){
	bt_store_close(&m->store);
	m->store.secret=false;
	m->storage_error=ENOKEY;
	m->storage_retry=0;
}

static const char*string(ipcbus_view v,const char*key){return ipcbus_view_string(ipcbus_view_get(v,key),NULL);}
static unsigned integer(ipcbus_view v,const char*key){int64_t n=0;ipcbus_view_int(ipcbus_view_get(v,key),&n);return n<0||n>UINT_MAX?0:n;}
static bool boolean(ipcbus_view v,const char*key){bool b=false;ipcbus_view_bool(ipcbus_view_get(v,key),&b);return b;}

static bool adapter_path(const char*path){
	const char*prefix="/kernel/bluetooth/hci";
	if(!path||strncmp(path,prefix,strlen(prefix)))return false;
	const char*p=path+strlen(prefix);
	if(!*p)return false;
	while(*p){if(*p<'0'||*p>'9')return false;p++;}
	return (size_t)(p-path)<64;
}

static int kernel_call(struct manager*m,const char*path,const char*method,ipcbus_writer*w){
	ipcbus_result result={.timeout_ms=5000};
	int r=ipcbus_call_method_writer(m->client,path,method,w,&result);
	if(r<0)return -1;
	int status=result.status;ipcbus_result_release(m->client,&result);
	if(status){errno=status<0?-status:status;return -1;}
	return 0;
}

static void publish(struct manager*m){
	ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"StoreError");ipcbus_write_int(&w,m->storage_error);
	ipcbus_write_key(&w,"Adapters");ipcbus_write_array_begin(&w);
	for(unsigned i=0;i<m->adapters_count;i++){
		struct adapter*a=&m->adapters[i];
		const char*names[]={"Powered","Blocked","Connectable"};
		bool*values[]={&a->powered,&a->blocked,&a->connectable};
		for(unsigned n=0;n<3;n++){
			ipcbus_result reply={.timeout_ms=1000};
			if(!ipcbus_read_property(m->client,a->path,names[n],&reply)){
				ipcbus_view_bool(reply.value,values[n]);ipcbus_result_release(m->client,&reply);
			}
		}
		ipcbus_write_map_begin(&w);ipcbus_write_key(&w,"Path");ipcbus_write_string(&w,m->adapters[i].path);
		ipcbus_write_key(&w,"Address");ipcbus_write_string(&w,a->address);
		ipcbus_write_key(&w,"Powered");ipcbus_write_bool(&w,m->adapters[i].powered);
		ipcbus_write_key(&w,"Blocked");ipcbus_write_bool(&w,m->adapters[i].blocked);
		ipcbus_write_key(&w,"Connectable");ipcbus_write_bool(&w,m->adapters[i].connectable);ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);ipcbus_write_key(&w,"Devices");ipcbus_write_array_begin(&w);
	for(unsigned i=0;i<m->devices_count;i++){
		struct device_state*d=&m->devices[i];
		ipcbus_write_map_begin(&w);ipcbus_write_key(&w,"Adapter");ipcbus_write_string(&w,d->adapter);
		ipcbus_write_key(&w,"Address");ipcbus_write_string(&w,d->address);
		ipcbus_write_key(&w,"Identity");ipcbus_write_string(&w,d->identity);
		ipcbus_write_key(&w,"LE");ipcbus_write_bool(&w,d->le);
		ipcbus_write_key(&w,"AddressType");ipcbus_write_int(&w,d->type);
		ipcbus_write_key(&w,"IdentityAddressType");ipcbus_write_int(&w,d->identity_type);
		ipcbus_write_key(&w,"Prompt");ipcbus_write_string(&w,d->prompt);
		ipcbus_write_key(&w,"Value");ipcbus_write_int(&w,d->value);
		ipcbus_write_key(&w,"Handle");ipcbus_write_int(&w,d->handle);
		ipcbus_write_key(&w,"Connection");ipcbus_write_int(&w,d->connection);
		ipcbus_write_key(&w,"Connected");ipcbus_write_bool(&w,d->connected);
		ipcbus_write_key(&w,"Paired");ipcbus_write_bool(&w,d->paired);
		ipcbus_write_key(&w,"Ready");ipcbus_write_bool(&w,d->ready);ipcbus_write_map_end(&w);
	}
	ipcbus_write_array_end(&w);ipcbus_write_map_end(&w);
	ipcbus_property_set_writer(m->state,&w);ipcbus_writer_fini(&w);
}

static bool bonded(struct manager*m,struct device_state*d){
	const char*local=NULL;
	for(unsigned i=0;i<m->adapters_count;i++)if(!strcmp(m->adapters[i].path,d->adapter))local=m->adapters[i].address;
	if(!local)return false;
	for(unsigned i=0;i<m->store.count;i++){
		const ipcbus_value*k=m->store.keys[i];
		const char*address=ipcbus_value_as_string(ipcbus_value_get(k,"Address"),NULL);bool le=false;
		ipcbus_value_as_bool(ipcbus_value_get(k,"LE"),&le);
		const char*adapter=ipcbus_value_as_string(ipcbus_value_get(k,"AdapterAddress"),NULL);
		int64_t type=0;if(le)ipcbus_value_as_int(ipcbus_value_get(k,"AddressType"),&type);
		if(address&&adapter&&!strcasecmp(address,d->identity)&&le==d->le&&(!le||type==d->identity_type)&&!strcasecmp(local,adapter))return true;
	}
	return false;
}

static void link_call(struct manager*m,struct device_state*d,const char*method){
	ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"Handle");ipcbus_write_int(&w,d->handle);
	ipcbus_write_key(&w,"Connection");ipcbus_write_int(&w,d->connection);
	ipcbus_write_key(&w,"MITM");ipcbus_write_bool(&w,false);ipcbus_write_map_end(&w);
	if(kernel_call(m,d->adapter,method,&w)<0&&errno!=EALREADY)fprintf(stderr,"bluetoothd: %s: %s\n",method,strerror(errno));
	ipcbus_writer_fini(&w);
}

static void load_keys(struct manager*m,const char*path){
	const char*local=NULL;
	for(unsigned i=0;i<m->adapters_count;i++)if(!strcmp(m->adapters[i].path,path))local=m->adapters[i].address;
	if(!local)return;
	for(unsigned i=0;i<m->store.count;i++){
		const char*adapter=ipcbus_value_as_string(ipcbus_value_get(m->store.keys[i],"AdapterAddress"),NULL);
		if(!adapter||strcmp(adapter,local))continue;
		bool le=false;ipcbus_value_as_bool(ipcbus_value_get(m->store.keys[i],"LE"),&le);
		ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_value_write(m->store.keys[i],&w);
		if(kernel_call(m,path,le?"LoadLTKs":"LoadLinkKeys",&w)<0)fprintf(stderr,"bluetoothd: load key: %s\n",strerror(errno));
		ipcbus_writer_fini(&w);
	}
}

static void scan_adapter(struct manager*m,const char*path){
	ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_write_null(&w);
	if(kernel_call(m,path,"StartDiscovery",&w)<0&&errno!=EALREADY)fprintf(stderr,"bluetoothd: discovery: %s\n",strerror(errno));
	ipcbus_writer_fini(&w);
}

/* Gives a controller on its shared placeholder address the unit's own one. */
static void public_address(struct manager*m,const char*path){
	ipcbus_result result={0};
	bool placeholder=false;
	char address[18];
	if(ipcbus_read_property(m->client,path,"DefaultAddress",&result))return;
	ipcbus_view_bool(result.value,&placeholder);
	ipcbus_result_release(m->client,&result);
	if(!placeholder)return;
	if(!bt_vendor_address(address)){
		fprintf(stderr,"bluetoothd: %s: no factory address, keeping the placeholder\n",path);
		return;
	}
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_string(&w,address);
	if(kernel_call(m,path,"SetPublicAddress",&w)<0)
		fprintf(stderr,"bluetoothd: %s: set public address: %s\n",path,strerror(errno));
	ipcbus_writer_fini(&w);
}

/* Peers see the unit by its host name, as BlueZ names a controller. */
static void local_name(struct manager*m,const char*path){
	struct utsname identity;
	ipcbus_writer w;
	if(uname(&identity)<0||!identity.nodename[0])return;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_string(&w,identity.nodename);
	if(kernel_call(m,path,"SetLocalName",&w)<0)
		fprintf(stderr,"bluetoothd: %s: set local name: %s\n",path,strerror(errno));
	ipcbus_writer_fini(&w);
}

static void add_adapter(struct manager*m,const char*path){
	if(!adapter_path(path))return;
	for(unsigned i=0;i<m->adapters_count;i++)if(!strcmp(path,m->adapters[i].path))return;
	if(m->adapters_count==BLUETOOTH_ADAPTERS)return;
	struct adapter*a=&m->adapters[m->adapters_count++];strlcpy(a->path,path,sizeof(a->path));
	ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_write_bool(&w,true);
	a->powered=kernel_call(m,path,"SetPowered",&w)==0;ipcbus_writer_fini(&w);
	if(a->powered)public_address(m,path);
	local_name(m,path);
	ipcbus_result address={0};
	if(!ipcbus_read_property(m->client,path,"Address",&address)){
		const char*text=ipcbus_view_string(address.value,NULL);if(text)strlcpy(a->address,text,sizeof(a->address));
		ipcbus_result_release(m->client,&address);
	}
	load_keys(m,path);
	bool privacy=false;
	for(unsigned i=0;i<m->store.count&&m->devices_count<BLUETOOTH_DEVICES;i++){
		const ipcbus_value*k=m->store.keys[i];
		const char*adapter=ipcbus_value_as_string(ipcbus_value_get(k,"AdapterAddress"),NULL);
		if(!adapter||strcmp(adapter,a->address))continue;
		struct device_state*d=&m->devices[m->devices_count++];
		const char*addr=ipcbus_value_as_string(ipcbus_value_get(k,"Address"),NULL);
		strlcpy(d->address,addr,sizeof(d->address));strlcpy(d->adapter,path,sizeof(d->adapter));
		strlcpy(d->identity,addr,sizeof(d->identity));
		ipcbus_value_as_bool(ipcbus_value_get(k,"LE"),&d->le);int64_t type=0;
		ipcbus_value_as_int(ipcbus_value_get(k,"AddressType"),&type);d->type=d->identity_type=type;d->paired=d->wanted=true;d->retry=time(NULL)+2;
		size_t size=0;ipcbus_value_as_blob(ipcbus_value_get(k,"IRK"),&size);if(d->le&&size==16)privacy=true;
	}
	if(privacy&&a->powered)scan_adapter(m,path);
	publish(m);
}

static void scan_adapters(struct manager*m){
	ipcbus_result result={0};
	if(ipcbus_list(m->client,"/kernel/bluetooth",&result)<0)return;
	for(size_t i=0;i<ipcbus_view_count(result.value);i++){
		ipcbus_view item=ipcbus_view_at(result.value,i);
		const char*path=string(item,"path"),*name=string(item,"name");
		if(name&&!strcmp(name,"SetPowered"))add_adapter(m,path);
	}
	ipcbus_result_release(m->client,&result);
}

static struct device_state*find_device(struct manager*m,const char*path,ipcbus_view event){
	const char*addr=string(event,"Address");
	if(!addr||strlen(addr)!=17)return NULL;
	bool le=boolean(event,"LE");
	const char*transport=string(event,"Transport");if(transport)le=!strcmp(transport,"le");
	unsigned type=le?integer(event,"AddressType"):0,identity_type=type;
	char identity[18];strlcpy(identity,addr,sizeof(identity));
	if(le&&integer(event,"AddressType")==1){
		ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"Address");ipcbus_write_string(&w,addr);ipcbus_write_key(&w,"AddressType");ipcbus_write_int(&w,1);
		ipcbus_write_key(&w,"LE");ipcbus_write_bool(&w,true);ipcbus_write_map_end(&w);
		ipcbus_result result={.timeout_ms=5000};
		if(!ipcbus_call_method_writer(m->client,path,"ResolveAddress",&w,&result)){
			const char*resolved=string(result.value,"Address");
			if(!result.status&&resolved){strlcpy(identity,resolved,sizeof(identity));identity_type=integer(result.value,"AddressType");}
			ipcbus_result_release(m->client,&result);
		}
		ipcbus_writer_fini(&w);
	}
	for(unsigned i=0;i<m->devices_count;i++)if(m->devices[i].le==le&&!strcmp(m->devices[i].adapter,path)&&
		((m->devices[i].type==type&&!strcasecmp(m->devices[i].address,addr))||
		 (m->devices[i].identity_type==identity_type&&!strcasecmp(m->devices[i].identity,identity)))){
		struct device_state*d=&m->devices[i];
		int64_t connection=0;if(ipcbus_view_int(ipcbus_view_get(event,"Connection"),&connection)&&connection>0)d->connection=connection;
		strlcpy(d->identity,identity,sizeof(d->identity));strlcpy(d->address,addr,sizeof(d->address));d->type=type;d->identity_type=identity_type;
		d->paired=bonded(m,d);return d;
	}
	if(m->devices_count==BLUETOOTH_DEVICES)return NULL;
	struct device_state*d=&m->devices[m->devices_count++];
	int64_t connection=0;if(ipcbus_view_int(ipcbus_view_get(event,"Connection"),&connection)&&connection>0)d->connection=connection;
	strlcpy(d->adapter,path,sizeof(d->adapter));strlcpy(d->address,addr,sizeof(d->address));strlcpy(d->identity,identity,sizeof(d->identity));d->le=le;
	d->type=type;d->identity_type=identity_type;d->paired=bonded(m,d);return d;
}

static void resync(struct manager*m){
	for(unsigned i=0;i<m->adapters_count;i++){
		const char*path=m->adapters[i].path;
		ipcbus_result result={.timeout_ms=5000};
		if(ipcbus_call_method(m->client,path,"GetConnections",NULL,&result)<0)continue;
		if(!result.status){
			for(unsigned n=0;n<m->devices_count;n++)if(!strcmp(m->devices[n].adapter,path))m->devices[n].connected=m->devices[n].ready=false;
			for(size_t n=0;n<ipcbus_view_count(result.value);n++){
				ipcbus_view item=ipcbus_view_at(result.value,n);
				struct device_state*d=find_device(m,path,item);if(!d)continue;
				d->connected=true;d->handle=integer(item,"Handle");d->ready=boolean(item,"Ready");
			}
		}
		ipcbus_result_release(m->client,&result);
		result=(ipcbus_result){.timeout_ms=5000};
		if(!ipcbus_call_method(m->client,path,"GetKeys",NULL,&result)){
			if(!result.status){
				for(size_t n=0;n<ipcbus_view_count(result.value);n++)bt_store_add(&m->store,ipcbus_view_at(result.value,n));
				if(m->store.count&&bt_store_save(&m->store)<0)memory_only(m,errno);
				else if(m->store.secret)m->storage_error=0;
			}
			ipcbus_result_release(m->client,&result);
		}
	}
	publish(m);
}

static void event(int bus,int sub,const ipcbus_message*msg,void*data){
	struct manager*m=data;(void)bus;(void)sub;
	if(msg->type==IPCBUS_MSG_LOST){scan_adapters(m);resync(m);return;}
	if(msg->type==IPCBUS_MSG_CHANGED){publish(m);return;}
	if(msg->type==IPCBUS_MSG_UP){if(msg->name&&!strcmp(msg->name,"SetPowered"))add_adapter(m,msg->path);return;}
	if(msg->type==IPCBUS_MSG_HANGUP&&msg->name&&!strcmp(msg->name,"SetPowered")){
		for(unsigned i=0;i<m->adapters_count;i++)if(!strcmp(m->adapters[i].path,msg->path)){
			memmove(&m->adapters[i],&m->adapters[i+1],(--m->adapters_count-i)*sizeof(m->adapters[0]));break;
		}
		publish(m);return;
	}
	if(msg->type!=IPCBUS_MSG_EVENT||!adapter_path(msg->path)||!msg->name)return;
	if(msg->pid)return;
	if(!strcmp(msg->name,"NewKey")){
		if(bt_store_add(&m->store,msg->value)<0){m->storage_error=errno;fprintf(stderr,"bluetoothd: reject key: %s\n",strerror(errno));}
		else if(bt_store_save(&m->store)<0)memory_only(m,errno);
		else if(m->store.secret)m->storage_error=0;
		publish(m);
		return;
	}
	if(strcmp(msg->name,"Events")&&strcmp(msg->name,"DeviceFound"))return;
	struct device_state*d=find_device(m,msg->path,msg->value);if(!d)return;
	const char*name=string(msg->value,"Event");
	if(name){
		d->handle=integer(msg->value,"Handle");
		if(!strcmp(name,"UserConfirmRequest")||!strcmp(name,"UserPasskeyRequest")||!strcmp(name,"PasskeyNotify")){
			strlcpy(d->prompt,name,sizeof(d->prompt));d->value=integer(msg->value,"Value");
		}else if(!strcmp(name,"PairComplete")||!strcmp(name,"Disconnected"))d->prompt[0]=0;
		if(!strcmp(name,"Connected")){d->connected=true;if(d->paired)link_call(m,d,"Pair");}
		else if(!strcmp(name,"Disconnected")){
			d->connected=d->ready=false;d->retry=d->wanted?time(NULL)+2:0;
			if(d->le)for(unsigned i=0;i<m->adapters_count;i++)if(!strcmp(m->adapters[i].path,d->adapter)&&m->adapters[i].connectable){
				ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_write_bool(&w,true);
				kernel_call(m,d->adapter,"SetConnectable",&w);ipcbus_writer_fini(&w);
			}
			if(d->le&&d->paired&&d->wanted)scan_adapter(m,d->adapter);
		}
		else if(!strcmp(name,"PairComplete")&&!integer(msg->value,"Status")){d->paired=bonded(m,d);link_call(m,d,"ConnectProfile");}
		else if(!strcmp(name,"Encrypted")&&integer(msg->value,"Value"))link_call(m,d,"ConnectProfile");
		else if(!strcmp(name,"ProfileReady"))d->ready=true;
		else if(!strcmp(name,"ProfileFailed")||(!strcmp(name,"Encrypted")&&!integer(msg->value,"Value")))d->ready=false;
	}
	ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"Adapter");ipcbus_write_string(&w,msg->path);
	ipcbus_write_key(&w,"Data");ipcbus_write_view(&w,msg->value);ipcbus_write_map_end(&w);
	ipcbus_send_channel_writer(m->events,&w);ipcbus_writer_fini(&w);publish(m);
}

static int32_t proxy(int bus,ipcbus_call*call,const ipcbus_message*msg,void*data){
	struct proxy_method*proxy=data;
	struct manager*m=proxy->manager;(void)bus;(void)call;
	const char*path=string(msg->value,"Adapter");
	if(!path&&m->adapters_count)path=m->adapters[0].path;
	if(!adapter_path(path))return -ENODEV;
	const char*method=proxy->name;
	if(!method)return -EINVAL;
	ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);
	ipcbus_view argument=ipcbus_view_get(msg->value,"Arguments");
	if(argument.at)ipcbus_write_view(&w,argument);
	else if(!strcmp(method,"SetPowered"))ipcbus_write_bool(&w,boolean(msg->value,"Powered"));
	else if(!strcmp(method,"SetBlocked"))ipcbus_write_bool(&w,boolean(msg->value,"Blocked"));
	else if(!strcmp(method,"SetConnectable"))ipcbus_write_bool(&w,boolean(msg->value,"Connectable"));
	else if(!strcmp(method,"StartDiscovery")||!strcmp(method,"StopDiscovery"))ipcbus_write_null(&w);
	else{ipcbus_writer_fini(&w);return -EINVAL;}
	int r=kernel_call(m,path,method,&w)<0?-errno:0;ipcbus_writer_fini(&w);
	if(!r&&!strcmp(method,"Connect")){
		struct device_state*d=find_device(m,path,argument);if(d)d->wanted=true;
	}else if(!r&&!strcmp(method,"Disconnect")){
		unsigned handle=integer(argument,"Handle");
		int64_t serial=0;ipcbus_view_int(ipcbus_view_get(argument,"Connection"),&serial);
		for(unsigned i=0;i<m->devices_count;i++)
			if(!strcmp(m->devices[i].adapter,path)&&m->devices[i].handle==handle&&
			   m->devices[i].connection==(uint64_t)serial)m->devices[i].wanted=false;
	}else if(!r&&(!strcmp(method,"SetBlocked")||!strcmp(method,"SetConnectable"))){
		for(unsigned i=0;i<m->adapters_count;i++)if(!strcmp(m->adapters[i].path,path)){
			struct adapter*a=&m->adapters[i];
			if(!strcmp(method,"SetBlocked")){
				a->blocked=argument.at?false:boolean(msg->value,"Blocked");
				if(argument.at)ipcbus_view_bool(argument,&a->blocked);
				if(a->blocked)a->powered=a->connectable=false;
			}else{
				a->connectable=boolean(msg->value,"Connectable");
				if(argument.at)ipcbus_view_bool(argument,&a->connectable);
			}
		}
		publish(m);
	}else if(!r&&!strcmp(method,"UserConfirmReply")){
		int64_t serial=0;ipcbus_view_int(ipcbus_view_get(argument,"Connection"),&serial);
			for(unsigned i=0;i<m->devices_count;i++)
				if(m->devices[i].handle==integer(argument,"Handle")&&
				   m->devices[i].connection==(uint64_t)serial&&
				   !strcmp(m->devices[i].adapter,path))m->devices[i].prompt[0]=0;
		publish(m);
	}else if(!r&&!strcmp(method,"SetPowered")){
		bool powered=boolean(msg->value,"Powered");if(argument.at)ipcbus_view_bool(argument,&powered);
		for(unsigned i=0;i<m->adapters_count;i++)if(!strcmp(m->adapters[i].path,path)){
			m->adapters[i].powered=powered;
			if(powered){
				public_address(m,path);
				ipcbus_result address={0};
				if(!ipcbus_read_property(m->client,path,"Address",&address)){
					const char*text=ipcbus_view_string(address.value,NULL);if(text)strlcpy(m->adapters[i].address,text,sizeof(m->adapters[i].address));
					ipcbus_result_release(m->client,&address);
				}
				load_keys(m,path);
			}
		}
		if(!powered)for(unsigned i=0;i<m->devices_count;i++)if(!strcmp(m->devices[i].adapter,path))m->devices[i].connected=m->devices[i].ready=false;
		publish(m);
	}
	return r;
}

static void reconnect(struct manager*m){
	time_t now=time(NULL);
	for(unsigned i=0;i<m->devices_count;i++){
		struct device_state*d=&m->devices[i];
		if(!d->paired||!d->wanted||d->connected||!d->retry||d->retry>now)continue;
		bool enabled=false;
		for(unsigned n=0;n<m->adapters_count;n++)if(!strcmp(m->adapters[n].path,d->adapter))enabled=m->adapters[n].powered;
		if(!enabled)continue;
		d->retry=now+10;
		ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"Address");ipcbus_write_string(&w,d->address);
		ipcbus_write_key(&w,"AddressType");ipcbus_write_int(&w,d->type);
		ipcbus_write_key(&w,"LE");ipcbus_write_bool(&w,d->le);ipcbus_write_map_end(&w);
		kernel_call(m,d->adapter,"Connect",&w);ipcbus_writer_fini(&w);
	}
}

static void retry_store(struct manager*m){
	int error=0;
	time_t now=time(NULL);
	if(m->store.secret||now<m->storage_retry)return;
	m->storage_retry=now+5;
	if(bluetoothd_backend_status(m->client,&error)<0){memory_only(m,error);return;}
	if(bluetoothd_backend_pending(error))return;
	if(error){memory_only(m,error);return;}
	if(bt_store_reopen_secret(&m->store,m->client)<0){memory_only(m,errno);return;}
	m->storage_error=0;m->persistence_warned=false;
	for(unsigned i=0;i<m->adapters_count;i++)load_keys(m,m->adapters[i].path);
	publish(m);
	aux_log(AUX_LOG_INFO,"bluetoothd","secret backend is open; bond persistence restored");
}

int bluetoothd_run(void){
	struct manager*m=calloc(1,sizeof(*m));
	int result=1;
	if(!m)return result;
	m->bus=m->client=-1;
	if((m->bus=ipcbus_create())<0||(m->client=ipcbus_create())<0)goto done;
	if(ipcbus_set_mode(m->bus,0600)<0)goto done;
	int backend_error=0;
	if(bluetoothd_backend_status(m->client,&backend_error)<0){memory_only(m,backend_error);}
	else if(bluetoothd_backend_pending(backend_error)){defer_store(m);}
	else if(backend_error){memory_only(m,backend_error);}
	else if(bt_store_open_secret(&m->store,m->client)<0){
		int saved=errno;
		bt_store_close(&m->store);
		memory_only(m,saved);
	}
	ipcbus_value*initial=ipcbus_value_map();
	m->state=ipcbus_create_property(m->bus,"/system/bluetooth","State",IPCBUS_PROP_READONLY,initial,NULL,NULL);
	ipcbus_value_free(initial);
	if(m->state<0||(m->events=ipcbus_create_channel(m->bus,"/system/bluetooth","Events"))<0)goto done;
	if (ipcbus_chown(m->state, (uid_t)-1, PKGD_BLUETOOTH_GID) < 0 ||
	    ipcbus_chmod(m->state, 0640) < 0)
		goto done;
	const char*methods[]={
		"SetPowered","StartDiscovery","StopDiscovery","Connect","Disconnect",
		"Pair","UserConfirmReply","ConnectProfile","SetBlocked","SetConnectable",
	};
	for(unsigned i=0;i<sizeof(methods)/sizeof(*methods);i++){
		m->methods[i]=(struct proxy_method){m,methods[i]};
		int handle = ipcbus_create_method(m->bus, "/system/bluetooth", methods[i],
						  proxy, &m->methods[i]);

		if (handle < 0)
			goto done;
		if (strcmp(methods[i], "ConnectProfile") &&
		    (ipcbus_chown(handle, (uid_t)-1, PKGD_BLUETOOTH_GID) < 0 ||
		     ipcbus_chmod(handle, 0710) < 0))
			goto done;
	}
	if(ipcbus_subscribe_prefix(m->bus,"/kernel/bluetooth",event,m)<0||
		ipcbus_watch_names(m->bus,"/kernel/bluetooth",event,m)<0||
		ipcbus_watch_properties(m->bus,"/kernel/bluetooth",event,m)<0)goto done;
	scan_adapters(m);resync(m);publish(m);
	const char*ready=getenv("ESYSMGR_STARTUP_FD");
	if(ready){int fd=atoi(ready);if(fd>=0){write(fd,"OK\n",3);close(fd);}}
	signal(SIGTERM,stop);signal(SIGINT,stop);
	while(!stopping){if(ipcbus_poll(m->bus,1000)<0&&errno!=EINTR)goto done;retry_store(m);reconnect(m);}
	result=0;
done:
	if(result)fprintf(stderr,"bluetoothd: %s\n",strerror(errno));
	if(m->bus>=0)ipcbus_destroy(m->bus);
	if(m->client>=0)ipcbus_destroy(m->client);
	bt_store_close(&m->store);free(m);return result;
}
