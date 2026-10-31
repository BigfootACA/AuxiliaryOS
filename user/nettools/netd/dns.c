/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<sys/socket.h>
#include<unistd.h>
#include<ipcbus-value.h>
#include"../nettools.h"
#include"netd.h"

#define DNS_MAX_LINKS 16U

static netd_link*find_link(netd*n,const char*name){
	netd_link*link;
	if(!name)return NULL;
	if((link=netd_link_find(n,name)))return link;
	for(size_t i=0;i<n->nlinks;i++)
		if(n->links[i].present&&!strcmp(n->links[i].name,name))
			return &n->links[i];
	return NULL;
}

static cJSON*find_dns_link(cJSON*links,const char*id){
	if(!id)return NULL;
	for(cJSON*item=links->child;item;item=item->next)
		if(!strcmp(net_json_string(item,"id",""),id))return item;
	return NULL;
}

static cJSON*add_dns_link(cJSON*links,netd_link*link){
	cJSON*item=find_dns_link(links,link->id);
	if(item)return item;
	if(cJSON_GetArraySize(links)>=(int)DNS_MAX_LINKS)return NULL;
	item=cJSON_CreateObject();
	if(!item)return NULL;
	cJSON_AddStringToObject(item,"id",link->id);
	cJSON_AddStringToObject(item,"interface",link->name);
	cJSON_AddNumberToObject(item,"incarnation",link->kernel.incarnation);
	cJSON_AddNumberToObject(item,"priority",0);
	cJSON_AddNumberToObject(item,"metric",100);
	cJSON_AddBoolToObject(item,"default_route",false);
	cJSON_AddItemToObject(item,"servers",cJSON_CreateArray());
	cJSON_AddItemToObject(item,"search",cJSON_CreateArray());
	cJSON_AddItemToObject(item,"route_domains",cJSON_CreateArray());
	cJSON_AddItemToObject(item,"subnets",cJSON_CreateArray());
	cJSON_AddItemToArray(links,item);
	return item;
}

static bool numeric_address(const char*text){
	struct in_addr v4;
	struct in6_addr v6;
	return text&&(inet_pton(AF_INET,text,&v4)==1||
		inet_pton(AF_INET6,text,&v6)==1);
}

static void filter_servers(cJSON*servers){
	int index=0;
	while(index<cJSON_GetArraySize(servers)){
		cJSON*item=cJSON_GetArrayItem(servers,index);
		if(numeric_address(net_json_string(item,"address",NULL)))index++;
		else cJSON_DeleteItemFromArray(servers,index);
	}
}

static void add_subnet(cJSON*item,const char*address,int prefix){
	cJSON*subnets=cJSON_GetObjectItemCaseSensitive(item,"subnets");
	cJSON*subnet;
	if(!cJSON_IsArray(subnets)||!numeric_address(address))return;
	if(cJSON_GetArraySize(subnets)>=4)return;
	subnet=cJSON_CreateObject();
	if(!subnet)return;
	cJSON_AddStringToObject(subnet,"address",address);
	cJSON_AddNumberToObject(subnet,"prefix",prefix);
	cJSON_AddItemToArray(subnets,subnet);
}

static void add_link_subnets(cJSON*item,netd_link*link){
	cJSON*addresses=link->addresses;
	if(!cJSON_IsArray(addresses))return;
	for(cJSON*address=addresses->child;address;address=address->next){
		if(net_json_int(address,"family",0,0,128)!=4)continue;
		add_subnet(item,net_json_string(address,"address",NULL),
			net_json_int(address,"prefix",0,0,32));
	}
}

