/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"savedstate.h"
#include<errno.h>
#include<fcntl.h>
#include<math.h>
#include<limits.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

typedef confd_saved_state_record saved_state_record;
struct confd_saved_state_record{
	confd_saved_state_key key;
	int64_t schema;
	uint64_t generation,runtime_epoch,revision;
	uint64_t writer_bus;
	uid_t writer_uid;
	pid_t writer_tgid;
	uint64_t save_command;
	bool armed;
	ipcbus_value*payload;
	saved_state_record*next;
};

static bool key_equal(const confd_saved_state_key*a,const confd_saved_state_key*b){
	return a&&b&&a->user==b->user&&a->app==b->app&&a->task==b->task&&a->activity==b->activity;
}

static void record_free(saved_state_record*record){
	if(!record)return;
	ipcbus_value_free(record->payload);free(record);
}

static void records_free(saved_state_record*record){
	while(record){saved_state_record*next=record->next;record_free(record);record=next;}
}

static saved_state_record*record_find(confd_saved_state_store*store,const confd_saved_state_key*key){
	for(saved_state_record*record=store->records;record;record=record->next)
		if(key_equal(&record->key,key))return record;
	errno=ENOENT;return NULL;
}

static int value_copy(ipcbus_view view,ipcbus_value**out){
	ipcbus_value*copy;
	if(!out){errno=EINVAL;return -1;}
	if(!(copy=ipcbus_value_from_view(view)))return -1;
	*out=copy;return 0;
}

static int validate_value(ipcbus_view view,unsigned depth,unsigned*nodes){
	ipcbus_type type=ipcbus_view_type(view);
	size_t length;
	if(!view.at||!nodes||*nodes==UINT_MAX){
		errno=EINVAL;return -1;
	}
	(*nodes)++;
	if(*nodes>CONFD_SAVED_STATE_MAX_NODES||depth>CONFD_SAVED_STATE_MAX_DEPTH){errno=E2BIG;return -1;}
	switch(type){
	case IPCBUS_TYPE_NULL:case IPCBUS_TYPE_BOOL:case IPCBUS_TYPE_INTEGER:break;
	case IPCBUS_TYPE_NUMBER:{double number;if(!ipcbus_view_number(view,&number)||!isfinite(number)){errno=EINVAL;return -1;}break;}
	case IPCBUS_TYPE_STRING:
		if(!ipcbus_view_string(view,&length)||length>CONFD_SAVED_STATE_MAX_STRING){errno=E2BIG;return -1;}
		break;
	case IPCBUS_TYPE_ARRAY:case IPCBUS_TYPE_MAP:
		if(ipcbus_view_count(view)>CONFD_SAVED_STATE_MAX_CONTAINER){errno=E2BIG;return -1;}
		for(size_t i=0;i<ipcbus_view_count(view);i++){
			if(type==IPCBUS_TYPE_MAP){const char*key=ipcbus_view_key_at(view,i,&length);if(!key||length>CONFD_SAVED_STATE_MAX_KEY){errno=E2BIG;return -1;}}
			if(validate_value(ipcbus_view_at(view,i),depth+1U,nodes)<0)return -1;
		}
		break;
	default:errno=EOPNOTSUPP;return -1;
	}
	return 0;
}

