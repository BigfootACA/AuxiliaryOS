/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * IPCBUS names
 *
 * One flat table of (kind, path, name). The namespace is open: anyone may
 * take a name nobody holds. Channels, methods and properties are separate
 * kinds, so a path can have one of each by the same name.
 */
#define TAG "ipcbus"
#include"ipcbus-private.h"

spinlock ipcbus_ns_lock=spinlock_initiator;
static hashmap names=hashmap_initiator;

static bool path_char(char c){
	return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-'||c=='.';
}

/*
 * A path is "/" or slash separated components of [A-Za-z0-9_.-], none of
 * them "." or "..", so that a path never means two things. A name is one
 * such component.
 */
int ipcbus_check_names(const char*path,const char*name){
	size_t len=0;
	if(!path||path[0]!='/')return EINVAL;
	// as a key holds them, whoever passes them, the kernel's own callers too
	if(strnlen(path,IPCBUS_PATH_MAX)>=IPCBUS_PATH_MAX||!name||strnlen(name,IPCBUS_NAME_MAX)>=IPCBUS_NAME_MAX)return EINVAL;
	for(const char*c=path+1;;c++){
		if(*c=='/'||!*c){
			const char*start=c-len;
			if(!len&&*c)return EINVAL;
			if(!len&&c!=path+1)return EINVAL;
			if((len==1&&start[0]=='.')||(len==2&&start[0]=='.'&&start[1]=='.'))return EINVAL;
			if(!*c)break;
			len=0;
			continue;
		}
		if(!path_char(*c))return EINVAL;
		len++;
	}
	if(!name||!name[0])return EINVAL;
	for(const char*c=name;*c;c++)if(!path_char(*c))return EINVAL;
	if(!strcmp(name,".")||!strcmp(name,".."))return EINVAL;
	return 0;
}

int ipcbus_check_path(const char*path){
	return ipcbus_check_names(path,"_");
}

int ipcbus_copy_path(mm_struct*mm,uintn_t upath,char*path){
	int r;
	if(!upath)return EFAULT;
	if((r=mm_copy_str_from_user(mm,path,upath,IPCBUS_PATH_MAX)))return r;
	return ipcbus_check_path(path);
}

int ipcbus_sub_flags(uint32_t flags,uint8_t*mode,uint8_t*kind){
	uint32_t prefix=flags&(IPCBUS_REG_PREFIX|IPCBUS_REG_NAMES|IPCBUS_REG_MONITOR|IPCBUS_REG_ACTIVATOR);
	uint32_t object=flags&(IPCBUS_REG_PROPERTY|IPCBUS_REG_METHOD);
	if(flags&~(prefix|object))return EINVAL;
	// one of each at most, and only events and changes come by kind under a prefix
	if((prefix&(prefix-1))||(object&(object-1)))return EINVAL;
	if(object==IPCBUS_REG_METHOD&&prefix)return EINVAL;
	if(object&&prefix&&prefix!=IPCBUS_REG_PREFIX)return EINVAL;
	*kind=object==IPCBUS_REG_PROPERTY?IPCBUS_KIND_PROPERTY:object==IPCBUS_REG_METHOD?IPCBUS_KIND_METHOD:IPCBUS_KIND_CHANNEL;
	*mode=prefix==IPCBUS_REG_PREFIX?IPCBUS_SUB_PREFIX:
		prefix==IPCBUS_REG_NAMES?IPCBUS_SUB_NAMES:
		prefix==IPCBUS_REG_MONITOR?IPCBUS_SUB_MONITOR:
		prefix==IPCBUS_REG_ACTIVATOR?IPCBUS_SUB_ACTIVATOR:IPCBUS_SUB_NAME;
	return 0;
}

int ipcbus_copy_names(mm_struct*mm,uintn_t upath,uintn_t uname,char*path,char*name){
	int r;
	if(!upath||!uname)return EFAULT;
	if((r=mm_copy_str_from_user(mm,path,upath,IPCBUS_PATH_MAX)))return r;
	if((r=mm_copy_str_from_user(mm,name,uname,IPCBUS_NAME_MAX)))return r;
	return ipcbus_check_names(path,name);
}

