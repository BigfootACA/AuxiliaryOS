/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"confd.h"
#include<cJSON.h>
#include<fcntl.h>
#include<linux/posix_acl.h>
#include<linux/posix_acl_xattr.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

#define CONFD_NAMESPACE_DIR_DEFAULT "/data/auxiliaryos/confd"
#define CONFD_NAMESPACE_MAX 64U
#define CONFD_NAMESPACE_LAYERS 8U

static bool namespace_prefix(const char*prefix,const char*name){
	size_t n=strlen(prefix);
	return !strncmp(prefix,name,n)&&(!name[n]||name[n]=='/');
}

bool confd_namespace_name_valid(const char*name){
	const char*part;
	size_t length;
	if(!name||!name[0]||(length=strlen(name))>CONF_NAMESPACE_NAME_MAX||name[0]=='/'||name[length-1]=='/')
		return false;
	part=name;
	for(const char*p=name;;p++){
		if(*p=='/'||!*p){
			size_t n=(size_t)(p-part);
			if(!n||(n==1&&part[0]=='.')||(n==2&&part[0]=='.'&&part[1]=='.'))return false;
			for(size_t i=0;i<n;i++)if(!((part[i]>='a'&&part[i]<='z')||
				(part[i]>='A'&&part[i]<='Z')||(part[i]>='0'&&part[i]<='9')||
				part[i]=='_'||part[i]=='-'||part[i]=='.'))return false;
			if(!*p)return true;
			part=p+1;
		}
	}
}


static bool namespace_access(const confd_namespace*ns,uid_t uid,gid_t gid,
	const gid_t*groups,size_t group_count,int access){
	if(!uid)return true;
	bool member=gid==ns->gid;
	for(size_t i=0;!member&&i<group_count;i++)member=groups[i]==ns->gid;
	unsigned shift=uid==ns->owner?6:member?3:0;
	return ((ns->mode>>shift)&(unsigned)access)==(unsigned)access;
}

bool confd_namespace_accessible(const confd_namespace*ns,uid_t uid,gid_t gid,int access){
	return namespace_access(ns,uid,gid,NULL,0,access);
}

bool confd_namespace_accessible_groups(const confd_namespace*ns,uid_t uid,gid_t gid,
	const gid_t*groups,size_t group_count,int access){
	return namespace_access(ns,uid,gid,groups,group_count,access);
}

static confd_namespace*namespace_alloc(const char*name,confd_store*store,uid_t owner,gid_t gid,
	mode_t mode,size_t quota,bool builtin){
	confd_namespace*ns=calloc(1,sizeof(*ns));
	if(!ns)return NULL;
	ns->channel=-1;
	if(!(ns->name=strdup(name)))goto fail;
	if(store)ns->store=store;
	else{
		if(!(ns->store=calloc(1,sizeof(*ns->store))))goto fail;
		ns->store->quota=quota;
		ns->store->inherit_owner=true;
		if(!(ns->store->root=confd_node_new("",true)))goto fail;
		ns->store->root->uid=owner;
		ns->store->root->gid=gid;
		ns->store->root->mode=mode&0777;
	}
	ns->owner=owner;ns->gid=gid;ns->mode=mode&0777;ns->quota=quota?quota:CONFD_MAX_STORE;
	ns->builtin=builtin;
	return ns;
fail:
	if(ns->store&&!store)confd_clear(ns->store),free(ns->store);
	free(ns->name);free(ns);return NULL;
}

static int namespace_path_at(const char*directory,const char*name,char*path,size_t size){
	static const char hex[]="0123456789abcdef";
	size_t base,length=strlen(name);
	if(!directory){errno=ENOENT;return -1;}
	base=strlen(directory);
	if(base+length*2+7>size){errno=ENAMETOOLONG;return -1;}
	memcpy(path,directory,base);path[base++]='/';
	for(size_t i=0;i<length;i++){
		unsigned char c=(unsigned char)name[i];
		path[base+i*2]=hex[c>>4];path[base+i*2+1]=hex[c&15U];
	}
	memcpy(path+base+length*2,".json",6);
	return 0;
}

int confd_namespace_channel_path(const char*name,char*path,size_t size){
	static const char hex[]="0123456789abcdef";
	size_t base=strlen(CONF_NAMESPACE_PATH_PREFIX),length;
	if(!confd_namespace_name_valid(name)){errno=EINVAL;return -1;}
	length=strlen(name);
	if(base+length*2+1>size){errno=ENAMETOOLONG;return -1;}
	memcpy(path,CONF_NAMESPACE_PATH_PREFIX,base);
	for(size_t i=0;i<length;i++){
		unsigned char c=(unsigned char)name[i];
		path[base+i*2]=hex[c>>4];path[base+i*2+1]=hex[c&15U];
	}
	path[base+length*2]=0;
	return 0;
}

void confd_namespace_registry_init(confd_namespace_registry*registry,confd_store*system){
	confd_namespace*ns;
	memset(registry,0,sizeof(*registry));
	ns=namespace_alloc(CONF_NAMESPACE_SYSTEM,system,0,0,0755,CONFD_MAX_STORE,true);
	if(!ns)return;
	registry->system=ns;registry->namespaces=ns;registry->count=1;
}

confd_namespace*confd_namespace_find(confd_namespace_registry*registry,const char*name){
	if(!registry||!name)return NULL;
	for(confd_namespace*ns=registry->namespaces;ns;ns=ns->next)
		if(!strcmp(ns->name,name))return ns;
	return NULL;
}

static void client_free(confd_client*client){
	free(client->namespace_name);free(client);
}

static int process_identity(pid_t pid,uid_t*uid,uint64_t*starttime){
	char path[64],text[2048];
	char*end,*at;
	int fd;
	ssize_t length;
	bool found=false;
	if(pid<=0){errno=ESRCH;return -1;}
	snprintf(path,sizeof(path),"/proc/%d/status",(int)pid);
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return -1;
	length=read(fd,text,sizeof(text)-1);close(fd);
	if(length<=0||length==(ssize_t)sizeof(text)-1){errno=ESRCH;return -1;}
	text[length]=0;
	for(char*line=text;line&&*line;line=strchr(line,'\n')){
		char*cursor;
		unsigned long value;
		if(*line=='\n')line++;
		if(strncmp(line,"Uid:",4))continue;
		cursor=line+4;
		for(unsigned i=0;i<2;i++){
			while(*cursor==' '||*cursor=='\t')cursor++;
			value=strtoul(cursor,&end,10);
			if(end==cursor||(*end&&*end!='\n'&&*end!='\t'&&*end!=' ')){
				errno=EINVAL;return -1;
			}
			cursor=end;
		}
		*uid=(uid_t)value;found=true;break;
	}
	if(!found){errno=EINVAL;return -1;}
	snprintf(path,sizeof(path),"/proc/%d/stat",(int)pid);
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return -1;
	length=read(fd,text,sizeof(text)-1);close(fd);
	if(length<=0||length==(ssize_t)sizeof(text)-1){errno=ESRCH;return -1;}
	text[length]=0;
	if(!(at=strrchr(text,')'))){errno=EINVAL;return -1;}
	at++;
	for(unsigned field=3;field<22;field++){
		while(*at==' ')at++;
		if(!*at||!strchr(at,' ')){errno=EINVAL;return -1;}
		at=strchr(at,' ')+1;
	}
	while(*at==' ')at++;
	*starttime=strtoull(at,&end,10);
	if(end==at||(*end&&*end!=' '&&*end!='\n')){errno=EINVAL;return -1;}
	return 0;
}

