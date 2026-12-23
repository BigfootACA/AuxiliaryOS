/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"confd.h"
#include"secret.h"
#include<aux/permissions.h>
#include<sys/window.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

bool confd_contains(const char*prefix,const char*path){
	size_t n=strlen(prefix);
	return !strcmp(prefix,"/")||(!strncmp(prefix,path,n)&&(!path[n]||path[n]=='/'));
}

bool confd_path_valid(const char*path){
	const char*part;
	unsigned depth=1;
	if(!path||path[0]!='/'||strlen(path)>=CONF_PATH_MAX)return false;
	if(!path[1])return true;
	part=path+1;
	for(const char*p=part;;p++){
		if(*p=='/'||!*p){
			size_t n=p-part;
			if(!n||(n==1&&part[0]=='.')||(n==2&&!memcmp(part,"..",2)))return false;
			if(!*p)return true;
			if(++depth>CONFD_MAX_DEPTH)return false;
			part=p+1;
		}else if(!((*p>='a'&&*p<='z')||(*p>='A'&&*p<='Z')||
			(*p>='0'&&*p<='9')||*p=='_'||*p=='-'||*p=='.'))return false;
	}
}

static ipcbus_value*copy_value(const ipcbus_value*value){
	ipcbus_writer w;
	ipcbus_value*copy=NULL;
	ipcbus_writer_init(&w,NULL,0);
	if(confd_result(ipcbus_value_write(value,&w))==0)
		copy=ipcbus_value_from_view(ipcbus_view_root(w.buf,w.len,NULL));
	ipcbus_writer_fini(&w);
	return copy;
}

confd_node*confd_node_new(const char*name,bool directory){
	confd_node*n=calloc(1,sizeof(*n));
	if(!n)return NULL;
	if(!(n->name=strdup(name))){free(n);return NULL;}
	n->directory=directory;n->save=true;n->mode=directory?0700:0600;
	return n;
}

void confd_node_free(confd_node*n){
	if(!n)return;
	for(size_t i=0;i<n->count;i++)confd_node_free(n->children[i]);
	free(n->children);free(n->name);ipcbus_value_free(n->value);free(n);
}

void confd_clear(confd_store*store){
	confd_node_free(store->root);store->root=NULL;
}

static size_t child_index(confd_node*n,const char*name){
	size_t lo=0,hi=n->count;
	while(lo<hi){
		size_t mid=lo+(hi-lo)/2;
		if(strcmp(n->children[mid]->name,name)<0)lo=mid+1;else hi=mid;
	}
	return lo;
}

confd_node*confd_child(confd_node*n,const char*name){
	size_t i;
	if(!n||!n->directory)return NULL;
	i=child_index(n,name);
	return i<n->count&&!strcmp(n->children[i]->name,name)?n->children[i]:NULL;
}

int confd_insert(confd_node*parent,confd_node*n){
	size_t i=child_index(parent,n->name);
	confd_node**children;
	if(i<parent->count&&!strcmp(parent->children[i]->name,n->name)){
		confd_node_free(parent->children[i]);parent->children[i]=n;
	}else{
		if(!(children=realloc(parent->children,(parent->count+1)*sizeof(*children))))return -1;
		parent->children=children;
		memmove(children+i+1,children+i,(parent->count-i)*sizeof(*children));
		children[i]=n;parent->count++;
	}
	n->parent=parent;
	return 0;
}

bool confd_access(const confd_store*s,const confd_node*n,int access){
	bool group=s->gid==n->gid;
	bool read_group=n->read_gid&&s->gid==n->read_gid;
	bool gui_read = n->gui_readable && (access & 2) == 0 &&
		s->gid == WINDOW_GUI_CLIENT_GID;
	for(size_t i=0;!group&&i<s->ngroups;i++)group=s->groups[i]==n->gid;
	if(n->read_gid)for(size_t i=0;!read_group&&i<s->ngroups;i++)
		read_group=s->groups[i]==n->read_gid;
	if (n->gui_readable && (access & 2) == 0)
		for (size_t i = 0; !gui_read && i < s->ngroups; i++)
			gui_read = s->groups[i] == WINDOW_GUI_CLIENT_GID;
	if ((read_group || gui_read) && (access & 2) == 0)
		return ((n->mode>>3)&access)==(unsigned)access;
	unsigned shift=s->uid==n->uid?6:group?3:0;
	return !s->uid||(((n->mode>>shift)&access)==(unsigned)access);
}

