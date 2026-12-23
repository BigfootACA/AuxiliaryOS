/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"savedstate.h"
#include<app-accounting.h>
#include<pkgd/builtin.h>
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
#define CONFD_SAVED_STATE_MAX_FENCES 8U
typedef struct saved_state_fence{
	uint64_t epoch,bus;
	uid_t uid;
	pid_t tgid;
}saved_state_fence;
struct confd_saved_state_record{
	confd_saved_state_key key;
	int64_t schema;
	uint64_t generation,runtime_epoch,writer_epoch,revision;
	uint64_t writer_bus;
	uid_t writer_uid;
	pid_t writer_tgid;
	saved_state_fence fences[CONFD_SAVED_STATE_MAX_FENCES];
	unsigned fence_count;
	uint64_t save_command;
	bool armed;
	ipcbus_value*payload;
	saved_state_record*next;
};

static bool fence_equal(const saved_state_fence*f,uint64_t epoch,uint64_t bus,uid_t uid,pid_t tgid){
	return f&&f->epoch==epoch&&f->bus==bus&&f->uid==uid&&f->tgid==tgid;
}

static bool fence_contains(const saved_state_record*record,uint64_t epoch,uint64_t bus,uid_t uid,pid_t tgid){
	if(!record)return false;
	for(unsigned i=0;i<record->fence_count;i++)
		if(fence_equal(&record->fences[i],epoch,bus,uid,tgid))return true;
	return false;
}

static int fence_append(saved_state_record*record,uint64_t epoch,uint64_t bus,uid_t uid,pid_t tgid){
	saved_state_fence fence={.epoch=epoch,.bus=bus,.uid=uid,.tgid=tgid};
	if(!record||!epoch||!bus){errno=EINVAL;return -1;}
	for(unsigned i=0;i<record->fence_count;i++)if(fence_equal(&record->fences[i],epoch,bus,uid,tgid))return 0;
	if(record->fence_count==CONFD_SAVED_STATE_MAX_FENCES){errno=E2BIG;return -1;}
	record->fences[record->fence_count++]=fence;
	return 0;
}

uint64_t confd_saved_state_app_id(const char*name){
	uint64_t hash=UINT64_C(1469598103934665603);
	if(!name)return 0;
	for(const unsigned char*p=(const unsigned char*)name;*p;p++)
		hash=(hash^*p)*UINT64_C(1099511628211);
	return hash&INT64_MAX;
}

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
	write_key(&writer,"writerEpoch",record->writer_epoch);
	write_key(&writer,"revision",record->revision);write_key(&writer,"writerBus",record->writer_bus);
	ipcbus_write_key(&writer,"writerUid");ipcbus_write_int(&writer,record->writer_uid);
	ipcbus_write_key(&writer,"writerTgid");ipcbus_write_int(&writer,record->writer_tgid);
	ipcbus_write_key(&writer,"fences");ipcbus_write_array_begin(&writer);
	for(unsigned i=0;i<record->fence_count;i++){
		const saved_state_fence*f=&record->fences[i];
		ipcbus_write_map_begin(&writer);write_key(&writer,"epoch",f->epoch);write_key(&writer,"bus",f->bus);
		ipcbus_write_key(&writer,"uid");ipcbus_write_int(&writer,f->uid);
		ipcbus_write_key(&writer,"tgid");ipcbus_write_int(&writer,f->tgid);ipcbus_write_map_end(&writer);
	}
	ipcbus_write_array_end(&writer);
	write_key(&writer,"saveCommand",record->save_command);ipcbus_write_key(&writer,"armed");ipcbus_write_bool(&writer,record->armed);
	ipcbus_write_key(&writer,"payload");if(record->payload)ipcbus_value_write(record->payload,&writer);else ipcbus_write_null(&writer);
	ipcbus_write_map_end(&writer);
	if(!writer.error)value=ipcbus_value_from_view(ipcbus_view_root(writer.buf,writer.len,NULL));
	ipcbus_writer_fini(&writer);return value;
}

static ipcbus_value*store_value(const confd_saved_state_store*store){
	ipcbus_value*root=ipcbus_value_map(),*records=ipcbus_value_array();
	int error=ENOMEM;
	if(!root||!records)goto fail;
	if((error=ipcbus_value_set(root,"version",ipcbus_value_int(1))))goto fail;
	for(const saved_state_record*record=store->records;record;record=record->next){
		ipcbus_value*value;
		if(!record->payload)continue;
		value=record_value(record);error=ENOMEM;
		if(!value||(error=ipcbus_value_append(records,value)))goto fail;
	}
	/* Takes records, also when it fails. */
	error=ipcbus_value_set(root,"records",records);records=NULL;
	if(error)goto fail;
	return root;
fail:ipcbus_value_free(root);ipcbus_value_free(records);errno=error;return NULL;
}