int confd_saved_state_validate(ipcbus_view payload){
	ipcbus_value_check_info info={0};
	ipcbus_writer writer;
	unsigned nodes=0;
	if(ipcbus_view_type(payload)!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
	if(validate_value(payload,0,&nodes)<0)return -1;
	ipcbus_writer_init(&writer,NULL,0);
	if(ipcbus_write_view(&writer,payload)<0||writer.len>CONFD_SAVED_STATE_MAX_PAYLOAD){
		int saved=writer.error?:E2BIG;ipcbus_writer_fini(&writer);errno=saved;return -1;
	}
	if(ipcbus_value_check(writer.buf,writer.len,&info)||info.nfds){
		ipcbus_writer_fini(&writer);errno=EOPNOTSUPP;return -1;
	}
	ipcbus_writer_fini(&writer);return 0;
}

static void write_key(ipcbus_writer*w,const char*name,uint64_t value){
	ipcbus_write_key(w,name);ipcbus_write_int(w,(int64_t)value);
}

static ipcbus_value*record_value(const saved_state_record*record){
	ipcbus_writer writer;
	ipcbus_value*value=NULL;
	ipcbus_writer_init(&writer,NULL,0);ipcbus_write_map_begin(&writer);
	write_key(&writer,"user",record->key.user);write_key(&writer,"app",record->key.app);
	write_key(&writer,"task",record->key.task);write_key(&writer,"activity",record->key.activity);
	ipcbus_write_key(&writer,"schema");ipcbus_write_int(&writer,record->schema);
	write_key(&writer,"generation",record->generation);write_key(&writer,"runtimeEpoch",record->runtime_epoch);
	write_key(&writer,"revision",record->revision);write_key(&writer,"writerBus",record->writer_bus);
	ipcbus_write_key(&writer,"writerUid");ipcbus_write_int(&writer,record->writer_uid);
	ipcbus_write_key(&writer,"writerTgid");ipcbus_write_int(&writer,record->writer_tgid);
	write_key(&writer,"saveCommand",record->save_command);ipcbus_write_key(&writer,"armed");ipcbus_write_bool(&writer,record->armed);
	ipcbus_write_key(&writer,"payload");if(record->payload)ipcbus_value_write(record->payload,&writer);else ipcbus_write_null(&writer);
	ipcbus_write_map_end(&writer);
	if(!writer.error)value=ipcbus_value_from_view(ipcbus_view_root(writer.buf,writer.len,NULL));
	ipcbus_writer_fini(&writer);return value;
}

static ipcbus_value*store_value(const confd_saved_state_store*store){
	ipcbus_value*root=ipcbus_value_map(),*records=ipcbus_value_array();
	if(!root||!records)goto fail;
	if(ipcbus_value_set(root,"version",ipcbus_value_int(1))<0)goto fail;
	for(const saved_state_record*record=store->records;record;record=record->next){
		ipcbus_value*value=record_value(record);if(!value||ipcbus_value_append(records,value)<0){ipcbus_value_free(value);goto fail;}
	}
	if(ipcbus_value_set(root,"records",records)<0)goto fail;
	return root;
fail:ipcbus_value_free(root);ipcbus_value_free(records);return NULL;
}

static bool get_uint(const ipcbus_value*map,const char*name,uint64_t*out){
	int64_t value;
	if(!ipcbus_value_as_int(ipcbus_value_get(map,name),&value)||value<0)return false;
	*out=(uint64_t)value;return true;
}

static saved_state_record*record_parse(const ipcbus_value*value){
	saved_state_record*record=calloc(1,sizeof(*record));int64_t schema,tgid;uint64_t writer_uid;
	const ipcbus_value*payload;
	bool armed;
	if(!record)return NULL;
	if(!get_uint(value,"user",&record->key.user)||!get_uint(value,"app",&record->key.app)||
		!get_uint(value,"task",&record->key.task)||!get_uint(value,"activity",&record->key.activity)||
		!ipcbus_value_as_int(ipcbus_value_get(value,"schema"),&schema)||schema<=0||
		!get_uint(value,"generation",&record->generation)||!get_uint(value,"runtimeEpoch",&record->runtime_epoch)||
		!get_uint(value,"revision",&record->revision)||!get_uint(value,"writerBus",&record->writer_bus)||
		!get_uint(value,"writerUid",&writer_uid)||writer_uid>UINT32_MAX||
		!ipcbus_value_as_int(ipcbus_value_get(value,"writerTgid"),&tgid)||tgid<0||tgid>INT32_MAX||
		!get_uint(value,"saveCommand",&record->save_command)||
		!ipcbus_value_as_bool(ipcbus_value_get(value,"armed"),&armed))goto fail;
	record->schema=schema;record->writer_uid=(uid_t)writer_uid;record->writer_tgid=(pid_t)tgid;record->armed=armed;
	payload=ipcbus_value_get(value,"payload");
	if(!payload||ipcbus_value_type(payload)==IPCBUS_TYPE_NULL)return record;
	{
		ipcbus_writer writer;ipcbus_writer_init(&writer,NULL,0);
		if(ipcbus_value_write(payload,&writer)<0||ipcbus_value_check(writer.buf,writer.len,NULL)||
			confd_saved_state_validate(ipcbus_view_root(writer.buf,writer.len,NULL))<0||
			!(record->payload=ipcbus_value_from_view(ipcbus_view_root(writer.buf,writer.len,NULL)))){
			ipcbus_writer_fini(&writer);goto fail;
		}
		ipcbus_writer_fini(&writer);
	}
	return record;
fail:record_free(record);errno=EINVAL;return NULL;
}

static int write_atomic(const char*path,const void*data,size_t size){
	char*temporary=NULL,*parent=NULL,*slash;int fd=-1,dir=-1,r=-1,saved;ssize_t written;
	if(asprintf(&temporary,"%s.tmp.XXXXXX",path)<0||!(parent=strdup(path)))goto done;
	slash=strrchr(parent,'/');if(slash==parent)slash[1]=0;else if(slash)*slash=0;
	if((dir=open(parent,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0||(fd=mkstemp(temporary))<0)goto done;
	if(fchmod(fd,0600)<0)goto done;
	for(size_t off=0;off<size;off+=(size_t)written){written=write(fd,(const char*)data+off,size-off);if(written<=0)goto done;}
	if(fsync(fd)<0||close(fd)<0){fd=-1;goto done;}fd=-1;
	if(rename(temporary,path)<0||fsync(dir)<0)goto done;
	r=0;
done:saved=errno?:EIO;if(fd>=0)close(fd);if(dir>=0)close(dir);if(r<0&&temporary)unlink(temporary);free(temporary);free(parent);errno=saved;return r;
}

static int store_write(confd_saved_state_store*store){
	ipcbus_value*root=NULL;ipcbus_writer writer;const void*data;size_t size;int r=-1,saved;
	if(!store->path)return 0;
	if(!(root=store_value(store)))return -1;
	ipcbus_writer_init(&writer,NULL,0);
	if(ipcbus_value_write(root,&writer)<0||ipcbus_writer_finish(&writer,&data,&size)<0)goto done;
	r=write_atomic(store->path,data,size);
done:saved=errno;ipcbus_writer_fini(&writer);ipcbus_value_free(root);errno=saved;return r;
}

static int store_load(confd_saved_state_store*store){
	struct stat statbuf;char*data=NULL;size_t used=0;int fd=-1,r=-1,saved;ipcbus_value*root=NULL;
	if(!store->path||((fd=open(store->path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW))<0&&errno==ENOENT))return 0;
	if(fd<0)return -1;
	if(fstat(fd,&statbuf)<0||!S_ISREG(statbuf.st_mode)||statbuf.st_size<0||statbuf.st_size>4*1024*1024)goto done;
	if(!(data=malloc((size_t)statbuf.st_size)))goto done;
	while(used<(size_t)statbuf.st_size){ssize_t got=read(fd,data+used,(size_t)statbuf.st_size-used);if(got<=0)goto done;used+=(size_t)got;}
	if(ipcbus_value_check(data,used,NULL))goto done;
	root=ipcbus_value_from_view(ipcbus_view_root(data,used,NULL));
	{
		uint64_t version;
		if(!root||ipcbus_value_type(root)!=IPCBUS_TYPE_MAP||!get_uint(root,"version",&version)||version!=1||
		ipcbus_value_type(ipcbus_value_get(root,"records"))!=IPCBUS_TYPE_ARRAY)goto done;
	}
	for(size_t i=0;i<ipcbus_value_count(ipcbus_value_get(root,"records"));i++){
		saved_state_record*record=record_parse(ipcbus_value_at(ipcbus_value_get(root,"records"),i));
		if(!record){errno=EINVAL;goto done;}record->next=store->records;store->records=record;
	}
	r=0;
done:saved=errno;if(fd>=0)close(fd);free(data);ipcbus_value_free(root);if(r<0){records_free(store->records);store->records=NULL;}errno=saved;return r;
}

int confd_saved_state_init(confd_saved_state_store*store,const char*path){
	if(!store){errno=EINVAL;return -1;}memset(store,0,sizeof(*store));
	if(path&&!(store->path=strdup(path)))return -1;
	if(store_load(store)<0){int saved=errno;confd_saved_state_fini(store);errno=saved;return -1;}return 0;
}

void confd_saved_state_fini(confd_saved_state_store*store){if(!store)return;records_free(store->records);free(store->path);memset(store,0,sizeof(*store));}

static int authorized(const saved_state_record*record,uint64_t epoch,uint64_t bus,uid_t uid,pid_t tgid){
	if(!record||record->runtime_epoch!=epoch){errno=ESTALE;return -1;}
	if(record->writer_bus!=bus||record->writer_uid!=uid||record->writer_tgid!=tgid){errno=EACCES;return -1;}
	return 0;
}

int confd_saved_state_bind(confd_saved_state_store*store,const confd_saved_state_key*key,int64_t schema,uint64_t generation,uint64_t epoch,uint64_t bus,uid_t uid,pid_t tgid,uint64_t*revision){
	saved_state_record*record=record_find(store,key);bool fresh=!record;int saved;uint64_t old_epoch,old_bus;uid_t old_uid;pid_t old_tgid;bool old_armed;
	if(schema<=0||!epoch||!bus||!key){errno=EINVAL;return -1;}
	if(!record){if(errno!=ENOENT)return -1;if(!(record=calloc(1,sizeof(*record))))return -1;record->key=*key;record->schema=schema;record->generation=generation;record->runtime_epoch=epoch;record->next=store->records;store->records=record;}
	else if(record->schema!=schema||record->generation!=generation){errno=ESTALE;return -1;}
	if(!fresh&&record->writer_bus&&
		(epoch<record->runtime_epoch||
		(epoch==record->runtime_epoch&&
		(record->writer_bus!=bus||record->writer_uid!=uid||record->writer_tgid!=tgid)))){errno=ESTALE;return -1;}
	old_epoch=record->runtime_epoch;old_bus=record->writer_bus;old_uid=record->writer_uid;old_tgid=record->writer_tgid;old_armed=record->armed;
	record->runtime_epoch=epoch;record->writer_bus=bus;record->writer_uid=uid;record->writer_tgid=tgid;record->armed=false;
	if(store_write(store)<0){saved=errno;if(fresh){store->records=record->next;record_free(record);}else{record->runtime_epoch=old_epoch;record->writer_bus=old_bus;record->writer_uid=old_uid;record->writer_tgid=old_tgid;record->armed=old_armed;}errno=saved;return -1;}
	if(revision)*revision=record->revision;
	return 0;
}

int confd_saved_state_arm(confd_saved_state_store*store,const confd_saved_state_key*key,uint64_t epoch,uint64_t command,uint64_t bus,uid_t uid,pid_t tgid,uint64_t*revision){
	saved_state_record*record=record_find(store,key);bool armed;uint64_t old;
	if(!record||authorized(record,epoch,bus,uid,tgid)<0||!command)return -1;
	armed=record->armed;old=record->save_command;if(armed&&old!=command){errno=EAGAIN;return -1;}
	record->armed=true;record->save_command=command;if(store_write(store)<0){record->armed=armed;record->save_command=old;return -1;}
	if(revision)*revision=record->revision;
	return 0;
}

int confd_saved_state_cancel(confd_saved_state_store*store,const confd_saved_state_key*key,uint64_t epoch,uint64_t command,uint64_t bus,uid_t uid,pid_t tgid,uint64_t*revision){
	saved_state_record*record=record_find(store,key);if(!record||authorized(record,epoch,bus,uid,tgid)<0)return -1;
	if(!record->armed||record->save_command!=command){errno=ESTALE;return -1;}record->armed=false;if(store_write(store)<0){record->armed=true;return -1;}if(revision)*revision=record->revision;return 0;
}

int confd_saved_state_commit(confd_saved_state_store*store,const confd_saved_state_key*key,uint64_t epoch,uint64_t command,uint64_t expected,int64_t schema,ipcbus_view payload,uint64_t bus,uid_t uid,pid_t tgid,uint64_t*revision){
	saved_state_record*record=record_find(store,key);ipcbus_value*copy=NULL,*old;uint64_t old_revision;bool old_armed;
	if(!record){errno=EACCES;return -1;}
	if(authorized(record,epoch,bus,uid,tgid)<0)return -1;
	if(!record->armed||record->save_command!=command){errno=EAGAIN;return -1;}
	if(record->schema!=schema){errno=ESTALE;return -1;}
	if(record->revision!=expected){errno=EAGAIN;return -1;}
	if(confd_saved_state_validate(payload)<0||value_copy(payload,&copy)<0)return -1;
	if(record->revision==UINT64_MAX){ipcbus_value_free(copy);errno=EOVERFLOW;return -1;}
	old=record->payload;old_revision=record->revision;old_armed=record->armed;record->payload=copy;record->revision++;record->armed=false;
	if(store_write(store)<0){record->payload=old;record->revision=old_revision;record->armed=old_armed;ipcbus_value_free(copy);return -1;}
	ipcbus_value_free(old);if(revision)*revision=record->revision;return 0;
}

int confd_saved_state_read(confd_saved_state_store*store,const confd_saved_state_key*key,uint64_t epoch,uint64_t bus,uid_t uid,pid_t tgid,int64_t*schema,uint64_t*generation,uint64_t*revision,ipcbus_value**payload){
	saved_state_record*record=record_find(store,key);if(!record){if(errno==ENOENT){if(schema)*schema=0;if(generation)*generation=0;if(revision)*revision=0;if(payload)*payload=NULL;return 0;}return -1;}
	if(authorized(record,epoch,bus,uid,tgid)<0)return -1;
	if(schema)*schema=record->schema;
	if(generation)*generation=record->generation;
	if(revision)*revision=record->revision;
	if(payload){
		*payload=NULL;
		if(record->payload){
			ipcbus_writer writer;ipcbus_writer_init(&writer,NULL,0);
			if(ipcbus_value_write(record->payload,&writer)<0||
				!(*payload=ipcbus_value_from_view(ipcbus_view_root(writer.buf,writer.len,NULL)))){
				ipcbus_writer_fini(&writer);return -1;
			}
			ipcbus_writer_fini(&writer);
		}
	}
	return 0;
}

int confd_saved_state_revoke(confd_saved_state_store*store,const confd_saved_state_key*key,uint64_t epoch,uint64_t bus,uid_t uid,pid_t tgid,uint64_t*revision){
	saved_state_record*record=record_find(store,key);uint64_t old_bus;uid_t old_uid;pid_t old_tgid;bool old_armed;int saved;
	if(!record||authorized(record,epoch,bus,uid,tgid)<0)return -1;
	old_bus=record->writer_bus;old_uid=record->writer_uid;old_tgid=record->writer_tgid;old_armed=record->armed;
	record->writer_bus=0;record->writer_uid=0;record->writer_tgid=0;record->armed=false;
	if(store_write(store)<0){saved=errno;record->writer_bus=old_bus;record->writer_uid=old_uid;record->writer_tgid=old_tgid;record->armed=old_armed;errno=saved;return -1;}
	if(revision)*revision=record->revision;
	return 0;
}

int confd_saved_state_drop(confd_saved_state_store*store,const confd_saved_state_key*key,uint64_t epoch,uint64_t bus,uid_t uid,pid_t tgid){
	saved_state_record**at=&store->records; saved_state_record*record;
	while(*at&&!key_equal(&(*at)->key,key))at=&(*at)->next;
	if(!*at){errno=ENOENT;return -1;}
	record=*at;
	if(uid){if(authorized(record,epoch,bus,uid,tgid)<0)return -1;}
	*at=record->next;
	if(store_write(store)<0){record->next=*at;*at=record;return -1;}
	record_free(record);return 0;
}
