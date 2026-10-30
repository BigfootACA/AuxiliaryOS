/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<errno.h>
#include<fcntl.h>
#include<net/if.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>
#include<conf.h>
#include"../nettools.h"
#include"netd.h"

#define CONFIG_FAIL(...) do{snprintf(error,size,__VA_ARGS__);return EINVAL;}while(0)

static void profiles_rebuild(netd*n);

static bool object_keys(const cJSON*object,const char*const*keys,size_t count){
	if(!cJSON_IsObject(object))return false;
	for(const cJSON*item=object->child;item;item=item->next){
		size_t i;
		for(i=0;i<count;i++)if(!strcmp(item->string,keys[i]))break;
		if(i==count)return false;
	}
	return true;
}

static bool valid_string(const cJSON*object,const char*key,bool optional,
	size_t min,size_t max){
	const cJSON*value=cJSON_GetObjectItemCaseSensitive(object,key);
	size_t length;
	if(!value)return optional;
	if(!cJSON_IsString(value))return false;
	length=strlen(value->valuestring);
	return length>=min&&length<=max;
}

static bool valid_int(const cJSON*object,const char*key,bool optional,int min,
	int max){
	const cJSON*value=cJSON_GetObjectItemCaseSensitive(object,key);
	if(!value)return optional;
	return cJSON_IsNumber(value)&&value->valuedouble>=min&&
		value->valuedouble<=max&&value->valuedouble==(double)(int)value->valuedouble;
}

static bool valid_bool(const cJSON*object,const char*key,bool optional){
	const cJSON*value=cJSON_GetObjectItemCaseSensitive(object,key);
	return !value?optional:cJSON_IsBool(value);
}

static bool valid_hex(const char*text,size_t min,size_t max){
	size_t length;
	if(!text||(length=strlen(text))<min||length>max||(length&1))return false;
	for(size_t i=0;i<length;i++)
		if(!((text[i]>='0'&&text[i]<='9')||
		   (text[i]>='a'&&text[i]<='f')))return false;
	return true;
}

static bool valid_id(const char*text){
	size_t length;
	if(!text||!(length=strlen(text))||length>=NETD_ID_MAX)return false;
	for(size_t i=0;i<length;i++)
		if(!((text[i]>='a'&&text[i]<='z')||
		   (text[i]>='A'&&text[i]<='Z')||
		   (text[i]>='0'&&text[i]<='9')||text[i]=='_'||
		   text[i]=='-'||text[i]=='.'))return false;
	return true;
}

static bool valid_interface(const char*text){
	size_t length;
	if(!text||!(length=strlen(text))||length>=IFNAMSIZ)return false;
	for(size_t i=0;i<length;i++)
		if(!((text[i]>='a'&&text[i]<='z')||
		   (text[i]>='A'&&text[i]<='Z')||
		   (text[i]>='0'&&text[i]<='9')||text[i]=='_'||
		   text[i]=='-'||text[i]=='.'||text[i]=='*'))return false;
	return true;
}

static bool valid_unicast(const char*text,bool prefix,unsigned family){
	char copy[INET6_ADDRSTRLEN+8];
	char*slash;
	unsigned max;
	unsigned char bytes[16];
	if(!text||strlen(text)>=sizeof(copy))return false;
	strlcpy(copy,text,sizeof(copy));
	slash=strchr(copy,'/');
	if(slash){
		char*end;
		unsigned long value;
		if(!prefix)return false;
		*slash++=0;
		value=strtoul(slash,&end,10);
		if(!*slash||*end)return false;
		max=family==AF_INET?32:128;
		if(value>max)return false;
	}
	if(inet_pton(family,copy,bytes)!=1)return false;
	if(family==AF_INET){
		if(bytes[0]==0||bytes[0]==127||bytes[0]>=224||
		   (bytes[0]==169&&bytes[1]==254))return false;
	}else if((bytes[0]&0xfe)==0xfc||bytes[0]==0xff||
		(bytes[0]==0xfe&&(bytes[1]&0xc0)==0x80))return false;
	return true;
}

static bool valid_domain(const char*text){
	size_t length;
	if(!text||!(length=strlen(text))||length>253)return false;
	for(size_t i=0;i<length;i++){
		unsigned char c=text[i];
		if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||
		   c=='-'||c=='.'||c=='_'))return false;
	}
	return true;
}

