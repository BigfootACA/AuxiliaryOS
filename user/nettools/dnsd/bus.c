/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<ctype.h>
#include<errno.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/prctl.h>
#include<sys/random.h>
#include<sys/resource.h>
#include<sys/capability.h>
#include<unistd.h>
#include<ipcbus-value.h>
#include"../nettools.h"
#include"dnsd.h"

static dnsd*running;

static const char*view_string(ipcbus_view value,const char*key){
	return ipcbus_view_string(ipcbus_view_get(value,key),NULL);
}

static __attribute__((noinline)) int reply(ipcbus_call*call,
	const cJSON*value){
	ipcbus_writer w;cJSON*empty=NULL;
	int r;
	if(!value&&!(value=empty=cJSON_CreateObject()))return -ENOMEM;
	ipcbus_writer_init(&w,NULL,0);
	r=net_json_write(&w,value);
	if(!r)r=ipcbus_reply_writer(call,0,&w);
	ipcbus_writer_fini(&w);
	cJSON_Delete(empty);
	return r<0?-errno:r;
}

static int error(ipcbus_call*call,int code,const char*message){
	const char*name="org.auxiliary.Network.Error.Failed";
	if(code==EINVAL)name="org.auxiliary.Network.Error.InvalidArgument";
	else if(code==ENOENT)name="org.auxiliary.Network.Error.NotFound";
	else if(code==EACCES)name="org.auxiliary.Network.Error.PermissionDenied";
	else if(code==EAGAIN)name="org.auxiliary.Network.Error.Busy";
	else if(code==ETIMEDOUT)name="org.auxiliary.Network.Error.Timeout";
	else if(code==EOPNOTSUPP)name="org.auxiliary.Network.Error.NotSupported";
	return ipcbus_reply_error(call,-code,name,message);
}

static void parent_done(int bus,int async,const ipcbus_message*msg,void*data){
	dnsd*d=data;
	(void)bus;(void)async;
	if(msg->type==IPCBUS_MSG_REPLY&&msg->error)d->stop=1;
}

static void parent_call(dnsd*d,const char*name,ipcbus_value*args){
	if(ipcbus_call_method_async(d->bus,DNSD_PARENT_CHILD,name,args,0,
	   parent_done,d)<0)d->stop=1;
	ipcbus_value_free(args);
}

int dnsd_publish(dnsd*d,const char*kind,const char*message){
	cJSON*event=cJSON_CreateObject();
	int r=0;
	if(!event)return ENOMEM;
	cJSON_AddStringToObject(event,"epoch",d->epoch);
	cJSON_AddNumberToObject(event,"child_generation",(double)d->child_generation);
	cJSON_AddNumberToObject(event,"config_generation",(double)d->config_generation);
	cJSON_AddStringToObject(event,"kind",kind);
	if(message){
		cJSON*problem=cJSON_CreateObject();
		cJSON_AddNumberToObject(problem,"code",EIO);
		cJSON_AddStringToObject(problem,"name","Failed");
		cJSON_AddStringToObject(problem,"message",message);
		cJSON_AddItemToObject(event,"error",problem);
	}
	if(d->events>=0){
		ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);
		net_json_write(&w,event);r=ipcbus_send_channel_writer(d->events,&w);
		ipcbus_writer_fini(&w);
	}
	if(d->control_events>=0){
		ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);
		net_json_write(&w,event);ipcbus_send_channel_writer(d->control_events,&w);
		ipcbus_writer_fini(&w);
	}
	cJSON_Delete(event);
	return r<0?errno:0;
}

