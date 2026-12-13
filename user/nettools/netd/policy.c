/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<arpa/inet.h>
#include<ctype.h>
#include<stdarg.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include"../nettools.h"
#include"netd.h"

#define RESOLV_CONF "/etc/resolv.conf"
#define RESOLV_BACKUP NETD_STATE_PATH "/resolv.conf.backup"

static bool prefix_zero(const char*text){
	const char*slash=text?strchr(text,'/'):NULL;
	if(!slash||strcmp(slash,"/0"))return false;
	return !strncmp(text,"0.0.0.0/",8)||!strncmp(text,"::/",3);
}

static bool link_default(netd_link*link,int family){
	if(!link||!cJSON_IsArray(link->routes))return false;
	for(cJSON*item=link->routes->child;item;item=item->next){
		if(net_json_int(item,"family",0,0,128)!=family)continue;
		if(!prefix_zero(net_json_string(item,"destination",NULL)))continue;
		if(family==4&&!net_json_string(item,"gateway",NULL))continue;
		return true;
	}
	return false;
}

static unsigned connection_metric(netd*n,netd_connection*c){
	netd_profile*p=netd_profile_find(n,c->profile);
	cJSON*network=p?cJSON_GetObjectItemCaseSensitive(p->value,"network"):NULL;
	cJSON*policy=cJSON_GetObjectItemCaseSensitive(n->config,"policy");
	unsigned fallback=(unsigned)net_json_int(policy,"wired_metric",100,0,32766);
	if(p&&!strcmp(p->type,"wifi"))
		fallback=(unsigned)net_json_int(policy,"wifi_metric",600,0,32766);
	else if(p&&(!strcmp(p->type,"cellular")||!strcmp(p->type,"ppp")))
		fallback=(unsigned)net_json_int(policy,"cellular_metric",700,0,32766);
	return (unsigned)net_json_int(network,"metric",(int)fallback,0,32766);
}

static bool connection_rank(netd*n,netd_connection*c,netd_link*link,int family,
	unsigned*metric,int*priority){
	netd_profile*p=netd_profile_find(n,c->profile);
	cJSON*network=p?cJSON_GetObjectItemCaseSensitive(p->value,"network"):NULL;
	if(!link||!p||!network||strcmp(c->state,"connected")||!link->carrier||
	   net_json_bool(network,"never_default",false))return false;
	if(!link_default(link,family))return false;
	*metric=connection_metric(n,c);
	*priority=p->priority;
	return true;
}

static void choose(netd*n,int family){
	netd_connection*best=NULL;
	unsigned best_metric=0;
	int best_priority=0;
	bool best_current=false;
	for(size_t i=0;i<n->nconnections;i++){
		netd_connection*c=&n->connections[i];
		netd_link*link=netd_link_find(n,c->link);
		bool current=family==4?c->default4:c->default6;
		if(current&&connection_rank(n,c,link,family,&best_metric,
			&best_priority)){
			best=c;
			best_current=true;
		}
	}
	for(size_t i=0;i<n->nconnections;i++){
		netd_connection*c=&n->connections[i];
		netd_link*link=netd_link_find(n,c->link);
		unsigned metric;
		int priority;
		if(family==4)netd_validate_network_changed(n,c);
		if(!connection_rank(n,c,link,family,&metric,&priority))continue;
		if(c==best)continue;
		if(!best||metric<best_metric||
		   (metric==best_metric&&priority>best_priority)||
		   (metric==best_metric&&priority==best_priority&&
		    !best_current&&strcmp(c->link,best->link)<0)){
			best=c;
			best_metric=metric;
			best_priority=priority;
			best_current=false;
		}
	}
	for(size_t i=0;i<n->nconnections;i++){
		netd_connection*c=&n->connections[i];
		bool current=family==4?c->default4:c->default6;
		if(family==4&&current!=(c==best))
			netd_validate_connection_reset(n,c);
		if(family==4)c->default4=c==best;
		else c->default6=c==best;
	}
	if(family==4)n->online4=best!=NULL;
	else n->online6=best!=NULL;
}