static bool usable_address(const cJSON*address,int family){
	const char*text;
	uint8_t bytes[16];
	if(net_json_int(address,"family",0,0,128)!=family)return false;
	text=net_json_string(address,"address",NULL);
	if(!text)return false;
	if(family==4){
		struct in_addr v4;
		if(inet_pton(AF_INET,text,&v4)!=1)return false;
		return (ntohl(v4.s_addr)>>24)!=127;
	}
	if(inet_pton(AF_INET6,text,bytes)!=1)return false;
	if(IN6_IS_ADDR_LOOPBACK((struct in6_addr*)bytes)||
	   IN6_IS_ADDR_LINKLOCAL((struct in6_addr*)bytes))return false;
	return true;
}

static bool configured_family(netd*n,int family){
	for(size_t i=0;i<n->nlinks;i++){
		cJSON*addresses=n->links[i].addresses;
		if(!n->links[i].present||!cJSON_IsArray(addresses))continue;
		for(cJSON*item=addresses->child;item;item=item->next)
			if(usable_address(item,family))return true;
	}
	return false;
}

static bool ipv6_loopback(void){
	struct sockaddr_in6 address={.sin6_family=AF_INET6};
	int fd=socket(AF_INET6,SOCK_DGRAM|SOCK_CLOEXEC,0);
	bool ok=false;
	if(fd<0)return false;
	address.sin6_addr=in6addr_loopback;
	if(!bind(fd,(struct sockaddr*)&address,sizeof(address)))ok=true;
	close(fd);
	return ok;
}

static void add_listener(cJSON*listeners,const char*address,const char*link){
	cJSON*item=cJSON_CreateObject();
	if(!item)return;
	cJSON_AddStringToObject(item,"address",address);
	cJSON_AddNumberToObject(item,"port",53);
	if(link)cJSON_AddStringToObject(item,"link",link);
	cJSON_AddItemToArray(listeners,item);
}

static void add_domain(cJSON*item,const char*domain){
	cJSON*domains=cJSON_GetObjectItemCaseSensitive(item,"route_domains");
	if(!cJSON_IsArray(domains)||!domain||!*domain)return;
	for(cJSON*value=domains->child;value;value=value->next)
		if(!strcasecmp(value->valuestring,domain))return;
	cJSON_AddItemToArray(domains,cJSON_CreateString(domain));
}

static void build_links(netd*n,cJSON*links,cJSON*listeners){
	for(size_t i=0;i<n->nconnections;i++){
		netd_connection*c=&n->connections[i];
		netd_link*link=netd_link_find(n,c->link);
		cJSON*item,*servers;
		if(strcmp(c->state,"connected")||!link)continue;
		if(!(item=add_dns_link(links,link)))continue;
		cJSON_DeleteItemFromObjectCaseSensitive(item,"servers");
		cJSON_DeleteItemFromObjectCaseSensitive(item,"search");
		cJSON_DeleteItemFromObjectCaseSensitive(item,"route_domains");
		servers=netd_connection_dns(n,c);
		if(!servers)continue;
		cJSON_AddItemToObject(item,"servers",cJSON_Duplicate(
			cJSON_GetObjectItemCaseSensitive(servers,"servers"),1));
		cJSON_AddItemToObject(item,"search",cJSON_Duplicate(
			cJSON_GetObjectItemCaseSensitive(servers,"search"),1));
		cJSON_AddItemToObject(item,"route_domains",cJSON_Duplicate(
			cJSON_GetObjectItemCaseSensitive(servers,"route_domains"),1));
		if(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(servers,
		   "default_route")))cJSON_ReplaceItemInObjectCaseSensitive(item,
			"default_route",cJSON_CreateTrue());
		cJSON_ReplaceItemInObjectCaseSensitive(item,"priority",
			cJSON_CreateNumber(net_json_int(servers,"priority",0,
				INT_MIN,INT_MAX)));
		cJSON_ReplaceItemInObjectCaseSensitive(item,"metric",
			cJSON_CreateNumber(net_json_int(servers,"metric",100,0,32766)));
		filter_servers(cJSON_GetObjectItemCaseSensitive(item,"servers"));
		cJSON_Delete(servers);
	}
	add_listener(listeners,"127.0.0.1",NULL);
	if(ipv6_loopback())add_listener(listeners,"::1",NULL);
}

