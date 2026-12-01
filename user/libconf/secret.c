/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<conf.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<sys/prctl.h>
#include<sys/resource.h>

typedef struct secret_request{
	ipcbus_writer writer;
	uint64_t bytes[(CONF_SECRET_MAX+2048)/8];
}secret_request;

static secret_request*begin(const char*path){
	struct rlimit limit={0};
	if(setrlimit(RLIMIT_CORE,&limit)<0||prctl(PR_SET_DUMPABLE,0UL,0UL,0UL,0UL)<0)return NULL;
	secret_request*q=calloc(1,sizeof(*q));
	if(!q)return NULL;
	ipcbus_writer_init(&q->writer,q->bytes,sizeof(q->bytes));
	ipcbus_write_map_begin(&q->writer);
	if(path){ipcbus_write_key(&q->writer,"path");ipcbus_write_string(&q->writer,path);}
	return q;
}

static int send_request(int bus,const char*method,secret_request*q,conf_secret_buffer*out,
	bool*match,int*error,ipcbus_value**list
){
	ipcbus_result reply={.timeout_ms=30000};
	int r,saved;
	ipcbus_write_map_end(&q->writer);
	r=ipcbus_call_method_writer(bus,CONF_SECRET_BUS_PATH,method,&q->writer,&reply);
	saved=errno;
	if(r>=0){
		if(reply.status<0)r=-1,saved=-reply.status;
		else if(out){
			size_t size=0;
			const void*p=ipcbus_view_blob(reply.value,&size);
			if(!p||size>CONF_SECRET_MAX)r=-1,saved=EPROTO;
			else if(!(out->data=malloc(size?:1)))r=-1,saved=ENOMEM;
			else{memcpy(out->data,p,size);out->size=size;}
		}else if(match&&!ipcbus_view_bool(reply.value,match))r=-1,saved=EPROTO;
		else if(list&&!(*list=ipcbus_value_from_view(reply.value)))r=-1,saved=errno;
		else if(error){
			int64_t value;
			if(!ipcbus_view_int(reply.value,&value)||value<0||value>4095)r=-1,saved=EPROTO;
			else *error=value;
		}
		ipcbus_result_release(bus,&reply);
		/* Release pool replies now rather than leaving them in a quiet bus. */
		(void)ipcbus_poll(bus,0);
	}
	ipcbus_writer_fini(&q->writer);explicit_bzero(q,sizeof(*q));free(q);
	explicit_bzero(&reply,sizeof(reply));errno=saved;return r<0?-1:0;
}

void conf_secret_free(conf_secret_buffer*buffer){
	if(!buffer)return;
	if(buffer->data){explicit_bzero(buffer->data,buffer->size);free(buffer->data);}
	*buffer=(conf_secret_buffer){0};
}

int conf_secret_open(int bus,const char*file,const char*key,bool create){
	secret_request*q;
	if(!file||!key){errno=EINVAL;return -1;}
	if(!(q=begin(file)))return -1;
	ipcbus_write_key(&q->writer,"key");ipcbus_write_string(&q->writer,key);
	return send_request(bus,create?"Initialize":"Open",q,NULL,NULL,NULL,NULL);
}

static int open_request(int bus,const char*method,const char*file,const char*key,
	bool volatile_store){
	secret_request*q;
	if(!file||!key){
		errno=EINVAL;
		return -1;
	}
	if(!(q=begin(file)))return -1;
	ipcbus_write_key(&q->writer,"key");
	ipcbus_write_string(&q->writer,key);
	if(volatile_store){
		ipcbus_write_key(&q->writer,"volatile");
		ipcbus_write_bool(&q->writer,true);
	}
	return send_request(bus,method,q,NULL,NULL,NULL,NULL);
}

int conf_secret_open_volatile(int bus,const char*file,const char*key,bool create){
	return open_request(bus,create?"Initialize":"Open",file,key,true);
}

int conf_secret_migrate(int bus,const char*file,const char*key,bool create){
	return open_request(bus,create?"MigrateInitialize":"Migrate",file,key,false);
}

int conf_secret_lock(int bus){
	secret_request*q=begin(NULL);
	return q?send_request(bus,"Lock",q,NULL,NULL,NULL,NULL):-1;
}

