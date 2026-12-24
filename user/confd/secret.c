/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"secret.h"
#include<crypt.h>
#include<crc.h>
#include<portal-notify.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/random.h>
#include<time.h>
#include<unistd.h>

#define SECRET_LEGACY_PIN 4

typedef struct secret_entry{
	const char*path;
	const void*value;
	size_t size;
	uid_t uid;
	gid_t gid;
	mode_t mode;
	int kind;
	uid_t readers[CONF_SECRET_READERS];
	size_t count;
}secret_entry;

typedef struct secret_data{
	unsigned char*bytes;
	size_t size;
	ipcbus_view root;
}secret_data;

static bool hash_valid(const char*hash);

static void wipe(void*data,size_t size){
	if(data){explicit_bzero(data,size);free(data);}
}

/* Watchers hear of a change only; every read of the store comes by here. */
static void publish_error(confd_secrets*s){
	int saved=errno;
	ipcbus_value*value;
	if(s->error_prop<=0||s->published_error==s->error||!(value=ipcbus_value_int(s->error)))return;
	if(ipcbus_property_set(s->error_prop,value)==0)s->published_error=s->error;
	ipcbus_value_free(value);
	errno=saved;
}

static void publish(confd_secrets*s){
	ipcbus_value*value;
	publish_error(s);
	if(s->volatile_prop<=0||!(value=ipcbus_value_bool(s->volatile_store)))return;
	(void)ipcbus_property_set(s->volatile_prop,value);
	ipcbus_value_free(value);
}

/*
 * Tells the user once per reason, through portald and without waiting: a
 * write that reboot will lose, or a save that failed. No secret goes along.
 */
static void unsaved(confd_secrets*s,bool failed,int error){
	unsigned bit=failed?2U:1U;
	char body[256];
	ipcbus_writer w;
	int saved=errno;
	if(s->bus<=0||(s->unsaved_sent&bit))return;
	if(failed)
		snprintf(body,sizeof(body),"Writing to persistent storage failed: %s. "
			"Recent changes will be lost on restart.",strerror(error));
	else
		snprintf(body,sizeof(body),"No persistent storage is available. Saved passwords "
			"and trusted devices will be lost on restart.");
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"app");
	ipcbus_write_string(&w,"System");
	ipcbus_write_key(&w,"icon");
	ipcbus_write_string(&w,"settings");
	ipcbus_write_key(&w,"title");
	if(failed)
		ipcbus_write_string(&w,"Secrets could not be saved");
	else
		ipcbus_write_string(&w,"Secrets are kept in memory only");
	ipcbus_write_key(&w,"body");
	ipcbus_write_string(&w,body);
	ipcbus_write_key(&w,"once");
	ipcbus_write_string(&w,failed?"confd-secrets-failed":"confd-secrets-volatile");
	ipcbus_write_map_end(&w);
	/* Retried on the next write while portald is not there yet. */
	if(!ipcbus_call_method_oneway_writer(s->bus,PORTAL_NOTIFY_PATH,PORTAL_NOTIFY_METHOD,&w))
		s->unsaved_sent|=bit;
	ipcbus_writer_fini(&w);
	errno=saved;
}

void confd_secret_clear(confd_secrets*s){
	free(s->file);free(s->key);s->file=s->key=NULL;s->error=ENOKEY;
	s->volatile_store=false;
	publish(s);
	if(s->rates)explicit_bzero(s->rates,sizeof(*s->rates)*CONFD_SECRET_RATES);
	if(s->paths)explicit_bzero(s->paths,sizeof(*s->paths)*CONFD_SECRET_PATHS);
	if(s->floods)explicit_bzero(s->floods,sizeof(*s->floods)*s->flood_capacity);
	s->flood_count=0;
	s->flood_window=s->flood_attempts=0;
}

void confd_secret_fini(confd_secrets*s){
	confd_secret_clear(s);
	free(s->rates);s->rates=NULL;
	free(s->paths);s->paths=NULL;
	free(s->floods);s->floods=NULL;s->flood_count=s->flood_capacity=0;
}

static const char*text(ipcbus_view value,const char*key){
	size_t n;
	const char*p=ipcbus_view_string(ipcbus_view_get(value,key),&n);
	return p&&!memchr(p,0,n)?p:NULL;
}

static bool number(ipcbus_view value,const char*key,uint32_t*out){
	int64_t n;
	if(!ipcbus_view_int(ipcbus_view_get(value,key),&n)||n<0||n>UINT32_MAX)return false;
	*out=n;return true;
}

static bool entry(ipcbus_view v,secret_entry*e){
	uint32_t kind,mode;
	ipcbus_view readers=ipcbus_view_get(v,"readers");
	*e=(secret_entry){.path=text(v,"path")};
	if(!e->path||!confd_path_valid(e->path)||!strcmp(e->path,"/")||
		!number(v,"uid",&e->uid)||!number(v,"gid",&e->gid)||
		!number(v,"mode",&mode)||mode&~0666U||!number(v,"kind",&kind)||
		(kind!=CONF_SECRET_OPAQUE&&kind!=CONF_SECRET_HASH&&kind!=SECRET_LEGACY_PIN)||
		ipcbus_view_type(readers)!=IPCBUS_TYPE_ARRAY||
		(e->count=ipcbus_view_count(readers))>CONF_SECRET_READERS||
		!(e->value=ipcbus_view_blob(ipcbus_view_get(v,"value"),&e->size))||e->size>CONF_SECRET_MAX)return false;
	e->kind=kind;e->mode=mode;
	if(kind!=CONF_SECRET_OPAQUE){
		char hash[128]={0};
		if(e->size>=sizeof(hash)||memchr(e->value,0,e->size))return false;
		memcpy(hash,e->value,e->size);
		bool valid=kind==CONF_SECRET_HASH?hash_valid(hash):e->size==8&&strspn(hash,"0123456789abcdef")==8;
		explicit_bzero(hash,sizeof(hash));
		if(!valid)return false;
	}
	for(size_t i=0;i<e->count;i++){
		int64_t id;
		if(!ipcbus_view_int(ipcbus_view_at(readers,i),&id)||id<0||id>UINT32_MAX)return false;
		e->readers[i]=id;
	}
	return true;
}