static confd_node*lookup(confd_store*s,const char*path,int access,bool create,bool with_deleted){
	char key[CONF_PATH_MAX];
	confd_node*n=s->root;
	if(!confd_path_valid(path)){errno=EINVAL;return NULL;}
	if(!n){
		if(!create){errno=ENOENT;return NULL;}
		if(!(s->root=n=confd_node_new("",true)))return NULL;
		n->mode=0755;
	}
	for(const char*p=path+1;*p;){
		const char*end=strchr(p,'/');
		size_t len=end?(size_t)(end-p):strlen(p);
		confd_node*child;
		if(!n->directory){errno=ENOTDIR;return NULL;}
		if(n->deleted&&!create&&!with_deleted){errno=ENOENT;return NULL;}
		if(!confd_access(s,n,1)){errno=EACCES;return NULL;}
		memcpy(key,p,len);key[len]=0;
		child=confd_child(n,key);
		if(child&&child->deleted&&create&&!confd_access(s,n,3)){errno=EACCES;return NULL;}
		if(!child){
			if(!create){errno=ENOENT;return NULL;}
			if(!confd_access(s,n,3)){errno=EACCES;return NULL;}
			if(!(child=confd_node_new(key,true)))return NULL;
			child->uid=s->inherit_owner?n->uid:s->uid;
			child->gid=s->inherit_owner?n->gid:s->gid;
			child->read_gid=n->read_gid;
			if(child->read_gid)
				child->mode=(child->mode&~050U)|(child->directory?050:040);
			if(confd_insert(n,child)<0){confd_node_free(child);return NULL;}
		}
		if(create)n->deleted=false;
		n=child;p+=len+!!end;
	}
	if(!create&&n->deleted&&!with_deleted){errno=ENOENT;return NULL;}
	if(!confd_access(s,n,access)){errno=EACCES;return NULL;}
	return n;
}

confd_node*confd_lookup(confd_store*s,const char*path,int access){
	return lookup(s,path,access,false,false);
}

confd_node*confd_lookup_all(confd_store*s,const char*path,int access){
	return lookup(s,path,access,false,true);
}

static confd_node*clone_node(const confd_node*old){
	confd_node*n=confd_node_new(old->name,old->directory);
	if(!n)return NULL;
	n->uid=old->uid;n->gid=old->gid;n->read_gid=old->read_gid;
	n->gui_readable = old->gui_readable;
	n->mode=old->mode;n->schema=old->schema;
	n->save=old->save;n->include=old->include;n->deleted=old->deleted;n->runtime=old->runtime;
	n->attributes=old->attributes;
	if(old->value&&!(n->value=copy_value(old->value)))goto fail;
	for(size_t i=0;i<old->count;i++){
		confd_node*c=clone_node(old->children[i]);
		if(!c)goto fail;
		if(confd_insert(n,c)<0){confd_node_free(c);goto fail;}
	}
	return n;
fail:
	confd_node_free(n);return NULL;
}

int confd_clone(const confd_store*s,confd_store*next){
	*next=(confd_store){.uid=s->uid,.gid=s->gid,.ngroups=s->ngroups,.quota=s->quota,
		.secrets=s->secrets,.inherit_owner=s->inherit_owner};
	memcpy(next->groups,s->groups,sizeof(next->groups));
	if(s->root)return (next->root=clone_node(s->root))?0:-1;
	if(!(next->root=confd_node_new("",true)))return -1;
	next->root->mode=0755;
	return 0;
}

static int check_value(ipcbus_view v,unsigned depth){
	ipcbus_type type=ipcbus_view_type(v);
	if(type==IPCBUS_TYPE_INVALID){errno=EINVAL;return -1;}
	if(type==IPCBUS_TYPE_FD||type==IPCBUS_TYPE_SHM){errno=EOPNOTSUPP;return -1;}
	if(depth>CONFD_MAX_DEPTH){errno=E2BIG;return -1;}
	for(size_t i=0;i<ipcbus_view_count(v);i++)
		if(check_value(ipcbus_view_at(v,i),depth+1)<0)return -1;
	return 0;
}

static int check_node(confd_node*n,size_t*bytes,size_t quota,unsigned depth,size_t pathlen){
	ipcbus_writer w;
	int r=0;
	*bytes+=sizeof(*n)+strlen(n->name)+1+n->count*sizeof(*n->children);
	pathlen+=strlen(n->name)+!!n->parent;
	if(depth>CONFD_MAX_DEPTH||pathlen>=CONF_PATH_MAX){errno=E2BIG;return -1;}
	if(!n->directory&&!n->deleted){
		ipcbus_writer_init(&w,NULL,0);
		if(confd_result(ipcbus_value_write(n->value,&w))<0)r=-1;
		else if(w.len>CONFD_MAX_VALUE){errno=E2BIG;r=-1;}
		else if(ipcbus_value_check(w.buf,w.len,NULL)){errno=EINVAL;r=-1;}
		else r=check_value(ipcbus_view_root(w.buf,w.len,NULL),0);
		*bytes+=w.len;ipcbus_writer_fini(&w);
		if(r<0)return -1;
	}
	if(*bytes>quota){errno=E2BIG;return -1;}
	for(size_t i=0;i<n->count;i++)if(check_node(n->children[i],bytes,quota,depth+1,pathlen)<0)return -1;
	return 0;
}