static int validate_strings(const cJSON*object,const char*key,bool optional,
	size_t max,bool addresses,bool prefix){
	const cJSON*array=cJSON_GetObjectItemCaseSensitive(object,key);
	if(!array)return optional?0:EINVAL;
	if(!cJSON_IsArray(array)||cJSON_GetArraySize(array)>(int)max)return EINVAL;
	for(const cJSON*item=array->child;item;item=item->next){
		if(!cJSON_IsString(item))return EINVAL;
		if(addresses){
			if(!valid_unicast(item->valuestring,prefix,AF_INET)&&
			   !valid_unicast(item->valuestring,prefix,AF_INET6))return EINVAL;
		}else if(!valid_domain(item->valuestring))return EINVAL;
	}
	return 0;
}

static int validate_route(const cJSON*route){
	static const char*const keys[]={"destination","gateway","metric"};
	const cJSON*destination;
	const char*gateway;
	int family;
	if(!object_keys(route,keys,ARRAY_SIZE(keys)))return EINVAL;
	if(!valid_string(route,"destination",false,1,64)||
	   !valid_string(route,"gateway",true,1,64)||
	   !valid_int(route,"metric",true,0,32766))return EINVAL;
	destination=cJSON_GetObjectItemCaseSensitive(route,"destination");
	gateway=net_json_string(route,"gateway",NULL);
	if(!strcmp(destination->valuestring,"default")){
		if(!gateway)return EINVAL;
		family=strchr(gateway,':')?AF_INET6:AF_INET;
	}else if(!valid_unicast(destination->valuestring,true,
		strchr(destination->valuestring,':')?AF_INET6:AF_INET))return EINVAL;
	else family=strchr(destination->valuestring,':')?AF_INET6:AF_INET;
	if(gateway&&!valid_unicast(gateway,false,family))return EINVAL;
	return 0;
}

static int validate_routes(const cJSON*object,bool optional){
	const cJSON*array=cJSON_GetObjectItemCaseSensitive(object,"routes");
	if(!array)return optional?0:EINVAL;
	if(!cJSON_IsArray(array)||cJSON_GetArraySize(array)>NETD_MAX_ROUTES)return EINVAL;
	for(const cJSON*route=array->child;route;route=route->next)
		if(validate_route(route))return EINVAL;
	return 0;
}

static int validate_dns(const cJSON*object,bool required){
	static const char*const keys[]={"servers","search","route_domains",
		"default_route","use_dhcp","use_ra"};
	if(!object_keys(object,keys,ARRAY_SIZE(keys)))return EINVAL;
	if(!required&&!object->child)return 0;
	if(validate_strings(object,"servers",true,8,true,false)||
	   validate_strings(object,"search",true,6,false,false)||
	   validate_strings(object,"route_domains",true,16,false,false)||
	   !valid_bool(object,"default_route",true)||
	   !valid_bool(object,"use_dhcp",true)||!valid_bool(object,"use_ra",true))
		return EINVAL;
	return 0;
}