static uint64_t key_hash(uint8_t kind,const char*key,size_t keylen){
	return hash_bytes(key,keylen)^((uint64_t)kind*UINT64_C(0x9E3779B97F4A7C15));
}

static ipcbus_entry*find_locked(uint8_t kind,const char*key,size_t keylen,uint64_t hash){
	for(list*l=hashmap_bucket(&names,hash);l;l=list_next(l)){
		ipcbus_entry*e=container_of(l,ipcbus_entry,hnode);
		if(e->hash==hash&&e->kind==kind&&e->keylen==keylen&&!memcmp(e->key,key,keylen))return e;
	}
	return NULL;
}

// move every entry into a bucket array allocated with the lock dropped
static list**grow_locked(list**fresh,size_t count){
	list**old=names.buckets;
	size_t oldcount=names.nbuckets;
	if(!fresh||count<=oldcount)return fresh;
	names.buckets=fresh;
	names.nbuckets=count;
	names.count=0;
	for(size_t i=0;i<oldcount;i++){
		for(list*l=old[i];l;){
			list*next=list_next(l);
			ipcbus_entry*e=container_of(l,ipcbus_entry,hnode);
			hashmap_add(&names,&e->hnode,e->hash);
			l=next;
		}
	}
	return old;
}

static size_t make_key(char*key,const char*path,const char*name){
	size_t plen=strlen(path),nlen=strlen(name);
	memcpy(key,path,plen+1);
	memcpy(key+plen+1,name,nlen+1);
	return plen+nlen+2;
}

int ipcbus_entry_get(uint8_t kind,const char*path,const char*name,bool create,ipcbus_entry**out){
	char key[IPCBUS_PATH_MAX+IPCBUS_NAME_MAX];
	ipcbus_entry*e,*fresh=NULL;
	list**buckets=NULL;
	size_t keylen=make_key(key,path,name),want=0;
	uint64_t hash=key_hash(kind,key,keylen);
	*out=NULL;
	for(;;){
		spinlock_lock(&ipcbus_ns_lock);
		if((e=find_locked(kind,key,keylen,hash))){
			e->refs++;
			spinlock_unlock(&ipcbus_ns_lock);
			break;
		}
		if(!create){
			spinlock_unlock(&ipcbus_ns_lock);
			return ENOENT;
		}
		if(names.count>=IPCBUS_ENTRIES_MAX){
			spinlock_unlock(&ipcbus_ns_lock);
			free(fresh);
			free(buckets);
			return ENOSPC;
		}
		if(!names.buckets||names.count+1>names.nbuckets*HASHMAP_LOAD){
			size_t need=names.nbuckets?names.nbuckets*2:64;
			if(want<need){
				// allocate with the lock dropped, then look again
				spinlock_unlock(&ipcbus_ns_lock);
				free(buckets);
				if(!(buckets=zalloc(need*sizeof(list*)))){
					free(fresh);
					return ENOMEM;
				}
				want=need;
				continue;
			}
			// whichever array is no longer in use is freed at the end
			buckets=grow_locked(buckets,want);
		}
		if(!fresh){
			spinlock_unlock(&ipcbus_ns_lock);
			if(!(fresh=zalloc(sizeof(*fresh)+keylen))){
				free(buckets);
				return ENOMEM;
			}
			memcpy(fresh->key,key,keylen);
			fresh->keylen=keylen;
			fresh->name=fresh->key+strlen(path)+1;
			fresh->hash=hash;
			fresh->kind=kind;
			fresh->lock=(spinlock)spinlock_initiator;
			mutex_init(&fresh->wlock,"ipcbus-property");
			fresh->waiting=list_queue_initiator;
			fresh->appear=wait_queue_initiator("ipcbus-activate");
			fresh->subs=list_queue_initiator;
			continue;
		}
		e=fresh;
		fresh=NULL;
		e->refs=1;
		hashmap_add(&names,&e->hnode,hash);
		spinlock_unlock(&ipcbus_ns_lock);
		break;
	}
	// a table that lost the race, or the one a grow replaced
	free(fresh);
	free(buckets);
	*out=e;
	return 0;
}

// another reference to an entry already held
ipcbus_entry*ipcbus_entry_ref(ipcbus_entry*e){
	spinlock_lock(&ipcbus_ns_lock);
	e->refs++;
	spinlock_unlock(&ipcbus_ns_lock);
	return e;
}