int conf_secret_status(int bus,int*error){
	secret_request*q;
	if(!error){errno=EINVAL;return -1;}
	if(!(q=begin(NULL)))return -1;
	return send_request(bus,"Status",q,NULL,NULL,error,NULL);
}

int conf_secret_migration_pending(int bus,bool*pending){
	secret_request*q;
	if(!pending){errno=EINVAL;return -1;}
	*pending=false;
	if(!(q=begin(NULL)))return -1;
	return send_request(bus,"MigrationPending",q,NULL,pending,NULL,NULL);
}

int conf_secret_set(int bus,const char*path,int kind,const void*data,size_t size){
	secret_request*q;
	if(!path||(!data&&size)||size>CONF_SECRET_MAX){errno=EINVAL;return -1;}
	if(!(q=begin(path)))return -1;
	ipcbus_write_key(&q->writer,"kind");ipcbus_write_int(&q->writer,kind);
	ipcbus_write_key(&q->writer,"value");ipcbus_write_blob(&q->writer,data,size);
	return send_request(bus,"Set",q,NULL,NULL,NULL,NULL);
}

int conf_secret_get(int bus,const char*path,conf_secret_buffer*out){
	secret_request*q;
	if(!path||!out){errno=EINVAL;return -1;}
	*out=(conf_secret_buffer){0};
	if(!(q=begin(path)))return -1;
	return send_request(bus,"Get",q,out,NULL,NULL,NULL);
}

int conf_secret_list(int bus,const char*path,ipcbus_value**value){
	secret_request*q;
	if(!path||!value){errno=EINVAL;return -1;}
	*value=NULL;
	if(!(q=begin(path)))return -1;
	return send_request(bus,"List",q,NULL,NULL,NULL,value);
}

int conf_secret_delete(int bus,const char*path){
	secret_request*q;
	if(!path){errno=EINVAL;return -1;}
	if(!(q=begin(path)))return -1;
	return send_request(bus,"Delete",q,NULL,NULL,NULL,NULL);
}

int conf_secret_access(int bus,const char*path,uid_t uid,gid_t gid,mode_t mode,const uid_t*readers,size_t count){
	secret_request*q;
	if(!path||count>CONF_SECRET_READERS||(count&&!readers)){errno=EINVAL;return -1;}
	if(!(q=begin(path)))return -1;
	ipcbus_write_key(&q->writer,"uid");ipcbus_write_int(&q->writer,uid);
	ipcbus_write_key(&q->writer,"gid");ipcbus_write_int(&q->writer,gid);
	ipcbus_write_key(&q->writer,"mode");ipcbus_write_int(&q->writer,mode);
	ipcbus_write_key(&q->writer,"readers");ipcbus_write_array_begin(&q->writer);
	for(size_t i=0;i<count;i++)ipcbus_write_int(&q->writer,readers[i]);
	ipcbus_write_array_end(&q->writer);
	return send_request(bus,"SetAccess",q,NULL,NULL,NULL,NULL);
}

int conf_secret_verify(int bus,const char*path,const char*tag,
	const char*password,bool*match){
	secret_request*q;
	size_t size;
	if(!path||!tag||!*tag||strnlen(tag,CONF_SECRET_TAG_MAX)>=CONF_SECRET_TAG_MAX||
		!password||!match||(size=strnlen(password,257))>256){errno=EINVAL;return -1;}
	*match=false;
	if(!(q=begin(path)))return -1;
	ipcbus_write_key(&q->writer,"tag");ipcbus_write_string(&q->writer,tag);
	ipcbus_write_key(&q->writer,"value");ipcbus_write_blob(&q->writer,password,size);
	return send_request(bus,"Verify",q,NULL,match,NULL,NULL);
}

int conf_secret_import_pin(int bus,const char*hash){
	secret_request*q;
	if(!hash||strlen(hash)!=8||strspn(hash,"0123456789abcdef")!=8){errno=EINVAL;return -1;}
	if(!(q=begin("/desktop/lock-pin")))return -1;
	ipcbus_write_key(&q->writer,"value");ipcbus_write_blob(&q->writer,hash,8);
	return send_request(bus,"ImportPin",q,NULL,NULL,NULL,NULL);
}