static cJSON*state_json(dnsd*d){
	cJSON*state=cJSON_CreateObject(),*links=cJSON_CreateArray();
	cJSON*listeners=cJSON_CreateArray(),*search=cJSON_CreateArray();
	cJSON*problem=cJSON_CreateObject();
	if(!state||!links||!listeners||!search||!problem)goto fail;
	cJSON_AddStringToObject(state,"state",d->state);
	cJSON_AddNumberToObject(state,"config_generation",(double)d->config_generation);
	for(size_t i=0;i<d->nlinks;i++){
		cJSON*item=cJSON_CreateObject();
		cJSON*servers;
		if(!item)goto fail;
		cJSON_AddStringToObject(item,"link",d->links[i].id);
		cJSON_AddNumberToObject(item,"priority",d->links[i].priority);
		cJSON_AddNumberToObject(item,"metric",d->links[i].metric);
		cJSON_AddBoolToObject(item,"default_route",d->links[i].default_route);
		if(!(servers=cJSON_CreateArray())){cJSON_Delete(item);goto fail;}
		for(size_t j=0;j<d->links[i].nservers;j++)
			cJSON_AddItemToArray(servers,cJSON_CreateString(
				d->links[i].servers[j].text));
		cJSON_AddItemToObject(item,"servers",servers);
		cJSON_AddItemToArray(links,item);
	}
	for(size_t i=0;i<d->nlisteners;i++){
		cJSON*item=cJSON_CreateObject();
		if(!item)goto fail;
		cJSON_AddStringToObject(item,"address",d->listeners[i].text);
		cJSON_AddNumberToObject(item,"port",d->listeners[i].port);
		if(d->listeners[i].link[0])
			cJSON_AddStringToObject(item,"link",d->listeners[i].link);
		cJSON_AddItemToArray(listeners,item);
	}
	for(size_t i=0;i<d->nlinks;i++)
		for(size_t j=0;j<d->links[i].nsearch;j++){
			bool found=false;
			for(cJSON*item=search->child;item;item=item->next)
				if(!strcmp(item->valuestring,d->links[i].search[j]))found=true;
			if(!found)cJSON_AddItemToArray(search,
				cJSON_CreateString(d->links[i].search[j]));
		}
	cJSON_AddItemToObject(state,"links",links);links=NULL;
	cJSON_AddItemToObject(state,"listeners",listeners);listeners=NULL;
	cJSON_AddItemToObject(state,"search",search);search=NULL;
	cJSON_AddNumberToObject(state,"cache_entries",(double)d->ncache);
	cJSON_AddNumberToObject(state,"cache_bytes",(double)d->cache_bytes);
	cJSON_AddNumberToObject(state,"hits",(double)d->hits);
	cJSON_AddNumberToObject(state,"misses",(double)d->misses);
	cJSON_AddNumberToObject(problem,"code",d->last_error[0]?EIO:0);
	cJSON_AddStringToObject(problem,"name",d->last_error[0]?"Failed":"None");
	cJSON_AddStringToObject(problem,"message",d->last_error);
	cJSON_AddItemToObject(state,"last_error",problem);problem=NULL;
	return state;
fail:
	cJSON_Delete(problem);cJSON_Delete(search);cJSON_Delete(listeners);
	cJSON_Delete(links);cJSON_Delete(state);
	return NULL;
}

static int publish_state(dnsd*d){
	cJSON*state=state_json(d);
	int r;
	if(!state)return ENOMEM;
	if(d->state_prop<0)r=EINVAL;
	else{
		ipcbus_writer w;ipcbus_writer_init(&w,NULL,0);
		net_json_write(&w,state);r=ipcbus_property_set_writer(d->state_prop,&w);
		ipcbus_writer_fini(&w);
	}
	cJSON_Delete(state);
	return r<0?errno:0;
}

static uint64_t scope_id(const char*id,unsigned incarnation,uint64_t generation){
	uint64_t hash=1469598103934665603ULL;
	for(const char*at=id;*at;at++)hash=(hash^(uint8_t)*at)*1099511628211ULL;
	hash^=incarnation;hash*=1099511628211ULL;
	hash^=generation;hash*=1099511628211ULL;
	return hash?:1;
}

static bool valid_domain(const char*text){
	size_t length;
	if(!text||!*text||(length=strlen(text))>253)return false;
	if(!strcmp(text,"."))return true;
	if(text[length-1]=='.')return false;
	for(size_t i=0;i<length;i++){
		unsigned char c=text[i];
		if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||
		   c=='-'||c=='.'||c=='_'))return false;
	}
	return true;
}

static int parse_strings(ipcbus_view value,char out[][DNSD_NAME_MAX],
	size_t capacity,size_t*count,char*message,size_t size){
	size_t used=0;
	*count=0;
	for(size_t i=0;i<ipcbus_view_count(value);i++){
		const char*text=ipcbus_view_string(ipcbus_view_at(value,i),NULL);
		bool duplicate=false;
		if(!valid_domain(text)){
			snprintf(message,size,"invalid DNS domain");
			return EINVAL;
		}
		for(size_t j=0;j<used;j++)if(!strcasecmp(out[j],text))duplicate=true;
		if(duplicate)continue;
		if(used>=capacity){
			snprintf(message,size,"too many DNS domains");
			return ENOSPC;
		}
		strlcpy(out[used++],text,DNSD_NAME_MAX);
	}
	*count=used;
	return 0;
}

static int parse_server(ipcbus_view value,dnsd_server*server,char*message,
	size_t size){
	const char*text=view_string(value,"address");
	int64_t port;
	memset(server,0,sizeof(*server));
	if(!text){
		snprintf(message,size,"DNS server address is missing");
		return EINVAL;
	}
	if(inet_pton(AF_INET,text,server->address)==1)server->family=AF_INET;
	else if(inet_pton(AF_INET6,text,server->address)==1)server->family=AF_INET6;
	else{
		snprintf(message,size,"DNS server is not numeric");
		return EINVAL;
	}
	if(!ipcbus_view_int(ipcbus_view_get(value,"port"),&port))port=53;
	if(port<=0||port>65535){
		snprintf(message,size,"invalid DNS server port");
		return EINVAL;
	}
	server->port=(uint16_t)port;
	strlcpy(server->text,text,sizeof(server->text));
	if(dnsd_forward_validate(server,message,size))return EINVAL;
	return 0;
}