/*
 * What the kernel lets only a full administrator switch, so its setting asks for no less than the
 * methods of /system/storage/AndroidData. Checked on the result of every change, so that no parent,
 * Rename, Import or Load gets around it.
 */
static const char*const admin_switches[]={
	"/storage/android-data/vhdx-scan",
	"/storage/android-data/key-handoff",
	"/storage/android-data/next-os-write",
};

/* 0 off, 1 on until confd stops, 2 on and saved. Anything but true counts as off. */
static int switch_state(const confd_store*s,const char*path){
	confd_node*n=s->root;
	bool on=false,save=true;
	for(const char*p=path+1;n&&*p;){
		char key[CONF_PATH_MAX];
		const char*end=strchr(p,'/');
		size_t length=end?(size_t)(end-p):strlen(p);
		if(n->deleted)return 0;
		memcpy(key,p,length);key[length]=0;
		save=save&&n->save;
		n=confd_child(n,key);
		p+=length+!!end;
	}
	if(!n||n->deleted||n->directory||!n->value||!ipcbus_value_as_bool(n->value,&on)||!on)return 0;
	return save&&n->save?2:1;
}

int confd_commit(confd_store*s,confd_store*next){
	size_t bytes=0;
	size_t quota=s->quota?s->quota:CONFD_MAX_STORE;
	if(s->limited)for(size_t i=0;i<sizeof(admin_switches)/sizeof(*admin_switches);i++)
		if(switch_state(s,admin_switches[i])!=switch_state(next,admin_switches[i])){errno=EACCES;return -1;}
	if(check_node(next->root,&bytes,quota,0,0)<0)return -1;
	if(confd_secret_migrate(s,next)<0)return -1;
	confd_clear(s);s->root=next->root;next->root=NULL;
	return 0;
}

int confd_store_usage(const confd_store*s,size_t*usage){
	if(!s||!usage||!s->root){errno=EINVAL;return -1;}
	*usage=0;
	return check_node(s->root,usage,SIZE_MAX,0,0);
}

static int writable(confd_store*s,confd_node*n){
	if(!confd_access(s,n,n->directory?3:2)){errno=EACCES;return -1;}
	for(size_t i=0;i<n->count;i++)if(writable(s,n->children[i])<0)return -1;
	return 0;
}

static void mark_deleted(confd_node*n){
	n->deleted=true;
	ipcbus_value_free(n->value);n->value=NULL;
	for(size_t i=0;i<n->count;i++)mark_deleted(n->children[i]);
}

static bool declared(confd_node*n){
	if(n->schema)return true;
	for(size_t i=0;i<n->count;i++)if(declared(n->children[i]))return true;
	return false;
}

static int assign(confd_store*s,confd_node*n,ipcbus_view value,bool tree){
	bool dir=tree&&ipcbus_view_type(value)==IPCBUS_TYPE_MAP;
	int type=dir?-1:(int)ipcbus_view_type(value);
	if(!type||(n->schema&&n->schema!=type)){errno=EINVAL;return -1;}
	if(!dir&&n->directory&&n->count){
		for(size_t i=0;i<n->count;i++)if(declared(n->children[i])){errno=EINVAL;return -1;}
		for(size_t i=0;i<n->count;i++)confd_node_free(n->children[i]);
		free(n->children);n->children=NULL;n->count=0;
	}
	n->directory=dir;n->deleted=false;n->include=false;
	ipcbus_value_free(n->value);n->value=NULL;
	if(!dir)return (n->value=ipcbus_value_from_view(value))?0:-1;
	for(size_t i=0;i<n->count;i++)
		if(!ipcbus_view_get(value,n->children[i]->name).at)mark_deleted(n->children[i]);
	for(size_t i=0;i<ipcbus_view_count(value);i++){
		const char*key=ipcbus_view_key_at(value,i,NULL);
		char path[CONF_PATH_MAX];
		confd_node*c=confd_child(n,key);
		if(strlen(key)+2>sizeof(path)){errno=EINVAL;return -1;}
		path[0]='/';strcpy(path+1,key);
		if(!confd_path_valid(path)||strchr(key,'/')){errno=EINVAL;return -1;}
		if(!c){
			if(!(c=confd_node_new(key,true)))return -1;
			c->uid=s->inherit_owner?n->uid:s->uid;
			c->gid=s->inherit_owner?n->gid:s->gid;
			c->read_gid=n->read_gid;
			if(c->read_gid)c->mode=(c->mode&~050U)|(c->directory?050:040);
			if(confd_insert(n,c)<0){confd_node_free(c);return -1;}
		}
		if(assign(s,c,ipcbus_view_at(value,i),true)<0)return -1;
	}
	return 0;
}