static void clients_remove(confd_namespace_registry*registry,const char*name){
	confd_client**at=&registry->clients;
	while(*at){
		confd_client*c=*at;
		if(name&&strcmp(c->namespace_name,name)){at=&c->next;continue;}
		*at=c->next;client_free(c);
	}
}

void confd_namespace_registry_fini(confd_namespace_registry*registry){
	confd_namespace*ns=registry->namespaces;
	while(ns){
		confd_namespace*next=ns->next;
		confd_namespace_close_channel(ns);
		if(ns!=registry->system&&ns->store){confd_clear(ns->store);free(ns->store);}
		free(ns->path);free(ns->name);free(ns);
		ns=next;
	}
	clients_remove(registry,NULL);
	free(registry->directory);
	memset(registry,0,sizeof(*registry));
}

confd_client*confd_namespace_client(confd_namespace_registry*registry,pid_t pid,uid_t uid){
	confd_client**at;
	uid_t actual;
	uint64_t starttime;
	if(!registry||!pid)return NULL;
	for(at=&registry->clients;*at;){
		confd_client*c=*at;
		if(c->pid!=pid||c->uid!=uid){at=&c->next;continue;}
		if(process_identity(pid,&actual,&starttime)<0||actual!=c->uid||starttime!=c->starttime){
			*at=c->next;client_free(c);registry->metadata_dirty=true;
			continue;
		}
		return c;
	}
	return NULL;
}

confd_namespace*confd_namespace_of_client(confd_namespace_registry*registry,pid_t pid,uid_t uid){
	confd_client*client=confd_namespace_client(registry,pid,uid);
	confd_namespace*ns=client?confd_namespace_find(registry,client->namespace_name):NULL;
	return ns&&ns->owner==client->owner?ns:NULL;
}

int confd_namespace_bind_bus(confd_namespace_registry*registry,pid_t pid,uid_t uid,uint64_t bus){
	confd_client*client;
	if(!bus||!(client=confd_namespace_client(registry,pid,uid))){errno=EACCES;return -1;}
	if(client->bus==bus)return 0;
	client->bus=bus;registry->metadata_dirty=true;
	return 0;
}

int confd_namespace_register_client(confd_namespace_registry*registry,pid_t pid,uid_t uid,uid_t owner,const char*name){
	confd_client*c;
	confd_namespace*ns;
	uid_t actual;
	uint64_t starttime;
	if(!registry||pid<=0||!(ns=confd_namespace_find(registry,name))){errno=ENOENT;return -1;}
	if(!namespace_prefix("app",name)||ns->owner!=owner||(uid&&!owner)){errno=EACCES;return -1;}
	if(process_identity(pid,&actual,&starttime)<0)return -1;
	if(actual!=uid){errno=EACCES;return -1;}
	for(c=registry->clients;c;c=c->next)if(c->pid==pid&&c->uid==uid)break;
	if(c){
		char*copy=strdup(name);
		if(!copy)return -1;
		free(c->namespace_name);c->namespace_name=copy;c->starttime=starttime;c->owner=owner;
		registry->metadata_dirty=true;return 0;
	}
	if(!(c=calloc(1,sizeof(*c)))||!(c->namespace_name=strdup(name))){
		free(c);return -1;
	}
	c->pid=pid;c->uid=uid;c->owner=owner;c->starttime=starttime;c->next=registry->clients;registry->clients=c;
	registry->metadata_dirty=true;
	return 0;
}

void confd_namespace_unregister_client(confd_namespace_registry*registry,pid_t pid,uid_t uid){
	confd_client**at;
	if(!registry)return;
	for(at=&registry->clients;*at;){
		confd_client*c=*at;
		if(c->pid==pid&&c->uid==uid){
			*at=c->next;client_free(c);registry->metadata_dirty=true;continue;
		}
		at=&c->next;
	}
}

static confd_namespace*namespace_user(confd_namespace_registry*registry,uid_t uid,gid_t gid){
	char name[64];
	confd_namespace*ns;
	const char*parents[]={CONF_NAMESPACE_SYSTEM};
	int length=snprintf(name,sizeof(name),"user/%u",(unsigned)uid);
	if(length<0||(size_t)length>=sizeof(name)){errno=EINVAL;return NULL;}
	if((ns=confd_namespace_find(registry,name)))return ns;
	return confd_namespace_create(registry,name,uid,gid,0700,CONF_NAMESPACE_DEFAULT_QUOTA,parents,1,false,true);
}

static confd_namespace*namespace_select(confd_namespace_registry*registry,const char*name,uid_t uid,gid_t gid,
	const gid_t*groups,size_t group_count,pid_t pid,int access){
	confd_namespace*ns;
	if(name&&*name){
		if(!(ns=confd_namespace_find(registry,name))){errno=ENOENT;return NULL;}
		/* An application may run as the user of others, so its process is what counts. */
		if(uid&&namespace_prefix("app",ns->name)){
			if(confd_namespace_of_client(registry,pid,uid)!=ns){errno=EACCES;return NULL;}
			uid=ns->owner;gid=ns->gid;
		}
		if((access&2)&&uid&&!strcmp(ns->name,CONF_NAMESPACE_SYSTEM)){
			if(!namespace_access(ns,uid,gid,groups,group_count,1)){errno=EACCES;return NULL;}
		}else{
			if(!namespace_access(ns,uid,gid,groups,group_count,access)){errno=EACCES;return NULL;}
			if((access&2)&&uid&&uid!=ns->owner){errno=EACCES;return NULL;}
		}
		return ns;
	}
	if(!uid)return registry->system;
	if((ns=confd_namespace_of_client(registry,pid,uid))&&
		namespace_access(ns,ns->owner,ns->gid,groups,group_count,access))return ns;
	return namespace_user(registry,uid,gid);
}