void ipcbus_entry_put(ipcbus_entry*e){
	bool last;
	if(!e)return;
	spinlock_lock(&ipcbus_ns_lock);
	if((last=!--e->refs))hashmap_del(&names,&e->hnode,e->hash);
	spinlock_unlock(&ipcbus_ns_lock);
	if(last)free(e);
}

size_t ipcbus_entry_count(void){
	size_t count;
	spinlock_lock(&ipcbus_ns_lock);
	count=names.count;
	spinlock_unlock(&ipcbus_ns_lock);
	return count;
}

int ipcbus_error_check(const void*data,size_t len){
	ipcbus_view root=ipcbus_view_root(data,len,NULL),message;
	size_t namelen=0;
	if(ipcbus_view_type(root)!=IPCBUS_TYPE_MAP)return EINVAL;
	if(!ipcbus_view_string(ipcbus_view_get(root,"error"),&namelen)||!namelen)return EINVAL;
	message=ipcbus_view_get(root,"message");
	if(message.at&&!ipcbus_view_string(message,NULL))return EINVAL;
	return 0;
}

bool ipcbus_path_under(const ipcbus_entry*e,const char*prefix,size_t len){
	size_t plen=(size_t)(e->name-e->key)-1;
	if(len==1)return true;
	return plen>=len&&!memcmp(e->key,prefix,len)&&(plen==len||e->key[len]=='/');
}

size_t ipcbus_entry_collect(const char*prefix,ipcbus_entry**out,size_t cap,size_t*total){
	size_t len=strlen(prefix),n=0,all=0;
	spinlock_lock(&ipcbus_ns_lock);
	for(size_t i=0;i<names.nbuckets;i++)for(list*l=names.buckets[i];l;l=list_next(l)){
		ipcbus_entry*e=container_of(l,ipcbus_entry,hnode);
		if(!ipcbus_path_under(e,prefix,len))continue;
		all++;
		if(n<cap){
			e->refs++;
			out[n++]=e;
		}
	}
	spinlock_unlock(&ipcbus_ns_lock);
	*total=all;
	return n;
}

void ipcbus_describe(ipcbus_entry*e,ipcbus_pvalue**slot,ipcbus_pvalue*value){
	ipcbus_pvalue*old;
	spinlock_lock(&e->lock);
	old=*slot;
	*slot=value;
	spinlock_unlock(&e->lock);
	ipcbus_pvalue_put(old);
}

int ipcbus_call_lookup(const char*path,const char*name,const perm_cred*cred,ipcbus_method**out){
	char key[IPCBUS_PATH_MAX+IPCBUS_NAME_MAX];
	size_t keylen=make_key(key,path,name);
	uint64_t hash=key_hash(IPCBUS_KIND_METHOD,key,keylen);
	ipcbus_method*m=NULL;
	ipcbus_entry*e;
	int r=ENOENT;
	spinlock_lock(&ipcbus_ns_lock);
	if((e=find_locked(IPCBUS_KIND_METHOD,key,keylen,hash))){
		spinlock_lock(&e->lock);
		if(e->m&&!ipcbus_perm_allows_locked(&e->m->perm,cred,PERM_EXEC))r=EACCES;
		else if(e->m){
			m=ipcbus_method_get(e->m);
			r=0;
		}
		spinlock_unlock(&e->lock);
	}
	spinlock_unlock(&ipcbus_ns_lock);
	*out=m;
	return r;
}

void ipcbus_sender_current(ipcbus_sender*who,const ipcbus_conn*bus){
	task*t=task_current();
	*who=(ipcbus_sender){.bus=bus?bus->id:0};
	if(!t)return;
	who->pid=t->pid;
	who->tgid=t->tgid;
	who->sid=t->sid;
	who->uid=t->euid;
	who->gid=t->egid;
}

int ipcbus_src_read(const ipcbus_src*src,size_t off,void*dst,size_t len){
	if(!len)return 0;
	if(off>src->len||len>src->len-off)return EINVAL;
	if(src->kptr){
		memcpy(dst,(const uint8_t*)src->kptr+off,len);
		return 0;
	}
	return mm_copy_from_user(src->mm,dst,src->uaddr+off,len);
}