static int parse_subnet(ipcbus_view value,dnsd_subnet*subnet,char*message,
	size_t size){
	const char*text=view_string(value,"address");
	struct in_addr parsed;
	int64_t prefix;
	uint32_t mask;
	if(!text||inet_pton(AF_INET,text,&parsed)!=1||
	   !ipcbus_view_int(ipcbus_view_get(value,"prefix"),&prefix)||prefix<0||
	   prefix>32){
		snprintf(message,size,"invalid DNS listener subnet");
		return EINVAL;
	}
	subnet->prefix=(unsigned)prefix;
	subnet->network=ntohl(parsed.s_addr);
	mask=prefix?UINT32_MAX<<(32-prefix):0;
	subnet->network&=mask;
	subnet->broadcast=subnet->network|~mask;
	return 0;
}

static int parse_link(ipcbus_view value,dnsd_link*link,uint64_t generation,
	char*message,size_t size){
	const char*id=view_string(value,"id");
	const char*interface=view_string(value,"interface");
	int64_t incarnation,priority,metric;
	ipcbus_view servers,subnets;
	int r;
	memset(link,0,sizeof(*link));
	if(!id||!*id||strlen(id)>=sizeof(link->id)){
		snprintf(message,size,"invalid DNS link id");
		return EINVAL;
	}
	if(interface&&strlen(interface)>=sizeof(link->interface)){
		snprintf(message,size,"DNS link interface is too long");
		return EINVAL;
	}
	if(!ipcbus_view_int(ipcbus_view_get(value,"incarnation"),&incarnation)||
	   incarnation<=0||incarnation>UINT_MAX||
	   !ipcbus_view_int(ipcbus_view_get(value,"priority"),&priority)||
	   !ipcbus_view_int(ipcbus_view_get(value,"metric"),&metric)||
	   priority<INT_MIN||priority>INT_MAX||metric<0||metric>32766){
		snprintf(message,size,"invalid DNS link attributes");
		return EINVAL;
	}
	strlcpy(link->id,id,sizeof(link->id));
	if(interface)strlcpy(link->interface,interface,sizeof(link->interface));
	link->incarnation=(unsigned)incarnation;
	link->priority=(unsigned)MAX(priority,0);
	link->metric=(unsigned)metric;
	ipcbus_view_bool(ipcbus_view_get(value,"default_route"),&link->default_route);
	servers=ipcbus_view_get(value,"servers");
	if(ipcbus_view_count(servers)>DNSD_MAX_SERVERS){
		snprintf(message,size,"too many DNS servers");
		return ENOSPC;
	}
	for(size_t i=0;i<ipcbus_view_count(servers);i++)
		if((r=parse_server(ipcbus_view_at(servers,i),&link->servers[i],
		   message,size)))return r;
	link->nservers=ipcbus_view_count(servers);
	if((r=parse_strings(ipcbus_view_get(value,"search"),link->search,
	   DNSD_MAX_SEARCH,&link->nsearch,message,size)))return r;
	if((r=parse_strings(ipcbus_view_get(value,"route_domains"),link->domains,
	   DNSD_MAX_DOMAINS,&link->ndomains,message,size)))return r;
	subnets=ipcbus_view_get(value,"subnets");
	if(ipcbus_view_count(subnets)>DNSD_MAX_SUBNETS){
		snprintf(message,size,"too many DNS listener subnets");
		return ENOSPC;
	}
	for(size_t i=0;i<ipcbus_view_count(subnets);i++)
		if((r=parse_subnet(ipcbus_view_at(subnets,i),&link->subnets[i],
		   message,size)))return r;
	link->nsubnets=ipcbus_view_count(subnets);
	link->scope=scope_id(link->id,link->incarnation,generation);
	return 0;
}