static void write_entry(ipcbus_writer*w,const secret_entry*e){
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"path");ipcbus_write_string(w,e->path);
	ipcbus_write_key(w,"uid");ipcbus_write_int(w,e->uid);
	ipcbus_write_key(w,"gid");ipcbus_write_int(w,e->gid);
	ipcbus_write_key(w,"mode");ipcbus_write_int(w,e->mode);
	ipcbus_write_key(w,"kind");ipcbus_write_int(w,e->kind);
	ipcbus_write_key(w,"readers");ipcbus_write_array_begin(w);
	for(size_t i=0;i<e->count;i++)ipcbus_write_int(w,e->readers[i]);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"value");ipcbus_write_blob(w,e->value,e->size);
	ipcbus_write_map_end(w);
}

static bool allowed(const secret_entry*e,const ipcbus_message*m,unsigned access){
	unsigned shift=m->uid==e->uid?6:ipcbus_peer_in_group(m,e->gid)?3:0;
	if(!m->uid||((e->mode>>shift)&access)==access)return true;
	if(access==4)for(size_t i=0;i<e->count;i++)if(e->readers[i]==m->uid)return true;
	return false;
}

static int load(confd_secrets*s,secret_data*d){
	unsigned char key[32];
	void*file=NULL;
	size_t size=0;
	int r=-1,saved;
	*d=(secret_data){0};
	if(!s->file){errno=s->error?:ENOKEY;return -1;}
	if(confd_secret_key(s->key,key,false)<0||confd_secret_read(s->file,&file,&size)<0)goto done;
	if(size<48||memcmp(file,"ACSECR1",8)){errno=EBADMSG;goto done;}
	unsigned char*h=file;
	uint32_t n=(uint32_t)h[8]|(uint32_t)h[9]<<8|(uint32_t)h[10]<<16|(uint32_t)h[11]<<24;
	if(n>SECRET_MAX_STORE||size!=48U+n){errno=EBADMSG;goto done;}
	if(!(d->bytes=malloc(n?:1)))goto done;
	d->size=n;
	if(confd_secret_crypt(false,key,h,h+32,n+16,d->bytes)<0)goto done;
	if(ipcbus_value_check(d->bytes,n,NULL)){errno=EBADMSG;goto done;}
	d->root=ipcbus_view_root(d->bytes,n,NULL);
	if(ipcbus_view_type(d->root)!=IPCBUS_TYPE_ARRAY){errno=EBADMSG;goto done;}
	for(size_t i=0;i<ipcbus_view_count(d->root);i++){
		secret_entry e,previous;
		if(!entry(ipcbus_view_at(d->root,i),&e)){errno=EBADMSG;goto done;}
		for(size_t j=0;j<i;j++){
			entry(ipcbus_view_at(d->root,j),&previous);
			if(!strcmp(e.path,previous.path)){errno=EBADMSG;goto done;}
		}
	}
	r=0;
done:
	saved=errno;explicit_bzero(key,sizeof(key));wipe(file,size);
	if(r<0){wipe(d->bytes,d->size);*d=(secret_data){0};s->error=saved;}
	else s->error=0;
	errno=saved;return r;
}

static int save(confd_secrets*s,const void*data,size_t size,bool create){
	unsigned char key[32],*file=NULL;
	int r=-1,saved;
	if(size>SECRET_MAX_STORE){errno=E2BIG;return -1;}
	if(!(file=calloc(1,size+48)))return -1;
	memcpy(file,"ACSECR1",8);
	for(unsigned i=0;i<4;i++)file[8+i]=size>>(i*8);
	if(confd_secret_key(s->key,key,false)<0||getentropy(file+12,12)<0||
		confd_secret_crypt(true,key,file,data,size,file+32)<0)goto done;
	r=confd_secret_write(s->file,file,size+48,create);
done:
	saved=errno;explicit_bzero(key,sizeof(key));wipe(file,size+48);
	s->error=r<0?saved:0;errno=saved;return r;
}

static int replace(confd_secrets*s,secret_data*d,const char*path,const secret_entry*e){
	ipcbus_writer w;
	void*buffer=malloc(SECRET_MAX_STORE);
	int r=-1,saved;
	if(!buffer)return -1;
	ipcbus_writer_init(&w,buffer,SECRET_MAX_STORE);ipcbus_write_array_begin(&w);
	for(size_t i=0;i<ipcbus_view_count(d->root);i++){
		ipcbus_view v=ipcbus_view_at(d->root,i);
		if(strcmp(text(v,"path"),path))ipcbus_write_view(&w,v);
	}
	if(e)write_entry(&w,e);
	ipcbus_write_array_end(&w);
	if(w.error)errno=w.error;
	else if((r=save(s,w.buf,w.len,false))<0)unsaved(s,true,errno);
	else if(s->volatile_store)unsaved(s,false,0);
	saved=errno;ipcbus_writer_fini(&w);wipe(buffer,SECRET_MAX_STORE);errno=saved;return r;
}

