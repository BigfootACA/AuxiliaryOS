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
#define DNS_SHM_MAX (256U*1024U)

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
	cJSON_AddItemToObject(item,"local_zones",cJSON_CreateArray());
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

static bool listener_loopback(const char*address){
	struct in_addr v4;
	struct in6_addr v6;
	if(inet_pton(AF_INET,address,&v4)==1)return (ntohl(v4.s_addr)>>24)==127;
	if(inet_pton(AF_INET6,address,&v6)==1)
		return IN6_IS_ADDR_LOOPBACK(&v6);
	return false;
}

static int bind_listener_socket(const char*text,uint16_t port,int type){
	struct sockaddr_storage storage;
	socklen_t length;
	int fd,one=1,r;
	memset(&storage,0,sizeof(storage));
	if(inet_pton(AF_INET,text,&((struct sockaddr_in*)&storage)->sin_addr)==1){
		struct sockaddr_in*in=(struct sockaddr_in*)&storage;
		in->sin_family=AF_INET;
		in->sin_port=htons(port);
		length=sizeof(*in);
	}else{
		struct sockaddr_in6*in6=(struct sockaddr_in6*)&storage;
		if(inet_pton(AF_INET6,text,&in6->sin6_addr)!=1)return -EINVAL;
		in6->sin6_family=AF_INET6;
		in6->sin6_port=htons(port);
		length=sizeof(*in6);
	}
	if((fd=socket(storage.ss_family,type|SOCK_CLOEXEC|SOCK_NONBLOCK,0))<0)
		return -errno;
	if(storage.ss_family==AF_INET6)
		(void)setsockopt(fd,IPPROTO_IPV6,IPV6_V6ONLY,&one,sizeof(one));
	if(bind(fd,(struct sockaddr*)&storage,length)<0){
		r=errno;
		close(fd);
		return -r;
	}
	if(type==SOCK_STREAM&&listen(fd,16)<0){
		r=errno;
		close(fd);
		return -r;
	}
	return fd;
}

static netd_dns_socket*socket_find(netd*n,const char*address,uint16_t port){
	for(size_t i=0;i<ARRAY_SIZE(n->dns_sockets);i++)
		if(n->dns_sockets[i].used&&n->dns_sockets[i].port==port&&
		   !strcmp(n->dns_sockets[i].address,address))
			return &n->dns_sockets[i];
	return NULL;
}

/*
 * Port 53 belongs to root or to a manager that can bind it. The local
 * endpoint comes from the socket unit that starts dnsd; every other one
 * is made here and handed over, so dnsd needs no bind capability. The
 * manager keeps what it bound, as an unchanged endpoint keeps its sockets
 * across a reconfigure.
 */
static int listener_sockets(netd*n,const cJSON*listeners,ipcbus_writer*w,
	char*error,size_t size){
	static netd_dns_socket*found[NETD_DNS_SOCKET_MAX];
	size_t nfound=0;
	int r=0;
	for(const cJSON*item=listeners->child;item;item=item->next){
		const char*address=net_json_string(item,"address",NULL);
		int64_t port=net_json_i64(item,"port",53,1,65535);
		netd_dns_socket*socket;
		if(!address||port>=1024||listener_loopback(address))continue;
		if(nfound>=ARRAY_SIZE(found)){r=ENOSPC;goto done;}
		if((socket=socket_find(n,address,(uint16_t)port))){
			found[nfound++]=socket;
		}else{
			size_t i;
			for(i=0;i<ARRAY_SIZE(n->dns_sockets);i++)
				if(!n->dns_sockets[i].used)break;
			if(i==ARRAY_SIZE(n->dns_sockets)){r=ENOSPC;goto done;}
			socket=&n->dns_sockets[i];
			if((socket->udp=bind_listener_socket(address,(uint16_t)port,
			   SOCK_DGRAM))<0||(socket->tcp=bind_listener_socket(address,
			    (uint16_t)port,SOCK_STREAM))<0){
				r=socket->udp<0?-socket->udp:-socket->tcp;
				if(socket->udp>=0)close(socket->udp);
				socket->udp=socket->tcp=-1;
				snprintf(error,size,"bind %s:%lld failed: %s",address,
					(long long)port,strerror(r));
				goto done;
			}
			socket->used=true;
			socket->port=(uint16_t)port;
			strlcpy(socket->address,address,sizeof(socket->address));
			found[nfound++]=socket;
		}
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"address");ipcbus_write_string(w,address);
		ipcbus_write_key(w,"port");ipcbus_write_int(w,port);
		ipcbus_write_key(w,"udp");ipcbus_write_fd(w,socket->udp);
		ipcbus_write_key(w,"tcp");ipcbus_write_fd(w,socket->tcp);
		ipcbus_write_map_end(w);
	}
done:
	/* an endpoint the configuration dropped gives its sockets back */
	for(size_t i=0;i<ARRAY_SIZE(n->dns_sockets);i++){
		bool kept=false;
		for(size_t j=0;j<nfound;j++)if(found[j]==&n->dns_sockets[i])kept=true;
		if(!n->dns_sockets[i].used||kept)continue;
		close(n->dns_sockets[i].udp);
		close(n->dns_sockets[i].tcp);
		memset(&n->dns_sockets[i],0,sizeof(n->dns_sockets[i]));
		n->dns_sockets[i].udp=n->dns_sockets[i].tcp=-1;
	}
	return r;
}

void netd_dns_sockets_close(netd*n){
	for(size_t i=0;i<ARRAY_SIZE(n->dns_sockets);i++){
		if(!n->dns_sockets[i].used)continue;
		close(n->dns_sockets[i].udp);
		close(n->dns_sockets[i].tcp);
		memset(&n->dns_sockets[i],0,sizeof(n->dns_sockets[i]));
	}
}

