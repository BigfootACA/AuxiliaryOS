/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"secret-crypto.h"
#include<errno.h>
#include<stdint.h>
#include<linux/if_alg.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<unistd.h>

int confd_secret_crypt(bool encrypt,const unsigned char key[32],const unsigned char header[32],
	const void*input,size_t size,void*output){
	struct sockaddr_alg address={.salg_family=AF_ALG,.salg_type="aead",.salg_name="gcm(aes)"};
	union{struct cmsghdr align;unsigned char bytes[CMSG_SPACE(4)+CMSG_SPACE(16)+CMSG_SPACE(4)];}control={0};
	struct iovec iov[2]={{.iov_base=(void*)header,.iov_len=32},{.iov_base=(void*)input,.iov_len=size}};
	struct msghdr message={.msg_iov=iov,.msg_iovlen=2,.msg_control=control.bytes,.msg_controllen=sizeof(control.bytes)};
	struct cmsghdr*c=CMSG_FIRSTHDR(&message);
	uint32_t operation=encrypt?ALG_OP_ENCRYPT:ALG_OP_DECRYPT,associated=32,ivlen=12;
	size_t length=encrypt?size+16:size-16;
	unsigned char*reply=NULL;
	int fd=-1,op=-1,r=-1,saved;
	if((!encrypt&&size<16)||size>SECRET_MAX_STORE+16){errno=EINVAL;return -1;}
	if((fd=socket(AF_ALG,SOCK_SEQPACKET|SOCK_CLOEXEC,0))<0)goto done;
	if(bind(fd,(struct sockaddr*)&address,sizeof(address))<0||
		setsockopt(fd,SOL_ALG,ALG_SET_KEY,key,32)<0||
		setsockopt(fd,SOL_ALG,ALG_SET_AEAD_AUTHSIZE,NULL,16)<0||
		(op=accept4(fd,NULL,NULL,SOCK_CLOEXEC))<0)goto done;
	c->cmsg_level=SOL_ALG;c->cmsg_type=ALG_SET_OP;c->cmsg_len=CMSG_LEN(4);memcpy(CMSG_DATA(c),&operation,4);
	c=CMSG_NXTHDR(&message,c);
	c->cmsg_level=SOL_ALG;c->cmsg_type=ALG_SET_IV;c->cmsg_len=CMSG_LEN(16);
	memcpy(CMSG_DATA(c),&ivlen,4);memcpy(CMSG_DATA(c)+4,header+12,12);
	c=CMSG_NXTHDR(&message,c);
	c->cmsg_level=SOL_ALG;c->cmsg_type=ALG_SET_AEAD_ASSOCLEN;c->cmsg_len=CMSG_LEN(4);memcpy(CMSG_DATA(c),&associated,4);
	if(!(reply=malloc(32+length)))goto done;
	if(sendmsg(op,&message,0)!=(ssize_t)(32+size)){if(!errno)errno=EIO;goto done;}
	if(recv(op,reply,32+length,0)!=(ssize_t)(32+length)){if(!errno)errno=EBADMSG;goto done;}
	memcpy(output,reply+32,length);r=0;
done:
	saved=errno;
	if(reply){explicit_bzero(reply,32+length);free(reply);}
	if(op>=0)close(op);
	if(fd>=0)close(fd);
	errno=saved;return r;
}