int confd_secret_migrate(confd_store*store,confd_store*next){
	confd_store root=*next;
	confd_node*n;
	secret_data d={0};
	const char*hash;
	size_t size;
	int r=-1,saved;
	root.uid=0;
	n=confd_lookup(&root,"/desktop/shell/lock_pin_hash",0);
	if(!n||!n->value)return 0;
	hash=ipcbus_value_as_string(n->value,&size);
	if(!hash||!size||!strcmp(hash,"stored"))return 0;
	if(size!=8||strspn(hash,"0123456789abcdef")!=8){errno=EINVAL;return -1;}
	if(!store->secrets){errno=ENOKEY;return -1;}
	store->secrets->migration_pending=true;
	if(load(store->secrets,&d)<0)goto done;
	secret_entry e={.path="/desktop/lock-pin",.kind=SECRET_LEGACY_PIN,.mode=0600,.value=hash,.size=size};
	bool found=false;
	for(size_t i=0;i<ipcbus_view_count(d.root);i++)if(!strcmp(text(ipcbus_view_at(d.root,i),"path"),e.path))found=true;
	ipcbus_value*marker=ipcbus_value_string("stored");
	if(!marker)goto done;
	if(!found&&replace(store->secrets,&d,e.path,&e)<0){ipcbus_value_free(marker);goto done;}
	ipcbus_value_free(n->value);n->value=marker;store->secrets->migration_pending=false;r=0;
done:
	saved=errno;wipe(d.bytes,d.size);errno=saved;return r;
}

/* A new key, only where neither the store nor its key exists yet. */
static int provision(const char*path,const char*key){
	unsigned char bytes[32],probe[24],header[32]={0};
	void*existing=NULL;
	size_t size;
	int r=-1,saved;
	/* Probe before provisioning a key on systems without AF_ALG. */
	if(getentropy(bytes,32)<0||confd_secret_crypt(true,bytes,header,NULL,0,probe)<0)goto done;
	if(confd_secret_read(path,&existing,&size)==0){
		wipe(existing,size);
		errno=EEXIST;
		goto done;
	}
	if(errno!=ENOENT)goto done;
	/*
	 * A key without a store is what a move left when it stopped between the
	 * two; nothing is encrypted with it yet, so the move goes on with it.
	 */
	if(confd_secret_key(key,bytes,false)==0){
		r=0;
		goto done;
	}
	if(errno!=ENOENT)goto done;
	r=confd_secret_key(key,bytes,true);
done:
	saved=errno;
	explicit_bzero(bytes,sizeof(bytes));
	explicit_bzero(probe,sizeof(probe));
	errno=saved;
	return r;
}

static int open_store(confd_secrets*s,const ipcbus_message*m,bool create){
	const char*path=text(m->value,"path"),*key=text(m->value,"key");
	secret_data d={0};
	unsigned char bytes[32],probe[24],header[32]={0};
	uint64_t empty[2];
	ipcbus_writer w;
	int r=-1,saved;
	bool volatile_store=false;
	if(m->uid){errno=EACCES;return -1;}
	confd_secret_clear(s);
	(void)ipcbus_view_bool(ipcbus_view_get(m->value,"volatile"),&volatile_store);
	if(!path||!key||!strcmp(path,key)){errno=EINVAL;goto done;}
	if(!(s->file=strdup(path))||!(s->key=strdup(key)))goto done;
	if(!create){r=load(s,&d);goto done;}
	/* Probe before provisioning a key on systems without AF_ALG. */
	if(getentropy(bytes,32)<0||confd_secret_crypt(true,bytes,header,NULL,0,probe)<0)goto done;
	void*existing=NULL;
	size_t size;
	if(confd_secret_read(path,&existing,&size)==0){wipe(existing,size);errno=EEXIST;goto done;}
	if(errno!=ENOENT)goto done;
	if(confd_secret_key(key,bytes,true)<0)goto done;
	ipcbus_writer_init(&w,empty,sizeof(empty));ipcbus_write_array_begin(&w);ipcbus_write_array_end(&w);
	r=save(s,w.buf,w.len,true);ipcbus_writer_fini(&w);
done:
	saved=errno;wipe(d.bytes,d.size);explicit_bzero(bytes,sizeof(bytes));explicit_bzero(probe,sizeof(probe));
	if(r<0){confd_secret_clear(s);s->error=saved;}
	if(!r)s->volatile_store=volatile_store;
	publish(s);
	errno=saved;return r;
}

/*
 * Moves the open volatile store into the persistent one: entries written
 * this boot replace those at the same path, the persistent file is replaced
 * atomically, and only then does the volatile copy go.
 */
static int move_store(confd_secrets*s,const ipcbus_message*m,bool create){
	const char*path=text(m->value,"path"),*key=text(m->value,"key");
	confd_secrets target={.error=ENOKEY};
	secret_data from={0},into={0};
	void*buffer=NULL;
	char*old_file,*old_key;
	ipcbus_writer w;
	int r=-1,saved;
	if(m->uid){
		errno=EACCES;
		return -1;
	}
	if(!s->volatile_store||!s->file||!path||!key||!strcmp(path,key)||
		!strcmp(path,s->file)||!strcmp(key,s->key)){
		errno=EINVAL;
		return -1;
	}
	if(load(s,&from)<0)return -1;
	if(!(target.file=strdup(path))||!(target.key=strdup(key)))goto done;
	if(create){
		if(provision(path,key)<0)goto done;
		/* A key left by a failed move is kept: the next move reuses it. */
	}else if(load(&target,&into)<0)goto done;
	if(!(buffer=malloc(SECRET_MAX_STORE)))goto done;
	ipcbus_writer_init(&w,buffer,SECRET_MAX_STORE);
	ipcbus_write_array_begin(&w);
	for(size_t i=0;!create&&i<ipcbus_view_count(into.root);i++){
		ipcbus_view v=ipcbus_view_at(into.root,i);
		bool replaced=false;
		for(size_t j=0;j<ipcbus_view_count(from.root)&&!replaced;j++)
			replaced=!strcmp(text(v,"path"),text(ipcbus_view_at(from.root,j),"path"));
		if(!replaced)ipcbus_write_view(&w,v);
	}
	for(size_t j=0;j<ipcbus_view_count(from.root);j++)
		ipcbus_write_view(&w,ipcbus_view_at(from.root,j));
	ipcbus_write_array_end(&w);
	if(w.error)errno=w.error;
	else r=save(&target,w.buf,w.len,create);
	saved=errno;
	ipcbus_writer_fini(&w);
	errno=saved;
	if(r<0)goto done;
	old_file=s->file;
	old_key=s->key;
	s->file=target.file;
	s->key=target.key;
	target.file=NULL;
	target.key=NULL;
	s->volatile_store=false;
	s->error=0;
	(void)unlink(old_file);
	(void)unlink(old_key);
	free(old_file);
	free(old_key);
	publish(s);
done:
	saved=errno;
	wipe(from.bytes,from.size);
	wipe(into.bytes,into.size);
	wipe(buffer,SECRET_MAX_STORE);
	free(target.file);
	free(target.key);
	publish_error(s);
	if(r<0)unsaved(s,true,saved);
	errno=saved;
	return r;
}