int netd_route_policy(netd*n){
	for(size_t i=0;i<n->nconnections;i++)
		n->connections[i].eligible4=n->connections[i].eligible6=false;
	for(size_t i=0;i<n->nconnections;i++){
		netd_connection*c=&n->connections[i];
		netd_link*link=netd_link_find(n,c->link);
		unsigned metric;
		int priority;
		c->eligible4=connection_rank(n,c,link,4,&metric,&priority);
		c->eligible6=connection_rank(n,c,link,6,&metric,&priority);
	}
	choose(n,4);
	choose(n,6);
	{
		int r=netd_dns_configure(n);
		if(!r)r=netd_dns_write(n);
		if(r)n->degraded=true;
		return r;
	}
}

static void add_unique(cJSON*array,const char*value){
	if(!value||!*value)return;
	for(cJSON*item=array->child;item;item=item->next)
		if(cJSON_IsString(item)&&!strcmp(item->valuestring,value))return;
	cJSON_AddItemToArray(array,cJSON_CreateString(value));
}

static void add_strings(cJSON*out,cJSON*value){
	if(!cJSON_IsArray(value))return;
	for(cJSON*item=value->child;item;item=item->next)
		if(cJSON_IsString(item))add_unique(out,item->valuestring);
}

static bool unexpired(const cJSON*item,uint64_t now){
	cJSON*valid=cJSON_GetObjectItemCaseSensitive(item,"valid_until_ms");
	return !cJSON_IsNumber(valid)||valid->valuedouble<=0||
		(uint64_t)valid->valuedouble>now;
}

static void add_ra(cJSON*out,cJSON*ra,bool servers,uint64_t now){
	cJSON*items=ra?cJSON_GetObjectItemCaseSensitive(ra,
		servers?"servers":"search"):NULL;
	if(!cJSON_IsArray(items))return;
	for(cJSON*item=items->child;item;item=item->next){
		if(!unexpired(item,now))continue;
		add_unique(out,net_json_string(item,servers?"address":"domain",NULL));
	}
}

static void collect_dns(netd*n,cJSON*servers,cJSON*search){
	uint64_t now=net_now_ms();
	for(int family=4;family<=6;family++)for(size_t i=0;i<n->nconnections;i++){
		netd_connection*c=&n->connections[i];
		netd_link*link=netd_link_find(n,c->link);
		netd_profile*p=netd_profile_find(n,c->profile);
		cJSON*network=p?cJSON_GetObjectItemCaseSensitive(p->value,
			"network"):NULL;
		cJSON*dns=network?cJSON_GetObjectItemCaseSensitive(network,"dns"):NULL;
		if(family==4?!c->default4:!c->default6)continue;
		add_strings(servers,cJSON_GetObjectItemCaseSensitive(dns,"servers"));
		add_strings(search,cJSON_GetObjectItemCaseSensitive(dns,"search"));
		if(c->lease){
			add_strings(servers,cJSON_GetObjectItemCaseSensitive(c->lease,
				"dns"));
			add_strings(search,cJSON_GetObjectItemCaseSensitive(c->lease,
				"search"));
		}
		if(family==6&&link){
			add_ra(servers,link->ra_dns,true,now);
			add_ra(search,link->ra_dns,false,now);
		}
	}
}

static void add_endpoint(cJSON*out,const char*address,const char*link,
	uint64_t valid,uint16_t port){
	cJSON*endpoint;
	if(!address||!*address||!out)return;
	endpoint=cJSON_CreateObject();
	if(!endpoint)return;
	cJSON_AddStringToObject(endpoint,"address",address);
	cJSON_AddNumberToObject(endpoint,"port",port?:53);
	if(link)cJSON_AddStringToObject(endpoint,"link",link);
	if(valid)cJSON_AddNumberToObject(endpoint,"valid_until_ms",(double)valid);
	cJSON_AddItemToArray(out,endpoint);
}