static bool get_uint(const ipcbus_value*map,const char*name,uint64_t*out){
	int64_t value;
	if(!ipcbus_value_as_int(ipcbus_value_get(map,name),&value)||value<0)return false;
	*out=(uint64_t)value;return true;
}

static bool get_optional_uint(const ipcbus_value*map,const char*name,uint64_t*out){
	if(!ipcbus_value_get(map,name))return true;
	return get_uint(map,name,out);
}

static saved_state_record*record_parse(const ipcbus_value*value){
	saved_state_record*record=calloc(1,sizeof(*record));int64_t schema,tgid;uint64_t writer_uid=0;
	const ipcbus_value*payload;
	bool armed;
	if(!record)return NULL;
	if(!get_uint(value,"user",&record->key.user)||!get_uint(value,"app",&record->key.app)||
		!get_uint(value,"task",&record->key.task)||!get_uint(value,"activity",&record->key.activity)||
		!ipcbus_value_as_int(ipcbus_value_get(value,"schema"),&schema)||schema<=0||
		!get_uint(value,"generation",&record->generation)||!get_uint(value,"runtimeEpoch",&record->runtime_epoch)||
		!get_optional_uint(value,"writerEpoch",&record->writer_epoch)||
		!get_uint(value,"revision",&record->revision)||!get_uint(value,"writerBus",&record->writer_bus)||
		!get_uint(value,"writerUid",&writer_uid)||writer_uid>UINT32_MAX||
		!ipcbus_value_as_int(ipcbus_value_get(value,"writerTgid"),&tgid)||tgid<0||tgid>INT32_MAX||
		!get_uint(value,"saveCommand",&record->save_command)||
		!ipcbus_value_as_bool(ipcbus_value_get(value,"armed"),&armed))goto fail;
	if(!record->writer_epoch)record->writer_epoch=record->runtime_epoch;
	record->schema=schema;record->writer_uid=(uid_t)writer_uid;record->writer_tgid=(pid_t)tgid;record->armed=armed;
	{
		const ipcbus_value*fences=ipcbus_value_get(value,"fences");
		if(fences){
			if(ipcbus_value_type(fences)!=IPCBUS_TYPE_ARRAY||
				ipcbus_value_count(fences)>CONFD_SAVED_STATE_MAX_FENCES)goto fail;
			for(size_t i=0;i<ipcbus_value_count(fences);i++){
				const ipcbus_value*entry=ipcbus_value_at(fences,i);uint64_t uid;int64_t tgid;
				uint64_t epoch,bus;
				if(ipcbus_value_type(entry)!=IPCBUS_TYPE_MAP||!get_uint(entry,"epoch",&epoch)||
					!get_uint(entry,"bus",&bus)||!get_uint(entry,"uid",&uid)||uid>UINT32_MAX||
					!ipcbus_value_as_int(ipcbus_value_get(entry,"tgid"),&tgid)||tgid<0||tgid>INT32_MAX||
					!epoch||!bus)goto fail;
				fence_append(record,epoch,bus,(uid_t)uid,(pid_t)tgid);
			}
		}else{
			uint64_t epoch=0,bus=0,uid=0;int64_t tgid=0;
			if(!get_optional_uint(value,"fencedEpoch",&epoch)||!get_optional_uint(value,"fencedBus",&bus)||
				!get_optional_uint(value,"fencedUid",&uid)||uid>UINT32_MAX)goto fail;
			if(ipcbus_value_get(value,"fencedTgid")&&
				(!ipcbus_value_as_int(ipcbus_value_get(value,"fencedTgid"),&tgid)||tgid<0||tgid>INT32_MAX))goto fail;
			if(epoch&&bus)fence_append(record,epoch,bus,(uid_t)uid,(pid_t)tgid);
		}
	}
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

static int sync_directory(int dir,bool final){
	const char*failure=getenv("CONFD_SAVED_STATE_FAIL_DIRSYNC");
	if(failure&&(!strcmp(failure,"1")||(final&&!strcmp(failure,"final")))){errno=EIO;return -1;}
	return fsync(dir);
}

static int write_atomic(const char*path,const void*data,size_t size,bool rotate_backup){
	char*temporary=NULL,*backup=NULL,*backup_temporary=NULL,*parent=NULL,*slash;
	int fd=-1,existing=-1,backup_fd=-1,old_fd=-1,dir=-1,r=-1,saved;ssize_t written;
	bool has_existing=false,final_renamed=false;
	if(asprintf(&temporary,"%s.tmp.XXXXXX",path)<0||asprintf(&backup,"%s.bak",path)<0||
		!(parent=strdup(path)))goto done;
	slash=strrchr(parent,'/');if(slash==parent)slash[1]=0;else if(slash)*slash=0;
	if((dir=open(parent,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0||(fd=mkstemp(temporary))<0)goto done;
	if(fchmod(fd,0600)<0)goto done;
	for(size_t off=0;off<size;off+=(size_t)written){
		written=write(fd,(const char*)data+off,size-off);
		if(written<=0)goto done;
	}
	if(fsync(fd)<0||close(fd)<0){fd=-1;goto done;}fd=-1;
	if(rotate_backup){
		existing=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
		if(existing>=0){
			struct stat statbuf;
			if(fstat(existing,&statbuf)<0||!S_ISREG(statbuf.st_mode)){errno=EINVAL;goto done;}
			has_existing=true;close(existing);existing=-1;
		}else if(errno!=ENOENT)goto done;
		if(has_existing){
			if(rename(path,backup)<0||sync_directory(dir,false)<0)goto done;
		}
	}else{
		existing=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
		if(existing>=0){
			struct stat statbuf;
			if(fstat(existing,&statbuf)<0||!S_ISREG(statbuf.st_mode)){errno=EINVAL;goto done;}
			has_existing=true;close(existing);existing=-1;
		}else if(errno!=ENOENT)goto done;
		if(has_existing){
			if(asprintf(&backup_temporary,"%s.old.XXXXXX",path)<0||
				(old_fd=mkstemp(backup_temporary))<0)goto done;
			close(old_fd);old_fd=-1;unlink(backup_temporary);
			if(rename(path,backup_temporary)<0||sync_directory(dir,false)<0)goto done;
		}
	}
	if(rename(temporary,path)<0)goto done;
	final_renamed=true;
	if(sync_directory(dir,true)<0)goto done;
	r=0;
done:
	saved=errno?:EIO;
	if(r==0&&has_existing&&!rotate_backup){
		(void)unlink(backup_temporary);
	}else if(r<0&&final_renamed&&has_existing){
		int failure=saved;
		if(rename(rotate_backup?backup:backup_temporary,path)==0)(void)fsync(dir);
		saved=failure;
	}else if(r<0&&final_renamed){
		(void)unlink(path);(void)fsync(dir);
	}else if(r<0&&has_existing){
		if(rename(rotate_backup?backup:backup_temporary,path)==0)(void)fsync(dir);
	}
	if(existing>=0)close(existing);
	if(old_fd>=0)close(old_fd);
	if(backup_fd>=0)close(backup_fd);
	if(fd>=0)close(fd);
	if(dir>=0)close(dir);
	if(r<0){if(temporary)unlink(temporary);if(backup_temporary)unlink(backup_temporary);}
	free(temporary);free(backup);free(backup_temporary);free(parent);errno=saved;return r;
}

struct saved_state_dirent{
	uint64_t ino;int64_t off;uint16_t reclen;uint8_t type;char name[];
};

static int sweep_temporary(const char*path){
	char*parent=NULL,*base,*slash,buffer[2048];size_t base_len;ssize_t length;int dir=-1,saved=0;
	if(!(parent=strdup(path)))return -1;
	slash=strrchr(parent,'/');
	if(slash){base=slash+1;if(slash==parent)slash[1]=0;else *slash=0;}
	else{base=parent;parent=strdup(".");if(!parent)return -1;}
	base_len=strlen(base);
	if((dir=open(parent,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0){saved=errno;free(parent);if(saved==ENOENT)return 0;errno=saved;return -1;}
	for(;(length=getdents64(dir,buffer,sizeof(buffer)))>0&&!saved;){
		for(ssize_t off=0;off<length;){
			struct saved_state_dirent*entry=(void*)(buffer+off);size_t header=offsetof(struct saved_state_dirent,name);char candidate[IPCBUS_PATH_MAX];int n;
			if((size_t)(length-off)<header+1||entry->reclen<header+1||entry->reclen>(size_t)(length-off)||
				!memchr(entry->name,0,entry->reclen-header)){saved=EIO;break;}
			off+=entry->reclen;
			{
				const char*suffix;
				if(!strcmp(entry->name,".")||!strcmp(entry->name,"..")||
					strncmp(entry->name,base,base_len))continue;
				suffix=entry->name+base_len;
				if(strncmp(suffix,".tmp.",5)&&strncmp(suffix,".old.",5)&&
					strncmp(suffix,".bak.tmp.",9)&&strncmp(suffix,".bak.old.",9)&&
					strncmp(suffix,".pending.tmp.",13)&&strncmp(suffix,".pending.old.",13))continue;
			}
			n=snprintf(candidate,sizeof(candidate),"%s/%s",parent,entry->name);
			if(n<0||(size_t)n>=sizeof(candidate)){saved=ENAMETOOLONG;break;}
			if(unlink(candidate)<0&&errno!=ENOENT){saved=errno;break;}
		}
	}
	if(length<0&&!saved)saved=errno;
	if(close(dir)<0&&!saved)saved=errno;
	free(parent);errno=saved;return saved?-1:0;
}

static bool package_user(uint64_t user){
	return (user>=APP_UID_BASE&&user<APP_UID_END)||
		(user>=PKGD_BUILTIN_UID_BASE&&user<PKGD_BUILTIN_UID_END);
}

static bool same_app(const saved_state_record*a,const saved_state_record*b){
	return a->key.user==b->key.user&&a->key.app==b->key.app;
}

/* Room for the first state of a record. One user over its share holds up nobody else. */
static int store_quota_check(const confd_saved_state_store*store,const saved_state_record*record){
	size_t count=0,packages=0,app=0,tasks=0;
	bool new_task=true;
	for(const saved_state_record*other=store->records;other;other=other->next){
		bool first=true;
		if(!other->payload||other==record)continue;
		count++;
		if(package_user(other->key.user))packages++;
		if(same_app(other,record))app++;
		if(other->key.user!=record->key.user)continue;
		if(other->key.task==record->key.task){new_task=false;continue;}
		for(const saved_state_record*seen=store->records;first&&seen!=other;seen=seen->next)
			if(seen->payload&&seen->key.user==other->key.user&&seen->key.task==other->key.task)first=false;
		if(first)tasks++;
	}
	if(count>=CONFD_SAVED_STATE_MAX_RECORDS||app>=CONFD_SAVED_STATE_MAX_APP_RECORDS||
		(package_user(record->key.user)&&packages>=CONFD_SAVED_STATE_MAX_PACKAGE_RECORDS)||
		(new_task&&tasks>=CONFD_SAVED_STATE_MAX_SESSION_TASKS)){errno=E2BIG;return -1;}
	return 0;
}

static int bound_quota_check(const confd_saved_state_store*store,const saved_state_record*record){
	size_t bound=0;
	for(const saved_state_record*other=store->records;other;other=other->next)
		if(!other->payload&&other!=record&&same_app(other,record))bound++;
	if(bound>=CONFD_SAVED_STATE_MAX_APP_BOUND){errno=E2BIG;return -1;}
	return 0;
}

static int store_write(confd_saved_state_store*store){
	ipcbus_value*root=NULL;ipcbus_writer writer;const void*data;size_t size;int r=-1,saved;
	if(!store->path)return 0;
	if(!(root=store_value(store)))return -1;
	ipcbus_writer_init(&writer,NULL,0);
	if(ipcbus_value_write(root,&writer)<0||ipcbus_writer_finish(&writer,&data,&size)<0)goto done;
	if(size>CONFD_SAVED_STATE_MAX_STORE_BYTES){errno=E2BIG;goto done;}
	r=write_atomic(store->path,data,size,true);
done:saved=errno;ipcbus_writer_fini(&writer);ipcbus_value_free(root);errno=saved;return r;
}

static int read_file_data(const char*path,char**data,size_t*size);

static int backup_marker_path(const char*path,char**marker){
	if(!path||!marker){errno=EINVAL;return -1;}
	return asprintf(marker,"%s.pending",path)<0?-1:0;
}

static int backup_pending(const char*path){
	char*marker=NULL;int r;
	if(backup_marker_path(path,&marker)<0)return -1;
	r=access(marker,F_OK);if(r<0&&errno==ENOENT)r=0;else if(r==0)r=1;
	free(marker);return r;
}

static int backup_mark_pending(const char*path){
	char*marker=NULL;int r,saved;
	if(backup_marker_path(path,&marker)<0)return -1;
	if(access(marker,F_OK)==0){free(marker);return 0;}
	r=write_atomic(marker,"pending",7,false);saved=errno;free(marker);errno=saved;return r;
}

static int backup_clear_pending(const char*path){
	char*marker=NULL;int r,saved;
	if(backup_marker_path(path,&marker)<0)return -1;
	r=unlink(marker);saved=errno;free(marker);
	if(r<0&&saved!=ENOENT){errno=saved;return -1;}
	return 0;
}

static int store_refresh_backup(const confd_saved_state_store*store){
	char*backup=NULL,*data=NULL;size_t size=0;int saved;
	if(!store||!store->path)return 0;
	if(getenv("CONFD_SAVED_STATE_FAIL_BACKUP")){errno=EIO;return -1;}
	if(asprintf(&backup,"%s.bak",store->path)<0)return -1;
	if(read_file_data(store->path,&data,&size)<0){saved=errno;free(backup);errno=saved;return -1;}
	if(write_atomic(backup,data,size,false)<0){saved=errno;free(data);free(backup);errno=saved;return -1;}
	free(data);free(backup);
	if(backup_clear_pending(store->path)<0)return -1;
	return 0;
}

static int read_file_data(const char*path,char**data,size_t*size){
	struct stat statbuf;size_t used=0;int fd=-1,saved;char*buffer=NULL;
	if(!data||!size){errno=EINVAL;return -1;}
	if((fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW))<0)return -1;
	if(fstat(fd,&statbuf)<0||!S_ISREG(statbuf.st_mode)||statbuf.st_size<0||
		(uint64_t)statbuf.st_size>CONFD_SAVED_STATE_MAX_STORE_BYTES){errno=E2BIG;goto fail;}
	if(!(buffer=malloc((size_t)statbuf.st_size+1U))){errno=ENOMEM;goto fail;}
	while(used<(size_t)statbuf.st_size){
		ssize_t got=read(fd,buffer+used,(size_t)statbuf.st_size-used);
		if(got<0&&errno==EINTR)continue;
		if(got<=0){errno=got?errno:EIO;goto fail;}
		used+=(size_t)got;
	}
	close(fd);*data=buffer;*size=used;return 0;
fail:saved=errno;if(fd>=0)close(fd);free(buffer);errno=saved;return -1;
}

static int store_parse(confd_saved_state_store*store,const char*data,size_t size){
	ipcbus_value*root=NULL;int saved=-1;
	if(ipcbus_value_check(data,size,NULL)){errno=EINVAL;goto done;}
	root=ipcbus_value_from_view(ipcbus_view_root(data,size,NULL));
	{
		uint64_t version;
		if(!root||ipcbus_value_type(root)!=IPCBUS_TYPE_MAP||!get_uint(root,"version",&version)||version!=1||
			ipcbus_value_type(ipcbus_value_get(root,"records"))!=IPCBUS_TYPE_ARRAY){errno=EINVAL;goto done;}
	}
	for(size_t i=0;i<ipcbus_value_count(ipcbus_value_get(root,"records"));i++){
		saved_state_record*record=record_parse(ipcbus_value_at(ipcbus_value_get(root,"records"),i));
		if(!record){errno=EINVAL;goto done;}
		if(!record->payload){record_free(record);continue;}
		record->next=store->records;store->records=record;
	}
	/* More than the shares allow is kept: a store that did not load would take every state with it. */
	saved=0;
done:
	if(saved<0){saved=errno?:EINVAL;records_free(store->records);store->records=NULL;}
	ipcbus_value_free(root);errno=saved;return saved? -1:0;
}

static int store_load_path(confd_saved_state_store*store,const char*path){
	char*data=NULL;size_t size=0;int r,saved;
	if(access(path,F_OK)<0&&errno==ENOENT)return 1;
	if(read_file_data(path,&data,&size)<0)return -1;
	r=store_parse(store,data,size);saved=errno;free(data);errno=saved;return r;
}

static int store_load(confd_saved_state_store*store){
	char*backup=NULL,*data=NULL;size_t size=0;int r,saved,pending;
	if(!store->path)return 0;
	pending=backup_pending(store->path);if(pending<0)return -1;
	r=store_load_path(store,store->path);
	if(r==0){if(pending)return store_refresh_backup(store);return 0;}
	saved=errno;
	if(pending&&r!=1)return -1;
	if(asprintf(&backup,"%s.bak",store->path)<0)return -1;
	r=store_load_path(store,backup);
	if(r==0){
		if(!read_file_data(backup,&data,&size)){if(write_atomic(store->path,data,size,false)<0){saved=errno;free(data);free(backup);errno=saved;return -1;}free(data);}
		free(backup);return 0;
	}
	if(r==1&&saved==ENOENT){free(backup);if(pending)errno=EIO;return pending?-1:0;}
	free(backup);errno=saved;return -1;
}

int confd_saved_state_init(confd_saved_state_store*store,const char*path){
	if(!store){errno=EINVAL;return -1;}memset(store,0,sizeof(*store));
	if(path&&!(store->path=strdup(path)))return -1;
	if(store->path&&sweep_temporary(store->path)<0){int saved=errno;confd_saved_state_fini(store);errno=saved;return -1;}
	if(store_load(store)<0){int saved=errno;confd_saved_state_fini(store);errno=saved;return -1;}return 0;
}

void confd_saved_state_fini(confd_saved_state_store*store){if(!store)return;records_free(store->records);free(store->path);memset(store,0,sizeof(*store));}

static int authorized(const saved_state_record*record,uint64_t epoch,uint64_t bus,uid_t uid,pid_t tgid){
	if(!record||record->writer_epoch!=epoch){errno=ESTALE;return -1;}
	if(record->writer_bus!=bus||record->writer_uid!=uid||record->writer_tgid!=tgid){errno=EACCES;return -1;}
	return 0;
}

void confd_saved_state_forget(confd_saved_state_store*store,const confd_saved_state_key*key,bool(*gone)(pid_t tgid)){
	saved_state_record*record=record_find(store,key);unsigned kept=0;
	if(!record)return;
	for(unsigned i=0;i<record->fence_count;i++)
		if(record->fences[i].tgid<=0||!gone(record->fences[i].tgid))record->fences[kept++]=record->fences[i];
	record->fence_count=kept;
}

static bool record_abandoned(const saved_state_record*record,bool(*gone)(pid_t tgid)){
	if(record->payload)return false;
	if(record->writer_bus&&(record->writer_tgid<=0||!gone(record->writer_tgid)))return false;
	for(unsigned i=0;i<record->fence_count;i++)
		if(record->fences[i].tgid<=0||!gone(record->fences[i].tgid))return false;
	return true;
}

bool confd_saved_state_reclaim(confd_saved_state_store*store,bool(*gone)(pid_t tgid),confd_saved_state_key*key){
	for(saved_state_record**at=&store->records;*at;at=&(*at)->next){
		saved_state_record*record=*at;
		if(!record_abandoned(record,gone))continue;
		*key=record->key;*at=record->next;record_free(record);
		return true;
	}
	return false;
}

static int saved_state_bind(confd_saved_state_store*store,const confd_saved_state_key*key,int64_t schema,uint64_t generation,uint64_t epoch,uint64_t bus,uid_t uid,pid_t tgid,uint64_t*revision,bool controller){
	saved_state_record*record=record_find(store,key);bool fresh=!record,reset=false,takeover=false;int saved;uint64_t old_epoch,old_writer_epoch,old_bus,old_generation,old_revision,old_save_command;uid_t old_uid;pid_t old_tgid;bool old_armed;int64_t old_schema;ipcbus_value*old_payload;unsigned old_fence_count; saved_state_fence old_fences[CONFD_SAVED_STATE_MAX_FENCES];
	if(schema<=0||!epoch||!bus||!key){errno=EINVAL;return -1;}
	if(!record){if(errno!=ENOENT)return -1;if(!(record=calloc(1,sizeof(*record))))return -1;record->key=*key;record->schema=schema;record->generation=generation;record->runtime_epoch=epoch;
		if(bound_quota_check(store,record)<0){record_free(record);errno=E2BIG;return -1;}
		record->next=store->records;store->records=record;}
	else if(record->schema!=schema||record->generation!=generation)reset=true;
	if(!fresh&&record->writer_bus&&record->writer_bus==bus&&record->writer_uid==uid&&record->writer_tgid==tgid&&
		epoch!=record->writer_epoch&&!controller){errno=ESTALE;return -1;}
	if(!fresh&&fence_contains(record,epoch,bus,uid,tgid)){errno=ESTALE;return -1;}
	if(!fresh&&record->fence_count==CONFD_SAVED_STATE_MAX_FENCES&&
		(!record->writer_bus||record->writer_epoch!=epoch||record->writer_bus!=bus||
		record->writer_uid!=uid||record->writer_tgid!=tgid)){errno=E2BIG;return -1;}
	if(!fresh&&record->writer_bus&&record->writer_epoch==epoch&&
		(record->writer_bus!=bus||record->writer_uid!=uid||record->writer_tgid!=tgid)){errno=ESTALE;return -1;}
	takeover=!fresh&&record->writer_bus&&
		(record->writer_epoch!=epoch||record->writer_bus!=bus||record->writer_uid!=uid||record->writer_tgid!=tgid);
	if(takeover&&record->fence_count==CONFD_SAVED_STATE_MAX_FENCES){errno=E2BIG;return -1;}
	old_schema=record->schema;old_generation=record->generation;old_epoch=record->runtime_epoch;old_writer_epoch=record->writer_epoch;old_bus=record->writer_bus;old_uid=record->writer_uid;old_tgid=record->writer_tgid;old_revision=record->revision;old_save_command=record->save_command;old_armed=record->armed;old_payload=record->payload;old_fence_count=record->fence_count;memcpy(old_fences,record->fences,sizeof(old_fences));
	record->schema=schema;record->generation=generation;
	if(fresh)record->runtime_epoch=epoch;
	else if(takeover){if(record->runtime_epoch==UINT64_MAX){errno=EOVERFLOW;return -1;}record->runtime_epoch++;}
	else if(epoch>record->runtime_epoch)record->runtime_epoch=epoch;
	record->writer_epoch=epoch;record->writer_bus=bus;record->writer_uid=uid;record->writer_tgid=tgid;record->armed=false;
	if(takeover)fence_append(record,old_writer_epoch,old_bus,old_uid,old_tgid);
	if(reset){record->revision=0;record->save_command=0;record->payload=NULL;}
	if(store_write(store)<0){
		saved=errno;
		if(fresh){store->records=record->next;record_free(record);}
		else{
			record->schema=old_schema;record->generation=old_generation;record->runtime_epoch=old_epoch;record->writer_epoch=old_writer_epoch;
			record->writer_bus=old_bus;record->writer_uid=old_uid;record->writer_tgid=old_tgid;
			record->revision=old_revision;record->save_command=old_save_command;record->armed=old_armed;
			record->payload=old_payload;record->fence_count=old_fence_count;memcpy(record->fences,old_fences,sizeof(old_fences));
		}
		errno=saved;return -1;
	}
	if(!fresh&&reset)ipcbus_value_free(old_payload);
	if(revision)*revision=record->revision;
	return 0;
}

int confd_saved_state_bind(confd_saved_state_store*store,const confd_saved_state_key*key,int64_t schema,uint64_t generation,uint64_t epoch,uint64_t bus,uid_t uid,pid_t tgid,uint64_t*revision){
	return saved_state_bind(store,key,schema,generation,epoch,bus,uid,tgid,revision,false);
}

int confd_saved_state_bind_controller(confd_saved_state_store*store,const confd_saved_state_key*key,int64_t schema,uint64_t generation,uint64_t epoch,uint64_t bus,uid_t uid,pid_t tgid,uint64_t*revision){
	return saved_state_bind(store,key,schema,generation,epoch,bus,uid,tgid,revision,true);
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
	if(!record->payload&&store_quota_check(store,record)<0)return -1;
	if(confd_saved_state_validate(payload)<0||value_copy(payload,&copy)<0)return -1;
	if(record->revision==UINT64_MAX){ipcbus_value_free(copy);errno=EOVERFLOW;return -1;}
	old=record->payload;old_revision=record->revision;old_armed=record->armed;record->payload=copy;record->revision++;record->armed=false;
	if(store_write(store)<0){record->payload=old;record->revision=old_revision;record->armed=old_armed;ipcbus_value_free(copy);return -1;}
	ipcbus_value_free(old);if(revision)*revision=record->revision;return 0;
}

static int record_copy_payload(const saved_state_record*record,ipcbus_value**payload){
	if(!payload)return 0;
	*payload=NULL;
	if(record->payload){
		ipcbus_writer writer;ipcbus_writer_init(&writer,NULL,0);
		if(ipcbus_value_write(record->payload,&writer)<0||
			!(*payload=ipcbus_value_from_view(ipcbus_view_root(writer.buf,writer.len,NULL)))){
			ipcbus_writer_fini(&writer);return -1;
		}
		ipcbus_writer_fini(&writer);
	}
	return 0;
}

int confd_saved_state_read(confd_saved_state_store*store,const confd_saved_state_key*key,uint64_t epoch,uint64_t bus,uid_t uid,pid_t tgid,int64_t*schema,uint64_t*generation,uint64_t*revision,ipcbus_value**payload){
	saved_state_record*record=record_find(store,key);if(!record){if(errno==ENOENT){if(schema)*schema=0;if(generation)*generation=0;if(revision)*revision=0;if(payload)*payload=NULL;return 0;}return -1;}
	if(authorized(record,epoch,bus,uid,tgid)<0)return -1;
	if(schema)*schema=record->schema;
	if(generation)*generation=record->generation;
	if(revision)*revision=record->revision;
	return record_copy_payload(record,payload);
}

int confd_saved_state_snapshot(confd_saved_state_store*store,const confd_saved_state_key*key,
	int64_t*schema,uint64_t*generation,uint64_t*revision,ipcbus_value**payload){
	saved_state_record*record=record_find(store,key);
	if(!record){
		if(errno!=ENOENT)return -1;
		if(schema)*schema=0;
		if(generation)*generation=0;
		if(revision)*revision=0;
		if(payload)*payload=NULL;
		return 0;
	}
	if(schema)*schema=record->schema;
	if(generation)*generation=record->generation;
	if(revision)*revision=record->revision;
	return record_copy_payload(record,payload);
}

int confd_saved_state_revoke(confd_saved_state_store*store,const confd_saved_state_key*key,uint64_t epoch,uint64_t bus,uid_t uid,pid_t tgid,uint64_t*revision){
	saved_state_record*record=record_find(store,key);uint64_t old_bus;uid_t old_uid;pid_t old_tgid;bool old_armed;unsigned old_fence_count; saved_state_fence old_fences[CONFD_SAVED_STATE_MAX_FENCES];int saved;
	if(!record||authorized(record,epoch,bus,uid,tgid)<0)return -1;
	if(record->fence_count==CONFD_SAVED_STATE_MAX_FENCES&&!fence_contains(record,epoch,bus,uid,tgid)){errno=E2BIG;return -1;}
	old_bus=record->writer_bus;old_uid=record->writer_uid;old_tgid=record->writer_tgid;old_armed=record->armed;old_fence_count=record->fence_count;memcpy(old_fences,record->fences,sizeof(old_fences));
	fence_append(record,epoch,bus,uid,tgid);
	record->writer_bus=0;record->writer_uid=0;record->writer_tgid=0;record->armed=false;
	if(store_write(store)<0){saved=errno;record->fence_count=old_fence_count;memcpy(record->fences,old_fences,sizeof(old_fences));record->writer_bus=old_bus;record->writer_uid=old_uid;record->writer_tgid=old_tgid;record->armed=old_armed;errno=saved;return -1;}
	if(revision)*revision=record->revision;
	return 0;
}

int confd_saved_state_drop_cas(confd_saved_state_store*store,const confd_saved_state_key*key,uint64_t epoch,uint64_t expected_revision,uint64_t bus,uid_t uid,pid_t tgid){
	saved_state_record**at=&store->records; saved_state_record*record;
	while(*at&&!key_equal(&(*at)->key,key))at=&(*at)->next;
	if(!*at){errno=ENOENT;return -1;}
	record=*at;
	if(uid){
		if(expected_revision!=UINT64_MAX&&record->revision!=expected_revision){errno=EAGAIN;return -1;}
		if(record->writer_epoch==epoch){if(authorized(record,epoch,bus,uid,tgid)<0)return -1;}
		else if(epoch<record->runtime_epoch||fence_contains(record,epoch,bus,uid,tgid)||
			record->key.user!=(uint64_t)uid||record->writer_bus==bus||
			(record->writer_uid==uid&&record->writer_tgid==tgid)){errno=ESTALE;return -1;}
	}
	*at=record->next;
	if(store_write(store)<0){record->next=*at;*at=record;return -1;}
	record_free(record);return 0;
}

int confd_saved_state_drop(confd_saved_state_store*store,const confd_saved_state_key*key,uint64_t epoch,uint64_t bus,uid_t uid,pid_t tgid){
	return confd_saved_state_drop_cas(store,key,epoch,UINT64_MAX,bus,uid,tgid);
}

/* CONFD_ANY_APP_USER takes the states of every user but root. */
int confd_saved_state_drop_app(confd_saved_state_store*store,uid_t user,uint64_t app){
	saved_state_record**at,*removed=NULL;int pending;
	if(!store){errno=EINVAL;return -1;}
	pending=store->path?backup_pending(store->path):0;if(pending<0)return -1;
	at=&store->records;
	while(*at){
		saved_state_record*record=*at;
		if((user==CONFD_ANY_APP_USER?!record->key.user:record->key.user!=user)||
			record->key.app!=app){at=&record->next;continue;}
		*at=record->next;record->next=removed;removed=record;
	}
	if(!removed&&!pending)return 0;
	if(store->path&&backup_mark_pending(store->path)<0){
		while(removed){saved_state_record*next=removed->next;removed->next=store->records;store->records=removed;removed=next;}
		return -1;
	}
	if(store_write(store)<0){
		while(removed){saved_state_record*next=removed->next;removed->next=store->records;store->records=removed;removed=next;}
		return -1;
	}
	if(store_refresh_backup(store)<0){records_free(removed);return -1;}
	records_free(removed);return 0;
}