static void add_server_listeners(netd*n,cJSON*links,cJSON*listeners){
	const cJSON*servers=cJSON_GetObjectItemCaseSensitive(n->config,
		"dhcp_servers");
	if(!cJSON_IsArray(servers))return;
	for(const cJSON*server=servers->child;server;server=server->next){
		const char*address=net_json_string(server,"address",NULL);
		const char*domain=net_json_string(server,"domain",NULL);
		netd_link*link=find_link(n,net_json_string(server,"interface",NULL));
		cJSON*record;
		if(!link||!net_json_bool(server,"enabled",true)||
		   !net_json_bool(server,"dns_listen",false)||
		   !numeric_address(address))continue;
		record=add_dns_link(links,link);
		if(!record)continue;
		add_link_subnets(record,link);
		add_domain(record,domain);
		add_listener(listeners,address,link->id);
	}
}

static void reverse_v4(const char*text,char*out,size_t size){
	struct in_addr address;
	uint8_t*bytes=(uint8_t*)&address;
	if(!text||inet_pton(AF_INET,text,&address)!=1){
		if(size)out[0]=0;
		return;
	}
	snprintf(out,size,"%u.%u.%u.%u.in-addr.arpa",bytes[3],bytes[2],
		bytes[1],bytes[0]);
}

static void add_local_record(cJSON*local,const char*name,const char*type,
	const char*key,const char*value,const char*link,uint64_t until,
	uint64_t now){
	cJSON*entry=cJSON_CreateObject(),*record,*data;
	if(!entry)return;
	record=cJSON_CreateObject();
	data=cJSON_CreateObject();
	if(!record||!data){
		cJSON_Delete(entry);cJSON_Delete(record);cJSON_Delete(data);
		return;
	}
	cJSON_AddStringToObject(record,"name",name);
	cJSON_AddStringToObject(record,"type",type);
	cJSON_AddNumberToObject(record,"ttl",until>now?
		(double)MIN((until-now)/1000,86400):1);
	cJSON_AddStringToObject(data,key,value);
	cJSON_AddItemToObject(record,"data",data);
	cJSON_AddItemToObject(entry,"record",record);
	cJSON_AddStringToObject(entry,"source","dhcp");
	if(link)cJSON_AddStringToObject(entry,"link",link);
	if(until)cJSON_AddNumberToObject(entry,"valid_until_ms",(double)until);
	cJSON_AddItemToArray(local,entry);
}

static void lease_records(netd*n,const cJSON*server,cJSON*local,
	uint64_t now){
	char path[NETD_PATH_MAX];
	const char*id=net_json_string(server,"id",NULL);
	const char*domain=net_json_string(server,"domain",NULL);
	netd_link*link=find_link(n,net_json_string(server,"interface",NULL));
	ipcbus_result answer={0};
	ipcbus_shm_ref ref;
	cJSON*leases=NULL;
	void*map=NULL;
	if(!id||!link||!net_json_bool(server,"enabled",true))return;
	snprintf(path,sizeof(path),NETD_BUS_PATH"/Dhcp/Servers/%s",id);
	if(ipcbus_call_method(n->bus,path,"Leases",NULL,&answer)<0)return;
	if(answer.status<0)goto done;
	if(!ipcbus_view_shm(ipcbus_view_get(answer.value,"data"),&ref))goto done;
	if(ipcbus_shm_map(&ref,false,&map)<0)goto done;
	if(net_bus_to_json(ipcbus_view_root(map,ref.size,NULL),&leases))goto done;
	if(!cJSON_IsArray(leases))goto done;
	for(cJSON*lease=leases->child;lease;lease=lease->next){
		const char*address=net_json_string(lease,"address",NULL);
		const char*hostname=net_json_string(lease,"hostname",NULL);
		const char*state=net_json_string(lease,"state","");
		uint64_t until=(uint64_t)MAX(net_json_i64(lease,"expire_ms",0,0,
			INT64_MAX),0);
		char name[256],reverse[64];
		if(strcmp(state,"bound")||!address||!hostname||!*hostname)continue;
		if(domain&&*domain)snprintf(name,sizeof(name),"%s.%s",hostname,domain);
		else strlcpy(name,hostname,sizeof(name));
		add_local_record(local,name,"A","address",address,link->id,until,now);
		reverse_v4(address,reverse,sizeof(reverse));
		add_local_record(local,reverse,"PTR","target",name,link->id,until,now);
	}
done:
	cJSON_Delete(leases);
	if(map)ipcbus_shm_unmap(&ref,map);
	ipcbus_result_release(n->bus,&answer);
}