static int validate_network(const cJSON*network){
	static const char*const keys[]={"interface","up","mtu","mac","addresses",
		"routes","dhcp","dhcp-wait","dns","ipv6","dhcp_client","metric",
		"never_default","required4"};
	static const char*const ipv6_keys[]={"autoconf","accept_ra","required"};
	static const char*const dhcp_keys[]={"timeout_ms","client_id_hex","hostname",
		"use_mtu","use_routes"};
	const cJSON*addresses,*ipv6,*dhcp_client,*dns;
	bool dhcp,ipv6_required=false;
	unsigned ipv4=0;
	if(!object_keys(network,keys,ARRAY_SIZE(keys))||
	   !valid_string(network,"interface",false,1,IFNAMSIZ-1)||
	   !valid_bool(network,"up",true)||!valid_int(network,"mtu",true,68,65535)||
	   !valid_string(network,"mac",true,17,17)||
	   !valid_bool(network,"dhcp",true)||!valid_bool(network,"dhcp-wait",true)||
	   !valid_int(network,"metric",true,0,32766)||
	   !valid_bool(network,"never_default",true)||
	   !valid_bool(network,"required4",true))return EINVAL;
	if(!valid_interface(net_json_string(network,"interface","")))return EINVAL;
	{
		const char*mac=net_json_string(network,"mac",NULL);
		uint8_t bytes[6];
		if(mac&&net_parse_hardware(mac,bytes,sizeof(bytes)))return EINVAL;
	}
	if(validate_strings(network,"addresses",true,NETD_MAX_ADDRESSES,true,true)||
	   validate_routes(network,true))return EINVAL;
	addresses=cJSON_GetObjectItemCaseSensitive(network,"addresses");
	for(const cJSON*item=addresses?addresses->child:NULL;item;item=item->next)
		if(!strchr(item->valuestring,':'))ipv4++;
	dhcp=net_json_bool(network,"dhcp",false);
	if(dhcp&&ipv4)return EINVAL;
	if(net_json_bool(network,"dhcp-wait",false)&&!dhcp)return EINVAL;
	dns=cJSON_GetObjectItemCaseSensitive(network,"dns");
	if(dns&&validate_dns(dns,false))return EINVAL;
	ipv6=cJSON_GetObjectItemCaseSensitive(network,"ipv6");
	if(ipv6){
		if(!object_keys(ipv6,ipv6_keys,ARRAY_SIZE(ipv6_keys))||
		   !valid_bool(ipv6,"autoconf",true)||
		   !valid_bool(ipv6,"accept_ra",true)||
		   !valid_bool(ipv6,"required",true))return EINVAL;
		ipv6_required=net_json_bool(ipv6,"required",false);
	}
	if(ipv6_required&&net_json_int(network,"mtu",1280,68,65535)<1280)
		return EINVAL;
	dhcp_client=cJSON_GetObjectItemCaseSensitive(network,"dhcp_client");
	if(dhcp_client){
		if(!object_keys(dhcp_client,dhcp_keys,ARRAY_SIZE(dhcp_keys))||
		   !valid_int(dhcp_client,"timeout_ms",true,1000,300000)||
		   !valid_string(dhcp_client,"client_id_hex",true,2,128)||
		   !valid_string(dhcp_client,"hostname",true,1,255)||
		   !valid_bool(dhcp_client,"use_mtu",true)||
		   !valid_bool(dhcp_client,"use_routes",true))return EINVAL;
		if(net_json_string(dhcp_client,"client_id_hex",NULL)&&
		   !valid_hex(net_json_string(dhcp_client,"client_id_hex",NULL),
			2,128))return EINVAL;
	}
	return 0;
}

static int validate_profile(const cJSON*profile){
	static const char*const keys[]={"id","name","type","autoconnect",
		"priority","match","network","wifi","cellular","ppp"};
	static const char*const match_keys[]={"mac","driver","kind"};
	const cJSON*match=cJSON_GetObjectItemCaseSensitive(profile,"match");
	const char*type=net_json_string(profile,"type",NULL);
	int extras=0;
	if(!object_keys(profile,keys,ARRAY_SIZE(keys))||
	   !valid_string(profile,"id",false,1,NETD_ID_MAX-1)||
	   !valid_string(profile,"name",false,1,NETD_NAME_MAX-1)||
	   !valid_string(profile,"type",false,1,15)||
	   !valid_bool(profile,"autoconnect",true)||
	   !valid_int(profile,"priority",true,0,32766)||!type)return EINVAL;
	if(!valid_id(net_json_string(profile,"id",NULL)))return EINVAL;
	if(match&&(!object_keys(match,match_keys,ARRAY_SIZE(match_keys))||
	   !valid_string(match,"mac",true,1,64)||
	   !valid_string(match,"driver",true,1,64)||
	   !valid_string(match,"kind",true,1,32)))return EINVAL;
	if(!cJSON_GetObjectItemCaseSensitive(profile,"network")||
	   validate_network(cJSON_GetObjectItemCaseSensitive(profile,"network")))
		return EINVAL;
	if(cJSON_GetObjectItemCaseSensitive(profile,"wifi"))extras++;
	if(cJSON_GetObjectItemCaseSensitive(profile,"cellular"))extras++;
	if(cJSON_GetObjectItemCaseSensitive(profile,"ppp"))extras++;
	if(!strcmp(type,"wired")&&extras)return EINVAL;
	if(strcmp(type,"wired")&&strcmp(type,"wifi")&&strcmp(type,"cellular")&&
	   strcmp(type,"ppp"))return EINVAL;
	if(strcmp(type,"wired")&&extras!=1)return EINVAL;
	return 0;
}