static bool hash_valid(const char*hash){
	const char*p=hash,*end;
	if(strncmp(p,"$6$",3))return false;
	p+=3;
	if(!strncmp(p,"rounds=",7)){
		char*tail;
		unsigned long rounds=strtoul(p+7,&tail,10);
		if(tail==p+7||*tail!='$'||rounds<1000||rounds>100000)return false;
		p=tail+1;
	}
	end=strchr(p,'$');
	if(!end||end==p||end-p>16||strlen(end+1)!=86)return false;
	for(;*p;p++)if(*p!='$'&&!strchr("./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz",*p))return false;
	return true;
}

static int password_hash(const char*password,struct crypt_data*hash){
	static const char digits[]="./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
	unsigned char random[16];
	char setting[21]="$6$";
	int r,saved;
	if(getentropy(random,sizeof(random))<0)return -1;
	for(unsigned i=0;i<16;i++)setting[i+3]=digits[random[i]&63];
	setting[19]='$';setting[20]=0;
	r=crypt_r(password,setting,hash)?0:-1;saved=errno;
	explicit_bzero(random,sizeof(random));explicit_bzero(setting,sizeof(setting));errno=saved;return r;
}

#ifdef CONFD_SECRET_TEST
unsigned confd_secret_hash_calls,confd_secret_root_reuse_slots;
#endif

static char*verify_crypt(const char*password,const char*stored,struct crypt_data*hash){
#ifdef CONFD_SECRET_TEST
	confd_secret_hash_calls++;
#endif
	return crypt_r(password,stored,hash);
}

static confd_secret_rate*rate_find(
	confd_secrets*s,uid_t uid,const char*path,const char*tag,uint64_t stamp,
	unsigned*free_slot,unsigned*reuse_slot,unsigned*uid_slots
){
	confd_secret_rate*rate=NULL;
	*free_slot=CONFD_SECRET_RATES;*reuse_slot=CONFD_SECRET_RATES;*uid_slots=0;
	for(unsigned i=0;i<CONFD_SECRET_RATES;i++){
		confd_secret_rate*item=&s->rates[i];
		if(item->window&&stamp-item->window>=60){
			*item=(confd_secret_rate){0};
		}
		if(item->window&&!item->attempts&&
		   *reuse_slot==CONFD_SECRET_RATES)*reuse_slot=i;
		if(item->window&&item->uid==uid){
			(*uid_slots)++;
		}
		if(item->window&&item->uid==uid&&!strcmp(item->name,path)&&!strcmp(item->tag,tag))
			rate=item;
		if(!item->window&&*free_slot==CONFD_SECRET_RATES)
			*free_slot=i;
	}
	return rate;
}

static confd_secret_path*path_find(
	confd_secrets*s,uid_t uid,const char*path,uint64_t stamp,
	unsigned*free_slot,unsigned*reuse_slot,unsigned*uid_slots
){
	confd_secret_path*found=NULL;
	*free_slot=CONFD_SECRET_PATHS;*reuse_slot=CONFD_SECRET_PATHS;*uid_slots=0;
	for(unsigned i=0;i<CONFD_SECRET_PATHS;i++){
		confd_secret_path*item=&s->paths[i];
		if(item->window&&stamp-item->window>=60){
			*item=(confd_secret_path){0};
		}
		if(item->window&&!item->attempts&&
		   *reuse_slot==CONFD_SECRET_PATHS)*reuse_slot=i;
		if(item->window&&item->uid==uid){
			(*uid_slots)++;
		}
		if(item->window&&item->uid==uid&&!strcmp(item->name,path))found=item;
		if(!item->window&&*free_slot==CONFD_SECRET_PATHS)
			*free_slot=i;
	}
	return found;
}

static confd_secret_flood*flood_find(confd_secrets*s,uid_t uid,bool create){
	confd_secret_flood*floods;
	unsigned capacity;
	for(unsigned i=0;i<s->flood_count;i++)
		if(s->floods[i].uid==uid)return &s->floods[i];
	if(!create)return NULL;
	if(s->flood_count==s->flood_capacity){
		capacity=s->flood_capacity?s->flood_capacity*2:32;
		floods=realloc(s->floods,sizeof(*floods)*capacity);
		if(!floods){errno=ENOMEM;return NULL;}
		s->floods=floods;s->flood_capacity=capacity;
	}
	floods=&s->floods[s->flood_count++];
	*floods=(confd_secret_flood){.uid=uid};
	return floods;
}

static bool rate_available(unsigned free_slot,unsigned reuse_slot,
	unsigned uid_slots,bool privileged){
	if(privileged)return free_slot!=CONFD_SECRET_RATES||
		reuse_slot!=CONFD_SECRET_RATES;
	if(uid_slots>=CONFD_SECRET_UID_SLOTS)return false;
	if(free_slot!=CONFD_SECRET_RATES&&
	   free_slot<(uid_slots?CONFD_SECRET_RATES-CONFD_SECRET_UID_SLOTS-
		CONFD_SECRET_FRESH_SLOTS:CONFD_SECRET_RATES-
			CONFD_SECRET_UID_SLOTS))return true;
	return reuse_slot!=CONFD_SECRET_RATES&&
		reuse_slot<CONFD_SECRET_RATES-CONFD_SECRET_UID_SLOTS;
}