static int parse_settings(dnsd*d,ipcbus_view settings,char*message,size_t size){
	int64_t entries=1024,bytes=DNSD_CACHE_BYTES,max_ttl=86400;
	int64_t negative=300,ndots=1,timeout=2000,attempts=2;
	if(!settings.at)return 0;
	(void)ipcbus_view_int(ipcbus_view_get(settings,"cache_entries"),&entries);
	(void)ipcbus_view_int(ipcbus_view_get(settings,"cache_bytes"),&bytes);
	(void)ipcbus_view_int(ipcbus_view_get(settings,"max_ttl"),&max_ttl);
	(void)ipcbus_view_int(ipcbus_view_get(settings,"max_negative_ttl"),
		&negative);
	(void)ipcbus_view_int(ipcbus_view_get(settings,"ndots"),&ndots);
	(void)ipcbus_view_int(ipcbus_view_get(settings,"timeout_ms"),&timeout);
	(void)ipcbus_view_int(ipcbus_view_get(settings,"attempts"),&attempts);
	if(entries<1||bytes<4096||max_ttl<0||negative<0||ndots<0||ndots>15||
	   timeout<100||timeout>10000||attempts<1||attempts>4){
		snprintf(message,size,"invalid DNS settings");
		return EINVAL;
	}
	d->max_entries=MIN((size_t)entries,(size_t)DNSD_CACHE_ENTRIES);
	d->max_bytes=MIN((size_t)bytes,(size_t)DNSD_CACHE_BYTES);
	d->max_ttl=(uint64_t)max_ttl;
	d->max_negative_ttl=(uint64_t)negative;
	d->ndots=(unsigned)ndots;
	d->timeout_ms=(unsigned)timeout;
	d->attempts=(unsigned)attempts;
	return 0;
}

static bool identity(dnsd*d,const ipcbus_message*msg){
	const char*epoch=view_string(msg->value,"epoch");
	int64_t generation;
	return msg->uid==0&&msg->tgid==d->controller_tgid&&
		msg->bus==d->controller_bus&&epoch&&!strcmp(epoch,d->epoch)&&
		ipcbus_view_int(ipcbus_view_get(msg->value,"child_generation"),
			&generation)&&(uint64_t)generation==d->child_generation;
}

static void notify_ready(dnsd*d){
	ipcbus_value*args=ipcbus_value_map();
	if(!args)return;
	ipcbus_value_set(args,"epoch",ipcbus_value_string(d->epoch));
	ipcbus_value_set(args,"child_generation",ipcbus_value_int(
		(int64_t)d->child_generation));
	ipcbus_value_set(args,"config_generation",ipcbus_value_int(
		(int64_t)d->config_generation));
	parent_call(d,"Ready",args);
}

static bool listener_link_known(ipcbus_view listeners,dnsd_link*links,
	size_t count){
	for(size_t i=0;i<ipcbus_view_count(listeners);i++){
		const char*id=view_string(ipcbus_view_at(listeners,i),"link");
		bool found=!id;
		for(size_t j=0;id&&j<count;j++)if(!strcmp(id,links[j].id))found=true;
		if(!found)return false;
	}
	return true;
}

static int configure(dnsd*d,ipcbus_call*call,ipcbus_view value){
	ipcbus_view listeners=ipcbus_view_get(value,"listeners");
	size_t nlinks=ipcbus_view_count(ipcbus_view_get(value,"links"));
	dnsd_link*links=NULL;
	int64_t generation;
	char message[160];
	int r;
	if(!ipcbus_view_int(ipcbus_view_get(value,"config_generation"),&generation)||
	   generation<0)return error(call,EINVAL,"invalid DNS generation");
	if(nlinks>DNSD_MAX_LINKS)return error(call,ENOSPC,"too many DNS links");
	if(nlinks&&!(links=calloc(nlinks,sizeof(*links))))
		return error(call,ENOMEM,"allocate DNS links");
	for(size_t i=0;i<nlinks;i++)
		if((r=parse_link(ipcbus_view_at(ipcbus_view_get(value,"links"),i),
		   &links[i],(uint64_t)generation,message,sizeof(message)))){
			free(links);
			return error(call,r,message);
		}
	if(!listener_link_known(listeners,links,nlinks)){
		free(links);
		return error(call,EINVAL,"DNS listener link is not configured");
	}
	if((r=dnsd_listener_update(d,listeners,message,sizeof(message)))){
		free(links);
		strlcpy(d->state,"degraded",sizeof(d->state));
		strlcpy(d->last_error,message,sizeof(d->last_error));
		publish_state(d);
		dnsd_publish(d,"listener-error",message);
		return error(call,r,message);
	}
	memcpy(d->links,links,sizeof(*links)*nlinks);
	d->nlinks=nlinks;
	free(links);
	if((r=parse_settings(d,ipcbus_view_get(value,"settings"),message,
	   sizeof(message)))){
		strlcpy(d->state,"degraded",sizeof(d->state));
		strlcpy(d->last_error,message,sizeof(d->last_error));
		publish_state(d);
		return error(call,r,message);
	}
	d->conf4=ipcbus_view_bool(ipcbus_view_get(value,"configured4"),
		(bool*)&(bool){true});
	d->conf6=ipcbus_view_bool(ipcbus_view_get(value,"configured6"),
		(bool*)&(bool){false});
	r=dnsd_local_static_set(d,ipcbus_view_get(value,"static"));
	if(!r)r=dnsd_local_set(d,ipcbus_view_get(value,"local"),net_now_ms());
	if(r){
		strlcpy(d->state,"degraded",sizeof(d->state));
		strlcpy(d->last_error,"invalid DNS local records",sizeof(d->last_error));
		publish_state(d);
		return error(call,r,d->last_error);
	}
	d->config_generation=(uint64_t)generation;
	d->generation++;
	{
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_int(&w,(int64_t)d->generation);
		ipcbus_property_set_writer(d->generation_prop,&w);
		ipcbus_writer_fini(&w);
	}
	dnsd_cache_clear(d);
	d->configured=true;
	d->ready=true;
	d->ready_pending=false;
	strlcpy(d->state,"ready",sizeof(d->state));
	d->last_error[0]=0;
	publish_state(d);
	dnsd_publish(d,"config-applied",NULL);
	notify_ready(d);
	return reply(call,NULL);
}