int netd_config_default(cJSON**out){
	const char*text=
		"{\"schema\":1,\"revision\":1,"
		"\"policy\":{\"wired_metric\":100,\"wifi_metric\":600,"
		"\"cellular_metric\":700,\"autoconnect\":true,\"airplane\":false},"
		"\"profiles\":[{\"id\":\"wired-default\",\"name\":\"Wired\","
		"\"type\":\"wired\",\"autoconnect\":true,\"priority\":0,"
		"\"match\":{\"kind\":\"ethernet\"},"
		"\"network\":{\"interface\":\"eth*\",\"up\":true,\"addresses\":[],"
		"\"routes\":[],\"dhcp\":true,\"dhcp-wait\":false,"
		"\"dns\":{\"servers\":[],\"search\":[],\"route_domains\":[],"
		"\"default_route\":true,\"use_dhcp\":true,\"use_ra\":true},"
		"\"ipv6\":{\"autoconf\":true,\"accept_ra\":true,\"required\":false},"
		"\"dhcp_client\":{\"timeout_ms\":45000,\"use_mtu\":true,"
		"\"use_routes\":true},\"metric\":100,\"never_default\":false,"
		"\"required4\":false}}],"
		"\"dns\":{\"cache_entries\":1024,\"cache_bytes\":4194304,"
		"\"max_ttl\":86400,\"max_negative_ttl\":300,\"ndots\":1,"
		"\"timeout_ms\":2000,\"attempts\":2,\"static_records\":[]},"
		"\"dhcp_servers\":[]}";
	if(!(*out=net_json_load(text,strlen(text))))return errno;
	return 0;
}

int netd_config_validate(netd*n,cJSON*value,char*error,size_t size){
	static const char*const root_keys[]={"schema","revision","policy",
		"profiles","dns","dhcp_servers"};
	static const char*const policy_keys[]={"wired_metric","wifi_metric",
		"cellular_metric","autoconnect","airplane"};
	static const char*const dns_keys[]={"cache_entries","cache_bytes",
		"max_ttl","max_negative_ttl","ndots","timeout_ms","attempts",
		"static_records"};
	const cJSON*profiles,*policy,*dns,*servers;
	(void)n;
	if(!object_keys(value,root_keys,ARRAY_SIZE(root_keys))||
	   !valid_int(value,"schema",false,1,1)||
	   !valid_int(value,"revision",false,1,INT_MAX))CONFIG_FAIL("invalid root");
	policy=cJSON_GetObjectItemCaseSensitive(value,"policy");
	if(!object_keys(policy,policy_keys,ARRAY_SIZE(policy_keys))||
	   !valid_int(policy,"wired_metric",false,0,32766)||
	   !valid_int(policy,"wifi_metric",false,0,32766)||
	   !valid_int(policy,"cellular_metric",false,0,32766)||
	   !valid_bool(policy,"autoconnect",false)||
	   !valid_bool(policy,"airplane",false))CONFIG_FAIL("invalid policy");
	profiles=cJSON_GetObjectItemCaseSensitive(value,"profiles");
	if(!cJSON_IsArray(profiles)||cJSON_GetArraySize(profiles)>NETD_MAX_PROFILES)
		CONFIG_FAIL("invalid profiles");
	for(const cJSON*profile=profiles->child;profile;profile=profile->next){
		const char*id;
		if(validate_profile(profile))CONFIG_FAIL("invalid profile");
		id=net_json_string(profile,"id",NULL);
		for(const cJSON*other=profiles->child;other!=profile;other=other->next)
			if(!strcmp(id,net_json_string(other,"id","")))CONFIG_FAIL("duplicate profile");
	}
	dns=cJSON_GetObjectItemCaseSensitive(value,"dns");
	if(!object_keys(dns,dns_keys,ARRAY_SIZE(dns_keys))||
	   !valid_int(dns,"cache_entries",false,1,1048576)||
	   !valid_int(dns,"cache_bytes",false,4096,16777216)||
	   !valid_int(dns,"max_ttl",false,0,2147483647)||
	   !valid_int(dns,"max_negative_ttl",false,0,2147483647)||
	   !valid_int(dns,"ndots",false,0,15)||
	   !valid_int(dns,"timeout_ms",false,100,10000)||
	   !valid_int(dns,"attempts",false,1,4)||
	   !cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(dns,"static_records")))
		CONFIG_FAIL("invalid dns");
	servers=cJSON_GetObjectItemCaseSensitive(value,"dhcp_servers");
	if(!cJSON_IsArray(servers)||cJSON_GetArraySize(servers)>8)
		CONFIG_FAIL("invalid dhcp servers");
	return 0;
}

