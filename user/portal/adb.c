/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"portal.h"
#include<conf.h>
#include<errno.h>
#include<fcntl.h>
#include<mbedtls/base64.h>
#include<mbedtls/md5.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

int portal_adb_fingerprint(const char*key,char*text,size_t size){
	unsigned char decoded[524],digest[16];
	size_t length;
	if(strlen(key)<700||size<48||mbedtls_base64_decode(decoded,sizeof(decoded),&length,
		(const unsigned char*)key,700)||length!=sizeof(decoded)||decoded[0]!=64||
		decoded[1]||decoded[2]||decoded[3]||mbedtls_md5(decoded,length,digest)){
		errno=EINVAL;return -1;
	}
	for(unsigned i=0;i<16;i++)snprintf(text+i*3,size-i*3,i==15?"%02X":"%02X:",digest[i]);
	return 0;
}

static int transfer(int fd,const void*data,size_t size){
	const char*p=data;
	while(size){
		ssize_t n=write(fd,p,size);
		if(n<0&&errno==EINTR)continue;
		if(n<=0){if(!n)errno=EIO;return -1;}
		p+=n;size-=n;
	}
	return 0;
}

int portal_adb_remember(const char*directory,const char*key){
	char fingerprint[48],temp[64];
	char*keys=NULL;
	struct stat st;
	int dir=-1,fd=-1,out=-1,r=-1,saved;
	size_t size=0,used=0;
	if(portal_adb_fingerprint(key,fingerprint,sizeof(fingerprint))<0)return -1;
	if((dir=open(directory,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0)return -1;
	if(fstat(dir,&st)<0||st.st_uid||(st.st_mode&0022)){errno=EACCES;goto done;}
	fd=openat(dir,"adb_keys",O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
	if(fd<0&&errno!=ENOENT)goto done;
	if(fd>=0){
		if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)||st.st_uid||(st.st_mode&0022)||
			st.st_size<0||st.st_size>32768-701){errno=EACCES;goto done;}
		size=st.st_size;
		if(!(keys=malloc(size+1)))goto done;
		while(used<size){
			ssize_t n=read(fd,keys+used,size-used);
			if(n<0&&errno==EINTR)continue;
			if(n<=0){if(!n)errno=EIO;goto done;}used+=n;
		}
		keys[size]=0;
		for(size_t at=0;at+700<=size;){
			if(!memcmp(keys+at,key,700)&&(at+700==size||keys[at+700]==' '||
				keys[at+700]=='\t'||keys[at+700]=='\n')){r=0;goto done;}
			char*end=memchr(keys+at,'\n',size-at);if(!end)break;at=end-keys+1;
		}
	}
	snprintf(temp,sizeof(temp),".adb_keys.%d",getpid());
	if((out=openat(dir,temp,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600))<0)goto done;
	if(transfer(out,keys,size)<0||(size&&keys[size-1]!='\n'&&transfer(out,"\n",1)<0)||
		transfer(out,key,700)<0||transfer(out,"\n",1)<0||fsync(out)<0||
		renameat(dir,temp,dir,"adb_keys")<0)goto done;
	r=fsync(dir);
done:
	saved=errno;
	if(out>=0){close(out);unlinkat(dir,temp,0);}
	if(fd>=0)close(fd);
	if(dir>=0)close(dir);
	free(keys);errno=saved;return r;
}

static int trust_path(const char*key,const char*prefix,char*path,size_t size){
	char fingerprint[48];
	if(portal_adb_fingerprint(key,fingerprint,sizeof(fingerprint))<0)return -1;
	size_t at=snprintf(path,size,"%s",prefix);
	if(at+33>size){errno=ENAMETOOLONG;return -1;}
	for(size_t i=0;fingerprint[i];i++)if(fingerprint[i]!=':')path[at++]=fingerprint[i];
	path[at]=0;
	return 0;
}

int portal_adb_trust(int bus,const char*key,bool save){
	char path[64],pending[64],line[701];
	conf_secret_buffer secret={0};
	if(trust_path(key,"/system/adb/hosts/",path,sizeof(path))<0||
		trust_path(key,"/system/adb/pending/",pending,sizeof(pending))<0)return -1;
	memcpy(line,key,700);line[700]='\n';
	if(save)return conf_secret_set(bus,path,CONF_SECRET_OPAQUE,line,sizeof(line));
	if(conf_secret_get(bus,pending,&secret)==0){
		conf_secret_free(&secret);errno=EAGAIN;return -1;
	}
	if(errno!=ENOENT)return -1;
	if(conf_secret_get(bus,path,&secret)<0)return -1;
	bool match=secret.size==sizeof(line)&&!memcmp(secret.data,line,sizeof(line));
	conf_secret_free(&secret);
	if(!match){errno=EACCES;return -1;}
	return 0;
}

static int read_pending(portal*s,uint32_t port,ipcbus_result*reply){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"port");ipcbus_write_int(&w,port);
	ipcbus_write_map_end(&w);
	int error=w.error;
	if(!error){
		if(ipcbus_call_method_writer(s->backend,PORTAL_ADB_PATH,"Pending",&w,reply)<0)
			error=errno;
		else if(reply->status<0)error=-reply->status;
	}
	ipcbus_writer_fini(&w);
	if(error){errno=error;return -1;}
	return 0;
}