confd_namespace*confd_namespace_select(confd_namespace_registry*registry,const char*name,uid_t uid,gid_t gid,pid_t pid){
	return namespace_select(registry,name,uid,gid,NULL,0,pid,4);
}

confd_namespace*confd_namespace_select_groups(confd_namespace_registry*registry,
	const char*name,uid_t uid,gid_t gid,const gid_t*groups,size_t group_count,pid_t pid){
	return namespace_select(registry,name,uid,gid,groups,group_count,pid,4);
}

confd_namespace*confd_namespace_authorize(confd_namespace_registry*registry,const char*name,uid_t uid,gid_t gid,
	pid_t pid,int access){
	return namespace_select(registry,name,uid,gid,NULL,0,pid,access);
}

confd_namespace*confd_namespace_authorize_groups(confd_namespace_registry*registry,
	const char*name,uid_t uid,gid_t gid,const gid_t*groups,size_t group_count,pid_t pid,int access){
	return namespace_select(registry,name,uid,gid,groups,group_count,pid,access);
}

void confd_namespace_mark_dirty(confd_namespace*ns){
	if(ns&&strcmp(ns->name,CONF_NAMESPACE_SYSTEM))ns->dirty=true;
}

typedef struct namespace_names{
	char**items;
	size_t count;
}namespace_names;

static void names_free(namespace_names*names){
	for(size_t i=0;i<names->count;i++)free(names->items[i]);
	free(names->items);names->items=NULL;names->count=0;
}

static bool names_has(const namespace_names*names,const char*name){
	for(size_t i=0;i<names->count;i++)if(!strcmp(names->items[i],name))return true;
	return false;
}

static int names_add(namespace_names*names,const char*name){
	char**items;
	char*copy;
	if(names_has(names,name))return 0;
	if(!(copy=strdup(name)))return -1;
	if(!(items=realloc(names->items,(names->count+1)*sizeof(*items)))){free(copy);return -1;}
	names->items=items;names->items[names->count++]=copy;
	return 0;
}

static int names_compare(const void*a,const void*b){
	return strcmp(*(char*const*)a,*(char*const*)b);
}

static ipcbus_value*namespace_get(confd_namespace*ns,const char*path,bool list,unsigned depth,
	uid_t uid,gid_t gid,const gid_t*groups,size_t group_count){
	confd_node*node;
	namespace_names names={0};
	ipcbus_value*result=NULL;
	if(depth>CONFD_NAMESPACE_LAYERS){errno=ELOOP;return NULL;}
	if(!namespace_access(ns,uid,gid,groups,group_count,4)){errno=EACCES;return NULL;}
	ns->store->uid=uid;ns->store->gid=gid;
	ns->store->ngroups=group_count>IPCBUS_MAX_GROUPS?IPCBUS_MAX_GROUPS:group_count;
	if(ns->store->ngroups)memcpy(ns->store->groups,groups,ns->store->ngroups*sizeof(*groups));
	node=confd_lookup_all(ns->store,path,4);
	if(!node){
		if(errno!=ENOENT)return NULL;
		for(size_t i=0;i<ns->parent_count;i++){
			result=namespace_get(ns->parents[i],path,list,depth+1,uid,gid,groups,group_count);
			if(result)return result;
			if(errno!=ENOENT)return NULL;
		}
		errno=ENOENT;return NULL;
	}
	if(node->deleted){errno=ENOENT;return NULL;}
	if(!node->directory){
		if(list){errno=ENOTDIR;return NULL;}
		return confd_get(ns->store,path,false);
	}
	if(!confd_access(ns->store,node,1)){errno=EACCES;return NULL;}
	/* For parents first, the highest-priority parent last, then local overrides. */
	for(size_t i=ns->parent_count;i>0;i--){
		ipcbus_value*parent=namespace_get(ns->parents[i-1],path,true,depth+1,uid,gid,groups,group_count);
		if(!parent){
			if(errno==ENOTDIR||errno==ENOENT)continue;
			names_free(&names);return NULL;
		}
		for(size_t j=0;j<ipcbus_value_count(parent);j++){
			const char*name=ipcbus_value_key_at(parent,j);
			if(name&&names_add(&names,name)<0){ipcbus_value_free(parent);names_free(&names);return NULL;}
		}
		ipcbus_value_free(parent);
	}
	for(size_t i=0;i<node->count;i++){
		if(names_add(&names,node->children[i]->name)<0){names_free(&names);return NULL;}
	}
	if(names.count)qsort(names.items,names.count,sizeof(*names.items),names_compare);
	if(!(result=ipcbus_value_map())){names_free(&names);return NULL;}
	for(size_t i=0;i<names.count;i++){
		char child[CONF_PATH_MAX];
		ipcbus_value*value;
		int length=snprintf(child,sizeof(child),"%s%s%s",path,!strcmp(path,"/")?"":"/",names.items[i]);
		if(length<0||(size_t)length>=sizeof(child)){errno=ENAMETOOLONG;goto fail;}
		if(list){
			confd_node*local=confd_lookup_all(ns->store,child,4);
			bool directory=false,found=false;
			if(local){
				if(local->deleted)continue;
				if(!confd_access(ns->store,local,4))continue;
				directory=local->directory;found=true;
			}else{
				for(size_t p=0;p<ns->parent_count&&!found;p++){
					ipcbus_value*parent=namespace_get(ns->parents[p],child,true,depth+1,uid,gid,groups,group_count);
					if(parent){directory=true;found=true;ipcbus_value_free(parent);}
					else if(errno==ENOTDIR){
						parent=namespace_get(ns->parents[p],child,false,depth+1,uid,gid,groups,group_count);
						if(parent){directory=false;found=true;ipcbus_value_free(parent);}
					}
				}
			}
			if(!found)continue;
			value=ipcbus_value_bool(directory);
		}else value=namespace_get(ns,child,false,depth+1,uid,gid,groups,group_count);
		if(!value)continue;
		if(ipcbus_value_set(result,names.items[i],value)<0){ipcbus_value_free(value);goto fail;}
	}
	names_free(&names);
	return result;
fail:
	names_free(&names);ipcbus_value_free(result);return NULL;
}

ipcbus_value*confd_namespace_get(confd_namespace*ns,const char*path,bool list){
	if(!ns){errno=EINVAL;return NULL;}
	return namespace_get(ns,path,list,0,ns->store->uid,ns->store->gid,
		ns->store->groups,ns->store->ngroups);
}