static void declare(confd_node*n){
	n->schema=n->directory?-1:(int)ipcbus_value_type(n->value);
	for(size_t i=0;i<n->count;i++)declare(n->children[i]);
}

static int update_in_place(confd_store*s,const char*path,ipcbus_view value,bool tree,bool def,const bool*save){
	confd_node*n;
	if(check_value(value,0)<0)return -1;
	if(!(n=lookup(s,path,2,true,false))||writable(s,n)<0)return -1;
	if(!n->parent&&(!tree||ipcbus_view_type(value)!=IPCBUS_TYPE_MAP))return -(errno=EINVAL);
	if(save&&s->uid&&s->uid!=n->uid)return -(errno=EACCES);
	if(assign(s,n,value,tree)<0)return -1;
	if(save)n->save=*save,n->attributes=true;
	n->runtime=!def;
	if(def)declare(n);
	return 0;
}

static int update(confd_store*s,const char*path,ipcbus_view value,bool tree,bool def,const bool*save){
	confd_store next;
	int r=-1,saved;
	if(confd_clone(s,&next)<0)return -1;
	if(update_in_place(&next,path,value,tree,def,save)==0)r=confd_commit(s,&next);
	saved=errno;confd_clear(&next);errno=saved;return r;
}

int confd_set(confd_store*s,const char*path,ipcbus_view value,bool tree){
	return update(s,path,value,tree,false,NULL);
}

int confd_set_save(confd_store*s,const char*path,ipcbus_view value,bool tree,bool save){
	return update(s,path,value,tree,false,&save);
}

int confd_default(confd_store*s,const char*path,ipcbus_view value,bool tree){
	confd_node*n=confd_lookup(s,path,2);
	if(n)return 0;
	if(errno!=ENOENT)return -1;
	return update(s,path,value,tree,true,NULL);
}

static int delete_in_place(confd_store*s,const char*path){
	confd_node*n;
	if(!(n=confd_lookup(s,path,2))||writable(s,n)<0)return -1;
	if(!n->parent)return -(errno=EBUSY);
	if(!confd_access(s,n->parent,3))return -(errno=EACCES);
	mark_deleted(n);n->runtime=true;n->include=false;
	return 0;
}

int confd_delete(confd_store*s,const char*path){
	confd_store next;
	int r=-1,saved;
	if(confd_clone(s,&next)<0)return -1;
	if(delete_in_place(&next,path)==0)r=confd_commit(s,&next);
	saved=errno;confd_clear(&next);errno=saved;return r;
}

int confd_transaction(confd_store*s,const char*path,bool exists,ipcbus_view expected,ipcbus_view operations){
	confd_store next;
	ipcbus_value*current=NULL,*want=NULL;
	ipcbus_writer actual_writer,expected_writer;
	int result=-1,saved;
	if(!s||!confd_path_valid(path)||ipcbus_view_type(operations)!=IPCBUS_TYPE_ARRAY||
	   !ipcbus_view_count(operations)||ipcbus_view_count(operations)>256)return -(errno=EINVAL);
	current=confd_get(s,path,false);
	if(!current&&errno!=ENOENT)return -1;
	if(!!current!=exists){ipcbus_value_free(current);return -(errno=EAGAIN);}
	if(exists){
		if(!(want=ipcbus_value_from_view(expected))){ipcbus_value_free(current);return -(errno=EINVAL);}
		ipcbus_writer_init(&actual_writer,NULL,0);
		ipcbus_writer_init(&expected_writer,NULL,0);
		if(confd_result(ipcbus_value_write(current,&actual_writer))<0||
		   confd_result(ipcbus_value_write(want,&expected_writer))<0){
			saved=errno;
		}else if(actual_writer.len!=expected_writer.len||
		   memcmp(actual_writer.buf,expected_writer.buf,actual_writer.len))saved=EAGAIN;
		else saved=0;
		ipcbus_writer_fini(&actual_writer);
		ipcbus_writer_fini(&expected_writer);
		ipcbus_value_free(want);
		ipcbus_value_free(current);
		if(saved)return -(errno=saved);
	}
	if(confd_clone(s,&next)<0)return -1;
	for(size_t index=0;index<ipcbus_view_count(operations);index++){
		ipcbus_view op=ipcbus_view_at(operations,index),field;
		const char*target;
		size_t length;
		bool remove,tree,save;
		if(ipcbus_view_type(op)!=IPCBUS_TYPE_MAP||
		   !(target=ipcbus_view_string(ipcbus_view_get(op,"path"),&length))||
		   memchr(target,0,length)||!confd_path_valid(target)||!confd_contains(path,target)){
			errno=EINVAL;goto done;
		}
		field=ipcbus_view_get(op,"delete");
		if(field.at){
			if(ipcbus_view_count(op)!=2||!ipcbus_view_bool(field,&remove)||!remove){errno=EINVAL;goto done;}
			if(delete_in_place(&next,target)<0)goto done;
		}else{
			if(ipcbus_view_count(op)!=4||!ipcbus_view_bool(ipcbus_view_get(op,"tree"),&tree)||
			   !ipcbus_view_bool(ipcbus_view_get(op,"save"),&save)||
			   !(field=ipcbus_view_get(op,"value")).at){errno=EINVAL;goto done;}
			if(update_in_place(&next,target,field,tree,false,&save)<0)goto done;
		}
	}
	result=confd_commit(s,&next);
done:
	saved=errno;confd_clear(&next);errno=saved;return result;
}