int portal_adb_answer_to(portal*s,const portal_item*item,unsigned choice,bool remember,const char*backend){
	ipcbus_writer w;
	ipcbus_result reply={0};
	char path[64],pending[64],line[701];
	bool journal=false,known=false;
	int r,error=0;
	if(choice&&remember){
		known=portal_adb_trust(s->backend,item->key,false)==0;
		if(!known&&errno!=ENOENT&&errno!=EAGAIN)error=errno;
		if(!known&&!error){
			if(trust_path(item->key,"/system/adb/hosts/",path,sizeof(path))<0||
				trust_path(item->key,"/system/adb/pending/",pending,sizeof(pending))<0)error=errno;
			else{
				memcpy(line,item->key,700);line[700]='\n';
				if(conf_secret_set(s->backend,pending,CONF_SECRET_OPAQUE,line,sizeof(line))<0)error=errno;
				else{
					journal=true;
					if(portal_adb_trust(s->backend,item->key,true)<0)error=errno;
				}
			}
		}
		if(error)choice=0;
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"port");ipcbus_write_int(&w,item->adb_port);
	ipcbus_write_key(&w,"id");ipcbus_write_int(&w,item->adb_id);
	ipcbus_write_key(&w,"allow");ipcbus_write_bool(&w,choice!=0);
	ipcbus_write_map_end(&w);
	r=ipcbus_call_method_writer(s->backend,backend,"Authorize",&w,&reply);
	if(!r){
		int status=reply.status;
		ipcbus_result_release(s->backend,&reply);
		if(status<0){errno=-status;r=-1;}
	}
	ipcbus_writer_fini(&w);
	if(r<0||error||!choice){
		int saved=error?:errno;
		if(journal&&(conf_secret_delete(s->backend,path)==0||errno==ENOENT))
			(void)conf_secret_delete(s->backend,pending);
		if(error||r<0){errno=saved;return -1;}
		return 0;
	}
	if(journal&&conf_secret_delete(s->backend,pending)<0)return 0;
	if(remember&&(mkdir("/etc/adb",0700)==0||errno==EEXIST))
		(void)portal_adb_remember("/etc/adb",item->key);
	return remember?1:0;
}

int portal_adb_answer(portal*s,const portal_item*item,unsigned choice,bool remember){
	return portal_adb_answer_to(s,item,choice,remember,PORTAL_ADB_PATH);
}

static void pending(portal*s,uint32_t port){
	ipcbus_result reply={0};
	int64_t id,remaining=60000;
	const char*key;
	char fingerprint[48];
	if(read_pending(s,port,&reply)<0)goto done;
	if(reply.status||!ipcbus_view_int(ipcbus_view_get(reply.value,"id"),&id)||id<=0)goto done;
	ipcbus_view lifetime=ipcbus_view_get(reply.value,"remaining");
	if(lifetime.at&&(!ipcbus_view_int(lifetime,&remaining)||remaining<=0||remaining>60000))goto done;
	for(size_t i=0;i<s->count;i++)if(s->items[i].adb_id==(uint64_t)id&&
		s->items[i].adb_port==port)goto done;
	key=ipcbus_view_string(ipcbus_view_get(reply.value,"key"),NULL);
	if(!key||strlen(key)>1024||portal_adb_fingerprint(key,fingerprint,sizeof(fingerprint))<0||
		s->count==PORTAL_QUEUE_MAX)goto done;
	portal_item*item=&s->items[s->count++];
	memset(item,0,sizeof(*item));
	item->id=++s->next_id;item->adb_id=id;item->deadline=portal_now()+remaining;
	item->adb_port=port;
	snprintf(item->key,sizeof(item->key),"%s",key);
	if(portal_adb_trust(s->backend,key,false)==0){
		(void)portal_adb_answer(s,item,1,false);s->count--;goto done;
	}
	item->request=(portal_request){.kind="adb",.title="Allow USB debugging?",
		.requester="USB debugging",.icon="terminal",.count=2,.timeout=60000,
		.remember=true,.choices={"Deny","Allow"}};
	const char*transport=ipcbus_view_string(ipcbus_view_get(reply.value,"transport"),NULL);
	if(transport&&!strcmp(transport,"tcp")){
		strcpy(item->request.title,"Allow network debugging?");
		strcpy(item->request.requester,"Network debugging");
	}
	snprintf(item->request.body,sizeof(item->request.body),"Computer RSA key fingerprint:\n%s",fingerprint);
	int storage_error=0;
	if(conf_secret_status(s->backend,&storage_error)<0||storage_error){
		item->request.remember=false;
		strcat(item->request.body,"\nTrusted-key storage is locked. Allow applies to this connection.");
	}
	portal_announce(s,item,"new");
done:
	ipcbus_result_release(s->backend,&reply);
}

int portal_adb_refresh(portal*s){
	ipcbus_result ports={0};
	for(size_t i=s->count;i>0;i--){
		portal_item*item=&s->items[i-1];
		ipcbus_result reply={0};
		int64_t id=0;
		if(!item->adb_port)continue;
		int r=read_pending(s,item->adb_port,&reply);
		int error=r<0?errno:0;
		if(!error)
			ipcbus_view_int(ipcbus_view_get(reply.value,"id"),&id);
		ipcbus_result_release(s->backend,&reply);
		if((!error||error==ENOENT)&&(uint64_t)id!=item->adb_id){
			item->adb_port=0;
			portal_finish(s,i-1,0,false,"disconnected");
		}
	}
	if(ipcbus_call_method(s->backend,PORTAL_ADB_PATH,"Ports",NULL,&ports)<0)return -1;
	int status=ports.status;
	for(size_t i=0;!status&&i<ipcbus_view_count(ports.value);i++){
		int64_t port;
		if(ipcbus_view_int(ipcbus_view_at(ports.value,i),&port)&&port>0&&port<=UINT32_MAX)
			pending(s,port);
	}
	ipcbus_result_release(s->backend,&ports);
	if(status<0){errno=-status;return -1;}
	return 0;
}