static bool path_available(unsigned free_slot,unsigned reuse_slot,
	unsigned uid_slots,bool privileged){
	if(privileged)return free_slot!=CONFD_SECRET_PATHS||
		reuse_slot!=CONFD_SECRET_PATHS;
	if(uid_slots>=CONFD_SECRET_UID_SLOTS)return false;
	if(free_slot!=CONFD_SECRET_PATHS&&
	   free_slot<(uid_slots?CONFD_SECRET_PATHS-CONFD_SECRET_UID_SLOTS-
		CONFD_SECRET_FRESH_SLOTS:CONFD_SECRET_PATHS-
			CONFD_SECRET_UID_SLOTS))return true;
	return reuse_slot!=CONFD_SECRET_PATHS&&
		reuse_slot<CONFD_SECRET_PATHS-CONFD_SECRET_UID_SLOTS;
}

static bool rate_slot(
	confd_secrets*s,unsigned free_slot,unsigned reuse_slot,unsigned uid_slots,
	 bool privileged,confd_secret_rate**result
){
	unsigned index;
	if(!privileged&&uid_slots>=CONFD_SECRET_UID_SLOTS){
		errno=EAGAIN;
		return false;
	}
	if(privileged)index=free_slot!=CONFD_SECRET_RATES?free_slot:reuse_slot;
	else if(free_slot!=CONFD_SECRET_RATES&&
		free_slot<(uid_slots?CONFD_SECRET_RATES-CONFD_SECRET_UID_SLOTS-
			CONFD_SECRET_FRESH_SLOTS:CONFD_SECRET_RATES-
				CONFD_SECRET_UID_SLOTS))index=free_slot;
	else index=reuse_slot;
	if(!privileged&&index>=CONFD_SECRET_RATES-CONFD_SECRET_UID_SLOTS){
		errno=EAGAIN;
		return false;
	}
	if(index>=CONFD_SECRET_RATES){errno=EAGAIN;return false;}
#ifdef CONFD_SECRET_TEST
	if(privileged&&index==reuse_slot)confd_secret_root_reuse_slots++;
#endif
	*result=&s->rates[index];
	explicit_bzero(*result,sizeof(**result));
	return true;
}

static bool path_slot(
	confd_secrets*s,unsigned free_slot,unsigned reuse_slot,unsigned uid_slots,
	 bool privileged,confd_secret_path**result
){
	unsigned index;
	if(!privileged&&uid_slots>=CONFD_SECRET_UID_SLOTS){
		errno=EAGAIN;
		return false;
	}
	if(privileged)index=free_slot!=CONFD_SECRET_PATHS?free_slot:reuse_slot;
	else if(free_slot!=CONFD_SECRET_PATHS&&
		free_slot<(uid_slots?CONFD_SECRET_PATHS-CONFD_SECRET_UID_SLOTS-
			CONFD_SECRET_FRESH_SLOTS:CONFD_SECRET_PATHS-
				CONFD_SECRET_UID_SLOTS))index=free_slot;
	else index=reuse_slot;
	if(!privileged&&index>=CONFD_SECRET_PATHS-CONFD_SECRET_UID_SLOTS){
		errno=EAGAIN;
		return false;
	}
	if(index>=CONFD_SECRET_PATHS){errno=EAGAIN;return false;}
#ifdef CONFD_SECRET_TEST
	if(privileged&&index==reuse_slot)confd_secret_root_reuse_slots++;
#endif
	*result=&s->paths[index];
	explicit_bzero(*result,sizeof(**result));
	return true;
}

static int rate(confd_secrets*s,const ipcbus_message*m,const char*path,
	const char*tag,int outcome);

#ifdef CONFD_SECRET_TEST
static void test_reset(confd_secrets*s){
	if(s->rates)explicit_bzero(s->rates,
		sizeof(*s->rates)*CONFD_SECRET_RATES);
	if(s->paths)explicit_bzero(s->paths,
		sizeof(*s->paths)*CONFD_SECRET_PATHS);
	if(s->floods)explicit_bzero(s->floods,
		sizeof(*s->floods)*s->flood_capacity);
	s->flood_count=0;s->flood_window=s->flood_attempts=0;
	confd_secret_root_reuse_slots=0;
}

static int test_fill_root(confd_secrets*s){
	struct timespec now;
	uint64_t stamp;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return -1;
	stamp=(uint64_t)now.tv_sec+1;
	test_reset(s);
	for(unsigned i=0;i<CONFD_SECRET_RATES;i++){
		s->rates[i].window=stamp;
		s->rates[i].uid=10000U+i;
		s->rates[i].attempts=1;
		snprintf(s->rates[i].name,sizeof(s->rates[i].name),
			"/root-fallback/%u",i);
		snprintf(s->rates[i].tag,sizeof(s->rates[i].tag),"tag-%u",i);
	}
	for(unsigned i=0;i<CONFD_SECRET_PATHS;i++){
		s->paths[i].window=stamp;
		s->paths[i].uid=10000U+i;
		s->paths[i].attempts=1;
		snprintf(s->paths[i].name,sizeof(s->paths[i].name),
			"/root-fallback/%u",i);
	}
	s->rates[CONFD_SECRET_RATES-1].attempts=0;
	s->paths[CONFD_SECRET_PATHS-1].attempts=0;
	return 0;
}