int confd_hide(confd_store*s,const char*path){
	confd_store next;
	confd_node*n;
	int r=-1,saved;
	if(confd_clone(s,&next)<0)return -1;
	if(!(n=lookup(&next,path,2,true,true)))goto done;
	if(!n->parent){errno=EBUSY;goto done;}
	if(!confd_access(s,n->parent,3)){errno=EACCES;goto done;}
	mark_deleted(n);n->runtime=true;n->include=false;
	r=confd_commit(s,&next);
done:
	saved=errno;confd_clear(&next);errno=saved;return r;
}

static ipcbus_value*read_node(confd_store*s,confd_node*n,bool list){
	ipcbus_value*v;
	if(!n->directory){
		if(list){errno=ENOTDIR;return NULL;}
		return copy_value(n->value);
	}
	if(!(v=ipcbus_value_map()))return NULL;
	for(size_t i=0;i<n->count;i++){
		confd_node*c=n->children[i];
		ipcbus_value*child;
		if(c->deleted||!confd_access(s,c,c->directory?5:4))continue;
		child=list?ipcbus_value_bool(c->directory):read_node(s,c,false);
		if(!child||confd_result(ipcbus_value_set(v,c->name,child))<0){ipcbus_value_free(v);return NULL;}
	}
	return v;
}

ipcbus_value*confd_get(confd_store*s,const char*path,bool list){
	confd_node*n=confd_lookup(s,path,4);
	if(!n)return NULL;
	if(n->directory&&!confd_access(s,n,1)){errno=EACCES;return NULL;}
	return read_node(s,n,list);
}

bool confd_mime_type_valid(const char*type){
	const char*slash;
	if(!type||!type[0]||strnlen(type,64U)>=64U||!(slash=strchr(type,'/'))||
		slash==type||!slash[1]||strchr(slash+1,'/'))return false;
	for(const char*p=type;*p;p++)if(!((*p>='a'&&*p<='z')||
		(*p>='A'&&*p<='Z')||(*p>='0'&&*p<='9')||*p=='/'||*p=='+'||
		*p=='-'||*p=='.'))return false;
	return true;
}

bool confd_app_id_valid(const char*id){
	if(!id||!id[0]||strnlen(id,96U)>=96U||
		!((*id>='a'&&*id<='z')||(*id>='0'&&*id<='9')))return false;
	for(const char*p=id+1;*p;p++)if(!((*p>='a'&&*p<='z')||
		(*p>='0'&&*p<='9')||*p=='.'||*p=='_'||*p=='-'))return false;
	return true;
}

int confd_mime_default_path(uid_t uid,const char*type,char*path,size_t capacity){
	static const char hex[]="0123456789abcdef";
	char key[192];
	size_t used=0;
	int length;
	if(!path||!capacity||!confd_mime_type_valid(type)){errno=EINVAL;return -1;}
	for(const unsigned char*p=(const unsigned char*)type;*p;p++){
		unsigned char value=*p>='A'&&*p<='Z'?(unsigned char)(*p-'A'+'a'):*p;
		if((value>='a'&&value<='z')||(value>='0'&&value<='9'))key[used++]=value;
		else key[used++]='_',key[used++]=hex[value>>4],key[used++]=hex[value&15U];
	}
	key[used]=0;
	length=snprintf(path,capacity,"/users/%u/mime-defaults/%s",(unsigned)uid,key);
	if(length<0||(size_t)length>=capacity){errno=ENAMETOOLONG;return -1;}
	return 0;
}

static confd_node*user_directory(confd_node*parent,const char*name,
	uid_t uid,gid_t gid,mode_t mode,bool create
){
	confd_node*node=confd_child(parent,name);
	if(node&&!node->deleted){
		if(!node->directory||node->uid!=uid||node->gid!=gid||node->mode!=mode){
			errno=EACCES;return NULL;
		}
		return node;
	}
	if(!create){errno=ENOENT;return NULL;}
	if(!(node=confd_node_new(name,true)))return NULL;
	node->uid=uid;node->gid=gid;node->mode=mode;
	if(confd_insert(parent,node)<0){confd_node_free(node);return NULL;}
	return node;
}

