// SPDX-License-Identifier: LGPL-3.0-or-later
#include<adb/service.h>
#include<auxinstall/service.h>
#include<arpa/inet.h>
#include<errno.h>
#include<netinet/in.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/capability.h>
#include<sys/prctl.h>
#include<sys/socket.h>
#include<sys/stat.h>
#include<sys/un.h>
#include<unistd.h>

#define ADB_PEER_CAP_LAST 40U

int adb_peer_test_main(int argc,char**argv);

static int serve(int fd, const struct sockaddr_un *address, socklen_t size,
		 unsigned int count, bool report_all, uid_t uid, gid_t gid)
{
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
		int size=report_all||(peer.uid==uid&&peer.gid==gid)?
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

static int serve_tcp_echo(unsigned short port)
{
	struct sockaddr_in address = {
		.sin_family = AF_INET,
		.sin_addr.s_addr = htonl(INADDR_LOOPBACK),
		.sin_port = htons(port),
	};
	static char buffer[4096];
	int listener, client;
	int reuse = 1;

	listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (listener < 0)
		return 1;
	if (setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse,
		       sizeof(reuse)) ||
	    bind(listener, (const struct sockaddr *)&address, sizeof(address)) ||
	    listen(listener, 8))
		return 1;
	puts("ready");
	fflush(stdout);
	for (;;) {
		ssize_t got;

		client = accept(listener, NULL, NULL);
		if (client < 0)
			return 1;
		while ((got = read(client, buffer, sizeof(buffer))) > 0) {
			ssize_t offset = 0;

			while (offset < got) {
				ssize_t written = write(client, buffer + offset,
							got - offset);

				if (written <= 0)
					break;
				offset += written;
			}
			if (offset != got)
				break;
		}
		close(client);
	}
}

int adb_peer_test_main(int argc,char**argv){
	struct sockaddr_un address={.sun_family=AF_UNIX};
	socklen_t size;
	int fd;
	char reply[64];
	ssize_t n;

	if(argc==2&&!strcmp(argv[1],"endpoint")){
		puts("ADB_ENDPOINT=" AUXINSTALL_STATUS_ENDPOINT);
		return 0;
	}
	if(argc==2&&!strcmp(argv[1],"check-ids")){
		uid_t uid,euid,suid;
		gid_t gid,egid,sgid;
		struct __user_cap_header_struct header={
			.version=_LINUX_CAPABILITY_VERSION_3,
			.pid=0,
		};
		struct __user_cap_data_struct caps[2]={0};
		uint64_t permitted,effective,inheritable;
		bool sets_empty=true;
		int nnp=prctl(PR_GET_NO_NEW_PRIVS,0,0,0,0);
		if(capget(&header,caps))return 1;
		permitted=caps[0].permitted|((uint64_t)caps[1].permitted<<32);
		effective=caps[0].effective|((uint64_t)caps[1].effective<<32);
		inheritable=caps[0].inheritable|((uint64_t)caps[1].inheritable<<32);
		for(unsigned int cap=0;cap<=ADB_PEER_CAP_LAST;cap++)
			if(prctl(PR_CAPBSET_READ,cap,0,0,0)!=0||
			   prctl(PR_CAP_AMBIENT,PR_CAP_AMBIENT_IS_SET,cap,0,0)!=0)
				sets_empty=false;
		if(getresuid(&uid,&euid,&suid)||getresgid(&gid,&egid,&sgid)||
			uid!=ADB_SHELL_UID||euid!=uid||suid!=uid||
			gid!=ADB_SHELL_GID||egid!=gid||sgid!=gid||
			getgroups(0,NULL)!=0||setuid(0)!=-1||errno!=EPERM||
			permitted||effective||inheritable||!sets_empty||
			prctl(PR_GET_KEEPCAPS,0,0,0,0)!=0||
			prctl(PR_GET_SECUREBITS,0,0,0,0)!=0||nnp!=1)
			return 1;
		printf("%u %u %d\n",uid,gid,nnp);
		return 0;
	}
	bool root_only = argc == 4 && !strcmp(argv[1], "listen-root");
	bool pathname = argc >= 3 && argv[2][0] == '/';

	if(argc >= 2 && !strcmp(argv[1], "echo-tcp")){
		char *end;
		unsigned long port;

		if(argc != 3 || !(port = strtoul(argv[2], &end, 10)) || *end ||
		   port > 65535)
			return 2;
		return serve_tcp_echo((unsigned short)port);
	}
	if(argc >= 2 && !strcmp(argv[1], "hold-tcp")){
		struct sockaddr_in remote = {
			.sin_family = AF_INET,
			.sin_addr.s_addr = htonl(INADDR_LOOPBACK),
		};
		char *end;
		unsigned long port;

		if(argc != 3 || !(port = strtoul(argv[2], &end, 10)) || *end ||
		   port > 65535)
			return 2;
		remote.sin_port = htons((uint16_t)port);
		fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		if(fd < 0 || connect(fd, (const struct sockaddr *)&remote,
				     sizeof(remote)))
			return 1;
		puts("ready");
		fflush(stdout);
		for(;;)pause();
	}
	if(argc<3||strlen(argv[2])>=sizeof(address.sun_path))return 2;
	if (pathname) {
		memcpy(address.sun_path, argv[2], strlen(argv[2]));
		if (root_only)
			umask(0177);
		size = offsetof(struct sockaddr_un, sun_path) + strlen(argv[2]) + 1;
	} else {
		memcpy(address.sun_path+1,argv[2],strlen(argv[2]));
		size=offsetof(struct sockaddr_un,sun_path)+1+strlen(argv[2]);
	}
	if(!strcmp(argv[1],"other-user")&&(setgid(65534)||setuid(65534)))return 1;
	if(!strcmp(argv[1],"impersonate")&&(setgid(ADB_SHELL_GID)||setuid(ADB_SHELL_UID)))return 1;
	fd=socket(AF_UNIX,SOCK_STREAM,0);
	if(fd<0)return 1;
	if (!strcmp(argv[1], "hold")) {
		if (bind(fd, (const struct sockaddr *)&address, size) ||
		    listen(fd, 1))
			return 1;
		puts("ready");
		fflush(stdout);
		for(;;)pause();
	}
	bool report_all=!strcmp(argv[1],"report");
	if(root_only)
		return serve(fd,&address,size,atoi(argv[3]),false,0,0);
	if(argc==4&&(report_all||!strcmp(argv[1],"listen")||!strcmp(argv[1],"impersonate")))
		return serve(fd,&address,size,atoi(argv[3]),report_all,
			     ADB_SHELL_UID,ADB_SHELL_GID);
	if(connect(fd,(const struct sockaddr*)&address,size))return 1;
	if (!strcmp(argv[1], "connect-peer")) {
		struct ucred peer;
		socklen_t length = sizeof(peer);

		if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &length) ||
		    length != sizeof(peer))
			return 1;
		printf("%u %u\n", peer.uid, peer.gid);
		return 0;
	}
	while((n=read(fd,reply,sizeof(reply)))>0)
		if(write(STDOUT_FILENO,reply,n)!=n)return 1;
	return n<0;
}