static cJSON*build_local(netd*n){
	cJSON*local=cJSON_CreateArray();
	const cJSON*servers=cJSON_GetObjectItemCaseSensitive(n->config,
		"dhcp_servers");
	uint64_t now=net_now_ms();
	if(!local)return NULL;
	if(cJSON_IsArray(servers))
		for(const cJSON*server=servers->child;server;server=server->next)
			lease_records(n,server,local,now);
	return local;
}

static cJSON*settings(netd*n){
	cJSON*dns=cJSON_GetObjectItemCaseSensitive(n->config,"dns");
	cJSON*copy=cJSON_Duplicate(dns,1);
	if(copy)cJSON_DeleteItemFromObjectCaseSensitive(copy,"static_records");
	return copy?:cJSON_CreateObject();
}

static uint64_t config_hash(const cJSON*value){
	char*text=net_json_print(value,NULL);
	uint64_t hash=1469598103934665603ULL;
	if(!text)return 0;
	for(const unsigned char*at=(const unsigned char*)text;*at;at++){
		hash^=*at;
		hash*=1099511628211ULL;
	}
	free(text);
	return hash;
}

int netd_dns_configure(netd*n){
	netd_child*child=&n->children[NETD_CHILD_DNSD];
	cJSON*root=NULL,*links=NULL,*listeners=NULL,*local=NULL,*static_records;
	uint64_t hash;
	bool created=false;
	ipcbus_value*args=NULL;
	int r=ENOMEM;
	if(!child->pid||!child->bus)return 0;
	if(!(root=cJSON_CreateObject())||!(links=cJSON_CreateArray())||
	   !(listeners=cJSON_CreateArray()))goto done;
	static_records=cJSON_GetObjectItemCaseSensitive(
		cJSON_GetObjectItemCaseSensitive(n->config,"dns"),
		"static_records");
	if(!static_records){
		static_records=cJSON_CreateArray();
		created=true;
	}
	if(!(local=build_local(n)))goto done;
	build_links(n,links,listeners);
	add_server_listeners(n,links,listeners);
	cJSON_AddStringToObject(root,"epoch",n->epoch);
	cJSON_AddNumberToObject(root,"child_generation",(double)child->generation);
	cJSON_AddNumberToObject(root,"config_generation",(double)n->generation);
	cJSON_AddBoolToObject(root,"configured4",configured_family(n,4));
	cJSON_AddBoolToObject(root,"configured6",configured_family(n,6));
	cJSON_AddItemToObject(root,"links",links);links=NULL;
	cJSON_AddItemToObject(root,"listeners",listeners);listeners=NULL;
	cJSON_AddItemToObject(root,"settings",settings(n));
	cJSON_AddItemToObject(root,"static",cJSON_Duplicate(static_records,1));
	cJSON_AddItemToObject(root,"local",local);local=NULL;
	hash=config_hash(root);
	if(child->configured&&child->has_config_hash&&
	   child->config_hash==hash){
		r=0;
		goto done;
	}
	if((r=net_json_to_bus(root,&args)))goto done;
	if(ipcbus_call_method(n->bus,NETD_BUS_PATH"/Dns/Control","Configure",args,
	   NULL)<0)r=errno;
	else{
		strlcpy(child->state,"configuring",sizeof(child->state));
		child->configured=true;
		child->config_generation=n->generation;
		child->config_hash=hash;
		child->has_config_hash=true;
		(void)netd_dns_write(n);
	}
done:
	if(created)cJSON_Delete(static_records);
	ipcbus_value_free(args);
	cJSON_Delete(local);
	cJSON_Delete(listeners);
	cJSON_Delete(links);
	cJSON_Delete(root);
	return r;
}