static int user_mime_path(confd_store*store,const char*type,char*path,
	size_t capacity,bool create
){
	confd_node*root,*users,*uid_node,*mime_node,*leaf;
	char uid_name[16];
	if(!store){errno=EINVAL;return -1;}
	if(!confd_mime_type_valid(type)||
		confd_mime_default_path(store->uid,type,path,capacity)<0)return -1;
	root=store->root;
	if(!root&&create){
		if(!(root=confd_node_new("",true)))return -1;
		root->uid=0;root->gid=0;root->mode=0755;store->root=root;
	}
	if(!root){errno=ENOENT;return -1;}
	if(!root->directory||root->deleted||(root->mode&0022)){
		errno=EACCES;return -1;
	}
	if(!confd_access(store,root,1)){errno=EACCES;return -1;}
	if(!(users=user_directory(root,"users",0,0,0755,create)))return -1;
	if(!confd_access(store,users,1)){errno=EACCES;return -1;}
	snprintf(uid_name,sizeof(uid_name),"%u",(unsigned)store->uid);
	if(!(uid_node=user_directory(users,uid_name,store->uid,store->gid,0700,create)))return -1;
	if(!confd_access(store,uid_node,3)){errno=EACCES;return -1;}
	if(!(mime_node=user_directory(uid_node,"mime-defaults",store->uid,store->gid,0700,create)))return -1;
	if(!confd_access(store,mime_node,3)){errno=EACCES;return -1;}
	leaf=confd_child(mime_node,strrchr(path,'/')+1);
	if(leaf&&!leaf->deleted&&
		(leaf->directory||leaf->uid!=store->uid||leaf->gid!=store->gid||leaf->mode!=0600)){
		errno=EACCES;return -1;
	}
	return 0;
}

ipcbus_value*confd_mime_default_get(confd_store*store,const char*type){
	char path[CONF_PATH_MAX];
	if(!store||user_mime_path(store,type,path,sizeof(path),false)<0)return NULL;
	return confd_get(store,path,false);
}

int confd_mime_default_set(confd_store*store,const char*type,const char*app_id){
	char path[CONF_PATH_MAX];
	confd_store next;
	ipcbus_writer writer;
	int result=-1,saved;
	if(!store||!confd_app_id_valid(app_id)){errno=EINVAL;return -1;}
	if(confd_clone(store,&next)<0)return -1;
	ipcbus_writer_init(&writer,NULL,0);
	if(user_mime_path(&next,type,path,sizeof(path),true)<0)goto done;
	result=ipcbus_write_string(&writer,app_id);
	if(!result)result=confd_set(
		&next,path,ipcbus_view_root(writer.buf,writer.len,NULL),false
	);
	if(!result){
		confd_node*leaf=confd_lookup(&next,path,2);
		if(!leaf)result=-1;
		else if(leaf->directory){errno=EISDIR;result=-1;}
		else leaf->uid=store->uid,leaf->gid=store->gid,leaf->mode=0600,leaf->attributes=true;
	}
	if(result&&writer.error)errno=writer.error;
	else if(!result)result=confd_commit(store,&next);
done:
	saved=errno;ipcbus_writer_fini(&writer);
	confd_clear(&next);
	errno=saved;
	return result;
}

int confd_mime_default_delete(confd_store*store,const char*type){
	char path[CONF_PATH_MAX];
	if(!store||user_mime_path(store,type,path,sizeof(path),false)<0)return -1;
	return confd_delete(store,path);
}

static int meta_set(confd_store*s,confd_node*n,const char*field,ipcbus_view value){
	int64_t v;
	bool save;
	if(!n)return -1;
	if(s->uid&&s->uid!=n->uid){errno=EACCES;return -1;}
	if(!strcmp(field,"save")){
		if(!ipcbus_view_bool(value,&save)){errno=EINVAL;return -1;}
		n->save=save;
	}else{
		if(!ipcbus_view_int(value,&v)||v<0||v>UINT32_MAX){errno=EINVAL;return -1;}
		if(!strcmp(field,"mode")){
			if(v>0777){errno=EINVAL;return -1;}
			n->mode=v;
		}else if(!strcmp(field,"owner")){
			if(s->uid){errno=EACCES;return -1;}
			n->uid=v;
		}else if(!strcmp(field,"group")){
			if(s->uid&&(gid_t)v!=s->gid){errno=EACCES;return -1;}
			n->gid=v;
		}else{errno=EINVAL;return -1;}
	}
	n->attributes=true;n->include=false;
	return 0;
}

int confd_meta(confd_store*s,const char*path,const char*field,ipcbus_view value){
	confd_store next;
	confd_node*n;
	int r=-1,saved;
	if(confd_clone(s,&next)<0)return -1;
	if(!(n=confd_lookup(&next,path,0))||meta_set(&next,n,field,value)<0)goto done;
	r=confd_commit(s,&next);
done:
	saved=errno;confd_clear(&next);errno=saved;return r;
}