static void add_domain(cJSON*item,const char*domain){
	cJSON*domains=cJSON_GetObjectItemCaseSensitive(item,"local_zones");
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
		if(!link||!net_json_bool(server,"enabled",true))continue;
		record=add_dns_link(links,link);
		if(!record)continue;
		add_link_subnets(record,link);
		add_domain(record,domain);
		if(net_json_bool(server,"dns_listen",false)&&numeric_address(address))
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

static bool valid_hostname_label(const char*text){
	size_t length;
	if(!text||!(length=strlen(text))||length>63)return false;
	for(size_t i=0;i<length;i++){
		unsigned char c=(unsigned char)text[i];
		bool edge=i==0||i+1==length;
		if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||
		   (c>='0'&&c<='9')||(c=='-'&&!edge)))return false;
	}
	return true;
}

void netd_dns_add_lease_json(cJSON*local,const cJSON*leases,
	const char*domain,const char*link,uint64_t now){
	if(!cJSON_IsArray(local)||!cJSON_IsArray(leases)||!domain||!*domain)
		return;
	for(const cJSON*lease=leases->child;lease;lease=lease->next){
		const char*address=net_json_string(lease,"address",NULL);
		const char*hostname=net_json_string(lease,"hostname",NULL);
		const char*state=net_json_string(lease,"state","");
		uint64_t until=(uint64_t)MAX(net_json_i64(lease,"expire_ms",0,0,
			INT64_MAX),0);
		char name[256],reverse[64];
		if(strcmp(state,"bound")||!address||!hostname||!*hostname)continue;
		if(!valid_hostname_label(hostname))continue;
		snprintf(name,sizeof(name),"%s.%s",hostname,domain);
		add_local_record(local,name,"A","address",address,link,until,now);
		reverse_v4(address,reverse,sizeof(reverse));
		add_local_record(local,reverse,"PTR","target",name,link,until,now);
	}
}

cJSON*netd_dns_bus_json(const void*data,size_t size){
	cJSON*json=NULL;
	void*copy;
	if(!data||!size||size>DNS_SHM_MAX)return NULL;
	if(!(copy=malloc(size)))return NULL;
	memcpy(copy,data,size);
	(void)net_bus_to_json(ipcbus_view_root(copy,size,NULL),&json);
	free(copy);
	return json;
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
	if(!id||!link||!domain||!*domain||
	   !net_json_bool(server,"enabled",true))return;
	snprintf(path,sizeof(path),NETD_BUS_PATH"/Dhcp/Servers/%s",id);
	if(ipcbus_call_method(n->bus,path,"Leases",NULL,&answer)<0)return;
	if(answer.status<0)goto done;
	if(!ipcbus_view_shm(ipcbus_view_get(answer.value,"data"),&ref))goto done;
	if(!ref.size||ref.size>DNS_SHM_MAX)goto done;
	if(ipcbus_shm_map(&ref,false,&map)<0)goto done;
	leases=netd_dns_bus_json(map,ref.size);
	ipcbus_shm_unmap(&ref,map);
	map=NULL;
	if(!leases)goto done;
	netd_dns_add_lease_json(local,leases,domain,link->id,now);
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
	cJSON*root=NULL,*links=NULL,*listeners=NULL,*listener_list=NULL,*local=NULL;
	cJSON*static_records;
	char message[160]="";
	uint64_t hash;
	bool created=false;
	int r=ENOMEM;
	if(!n->dnsd.available)return 0;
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
	cJSON_AddNumberToObject(root,"config_generation",(double)n->generation);
	cJSON_AddBoolToObject(root,"configured4",configured_family(n,4));
	cJSON_AddBoolToObject(root,"configured6",configured_family(n,6));
	cJSON_AddItemToObject(root,"links",links);links=NULL;
	cJSON_AddItemToObject(root,"listeners",listeners);listener_list=listeners;
	listeners=NULL;
	cJSON_AddItemToObject(root,"settings",settings(n));
	cJSON_AddItemToObject(root,"static",cJSON_Duplicate(static_records,1));
	cJSON_AddItemToObject(root,"local",local);local=NULL;
	hash=config_hash(root);
	if(n->dnsd.configured&&n->dnsd.config_hash==hash){
		r=0;
		goto done;
	}
	{
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		for(const cJSON*item=root->child;item;item=item->next){
			ipcbus_write_key(&w,item->string?:"");
			if(net_json_write(&w,item)<0){r=ENOMEM;goto call;}
		}
		ipcbus_write_key(&w,"sockets");ipcbus_write_array_begin(&w);
		if((r=listener_sockets(n,listener_list,&w,message,sizeof(message))))
			goto call;
		ipcbus_write_array_end(&w);
		ipcbus_write_map_end(&w);
		r=net_bus_call_writer(n->bus,NETD_BUS_PATH"/Dns/Control","Configure",
			&w,NULL);
	call:
		ipcbus_writer_fini(&w);
	}
	if(r){
		if(message[0])snprintf(n->dnsd.last_error,
			sizeof(n->dnsd.last_error),"%s",message);
		goto done;
	}
	{
		n->dnsd.configured=true;
		n->dnsd.ready=true;
		n->dnsd.config_generation=n->generation;
		n->dnsd.config_hash=hash;
		(void)netd_dns_write(n);
	}
done:
	if(created)cJSON_Delete(static_records);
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
		/* The daemon holds it now. */
		copy=NULL;
		netd_profiles_reload(n);
		netd_reconcile(n);
		if(n->dnsd.ready)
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