int netd_dns_set(netd*n,const cJSON*value,int expected,char*error,size_t size){
	static const char*const keys[]={"servers","search","route_domains"};
	cJSON*copy=NULL,*profiles,*profile=NULL,*network,*dns,*revision;
	const char*id=net_json_string(value,"profile",NULL);
	int r;
	if(!cJSON_IsObject(value)||!id)return EINVAL;
	for(const cJSON*item=value->child;item;item=item->next){
		size_t i;
		for(i=0;i<ARRAY_SIZE(keys);i++)if(!strcmp(item->string,keys[i]))break;
		if(i==ARRAY_SIZE(keys)&&strcmp(item->string,"profile")&&
		   strcmp(item->string,"expected_revision"))
			return EINVAL;
	}
	if((uint64_t)expected!=n->config_revision)return ESTALE;
	if(!(copy=cJSON_Duplicate(n->config,1)))return ENOMEM;
	profiles=cJSON_GetObjectItemCaseSensitive(copy,"profiles");
	if(cJSON_IsArray(profiles))for(cJSON*item=profiles->child;item;
	   item=item->next)if(!strcmp(net_json_string(item,"id",""),id)){
		profile=item;
		break;
	}
	if(!profile){r=ENOENT;goto done;}
	network=cJSON_GetObjectItemCaseSensitive(profile,"network");
	dns=network?cJSON_GetObjectItemCaseSensitive(network,"dns"):NULL;
	if(!dns||!cJSON_IsObject(dns)){r=EINVAL;goto done;}
	for(size_t i=0;i<ARRAY_SIZE(keys);i++){
		cJSON*item=cJSON_GetObjectItemCaseSensitive(value,keys[i]);
		cJSON*replacement=item?cJSON_Duplicate(item,1):cJSON_CreateArray();
		if(!replacement){r=ENOMEM;goto done;}
		if(cJSON_GetObjectItemCaseSensitive(dns,keys[i]))
			cJSON_ReplaceItemInObjectCaseSensitive(dns,keys[i],replacement);
		else cJSON_AddItemToObject(dns,keys[i],replacement);
	}
	revision=cJSON_GetObjectItemCaseSensitive(copy,"revision");
	if(!revision){r=EINVAL;goto done;}
	cJSON_SetNumberValue(revision,(double)(n->config_revision+1));
	r=netd_config_commit(n,copy,true,error,size);
	if(!r){
		netd_profiles_reload(n);
		netd_reconcile(n);
		if(n->children[NETD_CHILD_DNSD].pid&&
		   !strcmp(n->children[NETD_CHILD_DNSD].state,"ready"))
			r=netd_dns_configure(n);
	}
done:
	cJSON_Delete(copy);
	return r;
}

int netd_dns_flush(netd*n,const char*name,const char*link,cJSON**out){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_result answer={0};
	int r;
	if(!args)return ENOMEM;
	if(name&&*name)ipcbus_value_set(args,"name",ipcbus_value_string(name));
	if(link&&*link)ipcbus_value_set(args,"link",ipcbus_value_string(link));
	if(ipcbus_call_method(n->bus,NETD_BUS_PATH"/Dns","Flush",args,&answer)<0)
		r=errno;
	else if(answer.status<0)r=-answer.status;
	else if(out&&net_bus_to_json(answer.value,out))r=ENOMEM;
	else r=0;
	ipcbus_value_free(args);
	ipcbus_result_release(n->bus,&answer);
	return r;
}
