/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"sshd.h"
#include<linux/if_alg.h>
#include<string.h>
#include<sys/socket.h>
#include<unistd.h>

int ssh_hash(const void*data,size_t size,uint8_t*out,bool wide){
	struct sockaddr_alg address={.salg_family=AF_ALG};
	int fd=-1,op=-1,r=-1;
	strcpy((char*)address.salg_type,"hash");
	strcpy((char*)address.salg_name,wide?"sha512":"sha256");
	if((fd=socket(AF_ALG,SOCK_SEQPACKET|SOCK_CLOEXEC,0))<0||
		bind(fd,(void*)&address,sizeof(address))<0||(op=accept4(fd,NULL,NULL,SOCK_CLOEXEC))<0)goto done;
	if(send(op,data,size,0)!=(ssize_t)size||ssh_io(op,out,wide?64:32,false))goto done;
	r=0;
done:
	if(op>=0)close(op);
	if(fd>=0)close(fd);
	return r;
}