static uint16_t type_value(const char*text){
	if(!text)return 0;
	if(!strcasecmp(text,"A"))return DNS_TYPE_A;
	if(!strcasecmp(text,"AAAA"))return DNS_TYPE_AAAA;
	if(!strcasecmp(text,"CNAME"))return DNS_TYPE_CNAME;
	if(!strcasecmp(text,"PTR"))return DNS_TYPE_PTR;
	if(!strcasecmp(text,"SRV"))return DNS_TYPE_SRV;
	if(!strcasecmp(text,"TXT"))return DNS_TYPE_TXT;
	return 0;
}

static int32_t resolve_method(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data){
	dnsd*d=data;
	const char*name=view_string(msg->value,"name");
	const char*type_text=view_string(msg->value,"type");
	const char*link=view_string(msg->value,"link");
	uint8_t*packet;
	size_t length=0;
	uint32_t ttl=0;
	char source[24];
	bool search=true;
	int64_t class_=DNS_CLASS_IN;
	uint16_t type;
	int r;
	(void)bus;
	if(!name||strlen(name)>253||!(type=type_value(type_text)))
		return error(call,EINVAL,"invalid resolve request");
	if(!(packet=malloc(DNSD_PACKET_MAX)))return error(call,ENOMEM,"DNS query");
	(void)ipcbus_view_bool(ipcbus_view_get(msg->value,"search"),&search);
	(void)ipcbus_view_int(ipcbus_view_get(msg->value,"class"),&class_);
	if(class_!=DNS_CLASS_IN)return error(call,EINVAL,"invalid DNS class");
	r=dnsd_query(d,name,type,(uint16_t)class_,link,search,msg->uid,packet,
		DNSD_PACKET_MAX,&length,&ttl,source,sizeof(source),d->generation);
	if(r){free(packet);return error(call,r,"DNS query failed");}
	{
		cJSON*answer=dnsd_resolve_json(d,name,type,packet,length,source,
			net_now_ms());
		if(!answer){free(packet);return error(call,ENOMEM,"encode DNS answer");}
		r=reply(call,answer);
		cJSON_Delete(answer);
	}
	free(packet);
	return r;
}

static int32_t query_method(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data){
	dnsd*d=data;
	const char*name=view_string(msg->value,"name");
	const char*link=view_string(msg->value,"link");
	uint8_t*packet;
	size_t length=0;
	uint32_t ttl=0;
	char source[24],canonical[DNSD_NAME_MAX];
	int64_t type,class_=DNS_CLASS_IN;
	bool search=false;
	int r;
	(void)bus;
	if(!name||strlen(name)>253||
	   !ipcbus_view_int(ipcbus_view_get(msg->value,"type"),&type)||
	   type<=0||type>65535)return error(call,EINVAL,"invalid DNS query");
	(void)ipcbus_view_int(ipcbus_view_get(msg->value,"class"),&class_);
	if(class_<=0||class_>65535)return error(call,EINVAL,"invalid DNS class");
	(void)ipcbus_view_bool(ipcbus_view_get(msg->value,"search"),&search);
	if(!(packet=malloc(DNSD_PACKET_MAX)))return error(call,ENOMEM,"DNS query");
	r=dnsd_query(d,name,(uint16_t)type,(uint16_t)class_,link,search,msg->uid,
		packet,DNSD_PACKET_MAX,&length,&ttl,source,sizeof(source),
		d->generation);
	if(r){free(packet);return error(call,r,"DNS query failed");}
	{
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"rcode");
		ipcbus_write_int(&w,packet[3]&15U);
		ipcbus_write_key(&w,"packet");
		ipcbus_write_blob(&w,packet,length);
		ipcbus_write_key(&w,"source");
		ipcbus_write_string(&w,source);
		ipcbus_write_key(&w,"config_generation");
		ipcbus_write_int(&w,(int64_t)d->generation);
		if(!dnsd_canonical(packet,length,canonical,sizeof(canonical))){
			ipcbus_write_key(&w,"canonical");
			ipcbus_write_string(&w,canonical);
		}
		ipcbus_write_map_end(&w);
		r=ipcbus_reply_writer(call,0,&w);
		ipcbus_writer_fini(&w);
	}
	free(packet);
	return r<0?-errno:r;
}

