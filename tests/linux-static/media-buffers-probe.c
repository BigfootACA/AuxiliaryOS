/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<sys/socket.h>
#include<sys/wait.h>
#include<unistd.h>

static int receive_and_map(int fd,int expected){
	char byte;
	struct iovec iov={.iov_base=&byte,.iov_len=1};
	char control[CMSG_SPACE(sizeof(int))]={0};
	struct msghdr message={
		.msg_iov=&iov,.msg_iovlen=1,
		.msg_control=control,.msg_controllen=sizeof(control),
	};
	if(recvmsg(fd,&message,0)!=1)return 2;
	struct cmsghdr*header=CMSG_FIRSTHDR(&message);
	if(!header||header->cmsg_level!=SOL_SOCKET||
		header->cmsg_type!=SCM_RIGHTS)return 2;
	int buffer;
	memcpy(&buffer,CMSG_DATA(header),sizeof(buffer));
	void*mapped=mmap(NULL,getpagesize(),PROT_READ|PROT_WRITE,MAP_SHARED,buffer,0);
	int result=mapped==MAP_FAILED&&errno==expected?0:1;
	if(mapped!=MAP_FAILED)munmap(mapped,getpagesize());
	close(buffer);
	return result;
}

int main(int argc,char**argv){
	if(argc==4&&!strcmp(argv[1],"recipient"))
		return receive_and_map(atoi(argv[2]),atoi(argv[3]));
	int pair[2];
	if(socketpair(AF_UNIX,SOCK_STREAM,0,pair))return 2;
	pid_t child=fork();
	if(child<0)return 2;
	if(!child){
		char socket_arg[32],expected_arg[32];
		snprintf(socket_arg,sizeof(socket_arg),"%d",pair[1]);
		snprintf(expected_arg,sizeof(expected_arg),"%d",
			argc==2?atoi(argv[1]):EACCES);
		close(pair[0]);
		execl(argv[0],argv[0],"recipient",socket_arg,expected_arg,(char*)NULL);
		_exit(2);
	}
	close(pair[1]);
	char byte='x';
	struct iovec iov={.iov_base=&byte,.iov_len=1};
	char control[CMSG_SPACE(sizeof(int))]={0};
	struct msghdr message={
		.msg_iov=&iov,.msg_iovlen=1,
		.msg_control=control,.msg_controllen=sizeof(control),
	};
	struct cmsghdr*header=CMSG_FIRSTHDR(&message);
	header->cmsg_len=CMSG_LEN(sizeof(int));
	header->cmsg_level=SOL_SOCKET;
	header->cmsg_type=SCM_RIGHTS;
	int buffer=0;
	memcpy(CMSG_DATA(header),&buffer,sizeof(buffer));
	int result=sendmsg(pair[0],&message,0)==1?0:2;
	close(pair[0]);
	int status=-1;
	if(waitpid(child,&status,0)!=child||!WIFEXITED(status)||
		WEXITSTATUS(status))result=1;
	dprintf(2,"Linux media buffer probe: %u passed, %u failed\n",
		result?0U:1U,result?1U:0U);
	return result;
}
