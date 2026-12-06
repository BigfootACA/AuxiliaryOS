/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "confd.h"
#include "policy.h"
#include "secret-crypto.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/statfs.h>
#include <fs-magic.h>
#include <unistd.h>

#define POLICY_LIMIT (16U*1024*1024)
#define POLICY_BUS "/system/config/security"
static char policy_path[CONF_PATH_MAX+32];

static int read_at(int fd,void *data,size_t size,off_t offset)
{
	unsigned char *at=data;
	while(size){
		ssize_t count=pread(fd,at,size,offset);
		if(count<0&&errno==EINTR)continue;
		if(count<=0){if(!count)errno=EIO;return -1;}
		at+=count;size-=count;offset+=count;
	}
	return 0;
}

static int verify(const void *data,size_t size,const unsigned char signature[64])
{
	unsigned char key[32],extra;
	int fd=open("/kifs/etc/security/policy.pub",O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
	if(fd<0){errno=ENOKEY;return -1;}
	struct statfs fs;
	if(fstatfs(fd,&fs)<0||fs.f_type!=KIFS_SUPER_MAGIC){close(fd);errno=EACCES;return -1;}
	int result=read_at(fd,key,sizeof(key),0);
	if(!result&&pread(fd,&extra,1,32)!=0){errno=EBADMSG;result=-1;}
	int saved=errno;
	close(fd);
	if(result<0){errno=saved;return -1;}
	int error=confd_policy_signature(data,size,signature,key);
	if(error){errno=error;return -1;}
	return 0;
}

static int kernel_policy(int bus,const char *method,int fd,const unsigned char digest[32])
{
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=30000};
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"fd");ipcbus_write_fd(&writer,fd);
	ipcbus_write_key(&writer,"digest");ipcbus_write_blob(&writer,digest,32);
	ipcbus_write_map_end(&writer);
	int result=ipcbus_call_method_writer(bus,"/kernel/security",method,&writer,&reply);
	if(result>=0&&reply.status){errno=reply.status<0?-reply.status:EPROTO;result=-1;}
	int saved=errno;
	ipcbus_result_release(bus,&reply);ipcbus_writer_fini(&writer);
	errno=saved;return result<0?-1:0;
}

static int policy_file(const void *data,size_t size)
{
	/* The signed header digest binds the kernel's copy to these bytes. */
	int fd=memfd_create("confd-policy",MFD_CLOEXEC|MFD_ALLOW_SEALING|MFD_NOEXEC_SEAL),saved;
	if(fd<0)return -1;
	const unsigned char *at=data;
	size_t left=size;
	while(left){
		ssize_t count=write(fd,at,left);
		if(count<0&&errno==EINTR)continue;
		if(count<=0){if(!count)errno=EIO;goto fail;}
		at+=count;left-=count;
	}
	if(fcntl(fd,F_ADD_SEALS,F_SEAL_GROW|F_SEAL_SHRINK|F_SEAL_SEAL)<0)goto fail;
	return fd;
fail:
	saved=errno;close(fd);errno=saved;return -1;
}

static int32_t install_method(int bus,ipcbus_call *call,const ipcbus_message *message,void *private)
{
	(void)private;
	if(ipcbus_call_authorized(call)<0)return -errno;
	size_t signature_size;
	const unsigned char *signature=ipcbus_view_blob(ipcbus_view_get(message->value,"signature"),&signature_size);
	int input=ipcbus_view_fd(ipcbus_view_get(message->value,"fd"));
	struct stat st;
	if(!signature||signature_size!=64||input<0)return -EINVAL;
	if(fstat(input,&st)<0)return -errno;
	if(!S_ISREG(st.st_mode)||st.st_size<80||(uint64_t)st.st_size>POLICY_LIMIT)return -E2BIG;
	size_t size=st.st_size;
	unsigned char *record=malloc(size+64),*old=NULL;
	size_t old_size=0;
	if(!record)return -ENOMEM;
	memcpy(record,signature,64);
	int fd=-1,result=-1,saved;
	bool persisted=false;
	const char *stage="read";
	if(read_at(input,record+64,size,0)<0)goto done;
	stage="signature";
	if(verify(record+64,size,record)<0)goto done;
	stage="snapshot";
	if((fd=policy_file(record+64,size))<0)goto done;
	stage="validation";
	if(kernel_policy(bus,"Validate",fd,record+96)<0)goto done;
	stage="authorization";
	if(ipcbus_call_authorized(call)<0)goto done;
	stage="storage";
	if(confd_private_read(policy_path,POLICY_LIMIT+64,(void**)&old,&old_size)<0&&errno!=ENOENT)goto done;
	persisted=true;
	if(confd_secret_write(policy_path,record,size+64,false)<0)goto done;
	stage="publication";
	if(kernel_policy(bus,"Load",fd,record+96)<0)goto done;
	result=0;
done:
	saved=errno;
	if(result<0)fprintf(stderr,"confd: policy %s: %s\n",stage,strerror(saved));
	if(result<0&&persisted){
		int rollback=old?confd_secret_write(policy_path,old,old_size,false):confd_private_remove(policy_path);
		if(rollback<0)fprintf(stderr,"confd: cannot restore previous policy store: %s\n",strerror(errno));
	}
	if(fd>=0)close(fd);
	free(old);free(record);
	return result<0?-saved:0;
}

static int32_t boolean_method(int bus,ipcbus_call *call,const ipcbus_message *message,void *private)
{
	(void)private;
	if(ipcbus_call_authorized(call)<0)return -errno;
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	int result=ipcbus_write_view(&writer,message->value);
	ipcbus_result reply={.timeout_ms=30000};
	if(!result)result=ipcbus_call_method_writer(bus,"/kernel/security","SetBoolean",&writer,&reply);
	int error=result<0?errno:reply.status<0?-reply.status:reply.status?EPROTO:0;
	ipcbus_result_release(bus,&reply);ipcbus_writer_fini(&writer);
	return -error;
}

int confd_policy_restore(int bus,const char *directory)
{
	int length=snprintf(policy_path,sizeof(policy_path),"%s/mac-policy",directory);
	if(length<0||(size_t)length>=sizeof(policy_path)){errno=ENAMETOOLONG;return -1;}
	unsigned char *record=NULL;
	size_t size=0;
	if(confd_private_read(policy_path,POLICY_LIMIT+64,(void**)&record,&size)<0)return errno==ENOENT?0:-1;
	int fd=-1,result=-1,saved;
	if(size<64+80){errno=EBADMSG;goto done;}
	if(verify(record+64,size-64,record)<0||(fd=policy_file(record+64,size-64))<0)goto done;
	result=kernel_policy(bus,"Load",fd,record+96);
	if(result<0&&errno==ESTALE)result=0;
done:
	saved=errno;if(fd>=0)close(fd);free(record);errno=saved;return result;
}

int confd_policy_register(int bus,const char *directory)
{
	if(confd_policy_restore(bus,directory)<0)return -1;
	int handle=ipcbus_create_method(bus,POLICY_BUS,"Install",install_method,NULL);
	if(handle<0||ipcbus_chmod(handle,0500)<0)return -1;
	handle=ipcbus_create_method(bus,POLICY_BUS,"SetBoolean",boolean_method,NULL);
	return handle<0||ipcbus_chmod(handle,0500)<0?-1:0;
}