static int conf_metadata(netd*n,const char*path,mode_t mode){
	static const char*const names[]={"SetOwner","SetGroup","SetMode","SetSave"};
	int64_t values[]={0,0,(int64_t)mode,0};
	for(size_t i=0;i<ARRAY_SIZE(names);i++){
		ipcbus_value*args=ipcbus_value_map();
		int r;
		if(!args)return ENOMEM;
		ipcbus_value_set(args,"path",ipcbus_value_string(path));
		ipcbus_value_set(args,"value",i==3?ipcbus_value_bool(false):
			ipcbus_value_int(values[i]));
		r=conf_request(n->bus,names[i],args,CONF_NAMESPACE_SYSTEM,NULL);
		ipcbus_value_free(args);
		if(r<0)return errno;
	}
	return 0;
}

static int config_conf_set(netd*n,cJSON*value){
	ipcbus_value*args=ipcbus_value_map();
	ipcbus_value*converted=NULL;
	int r;
	if(!args)return ENOMEM;
	if((r=net_json_to_bus(value,&converted)))goto done;
	ipcbus_value_set(args,"path",ipcbus_value_string(NETD_CONFIG_PATH));
	ipcbus_value_set(args,"value",converted);
	ipcbus_value_set(args,"tree",ipcbus_value_bool(true));
	if(conf_request(n->bus,"Set",args,CONF_NAMESPACE_SYSTEM,NULL)<0)r=errno;
	if(!r)r=conf_metadata(n,"/network",0700);
	if(!r)r=conf_metadata(n,NETD_CONFIG_PATH,0600);
done:
	ipcbus_value_free(converted);
	ipcbus_value_free(args);
	return r;
}

static int config_file_load(netd*n,cJSON**out,char*error,size_t size){
	char*buffer;
	size_t length;
	int r;
	if(!(buffer=malloc(256U*1024U+1)))return ENOMEM;
	if(net_read_regular(NETD_CONFIG_FILE,buffer,256U*1024U,&length)<0){
		r=errno;
		free(buffer);
		if(r==ENOENT)return ENOENT;
		snprintf(error,size,"%s: %s",NETD_CONFIG_FILE,strerror(r));
		return r;
	}
	buffer[length]=0;
	if(!(*out=net_json_load(buffer,length))){
		free(buffer);
		snprintf(error,size,"invalid durable config");
		return EINVAL;
	}
	free(buffer);
	if((r=netd_config_validate(n,*out,error,size))){
		cJSON_Delete(*out);
		*out=NULL;
		return r;
	}
	return 0;
}

static cJSON*config_from_confd(netd*n){
	ipcbus_value*stored=NULL;
	ipcbus_writer w;
	const void*data;
	size_t length;
	cJSON*value=NULL;
	if(conf_get(n->bus,CONF_NAMESPACE_SYSTEM,NETD_CONFIG_PATH,&stored)<0)
		return NULL;
	ipcbus_writer_init(&w,NULL,0);
	if(ipcbus_value_write(stored,&w)>=0&&
	   ipcbus_writer_finish(&w,&data,&length)>=0)
		(void)net_bus_to_json(ipcbus_view_root(data,length,NULL),&value);
	ipcbus_writer_fini(&w);
	ipcbus_value_free(stored);
	return value;
}

int netd_config_load(netd*n){
	char error[256]="";
	cJSON*value=NULL;
	int r;
	r=config_file_load(n,&value,error,sizeof(error));
	if(r==ENOENT){
		value=config_from_confd(n);
		if(value){
			r=netd_config_validate(n,value,error,sizeof(error));
			if(r){cJSON_Delete(value);value=NULL;}
		}
		if(!value)r=netd_config_default(&value);
	}
	if(r){snprintf(n->last_error,sizeof(n->last_error),"%s",error);return r;}
	cJSON_Delete(n->config);
	n->config=value;
	n->config_revision=(uint64_t)net_json_int(value,"revision",1,1,INT_MAX);
	profiles_rebuild(n);
	if(!n->generation)netd_generation(n);
	if((r=config_conf_set(n,value)))snprintf(n->last_error,sizeof(n->last_error),
		"confd: %s",strerror(r));
	if(r==ENOENT||r==ECONNREFUSED)r=0;
	return r;
}