static int32_t get_config_method(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data){
	dnsd*d=data;
	cJSON*answer=cJSON_CreateObject(),*search=cJSON_CreateArray();
	int r;
	(void)bus;(void)msg;
	if(!answer||!search){cJSON_Delete(answer);cJSON_Delete(search);
		return error(call,ENOMEM,"encode DNS config");}
	cJSON_AddNumberToObject(answer,"config_generation",(double)d->config_generation);
	cJSON_AddBoolToObject(answer,"configured4",d->conf4);
	cJSON_AddBoolToObject(answer,"configured6",d->conf6);
	cJSON_AddNumberToObject(answer,"ndots",d->ndots);
	for(size_t i=0;i<d->nlinks;i++)
		for(size_t j=0;j<d->links[i].nsearch;j++){
			bool found=false;
			for(cJSON*item=search->child;item;item=item->next)
				if(!strcmp(item->valuestring,d->links[i].search[j]))found=true;
			if(!found)cJSON_AddItemToArray(search,
				cJSON_CreateString(d->links[i].search[j]));
		}
	cJSON_AddItemToObject(answer,"search",search);
	r=reply(call,answer);
	cJSON_Delete(answer);
	return r;
}

static int32_t flush_method(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data){
	dnsd*d=data;
	const char*name=view_string(msg->value,"name");
	const char*link=view_string(msg->value,"link");
	cJSON*answer;
	size_t removed;
	int r;
	(void)bus;
	if(msg->uid!=0)return error(call,EACCES,"DNS flush requires root");
	removed=dnsd_cache_flush(d,name,link);
	if(!(answer=cJSON_CreateObject()))return error(call,ENOMEM,"flush");
	cJSON_AddNumberToObject(answer,"removed",(double)removed);
	r=reply(call,answer);
	cJSON_Delete(answer);
	if(!r)dnsd_publish(d,"cache-flushed",NULL);
	return r;
}

static int32_t control_named(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*data,const char*name){
	dnsd*d=data;
	(void)bus;
	if(!identity(d,msg))return error(call,EACCES,"child identity mismatch");
	if(!strcmp(name,"Configure"))return configure(d,call,msg->value);
	if(!strcmp(name,"SetLeases")){
		int64_t generation;
		int r=dnsd_local_set(d,ipcbus_view_get(msg->value,"records"),
			net_now_ms());
		if(ipcbus_view_int(ipcbus_view_get(msg->value,"config_generation"),
		   &generation)&&generation>=0)d->config_generation=(uint64_t)generation;
		if(r)return error(call,r,"replace DNS local records");
		publish_state(d);
		return reply(call,NULL);
	}
	if(!strcmp(name,"Shutdown")){
		d->stop=1;
		return reply(call,NULL);
	}
	return error(call,EOPNOTSUPP,"control method not available");
}

#define CONTROL_METHOD(_name) \
static int32_t control_##_name(int bus,ipcbus_call*call, \
	const ipcbus_message*msg,void*data){ \
	(void)bus;return control_named(bus,call,msg,data,#_name); \
}
CONTROL_METHOD(Configure)
CONTROL_METHOD(SetLeases)
CONTROL_METHOD(Shutdown)

#define PUBLIC_METHOD(_name) \
static int32_t public_method_##_name(int bus,ipcbus_call*call, \
	const ipcbus_message*msg,void*data){ \
	(void)bus;return _name##_method(bus,call,msg,data); \
}
PUBLIC_METHOD(resolve)
PUBLIC_METHOD(query)
PUBLIC_METHOD(get_config)
PUBLIC_METHOD(flush)

static void parent_event(int bus,int sub,const ipcbus_message*msg,void*data){
	dnsd*d=data;
	(void)bus;(void)sub;
	if(msg->type==IPCBUS_MSG_LOST||msg->type==IPCBUS_MSG_HANGUP)d->stop=1;
}

static void signal_stop(int number){
	(void)number;
	if(running)running->stop=1;
}