ipcbus_value*confd_namespace_info(const confd_namespace*ns,uid_t uid,gid_t gid){
	ipcbus_writer w;
	ipcbus_value*value=NULL;
	size_t usage;
	bool full;
	if(!ns){errno=EINVAL;return NULL;}
	(void)gid;
	if(confd_store_usage(ns->store,&usage)<0)return NULL;
	full=!uid||uid==ns->owner;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"name");ipcbus_write_string(&w,ns->name);
	ipcbus_write_key(&w,"system");ipcbus_write_bool(&w,!strcmp(ns->name,CONF_NAMESPACE_SYSTEM));
	if(full){
		ipcbus_write_key(&w,"owner");ipcbus_write_int(&w,ns->owner);
		ipcbus_write_key(&w,"group");ipcbus_write_int(&w,ns->gid);
		ipcbus_write_key(&w,"mode");ipcbus_write_int(&w,ns->mode);
		ipcbus_write_key(&w,"quota");ipcbus_write_int(&w,(int64_t)ns->quota);
		ipcbus_write_key(&w,"usage");ipcbus_write_int(&w,(int64_t)usage);
		ipcbus_write_key(&w,"readonly");ipcbus_write_bool(&w,ns->read_only);
		ipcbus_write_key(&w,"parents");ipcbus_write_array_begin(&w);
		for(size_t i=0;i<ns->parent_count;i++)ipcbus_write_string(&w,ns->parents[i]->name);
		ipcbus_write_array_end(&w);
	}
	ipcbus_write_map_end(&w);
	if(!w.error)value=ipcbus_value_from_view(ipcbus_view_root(w.buf,w.len,NULL));
	else errno=w.error;
	ipcbus_writer_fini(&w);
	return value;
}

ipcbus_value*confd_namespace_list_groups(confd_namespace_registry*registry,uid_t uid,gid_t gid,
	const gid_t*groups,size_t group_count,pid_t pid){
	ipcbus_value*list=ipcbus_value_array();
	if(!list)return NULL;
	for(confd_namespace*ns=registry->namespaces;ns;ns=ns->next){
		ipcbus_value*info;
		uid_t user=uid;
		if(uid&&namespace_prefix("app",ns->name)){
			if(confd_namespace_of_client(registry,pid,uid)!=ns)continue;
			user=ns->owner;
		}
		if(!namespace_access(ns,user,gid,groups,group_count,4))continue;
		info=confd_namespace_info(ns,user,gid);
		if(!info){ipcbus_value_free(list);return NULL;}
		if(ipcbus_value_append(list,info)<0){ipcbus_value_free(info);ipcbus_value_free(list);return NULL;}
	}
	return list;
}

ipcbus_value*confd_namespace_list(confd_namespace_registry*registry,uid_t uid,gid_t gid,pid_t pid){
	return confd_namespace_list_groups(registry,uid,gid,NULL,0,pid);
}

confd_namespace*confd_namespace_create(confd_namespace_registry*registry,const char*name,uid_t owner,gid_t gid,
	mode_t mode,size_t quota,const char*const*parents,size_t parent_count,bool read_only,bool builtin){
	confd_namespace*ns,*at;
	if(!registry||!confd_namespace_name_valid(name)){errno=EINVAL;return NULL;}
	if(confd_namespace_find(registry,name)){errno=EEXIST;return NULL;}
	if(registry->count>=CONFD_NAMESPACE_MAX){errno=ENOSPC;return NULL;}
	if(parent_count>CONF_NAMESPACE_PARENTS_MAX||(parent_count&&!parents)){errno=EINVAL;return NULL;}
	if(quota<CONF_NAMESPACE_MIN_QUOTA||quota>CONF_NAMESPACE_MAX_QUOTA){errno=EINVAL;return NULL;}
	for(size_t i=0;i<parent_count;i++){
		if(!confd_namespace_find(registry,parents[i])){errno=ENOENT;return NULL;}
		for(size_t j=0;j<i;j++)if(!strcmp(parents[i],parents[j])){errno=EINVAL;return NULL;}
		if(!strcmp(parents[i],name)){errno=EINVAL;return NULL;}
	}
	if(!(ns=namespace_alloc(name,NULL,owner,gid,mode,quota,builtin)))return NULL;
	ns->read_only=read_only;ns->persistent=true;ns->dirty=true;
	for(size_t i=0;i<parent_count;i++)ns->parents[i]=confd_namespace_find(registry,parents[i]);
	ns->parent_count=parent_count;
	at=registry->namespaces;
	while(at&&at->next)at=at->next;
	if(at)at->next=ns;else registry->namespaces=ns;
	registry->count++;registry->metadata_dirty=true;
	return ns;
}

int confd_namespace_delete(confd_namespace_registry*registry,const char*name,uid_t uid){
	confd_namespace**at;
	confd_namespace*ns=confd_namespace_find(registry,name);
	if(!ns){errno=ENOENT;return -1;}
	if(!strcmp(name,CONF_NAMESPACE_SYSTEM)){errno=EPERM;return -1;}
	if(uid&&uid!=ns->owner){errno=EACCES;return -1;}
	for(confd_namespace*other=registry->namespaces;other;other=other->next)
		for(size_t i=0;i<other->parent_count;i++)
			if(other->parents[i]==ns){errno=EBUSY;return -1;}
	confd_namespace_close_channel(ns);
	clients_remove(registry,ns->name);
	for(at=&registry->namespaces;*at&&*at!=ns;at=&(*at)->next);
	if(*at)*at=ns->next;
	registry->count--;registry->metadata_dirty=true;
	confd_clear(ns->store);free(ns->store);free(ns->path);free(ns->name);free(ns);
	return 0;
}

/* Its data, owner and children stay; its clients and subscribers belong to the old name. */
int confd_namespace_rename(confd_namespace_registry*registry,const char*name,const char*to){
	confd_namespace*ns=confd_namespace_find(registry,name);
	char*copy;
	if(!ns){errno=ENOENT;return -1;}
	if(!strcmp(name,CONF_NAMESPACE_SYSTEM)){errno=EPERM;return -1;}
	if(!confd_namespace_name_valid(to)){errno=EINVAL;return -1;}
	if(confd_namespace_find(registry,to)){errno=EEXIST;return -1;}
	if(!(copy=strdup(to)))return -1;
	confd_namespace_close_channel(ns);
	clients_remove(registry,ns->name);
	free(ns->name);ns->name=copy;
	registry->metadata_dirty=true;
	return 0;
}

static void node_chown(confd_node*node,const confd_namespace*from,uid_t owner,gid_t gid){
	if(node->uid==from->owner)node->uid=owner;
	if(node->gid==from->gid)node->gid=gid;
	for(size_t i=0;i<node->count;i++)node_chown(node->children[i],from,owner,gid);
}