int confd_rename(confd_store*s,const char*path,const char*to){
	confd_store next;
	confd_node*old,*dest,*copy=NULL;
	int r=-1,saved;
	if(!confd_path_valid(path)||!confd_path_valid(to)){errno=EINVAL;return -1;}
	if(confd_contains(path,to)||confd_contains(to,path)){errno=EINVAL;return -1;}
	if(confd_clone(s,&next)<0)return -1;
	if(!(old=confd_lookup(&next,path,2))||writable(&next,old)<0)goto done;
	if(!old->parent||!confd_access(s,old->parent,3)){errno=EACCES;goto done;}
	dest=confd_lookup(&next,to,0);
	if(dest){errno=EEXIST;goto done;}
	if(errno!=ENOENT||!(dest=lookup(&next,to,2,true,false)))goto done;
	if(dest->schema){errno=EINVAL;goto done;}
	if(!(copy=clone_node(old)))goto done;
	free(copy->name);copy->name=strdup(dest->name);
	if(!copy->name)goto done;
	copy->runtime=true;copy->include=false;
	if(confd_insert(dest->parent,copy)<0)goto done;
	copy=NULL;mark_deleted(old);old->runtime=true;old->include=false;
	r=confd_commit(s,&next);
done:
	saved=errno;confd_node_free(copy);confd_clear(&next);errno=saved;return r;
}

static bool runtime(confd_node*n){
	if(n->runtime)return true;
	for(size_t i=0;i<n->count;i++)if(runtime(n->children[i]))return true;
	return false;
}

static int merge_node(confd_node*old,confd_node*in,bool defaults){
	int type=in->directory?-1:(int)ipcbus_value_type(in->value);
	if(old->runtime)return 0;
	if((!in->directory||in->deleted)&&runtime(old))return 0;
	if(!in->deleted&&old->schema&&old->schema!=type){errno=EINVAL;return -1;}
	if(in->schema&&old->schema&&in->schema!=old->schema){errno=EINVAL;return -1;}
	if(!in->directory&&!old->schema)
		for(size_t i=0;i<old->count;i++)if(declared(old->children[i])){errno=EINVAL;return -1;}
	if(!old->attributes){
		old->uid=in->uid;old->gid=in->gid;old->mode=in->mode;
		old->save=in->save;old->include=in->include;
	}
	old->deleted=in->deleted;
	if(defaults&&!in->deleted)old->schema=type;
	else if(in->schema)old->schema=in->schema;
	ipcbus_value_free(old->value);old->value=NULL;
	old->directory=in->directory;
	if(old->read_gid)old->mode=(old->mode&~050U)|(old->directory?050:040);
	if(!in->directory){
		for(size_t i=0;i<old->count;i++)confd_node_free(old->children[i]);
		free(old->children);old->children=NULL;old->count=0;
		return in->deleted?0:(old->value=copy_value(in->value))?0:-1;
	}
	for(size_t i=0;i<in->count;i++){
		confd_node*c=in->children[i],*dest=confd_child(old,c->name);
		if(!dest){
			if(!(dest=confd_node_new(c->name,c->directory)))return -1;
			dest->read_gid=old->read_gid;
			if(dest->read_gid)
				dest->mode=(dest->mode&~050U)|(dest->directory?050:040);
			if(confd_insert(old,dest)<0){confd_node_free(dest);return -1;}
		}
		if(merge_node(dest,c,defaults)<0)return -1;
	}
	if(in->deleted)mark_deleted(old);
	return 0;
}

int confd_merge(confd_store*s,confd_node*root,bool defaults){
	confd_store next;
	int r,saved;
	if(confd_clone(s,&next)<0)return -1;
	r=merge_node(next.root,root,defaults);
	if(!r)r=confd_commit(s,&next);
	saved=errno;confd_clear(&next);errno=saved;return r;
}

int confd_settings_permissions(confd_store*store,gid_t gid){
	static const char*const paths[]={
		"/desktop","/desktop/shell","/desktop/shell/mode",
		"/desktop/shell/theme","/desktop/shell/theme_pack",
		"/desktop/shell/nav","/desktop/shell/gesture_sensitivity",
		"/desktop/shell/gesture_edge_width_dp",
		"/desktop/shell/gesture_handle_visible",
		"/desktop/shell/gesture_immersive","/desktop/shell/wallpaper",
		"/desktop/shell/dpi","/desktop/shell/cutout_x",
		"/desktop/shell/cutout_y","/desktop/shell/cutout_w",
		"/desktop/shell/cutout_h","/desktop/shell/rotation_locked",
		"/desktop/shell/lock_enabled","/desktop/shell/lock_pin_hash",
		"/desktop/shell/idle_lock_sec","/desktop/shell/language",
		"/desktop/shell/brightness","/desktop/shell/pointer_speed",
		"/desktop/shell/watch_shape","/desktop/shell/watch_input",
		"/desktop/shell/show_fps",
		"/desktop/shell/overscan_left","/desktop/shell/overscan_top",
		"/desktop/shell/overscan_right","/desktop/shell/overscan_bottom",
	};
	confd_store next;
	int result=-1,saved;
	if(!store||!gid){errno=EINVAL;return -1;}
	if(confd_clone(store,&next)<0)return -1;
	next.uid=0,next.gid=0,next.ngroups=0;
	for(size_t i=0;i<sizeof(paths)/sizeof(*paths);i++){
		confd_node*node=confd_lookup(&next,paths[i],0);
		if(!node)goto done;
		node->gid=gid;
		node->mode=i<2?0750:0660;
		node->attributes=true;
	}
	result=confd_commit(store,&next);
done:
	saved=errno;confd_clear(&next);errno=saved;
	return result;
}