static __attribute__((noinline)) uint64_t child_hello(dnsd*d){
	ipcbus_value*args=ipcbus_value_map();ipcbus_result hello={0};
	int64_t controller_pid,controller_bus,heartbeat;
	if(!args)return 0;
	ipcbus_value_set(args,"epoch",ipcbus_value_string(d->epoch));
	ipcbus_value_set(args,"child_generation",ipcbus_value_int(
		(int64_t)d->child_generation));
	ipcbus_value_set(args,"version",ipcbus_value_int(1));
	if(ipcbus_call_method(d->bus,DNSD_PARENT_CHILD,"Hello",args,&hello)<0){
		ipcbus_value_free(args);
		return 0;
	}
	ipcbus_value_free(args);
	if(hello.status<0||!ipcbus_view_int(ipcbus_view_get(hello.value,
		"controller_tgid"),&controller_pid)||
	   !ipcbus_view_int(ipcbus_view_get(hello.value,"controller_bus"),
		&controller_bus)||
	   !ipcbus_view_int(ipcbus_view_get(hello.value,"heartbeat_ms"),
		&heartbeat)||controller_pid!=getppid()||controller_bus<=0||
	   heartbeat<=0){
		ipcbus_result_release(d->bus,&hello);
		return 0;
	}
	d->controller_tgid=(pid_t)controller_pid;
	d->controller_bus=(uint64_t)controller_bus;
	ipcbus_result_release(d->bus,&hello);
	return (uint64_t)heartbeat;
}

static int drop_privileges(void){
	struct __user_cap_header_struct header={
		.version=_LINUX_CAPABILITY_VERSION_3,
		.pid=0,
	};
	struct __user_cap_data_struct caps[2]={{0}};
	if(setgroups(0,NULL)<0)return errno;
	if(setgid(NETD_DNS_GID)<0)return errno;
	if(prctl(PR_SET_KEEPCAPS,1,0,0,0)<0)return errno;
	if(setuid(NETD_DNS_UID)<0)return errno;
	if(prctl(PR_SET_KEEPCAPS,0,0,0,0)<0)return errno;
	caps[0].permitted=(1U<<CAP_NET_RAW)|(1U<<CAP_NET_BIND_SERVICE);
	caps[0].effective=caps[0].permitted;
	if(capset(&header,caps)<0)return errno;
	return 0;
}

static int create_objects(dnsd*d){
	static const struct{const char*name;ipcbus_method_cb cb;}control[]={
		{"Configure",control_Configure},
		{"SetLeases",control_SetLeases},
		{"Shutdown",control_Shutdown},
	};
	static const struct{const char*name;ipcbus_method_cb cb;}public[]={
		{"Resolve",public_method_resolve},
		{"Query",public_method_query},
		{"GetConfig",public_method_get_config},
		{"Flush",public_method_flush},
	};
	int handle;
	if(ipcbus_set_policy(d->bus,DNSD_BUS_PATH,NETD_DNS_UID,-1)<0||
	   ipcbus_set_mode(d->bus,0500)<0)return errno;
	d->events=ipcbus_create_channel(d->bus,DNSD_BUS_PATH,"Events");
	d->epoch_prop=ipcbus_create_property(d->bus,DNSD_BUS_PATH,"Epoch",
		IPCBUS_PROP_READONLY,NULL,NULL,NULL);
	d->generation_prop=ipcbus_create_property(d->bus,DNSD_BUS_PATH,"Generation",
		IPCBUS_PROP_READONLY,NULL,NULL,NULL);
	d->state_prop=ipcbus_create_property(d->bus,DNSD_BUS_PATH,"State",
		IPCBUS_PROP_READONLY,NULL,NULL,NULL);
	if(d->events<0||d->epoch_prop<0||d->generation_prop<0||d->state_prop<0)
		return errno;
	if(ipcbus_chmod(d->events,0444)<0||ipcbus_chmod(d->epoch_prop,0444)<0||
	   ipcbus_chmod(d->generation_prop,0444)<0||
	   ipcbus_chmod(d->state_prop,0444)<0)return errno;
	for(size_t i=0;i<ARRAY_SIZE(public);i++)
		if((handle=ipcbus_create_method(d->bus,DNSD_BUS_PATH,public[i].name,
		   public[i].cb,d))<0||ipcbus_chmod(handle,0555)<0)return errno;
	{
		ipcbus_writer w;
		ipcbus_writer_init(&w,NULL,0);ipcbus_write_string(&w,d->epoch);
		ipcbus_property_set_writer(d->epoch_prop,&w);ipcbus_writer_fini(&w);
		ipcbus_writer_init(&w,NULL,0);ipcbus_write_int(&w,0);
		ipcbus_property_set_writer(d->generation_prop,&w);ipcbus_writer_fini(&w);
	}
	d->control_events=ipcbus_create_channel(d->bus,DNSD_CONTROL,"Events");
	if(d->control_events<0||ipcbus_chmod(d->control_events,0400)<0)
		return errno;
	for(size_t i=0;i<ARRAY_SIZE(control);i++){
		handle=ipcbus_create_method(d->bus,DNSD_CONTROL,control[i].name,
			control[i].cb,d);
		if(handle<0||ipcbus_chmod(handle,0500)<0)return errno;
		if(!strcmp(control[i].name,"Configure"))d->control_configure=handle;
		else if(!strcmp(control[i].name,"SetLeases"))d->control_leases=handle;
		else if(!strcmp(control[i].name,"Shutdown"))d->control_shutdown=handle;
	}
	return 0;
}