static int test_fill_shared(confd_secrets*s){
	char path[64];
	test_reset(s);
	for(unsigned uid=7000;uid<7032;uid++)for(unsigned slot=0;slot<
		CONFD_SECRET_UID_SLOTS;slot++){
		ipcbus_message message={.uid=uid};
		snprintf(path,sizeof(path),"/shared/%u/%u",uid,slot);
		(void)rate(s,&message,path,"fill",0);
		s->flood_window=s->flood_attempts=s->flood_count=0;
		if(s->floods)explicit_bzero(s->floods,
			sizeof(*s->floods)*s->flood_capacity);
	}
	return 0;
}
#endif

static int rate(confd_secrets*s,const ipcbus_message*m,const char*path,const char*tag,
	int outcome){
	struct timespec now;
	uint64_t seconds,stamp;
	unsigned free_rate=CONFD_SECRET_RATES,reuse_rate=CONFD_SECRET_RATES,rate_slots=0;
	unsigned free_path=CONFD_SECRET_PATHS,reuse_path=CONFD_SECRET_PATHS,path_slots=0;
	confd_secret_rate*rate;
	confd_secret_path*aggregate;
	confd_secret_flood*flood;
	bool privileged=!m->uid;
	if(clock_gettime(CLOCK_MONOTONIC,&now)<0)return -1;
	seconds=now.tv_sec;stamp=seconds+1;
	if(!s->flood_window||stamp-s->flood_window>=60){
		s->flood_window=stamp;s->flood_attempts=0;
		s->flood_count=0;
		if(s->floods)explicit_bzero(s->floods,sizeof(*s->floods)*s->flood_capacity);
	}
	if(!privileged&&s->flood_attempts>=CONFD_SECRET_FLOOD_ATTEMPTS){
		errno=EAGAIN;return -1;
	}
	flood=flood_find(s,m->uid,false);
	if(!privileged&&flood&&flood->attempts>=CONFD_SECRET_UID_FLOOD_ATTEMPTS){
		errno=EAGAIN;return -1;
	}
	rate=rate_find(s,m->uid,path,tag,stamp,
		&free_rate,&reuse_rate,&rate_slots);
	aggregate=path_find(s,m->uid,path,stamp,
		&free_path,&reuse_path,&path_slots);
	if(aggregate&&aggregate->attempts>=CONFD_SECRET_PATH_ATTEMPTS){errno=EAGAIN;return -1;}
	if(rate&&rate->attempts>=CONFD_SECRET_TAG_ATTEMPTS){errno=EAGAIN;return -1;}
	if(outcome<0){
		if((!rate&&!rate_available(free_rate,reuse_rate,rate_slots,
		   privileged))||(!aggregate&&!path_available(free_path,
		   reuse_path,path_slots,privileged))){
			errno=EAGAIN;return -1;
		}
		return 0;
	}
	if(!rate&&!rate_slot(s,free_rate,reuse_rate,rate_slots,privileged,&rate))
		return -1;
	if(!aggregate&&!path_slot(s,free_path,reuse_path,path_slots,privileged,
	   &aggregate))return -1;
	if(!flood&&!(flood=flood_find(s,m->uid,true)))return -1;
	if(!rate->window){
		*rate=(confd_secret_rate){.window=stamp,.uid=m->uid};
		strlcpy(rate->name,path,sizeof(rate->name));
		strlcpy(rate->tag,tag,sizeof(rate->tag));
	}
	if(!aggregate->window){
		*aggregate=(confd_secret_path){.window=stamp,.uid=m->uid};
		strlcpy(aggregate->name,path,sizeof(aggregate->name));
	}
	if(!privileged)s->flood_attempts++;
	flood->attempts++;
	if(outcome){rate->attempts=0;aggregate->attempts=0;}
	else{rate->attempts++;aggregate->attempts++;}
	return 0;
}