static void add_endpoints(cJSON*out,const cJSON*strings,const char*link,
	uint64_t valid){
	if(!cJSON_IsArray(strings))return;
	for(const cJSON*item=strings->child;item;item=item->next)
		if(cJSON_IsString(item))
			add_endpoint(out,item->valuestring,link,valid,53);
		else if(cJSON_IsObject(item))
			add_endpoint(out,net_json_string(item,"address",NULL),link,valid,
				(uint16_t)net_json_int(item,"port",53,1,65535));
}

static void add_ra_endpoints(cJSON*out,cJSON*ra,const char*link,uint64_t now){
	cJSON*items=ra?cJSON_GetObjectItemCaseSensitive(ra,"servers"):NULL;
	if(!cJSON_IsArray(items))return;
	for(cJSON*item=items->child;item;item=item->next){
		uint64_t valid=0;
		cJSON*until=cJSON_GetObjectItemCaseSensitive(item,"valid_until_ms");
		if(!unexpired(item,now))continue;
		if(cJSON_IsNumber(until)&&until->valuedouble>0)
			valid=(uint64_t)until->valuedouble;
		add_endpoint(out,net_json_string(item,"address",NULL),link,valid,
			(uint16_t)net_json_int(item,"port",53,1,65535));
	}
}

cJSON*netd_connection_dns(netd*n,netd_connection*connection){
	netd_profile*profile=netd_profile_find(n,connection->profile);
	netd_link*link=netd_link_find(n,connection->link);
	cJSON*network=profile?cJSON_GetObjectItemCaseSensitive(profile->value,
		"network"):NULL;
	cJSON*dns=network?cJSON_GetObjectItemCaseSensitive(network,"dns"):NULL;
	cJSON*lease_dns=net_json_bool(dns,"use_dhcp",true)&&connection->lease?
		cJSON_GetObjectItemCaseSensitive(connection->lease,"dns"):NULL;
	cJSON*lease_search=connection->lease?cJSON_GetObjectItemCaseSensitive(
		connection->lease,"search"):NULL;
	cJSON*record=cJSON_CreateObject(),*servers=cJSON_CreateArray(),
		*search=cJSON_CreateArray(),*domains=cJSON_CreateArray();
	uint64_t now=net_now_ms(),valid=connection->lease_expire_ms;
	if(!record||!servers||!search||!domains)goto fail;
	add_endpoints(servers,cJSON_GetObjectItemCaseSensitive(dns,"servers"),
		connection->link,0);
	add_endpoints(servers,lease_dns,connection->link,valid);
	add_strings(search,cJSON_GetObjectItemCaseSensitive(dns,"search"));
	add_strings(search,lease_search);
	add_strings(domains,cJSON_GetObjectItemCaseSensitive(dns,
		"route_domains"));
	if(link){
		add_ra_endpoints(servers,link->ra_dns,connection->link,now);
		add_ra(search,link->ra_dns,false,now);
	}
	cJSON_AddStringToObject(record,"link",connection->link);
	cJSON_AddStringToObject(record,"connection",connection->id);
	cJSON_AddItemToObject(record,"servers",servers);
	cJSON_AddItemToObject(record,"search",search);
	cJSON_AddItemToObject(record,"route_domains",domains);
	cJSON_AddBoolToObject(record,"default_route",
		connection->default4||connection->default6);
	cJSON_AddNumberToObject(record,"priority",
		profile?profile->priority:0);
	cJSON_AddNumberToObject(record,"metric",connection_metric(n,connection));
	if(valid)cJSON_AddNumberToObject(record,"valid_until_ms",(double)valid);
	return record;
fail:
	cJSON_Delete(record);cJSON_Delete(servers);cJSON_Delete(search);
	cJSON_Delete(domains);
	return NULL;
}

static void backup_dns(netd*n,const char*current,size_t length){
	struct stat st;
	if(!strncmp(current,"# generated by netd",19))return;
	if(mkdir(NETD_STATE_PATH,0700)<0&&errno!=EEXIST)return;
	if(!stat(RESOLV_BACKUP,&st)||errno!=ENOENT)return;
	(void)net_write_atomic(RESOLV_BACKUP,current,length,0644);
	n->dns_backed_up=true;
}