/* What the old owner has in it goes along; its clients were the old owner's. */
int confd_namespace_set_owner(confd_namespace_registry*registry,const char*name,uid_t owner,gid_t gid){
	confd_namespace*ns=confd_namespace_find(registry,name);
	if(!ns){errno=ENOENT;return -1;}
	if(!strcmp(name,CONF_NAMESPACE_SYSTEM)){errno=EPERM;return -1;}
	if(ns->owner==owner&&ns->gid==gid)return 0;
	confd_namespace_close_channel(ns);
	clients_remove(registry,ns->name);
	node_chown(ns->store->root,ns,owner,gid);
	ns->owner=owner;ns->gid=gid;ns->dirty=true;
	registry->metadata_dirty=true;
	return 0;
}

int confd_namespace_set_readonly(confd_namespace_registry*registry,const char*name,uid_t uid,bool read_only){
	confd_namespace*ns=confd_namespace_find(registry,name);
	if(!ns){errno=ENOENT;return -1;}
	if(uid&&uid!=ns->owner){errno=EACCES;return -1;}
	if(ns->read_only==read_only)return 0;
	ns->read_only=read_only;
	registry->metadata_dirty=true;
	return 0;
}

static int mkdir_private(const char*path){
	struct stat st;
	if(mkdir(path,0700)<0&&errno!=EEXIST)return -1;
	if(lstat(path,&st)<0)return -1;
	if(!S_ISDIR(st.st_mode)||st.st_uid||(st.st_mode&0077)){errno=EACCES;return -1;}
	return 0;
}

static int mkdir_parents(const char*path){
	char directory[CONF_PATH_MAX];
	size_t length=strlen(path);
	if(!length||length>=sizeof(directory)){errno=ENAMETOOLONG;return -1;}
	memcpy(directory,path,length+1);
	for(char*at=directory+(*directory=='/');*at;at++){
		struct stat st;
		if(*at!='/')continue;
		*at=0;
		if(mkdir(directory,0755)<0&&errno!=EEXIST)return -1;
		if(lstat(directory,&st)<0||!S_ISDIR(st.st_mode)){errno=EACCES;return -1;}
		*at='/';
	}
	return mkdir_private(path);
}