static void profiles_rebuild(netd*n){
	cJSON*profiles=cJSON_GetObjectItemCaseSensitive(n->config,"profiles");
	netd_profile*old=NULL;
	size_t nold=n->nprofiles;
	if(nold&&(old=malloc(sizeof(*old)*nold)))memcpy(old,n->profiles,
		sizeof(*old)*nold);
	else nold=0;
	n->nprofiles=0;
	for(cJSON*profile=profiles?profiles->child:NULL;
	    profile&&n->nprofiles<ARRAY_SIZE(n->profiles);profile=profile->next){
		const char*id=net_json_string(profile,"id","");
		int summary_prop=-1,events=-1;
		bool ephemeral=false;
		unsigned owner=0;
		size_t match;
		for(match=0;match<nold;match++)
			if(!strcmp(old[match].id,id))break;
		if(match<nold){
			summary_prop=old[match].summary_prop;
			events=old[match].events;
			ephemeral=old[match].ephemeral;
			owner=old[match].owner;
		}
		netd_profile*p=&n->profiles[n->nprofiles++];
		memset(p,0,sizeof(*p));
		p->summary_prop=summary_prop;p->events=events;
		p->ephemeral=ephemeral;p->owner=owner;
		strlcpy(p->id,id,sizeof(p->id));
		strlcpy(p->name,net_json_string(profile,"name",""),sizeof(p->name));
		strlcpy(p->type,net_json_string(profile,"type","wired"),sizeof(p->type));
		p->autoconnect=net_json_bool(profile,"autoconnect",true);
		p->priority=net_json_int(profile,"priority",0,0,32766);
		p->value=profile;
	}
	free(old);
}

void netd_profiles_reload(netd*n){
	profiles_rebuild(n);
	netd_publish_profiles(n);
}

int netd_config_commit(netd*n,cJSON*value,bool persist,char*error,
	size_t size){
	cJSON*old=n->config;
	size_t length=0;
	char*text=NULL;
	int r;
	if((r=netd_config_validate(n,value,error,size)))return r;
	if(persist){
		if(!(text=net_json_print(value,&length))){
			snprintf(error,size,"out of memory");
			return ENOMEM;
		}
		if(mkdir(NETD_STATE_PATH,0700)<0&&errno!=EEXIST){
			r=errno;
			snprintf(error,size,"%s: %s",NETD_STATE_PATH,strerror(r));
			free(text);
			return r;
		}
	}
	n->config=value;
	if(n->bus>=0&&(r=config_conf_set(n,value))){
		n->config=old;
		snprintf(error,size,"confd: %s",strerror(r));
		free(text);
		return r;
	}
	if(persist&&net_write_atomic(NETD_CONFIG_FILE,text,length,0600)<0){
		r=errno;
		snprintf(error,size,"%s: %s",NETD_CONFIG_FILE,strerror(r));
		n->config=old;
		(void)config_conf_set(n,old);
		free(text);
		return r;
	}
	free(text);
	cJSON_Delete(old);
	n->config_revision=(uint64_t)net_json_int(value,"revision",1,1,INT_MAX);
	profiles_rebuild(n);
	netd_generation(n);
	return 0;
}

static int next_revision(netd*n,cJSON*value){
	cJSON*item=cJSON_GetObjectItemCaseSensitive(value,"revision");
	if(!item||!cJSON_IsNumber(item))return EINVAL;
	cJSON_SetNumberValue(item,(double)(n->config_revision+1));
	return 0;
}

int netd_profile_add(netd*n,const cJSON*value,bool persist,int expected,
	cJSON**result,char*error,size_t size){
	cJSON*copy=cJSON_Duplicate(n->config,1),*profiles,*item,*id;
	char allocated[NETD_ID_MAX];
	int r;
	if(!copy)return ENOMEM;
	if((uint64_t)expected!=n->config_revision){
		cJSON_Delete(copy);
		snprintf(error,size,"stale revision");
		return ESTALE;
	}
	profiles=cJSON_GetObjectItemCaseSensitive(copy,"profiles");
	item=cJSON_Duplicate(value,1);
	if(!item||!profiles){
		cJSON_Delete(item);
		cJSON_Delete(copy);
		return ENOMEM;
	}
	id=cJSON_GetObjectItemCaseSensitive(item,"id");
	if(!cJSON_IsString(id)||!id->valuestring[0]){
		snprintf(allocated,sizeof(allocated),"p%08x",++n->next_operation);
		id=cJSON_CreateString(allocated);
		if(!id||!cJSON_ReplaceItemInObjectCaseSensitive(item,"id",id)){
			cJSON_Delete(id);
			cJSON_Delete(item);
			cJSON_Delete(copy);
			return ENOMEM;
		}
	}
	if(!cJSON_AddItemToArray(profiles,item)){
		cJSON_Delete(item);
		cJSON_Delete(copy);
		return ENOMEM;
	}
	if(next_revision(n,copy)){
		cJSON_Delete(copy);
		return EINVAL;
	}
	if((r=netd_config_commit(n,copy,persist,error,size)))return r;
	if(result)*result=cJSON_Duplicate(item,1);
	netd_reconcile(n);
	return 0;
}

