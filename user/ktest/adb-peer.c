// SPDX-License-Identifier: LGPL-3.0-or-later
#include<adb/service.h>
#include<errno.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/capability.h>
#include<sys/prctl.h>
#include<sys/socket.h>
#include<sys/un.h>
#include<unistd.h>

int adb_peer_test_main(int argc,char**argv);

static int serve(int fd,const struct sockaddr_un*address,socklen_t size,unsigned int count,bool report_all){
	if(bind(fd,(const struct sockaddr*)address,size)||listen(fd,4))return 1;
	puts("ready");
	fflush(stdout);
	for(unsigned int i=0;i<count;i++){
		struct ucred peer;
		socklen_t length=sizeof(peer);
		char reply[64];
		int client=accept(fd,NULL,NULL);
		if(client<0)return 1;
		if(getsockopt(client,SOL_SOCKET,SO_PEERCRED,&peer,&length)||length!=sizeof(peer)){
			close(client);
			return 1;
		}
		int size=report_all||(peer.uid==ADB_SHELL_UID&&peer.gid==ADB_SHELL_GID)?
			snprintf(reply,sizeof(reply),"%u %u\n",peer.uid,peer.gid):
			snprintf(reply,sizeof(reply),"denied\n");
		ssize_t written=write(client,reply,size);
		close(client);
		if(written!=size)return 1;
	}
	close(fd);
	puts("done");
	return 0;
}

int adb_peer_test_main(int argc,char**argv){
	struct sockaddr_un address={.sun_family=AF_UNIX};
	socklen_t size;
	int fd;
	char reply[64];
	ssize_t n;

	if(argc==2&&!strcmp(argv[1],"check-ids")){
		uid_t uid,euid,suid;
		gid_t gid,egid,sgid;
		int nnp=prctl(PR_GET_NO_NEW_PRIVS,0,0,0,0);
		if(getresuid(&uid,&euid,&suid)||getresgid(&gid,&egid,&sgid)||
			uid!=ADB_SHELL_UID||euid!=uid||suid!=uid||
			gid!=ADB_SHELL_GID||egid!=gid||sgid!=gid||
			getgroups(0,NULL)!=0||setuid(0)!=-1||errno!=EPERM||
			prctl(PR_CAPBSET_READ,CAP_SYS_ADMIN,0,0,0)!=0||nnp!=1)
			return 1;
		printf("%u %u %d\n",uid,gid,nnp);
		return 0;
	}
	if(argc<3||strlen(argv[2])>=sizeof(address.sun_path))return 2;
	memcpy(address.sun_path+1,argv[2],strlen(argv[2]));
	size=offsetof(struct sockaddr_un,sun_path)+1+strlen(argv[2]);
	if(!strcmp(argv[1],"other-user")&&(setgid(65534)||setuid(65534)))return 1;
	if(!strcmp(argv[1],"impersonate")&&(setgid(ADB_SHELL_GID)||setuid(ADB_SHELL_UID)))return 1;
	fd=socket(AF_UNIX,SOCK_STREAM,0);
	if(fd<0)return 1;
	bool report_all=!strcmp(argv[1],"report");
	if(argc==4&&(report_all||!strcmp(argv[1],"listen")||!strcmp(argv[1],"impersonate")))
		return serve(fd,&address,size,atoi(argv[3]),report_all);
	if(connect(fd,(const struct sockaddr*)&address,size))return 1;
	while((n=read(fd,reply,sizeof(reply)))>0)
		if(write(STDOUT_FILENO,reply,n)!=n)return 1;
	return n<0;
}