static __attribute__((noinline)) int write_atomic(const char*path,const char*data,size_t size){
	char*temporary=NULL,*parent=NULL,*slash;
	int fd=-1,dir=-1,r=-1,saved;
	FILE*file=NULL;
	if(asprintf(&temporary,"%s.tmp.XXXXXX",path)<0||!(parent=strdup(path)))goto done;
	slash=strrchr(parent,'/');if(slash==parent)slash[1]=0;else if(slash)*slash=0;
	if((dir=open(parent,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0||(fd=mkstemp(temporary))<0)goto done;
	if(!(file=fdopen(fd,"w")))goto done;
	fd=-1;
	if(fwrite(data,1,size,file)!=size||fflush(file)<0||fsync(fileno(file))<0)goto done;
	if(fclose(file)<0){file=NULL;goto done;}file=NULL;
	if(rename(temporary,path)<0||fsync(dir)<0)goto done;
	r=0;
done:
	saved=errno?:EIO;
	if(file)fclose(file);
	if(fd>=0)close(fd);
	if(dir>=0)close(dir);
	if(temporary&&r<0)unlink(temporary);
	free(temporary);free(parent);errno=saved;return r;
}

static __attribute__((noinline)) int metadata_save(confd_namespace_registry*registry,const char*directory){
	cJSON*root=NULL,*array=NULL,*clients=NULL;
	char*text=NULL,path[CONF_PATH_MAX];
	int length,r=-1,saved;
	if(!(root=cJSON_CreateObject())||!(array=cJSON_AddArrayToObject(root,"namespaces"))||
		!(clients=cJSON_AddArrayToObject(root,"clients")))goto done;
	if(!cJSON_AddNumberToObject(root,"version",2))goto done;
	for(confd_namespace*ns=registry->namespaces;ns;ns=ns->next){
		cJSON*item,*parents;
		if(!strcmp(ns->name,CONF_NAMESPACE_SYSTEM))continue;
		if(!(item=cJSON_CreateObject())||!cJSON_AddStringToObject(item,"name",ns->name)||
			!cJSON_AddNumberToObject(item,"owner",ns->owner)||
			!cJSON_AddNumberToObject(item,"group",ns->gid)||
			!cJSON_AddNumberToObject(item,"mode",ns->mode)||
			!cJSON_AddNumberToObject(item,"quota",ns->quota)||
			!cJSON_AddBoolToObject(item,"readonly",ns->read_only)||
			!(parents=cJSON_AddArrayToObject(item,"parents"))){
			cJSON_Delete(item);goto done;
		}
		for(size_t i=0;i<ns->parent_count;i++)
			if(!cJSON_AddItemToArray(parents,cJSON_CreateString(ns->parents[i]->name)))goto done;
		if(!cJSON_AddItemToArray(array,item)){cJSON_Delete(item);goto done;}
	}
	for(confd_client*client=registry->clients;client;client=client->next){
		cJSON*item=cJSON_CreateObject();
		char starttime[32],bus[32];
		snprintf(starttime,sizeof(starttime),"%llu",(unsigned long long)client->starttime);
		snprintf(bus,sizeof(bus),"%llu",(unsigned long long)client->bus);
		if(!item||!cJSON_AddNumberToObject(item,"pid",client->pid)||
			!cJSON_AddNumberToObject(item,"uid",client->uid)||
			!cJSON_AddNumberToObject(item,"owner",client->owner)||
			!cJSON_AddStringToObject(item,"starttime",starttime)||
			!cJSON_AddStringToObject(item,"bus",bus)||
			!cJSON_AddStringToObject(item,"namespace",client->namespace_name)){
			cJSON_Delete(item);goto done;
		}
		if(!cJSON_AddItemToArray(clients,item)){cJSON_Delete(item);goto done;}
	}
	if(!(text=cJSON_PrintUnformatted(root)))goto done;
	length=snprintf(path,sizeof(path),"%s/namespaces.json",directory);
	if(length<0||(size_t)length>=sizeof(path)){errno=ENAMETOOLONG;goto done;}
	r=write_atomic(path,text,strlen(text));
done:
	saved=errno;cJSON_free(text);cJSON_Delete(root);errno=saved;return r;
}

static int namespace_directory(confd_namespace_registry*registry,const char*requested){
	const char*path;
	char*copy;
	if(!requested&&registry->directory)return 0;
	path=requested?requested:getenv("CONFD_NAMESPACE_DIR");
	if(!path||!*path)path=CONFD_NAMESPACE_DIR_DEFAULT;
	if(registry->directory&&!strcmp(registry->directory,path))return 0;
	if(!(copy=strdup(path)))return -1;
	free(registry->directory);registry->directory=copy;
	return mkdir_parents(path);
}

static __attribute__((noinline)) int sync_directory(const char*path){
	int fd=open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC),r;
	if(fd<0)return -1;
	r=fsync(fd);close(fd);
	return r;
}

static __attribute__((noinline)) int remove_tree_path(const char*path){
	struct entry{uint64_t inode,offset;uint16_t length;uint8_t type;char name[];};
	union{uint64_t align;char bytes[2048];}buffer;
	int fd,r=0;
	ssize_t length;
	if((fd=open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return errno==ENOENT?0:-1;
	while((length=getdents64(fd,buffer.bytes,sizeof(buffer.bytes)))>0){
		for(ssize_t at=0;at<length;){
			struct entry*entry=(void*)(buffer.bytes+at);
			size_t base=offsetof(struct entry,name);
			char child[CONF_PATH_MAX];
			struct stat st;
			if(entry->length<base+1||entry->length>(size_t)(length-at)){errno=EIO;r=-1;break;}
			at+=entry->length;
			if(!strcmp(entry->name,".")||!strcmp(entry->name,".."))continue;
			if(snprintf(child,sizeof(child),"%s/%s",path,entry->name)>=(int)sizeof(child)){
				errno=ENAMETOOLONG;r=-1;break;
			}
			if(lstat(child,&st)<0){r=-1;break;}
			if(S_ISDIR(st.st_mode)){if(remove_tree_path(child)<0){r=-1;break;}}
			else if(unlink(child)<0){r=-1;break;}
		}
		if(r<0)break;
	}
	if(length<0)r=-1;
	close(fd);
	if(!r&&rmdir(path)<0&&errno!=ENOENT)r=-1;
	return r;
}

static int generation_name(uint64_t generation,char*name,size_t size){
	int length=snprintf(name,size,"%020llu",(unsigned long long)generation);
	if(length<0||(size_t)length>=size){errno=ENAMETOOLONG;return -1;}
	return 0;
}

static int generation_directory(const confd_namespace_registry*registry,uint64_t generation,char*path,size_t size){
	char name[32];
	int length;
	if(generation_name(generation,name,sizeof(name))<0)return -1;
	length=snprintf(path,size,"%s/generations/%s",registry->directory,name);
	if(length<0||(size_t)length>=size){errno=ENAMETOOLONG;return -1;}
	return 0;
}

static __attribute__((noinline)) int copy_file(const char*source,const char*destination){
	char buffer[2048];
	int in=-1,out=-1,r=-1,saved;
	ssize_t length;
	if((in=open(source,O_RDONLY|O_CLOEXEC|O_NOFOLLOW))<0)goto done;
	if((out=open(destination,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600))<0)goto done;
	while((length=read(in,buffer,sizeof(buffer)))>0){
		size_t used=0;
		while(used<(size_t)length){
			ssize_t written=write(out,buffer+used,(size_t)length-used);
			if(written<=0)goto done;
			used+=(size_t)written;
		}
	}
	if(length<0||fsync(out)<0)goto done;
	r=0;
done:
	saved=errno?:EIO;
	if(in>=0)close(in);
	if(out>=0&&close(out)<0&&r==0){r=-1;saved=errno;}
	if(r<0)unlink(destination);
	errno=saved;return r;
}

static __attribute__((noinline)) int namespace_set_path(confd_namespace*ns,const char*path){
	char*copy=strdup(path);
	if(!copy)return -1;
	free(ns->path);ns->path=copy;
	return 0;
}

static __attribute__((noinline)) int cleanup_generations(const confd_namespace_registry*registry,uint64_t current){
	struct entry{uint64_t inode,offset;uint16_t length;uint8_t type;char name[];};
	union{uint64_t align;char bytes[2048];}buffer;
	char directory[CONF_PATH_MAX],name[32];
	int fd;
	ssize_t got;
	int length=snprintf(directory,sizeof(directory),"%s/generations",registry->directory);
	if(length<0||(size_t)length>=sizeof(directory))return -1;
	if((fd=open(directory,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return errno==ENOENT?0:-1;
	if(generation_name(current,name,sizeof(name))<0){close(fd);return -1;}
	while((got=getdents64(fd,buffer.bytes,sizeof(buffer.bytes)))>0){
		for(ssize_t at=0;at<got;){
			struct entry*entry=(void*)(buffer.bytes+at);
			size_t base=offsetof(struct entry,name);
			char path[CONF_PATH_MAX];
			if(entry->length<base+1||entry->length>(size_t)(got-at)){close(fd);errno=EIO;return -1;}
			at+=entry->length;
			if(!strcmp(entry->name,".")||!strcmp(entry->name,"..")||!strcmp(entry->name,name))continue;
			if(snprintf(path,sizeof(path),"%s/%s",directory,entry->name)<(int)sizeof(path))
				(void)remove_tree_path(path);
		}
	}
	close(fd);return got<0?-1:0;
}

static bool current_is(const char*path,const char*id){
	char text[64];
	ssize_t length;
	int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
	if(fd<0)return false;
	length=read(fd,text,sizeof(text));close(fd);
	return length==(ssize_t)strlen(id)&&!memcmp(text,id,(size_t)length);
}

int confd_namespace_flush(confd_namespace_registry*registry){
	char generations[CONF_PATH_MAX],temporary[CONF_PATH_MAX],final[CONF_PATH_MAX],current[CONF_PATH_MAX];
	char id[32];
	char**paths=NULL;
	bool dirty=false,published=false;
	size_t index;
	uint64_t next;
	int length,r=-1,saved,publish;
	if(!registry||namespace_directory(registry,NULL)<0)return -1;
	for(confd_namespace*ns=registry->namespaces;ns;ns=ns->next){
		if(ns!=registry->system&&ns->dirty){dirty=true;break;}
	}
	if(!dirty&&!registry->metadata_dirty)return 0;
	if(registry->generation==UINT64_MAX){errno=EOVERFLOW;return -1;}
	next=registry->generation+1;
	if(cleanup_generations(registry,registry->generation)<0)return -1;
	length=snprintf(generations,sizeof(generations),"%s/generations",registry->directory);
	if(length<0||(size_t)length>=sizeof(generations)){errno=ENAMETOOLONG;return -1;}
	if(mkdir_private(generations)<0)return -1;
	if(generation_directory(registry,next,final,sizeof(final))<0)return -1;
	if((length=snprintf(temporary,sizeof(temporary),"%s/.tmp.%d.%llu",generations,(int)getpid(),
		(unsigned long long)next))<0||(size_t)length>=sizeof(temporary)||mkdir_private(temporary)<0)
		return -1;
	if(!(paths=calloc(registry->count,sizeof(*paths))))goto done;
	index=0;
	for(confd_namespace*ns=registry->namespaces;ns;ns=ns->next){
		char destination[CONF_PATH_MAX];
		if(ns==registry->system)continue;
		index++;
		if(namespace_path_at(temporary,ns->name,destination,sizeof(destination))<0)goto done;
		if(ns->dirty||!ns->path){
			if(confd_save(ns->store,destination,NULL)<0)goto done;
		}else if(copy_file(ns->path,destination)<0)goto done;
		if(namespace_path_at(final,ns->name,destination,sizeof(destination))<0||
			!(paths[index]=strdup(destination)))goto done;
	}
	if(metadata_save(registry,temporary)<0||sync_directory(temporary)<0)goto done;
	if(rename(temporary,final)<0)goto done;
	published=true;
	if(sync_directory(generations)<0)goto done;
	if(generation_name(next,id,sizeof(id))<0)goto done;
	length=snprintf(current,sizeof(current),"%s/namespaces.current",registry->directory);
	if(length<0||(size_t)length>=sizeof(current)){errno=ENAMETOOLONG;goto done;}
	publish=write_atomic(current,id,strlen(id));
	if(publish<0&&!current_is(current,id))goto done;
	registry->generation=next;
	index=0;
	for(confd_namespace*ns=registry->namespaces;ns;ns=ns->next){
		if(ns==registry->system)continue;
		index++;
		free(ns->path);ns->path=paths[index];paths[index]=NULL;
		ns->dirty=false;
	}
	registry->metadata_dirty=false;
	r=publish<0?-1:0;
	(void)cleanup_generations(registry,next);
done:
	saved=errno;
	if(paths)
		for(size_t i=0;i<registry->count;i++)free(paths[i]);
	free(paths);
	if(r<0&&!published)(void)remove_tree_path(temporary);
	errno=saved;return r;
}

static char* read_metadata(const char*path,size_t*length){
	struct stat st;
	char*text;
	int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
	if(fd<0)return NULL;
	if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)||st.st_size<0||st.st_size>1024*1024){close(fd);errno=EINVAL;return NULL;}
	if(!(text=malloc((size_t)st.st_size+1))){close(fd);return NULL;}
	ssize_t n=read(fd,text,(size_t)st.st_size);
	int saved=errno;
	close(fd);
	if(n!=(ssize_t)st.st_size){free(text);errno=n<0?saved:EIO;return NULL;}
	text[n]=0;*length=(size_t)n;return text;
}

static int namespace_load_data(confd_namespace*ns,const char*directory){
	char path[CONF_PATH_MAX];
	int r;
	if(namespace_path_at(directory,ns->name,path,sizeof(path))<0)return -1;
	r=confd_load(ns->store,path,NULL,false,false);
	if(!r)return 0;
	fprintf(stderr,"confd: load namespace %s: %s\n",ns->name,strerror(errno));
	return -1;
}

static void namespaces_discard_runtime(confd_namespace_registry*registry){
	confd_namespace*ns=registry->system?registry->system->next:NULL;
	if(registry->system)registry->system->next=NULL;
	while(ns){
		confd_namespace*next=ns->next;
		confd_namespace_close_channel(ns);
		if(ns->store){confd_clear(ns->store);free(ns->store);}
		free(ns->path);free(ns->name);free(ns);
		ns=next;
	}
	clients_remove(registry,NULL);
	registry->count=registry->system?1:0;
	registry->metadata_dirty=false;
}

static int current_generation(const confd_namespace_registry*registry,uint64_t*generation){
	char path[CONF_PATH_MAX],text[64];
	int fd,length;
	ssize_t length_read;
	char*end;
	length=snprintf(path,sizeof(path),"%s/namespaces.current",registry->directory);
	if(length<0||(size_t)length>=sizeof(path)){errno=ENAMETOOLONG;return -1;}
	if((fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW))<0)return -1;
	length_read=read(fd,text,sizeof(text)-1);
	close(fd);
	if(length_read<=0||length_read==(ssize_t)sizeof(text)-1){errno=EINVAL;return -1;}
	text[length_read]=0;
	*generation=strtoull(text,&end,10);
	if(end==text||(*end&&*end!='\n')||(*end=='\n'&&end[1])){errno=EINVAL;return -1;}
	return 0;
}

static int namespace_manifest_load(confd_namespace_registry*registry,const char*path,const char*data_directory){
	char data_path[CONF_PATH_MAX];
	size_t length;
	char*text;
	cJSON*root,*array,*clients;
	int saved,r=-1;
	if(!(text=read_metadata(path,&length))){
		return -1;
	}
	if(!(root=cJSON_ParseWithLength(text,length))){
		errno=EINVAL;goto done;
	}
	cJSON*version=cJSON_GetObjectItemCaseSensitive(root,"version");
	if(!cJSON_IsNumber(version)||version->valuedouble!=2){errno=EINVAL;goto done;}
	if(!(array=cJSON_GetObjectItemCaseSensitive(root,"namespaces"))||!cJSON_IsArray(array)){
		errno=EINVAL;goto done;
	}
	clients=cJSON_GetObjectItemCaseSensitive(root,"clients");
	if(clients&&!cJSON_IsArray(clients)){errno=EINVAL;goto done;}
	cJSON*item;
	cJSON_ArrayForEach(item,array){
		cJSON*name=cJSON_GetObjectItemCaseSensitive(item,"name");
		cJSON*owner=cJSON_GetObjectItemCaseSensitive(item,"owner");
		cJSON*group=cJSON_GetObjectItemCaseSensitive(item,"group");
		cJSON*mode=cJSON_GetObjectItemCaseSensitive(item,"mode");
		cJSON*quota=cJSON_GetObjectItemCaseSensitive(item,"quota");
		cJSON*readonly=cJSON_GetObjectItemCaseSensitive(item,"readonly");
		cJSON*parents=cJSON_GetObjectItemCaseSensitive(item,"parents");
		const char*parent_names[CONF_NAMESPACE_PARENTS_MAX];
		size_t parent_count=0;
		confd_namespace*ns;
		if(!cJSON_IsString(name)||!cJSON_IsNumber(owner)||!cJSON_IsNumber(group)||
			!cJSON_IsNumber(mode)||!cJSON_IsNumber(quota)||!cJSON_IsBool(readonly)||
			!cJSON_IsArray(parents)||owner->valuedouble<0||owner->valuedouble>UINT32_MAX||
			group->valuedouble<0||group->valuedouble>UINT32_MAX||
			mode->valuedouble<0||mode->valuedouble>0777||
			quota->valuedouble<CONF_NAMESPACE_MIN_QUOTA||quota->valuedouble>CONF_NAMESPACE_MAX_QUOTA){
			errno=EINVAL;goto done;
		}
		cJSON*parent;
		cJSON_ArrayForEach(parent,parents){
			if(!cJSON_IsString(parent)||parent_count==CONF_NAMESPACE_PARENTS_MAX){errno=EINVAL;goto done;}
			parent_names[parent_count++]=parent->valuestring;
		}
		ns=confd_namespace_create(registry,name->valuestring,(uid_t)owner->valuedouble,
			(gid_t)group->valuedouble,(mode_t)mode->valuedouble,(size_t)quota->valuedouble,
			parent_names,parent_count,cJSON_IsTrue(readonly),false);
		if(!ns)goto done;
	}
	cJSON_ArrayForEach(item,clients){
		cJSON*pid=cJSON_GetObjectItemCaseSensitive(item,"pid");
		cJSON*uid=cJSON_GetObjectItemCaseSensitive(item,"uid");
		cJSON*owner=cJSON_GetObjectItemCaseSensitive(item,"owner");
		cJSON*starttime=cJSON_GetObjectItemCaseSensitive(item,"starttime");
		cJSON*bus=cJSON_GetObjectItemCaseSensitive(item,"bus");
		cJSON*name=cJSON_GetObjectItemCaseSensitive(item,"namespace");
		confd_namespace*ns;
		uid_t actual;
		uint64_t actual_starttime,saved_starttime,saved_bus=0;
		char*end;
		if(!cJSON_IsNumber(pid)||!cJSON_IsNumber(uid)||!cJSON_IsString(starttime)||
			!cJSON_IsString(name)||pid->valuedouble<1||pid->valuedouble>INT32_MAX||
			uid->valuedouble<0||uid->valuedouble>UINT32_MAX){errno=EINVAL;goto done;}
		if(!owner)owner=uid;
		if(!cJSON_IsNumber(owner)||owner->valuedouble<0||owner->valuedouble>UINT32_MAX){
			errno=EINVAL;goto done;
		}
		saved_starttime=strtoull(starttime->valuestring,&end,10);
		if(end==starttime->valuestring||*end){errno=EINVAL;goto done;}
		if(bus){
			if(!cJSON_IsString(bus)){errno=EINVAL;goto done;}
			saved_bus=strtoull(bus->valuestring,&end,10);
			if(end==bus->valuestring||*end){errno=EINVAL;goto done;}
		}
		ns=confd_namespace_find(registry,name->valuestring);
		if(!ns||!namespace_prefix("app",name->valuestring)||ns->owner!=(uid_t)owner->valuedouble)continue;
		if(process_identity((pid_t)pid->valuedouble,&actual,&actual_starttime)<0||
			actual!=(uid_t)uid->valuedouble||actual_starttime!=saved_starttime)continue;
		if(confd_namespace_register_client(registry,(pid_t)pid->valuedouble,
			(uid_t)uid->valuedouble,(uid_t)owner->valuedouble,name->valuestring)<0)goto done;
		if(saved_bus&&confd_namespace_bind_bus(registry,(pid_t)pid->valuedouble,
			(uid_t)uid->valuedouble,saved_bus)<0)goto done;
	}
	for(confd_namespace*ns=registry->namespaces;ns;ns=ns->next){
		if(ns==registry->system)continue;
		if(namespace_load_data(ns,data_directory)<0)goto done;
		if(namespace_path_at(data_directory,ns->name,data_path,sizeof(data_path))<0)goto done;
		if(namespace_set_path(ns,data_path)<0)goto done;
		ns->dirty=false;
	}
	registry->metadata_dirty=false;
	r=0;
done:
	saved=errno;cJSON_Delete(root);free(text);errno=saved;return r;
}

int confd_namespace_load(confd_namespace_registry*registry,const char*directory){
	char path[CONF_PATH_MAX],generation_path[CONF_PATH_MAX];
	uint64_t generation;
	if(!registry||namespace_directory(registry,directory)<0)return -1;
	if(current_generation(registry,&generation)==0){
		if(generation_directory(registry,generation,generation_path,sizeof(generation_path))<0)goto fail;
		if(snprintf(path,sizeof(path),"%s/namespaces.json",generation_path)>=(int)sizeof(path)){
			errno=ENAMETOOLONG;goto fail;
		}
		if(namespace_manifest_load(registry,path,generation_path)<0)goto fail;
		registry->generation=generation;
		return 0;
	}
	if(errno!=ENOENT)goto fail;
	if(snprintf(path,sizeof(path),"%s/namespaces.json",registry->directory)>=(int)sizeof(path)){
		errno=ENAMETOOLONG;goto fail;
	}
	if(access(path,F_OK)==0){errno=EINVAL;goto fail;}
	return 0;
fail:
	namespaces_discard_runtime(registry);
	return -1;
}

int confd_namespace_open_channel(confd_namespace_registry*registry,confd_namespace*ns,int bus){
	char path[CONF_PATH_MAX];
	mode_t mode;
	int channel;
	(void)registry;
	if(ns->channel>=0)return 0;
	if(confd_namespace_channel_path(ns->name,path,sizeof(path))<0)return -1;
	if(ipcbus_ensure_policy(bus,path,0,-1)<0)return -1;
	if((channel=ipcbus_create_channel(bus,path,"Changed"))<0)return -1;
	mode=((ns->mode&0400)?0400:0)|((ns->mode&0040)?0040:0)|((ns->mode&0004)?0004:0);
	if(ipcbus_chown(channel,ns->owner,ns->gid)<0||ipcbus_chmod(channel,mode)<0){
		int saved=errno;close(channel);errno=saved;return -1;
	}
	ns->channel=channel;
	return 0;
}

/* Lets a client that is not the owner subscribe; changed() sends to the namespace's clients only. */
int confd_namespace_admit_channel(confd_namespace*ns,uid_t uid){
	struct{
		struct posix_acl_xattr_header header;
		struct posix_acl_xattr_entry entries[5];
	}acl={
		.header={POSIX_ACL_XATTR_VERSION},
		.entries={
			{ACL_USER_OBJ,ACL_READ,ACL_UNDEFINED_ID},
			{ACL_USER,ACL_READ,uid},
			{ACL_GROUP_OBJ,0,ACL_UNDEFINED_ID},
			{ACL_MASK,ACL_READ,ACL_UNDEFINED_ID},
			{ACL_OTHER,0,ACL_UNDEFINED_ID},
		},
	};
	if(!uid||uid==ns->owner)return 0;
	return ipcbus_set_acl(ns->channel,&acl,sizeof(acl));
}

void confd_namespace_close_channel(confd_namespace*ns){
	if(ns&&ns->channel>=0){close(ns->channel);ns->channel=-1;}
}