static int32_t dispatch(int bus,ipcbus_call*call,const ipcbus_message*m,void*userdata){
	confd_secret_method*handler=userdata;
	confd_secrets*s=handler->store;
	const char*method=handler->name,*path=text(m->value,"path");
	secret_data d={0};
	secret_entry e={0};
	struct crypt_data hash={0};
	char password[257]={0},stored[128]={0},tag[CONF_SECRET_TAG_MAX]={0};
	ipcbus_writer w;
	void*response;
	bool found=false,match=false;
	int r=-1,saved;
	(void)bus;
	if(!method)return -EINVAL;
	if(!strcmp(method,"Open")||!strcmp(method,"Initialize"))
		return open_store(s,m,!strcmp(method,"Initialize"))<0?-errno:0;
	if(!strcmp(method,"Migrate")||!strcmp(method,"MigrateInitialize"))
		return move_store(s,m,!strcmp(method,"MigrateInitialize"))<0?-errno:0;
	if(!strcmp(method,"Lock")){
		if(m->uid)return -EACCES;
		confd_secret_clear(s);return 0;
	}
	if(!(response=malloc(CONF_SECRET_MAX+32)))return -ENOMEM;
	ipcbus_writer_init(&w,response,CONF_SECRET_MAX+32);
	if(!strcmp(method,"Status")){
#ifdef CONFD_SECRET_TEST
		if(m->uid&&path&&(!strcmp(path,"/hash-calls")||
			!strncmp(path,"/test-",6))){errno=EACCES;goto done;}
		if(path&&!strcmp(path,"/hash-calls"))ipcbus_write_int(&w,confd_secret_hash_calls);
		else if(path&&!strcmp(path,"/test-reset-rates")){
			test_reset(s);ipcbus_write_int(&w,0);
		}else if(path&&!strcmp(path,"/test-flood-attempts"))
			ipcbus_write_int(&w,s->flood_attempts);
		else if(path&&!strcmp(path,"/test-root-fill"))
			ipcbus_write_int(&w,test_fill_root(s));
		else if(path&&!strcmp(path,"/test-fill-shared"))
			ipcbus_write_int(&w,test_fill_shared(s));
		else if(path&&!strcmp(path,"/test-root-reuse-slots"))
			ipcbus_write_int(&w,confd_secret_root_reuse_slots);
		else if(path&&!strcmp(path,"/test-root-victim-rate"))
			ipcbus_write_int(&w,s->rates[0].attempts);
		else if(path&&!strcmp(path,"/test-root-victim-path"))
			ipcbus_write_int(&w,s->paths[0].attempts);
		else if(path&&!strcmp(path,"/test-root-reserved-rate"))
			ipcbus_write_int(&w,
				s->rates[CONFD_SECRET_RATES-CONFD_SECRET_UID_SLOTS].attempts);
		else if(path&&!strcmp(path,"/test-root-reserved-path"))
			ipcbus_write_int(&w,
				s->paths[CONFD_SECRET_PATHS-CONFD_SECRET_UID_SLOTS].attempts);
		else if(path&&!strcmp(path,"/test-global-attempt")){
			int64_t uid;
			int64_t outcome=1;
			if(!ipcbus_view_int(ipcbus_view_get(m->value,"uid"),&uid)||
			   uid<=0||uid>UINT32_MAX){errno=EINVAL;goto done;}
			ipcbus_view_int(ipcbus_view_get(m->value,"outcome"),&outcome);
			if(outcome<0||outcome>1){errno=EINVAL;goto done;}
			ipcbus_message call=*m;
			call.uid=(uid_t)uid;
			char attempt_path[64];
			snprintf(attempt_path,sizeof(attempt_path),
				"/global/%lld",uid);
			int attempt=rate(s,&call,attempt_path,"test",(int)outcome);
			ipcbus_write_int(&w,attempt<0?-errno:0);
		}
		else ipcbus_write_int(&w,s->error);
#else
		ipcbus_write_int(&w,s->error);
#endif
		r=ipcbus_reply_writer(call,0,&w);goto done;
	}
	if(!strcmp(method,"MigrationPending")){
		ipcbus_write_bool(&w,s->migration_pending);r=ipcbus_reply_writer(call,0,&w);goto done;
	}
	if(!path||!confd_path_valid(path)||(!strcmp(path,"/")&&strcmp(method,"List"))){errno=EINVAL;goto done;}
	if(!strcmp(method,"ImportPin")&&(m->uid||strcmp(path,"/desktop/lock-pin"))){errno=EACCES;goto done;}
	if(load(s,&d)<0)goto done;
	if(!strcmp(method,"List")){
		ipcbus_write_map_begin(&w);
		for(size_t i=0;i<ipcbus_view_count(d.root);i++){
			secret_entry listed;
			entry(ipcbus_view_at(d.root,i),&listed);
			if(listed.kind==CONF_SECRET_OPAQUE&&confd_contains(path,listed.path)&&
				(!m->uid||m->uid==listed.uid)&&allowed(&listed,m,4)){
				ipcbus_write_key(&w,listed.path);ipcbus_write_int(&w,listed.kind);
			}
		}
		ipcbus_write_map_end(&w);r=ipcbus_reply_writer(call,0,&w);goto done;
	}
	for(size_t i=0;i<ipcbus_view_count(d.root);i++){
		entry(ipcbus_view_at(d.root,i),&e);
		if((found=!strcmp(e.path,path)))break;
	}
	if(!found){
		if(strcmp(method,"Set")&&strcmp(method,"ImportPin")){errno=ENOENT;goto done;}
		if(m->uid){errno=EACCES;goto done;}
		e=(secret_entry){.path=path,.mode=0600};
	}
	if(!strcmp(method,"ImportPin")){
		size_t size;
		const char*value=ipcbus_view_blob(ipcbus_view_get(m->value,"value"),&size);
		if(!value||size!=8){errno=EINVAL;goto done;}
		memcpy(stored,value,8);
		if(strspn(stored,"0123456789abcdef")!=8){errno=EINVAL;goto done;}
		if(found)r=0;
		else{e.kind=SECRET_LEGACY_PIN;e.value=stored;e.size=8;r=replace(s,&d,path,&e);}
	}else if(!strcmp(method,"Get")){
		if((e.kind!=CONF_SECRET_OPAQUE&&m->uid)||!allowed(&e,m,4)){errno=EACCES;goto done;}
		ipcbus_write_blob(&w,e.value,e.size);r=ipcbus_reply_writer(call,0,&w);
	}else if(!strcmp(method,"Verify")){
		size_t size,tag_size;
		const char*tag_value=ipcbus_view_string(ipcbus_view_get(m->value,"tag"),&tag_size);
		const void*candidate=ipcbus_view_blob(ipcbus_view_get(m->value,"value"),&size);
		if(!tag_value||!tag_size||tag_size>=sizeof(tag)||memchr(tag_value,0,tag_size)){
			errno=EINVAL;goto done;
		}
		memcpy(tag,tag_value,tag_size);tag[tag_size]=0;
		if(e.kind==CONF_SECRET_OPAQUE||!allowed(&e,m,4)){errno=EACCES;goto done;}
		if(!candidate||size>256||memchr(candidate,0,size)||e.size>=sizeof(stored)){errno=EINVAL;goto done;}
		if(rate(s,m,path,tag,-1)<0)goto done;
		memcpy(password,candidate,size);memcpy(stored,e.value,e.size);
		if(e.kind==SECRET_LEGACY_PIN)snprintf(hash.output,sizeof(hash.output),"%08x",crc32(password,size));
		else if(!hash_valid(stored)||!verify_crypt(password,stored,&hash))goto done;
		unsigned difference=0;
		for(size_t i=0;i<sizeof(stored);i++)difference|=(unsigned char)stored[i]^(unsigned char)hash.output[i];
		match=!difference;
		if(rate(s,m,path,tag,match?1:0)<0)goto done;
		if(match&&e.kind==SECRET_LEGACY_PIN){
			if(password_hash(password,&hash)<0)goto done;
			e.kind=CONF_SECRET_HASH;e.value=hash.output;e.size=strlen(hash.output);
			if(replace(s,&d,path,&e)<0)goto done;
		}
		ipcbus_write_bool(&w,match);r=ipcbus_reply_writer(call,0,&w);
	}else if(!strcmp(method,"SetAccess")){
		uint32_t uid,gid,mode;
		ipcbus_view readers=ipcbus_view_get(m->value,"readers");
		if(m->uid&&m->uid!=e.uid){errno=EACCES;goto done;}
		if(!number(m->value,"uid",&uid)||!number(m->value,"gid",&gid)||!number(m->value,"mode",&mode)||
			mode&~0666U||ipcbus_view_type(readers)!=IPCBUS_TYPE_ARRAY||
			ipcbus_view_count(readers)>CONF_SECRET_READERS){errno=EINVAL;goto done;}
		if(m->uid&&(uid!=e.uid||(gid!=e.gid&&!ipcbus_peer_in_group(m,gid)))){errno=EACCES;goto done;}
		e.uid=uid;e.gid=gid;e.mode=mode;e.count=ipcbus_view_count(readers);
		for(size_t i=0;i<e.count;i++){
			int64_t id;
			if(!ipcbus_view_int(ipcbus_view_at(readers,i),&id)||id<0||id>UINT32_MAX){errno=EINVAL;goto done;}
			e.readers[i]=id;
		}
		r=replace(s,&d,path,&e);
	}else{
		if(!allowed(&e,m,2)){errno=EACCES;goto done;}
		if(!strcmp(method,"Delete"))r=replace(s,&d,path,NULL);
		else if(!strcmp(method,"Set")){
			uint32_t kind;
			if(!number(m->value,"kind",&kind)||(kind!=CONF_SECRET_OPAQUE&&kind!=CONF_SECRET_HASH&&kind!=CONF_SECRET_PASSWORD)||
				!(e.value=ipcbus_view_blob(ipcbus_view_get(m->value,"value"),&e.size))||e.size>CONF_SECRET_MAX){errno=EINVAL;goto done;}
			if(kind!=CONF_SECRET_OPAQUE){
				if(e.size>(kind==CONF_SECRET_HASH?127:256)||memchr(e.value,0,e.size)){errno=EINVAL;goto done;}
				memcpy(kind==CONF_SECRET_HASH?stored:password,e.value,e.size);
				if(kind==CONF_SECRET_HASH&&!hash_valid(stored)){errno=EINVAL;goto done;}
				if(kind==CONF_SECRET_PASSWORD){
					if(password_hash(password,&hash)<0)goto done;
					e.value=hash.output;e.size=strlen(hash.output);
				}
				kind=CONF_SECRET_HASH;
			}
			e.kind=kind;r=replace(s,&d,path,&e);
		}else errno=EOPNOTSUPP;
	}
done:
	saved=errno;wipe(d.bytes,d.size);explicit_bzero(&hash,sizeof(hash));
	explicit_bzero(password,sizeof(password));explicit_bzero(stored,sizeof(stored));
	ipcbus_writer_fini(&w);wipe(response,CONF_SECRET_MAX+32);
	publish_error(s);
	return r<0?-(saved?:EIO):0;
}