int dnsd_main(int argc,char**argv){
	dnsd*d=calloc(1,sizeof(*d));
	struct pollfd*fds=NULL;
	struct rlimit core={0};
	uint64_t heartbeat,deadline;
	int result=1;
	if(!d)return 1;
	d->bus=d->events=d->control_events=-1;
	d->state_prop=d->epoch_prop=d->generation_prop=-1;
	d->control_configure=d->control_leases=d->control_shutdown=-1;
	d->max_entries=DNSD_CACHE_ENTRIES;
	d->max_bytes=DNSD_CACHE_BYTES;
	d->max_ttl=86400;
	d->max_negative_ttl=300;
	d->ndots=1;
	d->timeout_ms=2000;
	d->attempts=2;
	strlcpy(d->state,"starting",sizeof(d->state));
	if(argc!=5||strcmp(argv[1],"--parent-epoch")||
	   strcmp(argv[3],"--generation"))goto bad_argv;
	if(strlen(argv[2])!=32||!strcmp(argv[4],"0"))goto bad_argv;
	{
		char*end;unsigned long long generation=strtoull(argv[4],&end,10);
		if(*end||generation>INT_MAX)goto bad_argv;
		d->child_generation=generation;
	}
	strlcpy(d->epoch,argv[2],sizeof(d->epoch));
	(void)setrlimit(RLIMIT_CORE,&core);
	(void)prctl(PR_SET_DUMPABLE,0UL,0UL,0UL,0UL);
	if((d->bus=ipcbus_create())<0)goto done;
	if((result=create_objects(d)))goto done;
	if(ipcbus_watch_property(d->bus,DNSD_PARENT_CHILD,"State",parent_event,d)<0)
		goto done;
	if((result=dnsd_hosts_load(d,"/etc/hosts")))goto done;
	if((result=drop_privileges()))goto done;
	if(!(heartbeat=child_hello(d))){result=EPROTO;goto done;}
	deadline=net_now_ms()+heartbeat;
	if(!(fds=calloc(DNSD_MAX_LISTENERS*4+1,sizeof(*fds)))){result=ENOMEM;goto done;}
	running=d;
	signal(SIGTERM,signal_stop);signal(SIGINT,signal_stop);
	signal(SIGPIPE,SIG_IGN);
	while(!d->stop){
		size_t count=1,extra=0;
		uint64_t now=net_now_ms();
		int timeout=1000;
		fds[0]=(struct pollfd){.fd=d->bus,.events=POLLIN};
		if((result=dnsd_listener_fds(d,fds+1,DNSD_MAX_LISTENERS*4,&extra)))
			goto done;
		count+=extra;
		(void)dnsd_listener_poll(d,now);
		if(deadline<=now)timeout=0;
		else if(deadline-now<INT_MAX&&(int)(deadline-now)<timeout)
			timeout=(int)(deadline-now);
		if(poll(fds,count,timeout)<0&&errno!=EINTR){result=errno;goto done;}
		if(fds[0].revents&&ipcbus_poll(d->bus,0)<0&&errno!=EINTR){
			result=errno;
			goto done;
		}
		for(size_t i=1;i<count;i++)if(fds[i].revents){
			(void)dnsd_listener_data(d,fds[i].fd,fds[i].revents,
				net_now_ms());
		}
		now=net_now_ms();
		if(now>=deadline){
			ipcbus_value*args=ipcbus_value_map();
			if(args){
				ipcbus_value_set(args,"epoch",ipcbus_value_string(d->epoch));
				ipcbus_value_set(args,"child_generation",ipcbus_value_int(
					(int64_t)d->child_generation));
				ipcbus_value_set(args,"config_generation",ipcbus_value_int(
					(int64_t)d->config_generation));
				parent_call(d,"Heartbeat",args);
			}
			deadline=now+heartbeat;
		}
	}
	result=0;
done:
	dnsd_listener_close(d);
	free(fds);
	if(d->bus>=0)ipcbus_destroy(d->bus);
	free(d);
	return result;
bad_argv:
	fprintf(stderr,"usage: dnsd --parent-epoch EPOCH --generation N\n");
	free(d);
	return 2;
}