static int write_resolv(netd*n,const char*text,size_t length){
	char*current=malloc(4096);
	size_t used=0;
	int r;
	if(!current)return ENOMEM;
	if(!net_read_regular(RESOLV_CONF,current,4096,&used)){
		backup_dns(n,current,used);
		if(used==length&&!memcmp(current,text,length)){r=0;goto out;}
	}else if(errno!=ENOENT){r=errno;goto out;}
	if(net_write_atomic(RESOLV_CONF,text,length,0644)<0){r=errno;goto out;}
	n->dns_written=true;
	r=0;
out:
	free(current);
	return r;
}

static bool dns_append(char*text,size_t capacity,size_t*used,
	const char*format,...){
	va_list args;
	int length;
	if(*used+1>=capacity)return false;
	va_start(args,format);
	length=vsnprintf(text+*used,capacity-*used,format,args);
	va_end(args);
	if(length<0||(size_t)length>=capacity-*used)return false;
	*used+=(size_t)length;
	return true;
}

int netd_dns_build(netd*n,char*text,size_t capacity,size_t*used){
	cJSON*servers=cJSON_CreateArray(),*search=cJSON_CreateArray();
	bool truncated=false;
	*used=0;
	if(!servers||!search){
		cJSON_Delete(servers);cJSON_Delete(search);
		return ENOMEM;
	}
	collect_dns(n,servers,search);
	*used=(size_t)snprintf(text,capacity,
		"# generated by netd; local resolver only\n");
	if(*used>=capacity)*used=capacity-1;
	if(!dns_append(text,capacity,used,"nameserver 127.0.0.1\n"))
		truncated=true;
	if(search->child){
		if(!dns_append(text,capacity,used,"search"))truncated=true;
		for(cJSON*item=search->child;!truncated&&item;item=item->next){
			const char*value=item->valuestring;
			bool valid=*value&&strlen(value)<256;
			for(size_t i=0;valid&&value[i];i++)
				valid=isalnum((unsigned char)value[i])||value[i]=='-'||
					value[i]=='.'||value[i]=='_';
			if(valid&&!dns_append(text,capacity,used," %s",value))
				truncated=true;
		}
		if(!truncated&&!dns_append(text,capacity,used,"\n"))
			truncated=true;
	}
	// drop an incomplete trailing line instead of leaving half a file
	if(truncated)
		while(*used&&text[*used-1]!='\n')(*used)--;
	text[*used]=0;
	cJSON_Delete(servers);cJSON_Delete(search);
	return 0;
}

int netd_dns_write(netd*n){
	char*text=malloc(sizeof(n->dns_text));
	size_t used=0;
	int r;
	if(!n->dnsd.ready){
		n->dns_ready=false;
		return 0;
	}
	if(!text)return ENOMEM;
	if((r=netd_dns_build(n,text,sizeof(n->dns_text),&used))){
		free(text);
		return r;
	}
	if(strncmp(n->dns_text,text,used+1)){
		r=write_resolv(n,text,used);
		if(!r)memcpy(n->dns_text,text,used+1);
	}
	n->dns_ready=!r;
	free(text);
	return r;
}

void netd_dns_restore(netd*n){
	char*current=malloc(4096),*backup=malloc(4096);
	size_t current_length=0,backup_length=0;
	if(!current||!backup)goto out;
	if(!n->dns_written||!n->dns_backed_up)goto out;
	if(net_read_regular(RESOLV_CONF,current,4096,&current_length)<0||
	   strncmp(current,"# generated by netd",19))goto out;
	if(net_read_regular(RESOLV_BACKUP,backup,4096,&backup_length)<0)goto out;
	(void)net_write_atomic(RESOLV_CONF,backup,backup_length,0644);
	n->dns_written=false;
out:
	free(current);free(backup);
}