int confd_secret_register(int bus,confd_secrets*s,confd_store*store){
	static const char*const methods[]={"Open","Initialize","Lock","Status","MigrationPending",
		"Set","Get","List","Delete","SetAccess","Verify","ImportPin",
		"Migrate","MigrateInitialize"};
	_Static_assert(sizeof(methods)/sizeof(*methods)==sizeof(s->methods)/sizeof(*s->methods),
		"one handler slot per method");
	ipcbus_value*initial=NULL;
	s->error=ENOKEY;
	s->bus=bus;
	s->volatile_prop=s->error_prop=-1;
	s->published_error=s->error;
	if(!(s->rates=calloc(CONFD_SECRET_RATES,sizeof(*s->rates))))return -1;
	if(!(s->paths=calloc(CONFD_SECRET_PATHS,sizeof(*s->paths))))goto fail;
	if(ipcbus_ensure_policy(bus,CONF_SECRET_BUS_PATH,0,-1)<0)goto fail;
	/* State before methods: a method there tells callers the service is up. */
	if(!(initial=ipcbus_value_bool(false))||
		(s->volatile_prop=ipcbus_create_property(bus,CONF_SECRET_BUS_PATH,
			CONF_SECRET_VOLATILE,IPCBUS_PROP_READONLY,initial,NULL,NULL))<0){
		ipcbus_value_free(initial);
		goto fail;
	}
	ipcbus_value_free(initial);
	if(!(initial=ipcbus_value_int(s->error))||
		(s->error_prop=ipcbus_create_property(bus,CONF_SECRET_BUS_PATH,
			CONF_SECRET_ERROR,IPCBUS_PROP_READONLY,initial,NULL,NULL))<0){
		ipcbus_value_free(initial);
		goto fail;
	}
	ipcbus_value_free(initial);
	for(size_t i=0;i<sizeof(methods)/sizeof(*methods);i++){
		int method;
		s->methods[i]=(confd_secret_method){.store=s,.name=methods[i]};
		method=ipcbus_create_method_ex(bus,CONF_SECRET_BUS_PATH,methods[i],IPCBUS_REG_SECRET,dispatch,&s->methods[i]);
		if(method<0)goto fail;
		/* Desktop settings may query state, never secret contents. */
		if((!strcmp(methods[i],"Status")||!strcmp(methods[i],"MigrationPending"))&&
			ipcbus_chmod(method,0555)<0)goto fail;
	}
	store->secrets=s;
	return 0;
fail:
	confd_secret_fini(s);return -1;
}