static bool config_read_allowed(const char*path){
	static const char*const roots[]={"/desktop","/network"};
	for(size_t i=0;i<sizeof(roots)/sizeof(*roots);i++)
		if(confd_contains(roots[i],path))return true;
	return false;
}

static bool config_gui_read_allowed(const char*path){
	static const char*const appearance[]={
		"/desktop/shell/theme","/desktop/shell/theme_pack",
		"/desktop/shell/language","/desktop/shell/dpi",
		"/desktop/shell/font",
	};
	if(!strcmp(path,"/")||!strcmp(path,"/desktop")||
		!strcmp(path,"/desktop/shell"))return true;
	for(size_t i=0;i<sizeof(appearance)/sizeof(*appearance);i++)
		if(!strcmp(path,appearance[i]))return true;
	return false;
}

static int config_read_node(confd_node*node,gid_t gid,char*path,size_t size){
	size_t length=strlen(path);
	bool allowed=!strcmp(path,"/")||config_read_allowed(path);
	node->read_gid=0;
	node->gui_readable = false;
	if(allowed&&strcmp(path,"/desktop/shell/lock_pin_hash")){
		node->read_gid=gid;
		node->mode|=node->directory?050:040;
		node->attributes=true;
		node->gui_readable=config_gui_read_allowed(path);
	}
	for(size_t i=0;i<node->count;i++){
		int written=snprintf(path+length,size-length,"%s%s",length>1?"/":"",
			node->children[i]->name);
		if(written<0||(size_t)written>=size-length){errno=ENAMETOOLONG;return -1;}
		if(config_read_node(node->children[i],gid,path,size)<0)return -1;
		path[length]=0;
	}
	return 0;
}

int confd_config_read_permissions(confd_store*store,gid_t gid){
	confd_store next;
	char path[CONF_PATH_MAX]="/";
	int result=-1,saved;
	if(!store||!gid){errno=EINVAL;return -1;}
	if(confd_clone(store,&next)<0)return -1;
	next.uid=0,next.gid=0,next.ngroups=0;
	if(!config_read_node(next.root,gid,path,sizeof(path)))result=confd_commit(store,&next);
	saved=errno;confd_clear(&next);errno=saved;
	return result;
}

int confd_app_permissions(confd_store*store){
	static const struct{const char*path;gid_t gid;mode_t mode;} paths[]={
		{"/gui",0,0711},
		{"/gui/clipboard",AUX_CLIPBOARD_CONFIG_GID,0750},
		{"/gui/clipboard/history",AUX_CLIPBOARD_CONFIG_GID,0660},
		{"/gui/logviewer",AUX_LOG_VIEWER_CONFIG_GID,0750},
		{"/gui/logviewer/per_page",AUX_LOG_VIEWER_CONFIG_GID,0660},
		{"/gui/serial",AUX_TERMINAL_CONFIG_GID,0750},
		{"/gui/serial/save_status",AUX_TERMINAL_CONFIG_GID,0660},
		{"/gui/serial/default_speed",AUX_TERMINAL_CONFIG_GID,0660},
		{"/gui/serial/speed",AUX_TERMINAL_CONFIG_GID,0660},
		{"/gui/serial/default_port",AUX_TERMINAL_CONFIG_GID,0660},
		{"/gui/serial/port",AUX_TERMINAL_CONFIG_GID,0660},
	};
	confd_store next;
	int result=-1,saved;
	if(!store){errno=EINVAL;return -1;}
	if(confd_clone(store,&next)<0)return -1;
	next.uid=0,next.gid=0,next.ngroups=0;
	for(size_t i=0;i<sizeof(paths)/sizeof(*paths);i++){
		confd_node*node=confd_lookup(&next,paths[i].path,0);
		if(!node){
			if(errno==ENOENT)continue;
			goto done;
		}
		node->gid=paths[i].gid;node->mode=paths[i].mode;
		node->read_gid = 0;
		node->gui_readable = false;
		node->attributes = true;
	}
	result=confd_commit(store,&next);
done:
	saved=errno;confd_clear(&next);errno=saved;
	return result;
}