int netd_profile_update(netd*n,const char*id,const cJSON*value,int expected,
	bool apply,char*error,size_t size){
	cJSON*copy=cJSON_Duplicate(n->config,1),*profiles,*item,*replacement;
	int r;
	if(!copy)return ENOMEM;
	if((uint64_t)expected!=n->config_revision){
		cJSON_Delete(copy);
		return ESTALE;
	}
	profiles=cJSON_GetObjectItemCaseSensitive(copy,"profiles");
	for(item=profiles?profiles->child:NULL;item;item=item->next)
		if(!strcmp(net_json_string(item,"id",""),id))break;
	if(!item){cJSON_Delete(copy);return ENOENT;}
	if(strcmp(net_json_string(value,"id",""),id)){cJSON_Delete(copy);return EINVAL;}
	replacement=cJSON_Duplicate(value,1);
	if(!replacement||!cJSON_ReplaceItemViaPointer(profiles,item,replacement)){
		cJSON_Delete(replacement);
		cJSON_Delete(copy);
		return ENOMEM;
	}
	if(next_revision(n,copy)){cJSON_Delete(copy);return EINVAL;}
	if((r=netd_config_commit(n,copy,true,error,size)))return r;
	if(apply)netd_reconcile(n);
	return 0;
}

int netd_profile_delete(netd*n,const char*id,int expected,bool disconnect,
	bool persist,char*error,size_t size){
	cJSON*copy=cJSON_Duplicate(n->config,1),*profiles,*item;
	netd_profile*profile;
	int r;
	if(!copy)return ENOMEM;
	if((uint64_t)expected!=n->config_revision){cJSON_Delete(copy);return ESTALE;}
	profiles=cJSON_GetObjectItemCaseSensitive(copy,"profiles");
	for(item=profiles?profiles->child:NULL;item;item=item->next)
		if(!strcmp(net_json_string(item,"id",""),id))break;
	if(!item){cJSON_Delete(copy);return ENOENT;}
	profile=netd_profile_find(n,id);
	if(profile)for(size_t i=0;i<n->nconnections;i++)
		if(!strcmp(n->connections[i].profile,id)&&
		   strcmp(n->connections[i].state,"disconnected")){
			if(!disconnect){cJSON_Delete(copy);return EBUSY;}
			netd_stop_connection(n,&n->connections[i],false,NULL,0);
		}
	cJSON_DetachItemViaPointer(profiles,item);
	cJSON_Delete(item);
	if(next_revision(n,copy)){cJSON_Delete(copy);return EINVAL;}
	if((r=netd_config_commit(n,copy,persist,error,size)))return r;
	netd_reconcile(n);
	return 0;
}

int netd_profile_own(netd*n,const char*id,unsigned owner){
	netd_profile*profile=netd_profile_find(n,id);
	if(!profile||owner>=ARRAY_SIZE(n->owners)||!n->owners[owner].used)
		return EINVAL;
	profile->ephemeral=true;profile->owner=owner;
	return 0;
}

int netd_policy_set(netd*n,const cJSON*value,int expected,char*error,
	size_t size){
	cJSON*copy=cJSON_Duplicate(n->config,1),*replacement;
	int r;
	if(!copy)return ENOMEM;
	if((uint64_t)expected!=n->config_revision){cJSON_Delete(copy);return ESTALE;}
	replacement=cJSON_Duplicate(value,1);
	if(!replacement||!cJSON_ReplaceItemInObjectCaseSensitive(copy,"policy",
		replacement)){
		cJSON_Delete(replacement);
		cJSON_Delete(copy);
		return ENOMEM;
	}
	if(next_revision(n,copy)){cJSON_Delete(copy);return EINVAL;}
	if((r=netd_config_commit(n,copy,true,error,size)))return r;
	netd_reconcile(n);
	return 0;
}
