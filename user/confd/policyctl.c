/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <conf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int confctl_policy(int bus,int argc,char **argv)
{
	ipcbus_writer writer;
	ipcbus_result reply={.timeout_ms=30000};
	int fd=-1,result=-1;
	const char *method=NULL;
	const char *object="/system/config/security";
	ipcbus_writer_init(&writer,NULL,0);
	if(argc==2&&!strcmp(argv[0],"mode")){
		if(strcmp(argv[1],"permissive")&&strcmp(argv[1],"enforcing"))goto usage;
		ipcbus_write_string(&writer,argv[1]);
		result=ipcbus_write_property_writer(bus,"/kernel/security","Mode",&writer);
		goto done;
	}
	ipcbus_write_map_begin(&writer);
	if(argc==2&&!strcmp(argv[0],"relabel")){
		if((fd=open(argv[1],O_PATH|O_NOFOLLOW|O_CLOEXEC))<0)goto done;
		ipcbus_write_key(&writer,"fd");ipcbus_write_fd(&writer,fd);
		method="Relabel";object="/kernel/security";
	}else if(argc==3&&!strcmp(argv[0],"install")){
		unsigned char signature[64];
		struct stat st;
		int sig=open(argv[2],O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
		if(sig<0)goto done;
		if(fstat(sig,&st)<0||st.st_size!=64){close(sig);errno=EINVAL;goto done;}
		size_t received=0;
		while(received<sizeof(signature)){
			ssize_t count=read(sig,signature+received,sizeof(signature)-received);
			if(count<0&&errno==EINTR)continue;
			if(count<=0){close(sig);errno=EIO;goto done;}
			received+=count;
		}
		close(sig);
		if((fd=open(argv[1],O_RDONLY|O_CLOEXEC|O_NOFOLLOW))<0)goto done;
		ipcbus_write_key(&writer,"fd");ipcbus_write_fd(&writer,fd);
		ipcbus_write_key(&writer,"signature");ipcbus_write_blob(&writer,signature,sizeof(signature));
		method="Install";
	}else if(argc==3&&!strcmp(argv[0],"set-boolean")){
		if(strcmp(argv[2],"true")&&strcmp(argv[2],"false"))goto usage;
		ipcbus_write_key(&writer,"name");ipcbus_write_string(&writer,argv[1]);
		ipcbus_write_key(&writer,"value");ipcbus_write_bool(&writer,!strcmp(argv[2],"true"));
		method="SetBoolean";
	}else goto usage;
	ipcbus_write_map_end(&writer);
	result=ipcbus_call_method_writer(bus,object,method,&writer,&reply);
	if(result>=0&&reply.status){errno=reply.status<0?-reply.status:EPROTO;result=-1;}
	goto done;
usage:
	fputs("Usage: confctl policy install POLICY SIGNATURE\n"
		"       confctl policy relabel PATH\n"
		"       confctl policy set-boolean NAME true|false\n"
		"       confctl policy mode permissive|enforcing\n",stderr);
	result=2;
done:
	if(result<0)perror("confctl policy");
	ipcbus_result_release(bus,&reply);ipcbus_writer_fini(&writer);
	if(fd>=0)close(fd);
	return result<0?1:result==2?2:0;
}
