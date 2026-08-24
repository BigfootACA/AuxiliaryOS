/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"notification-private.h"
#include<errno.h>
#include<fcntl.h>
#include<string.h>
#include<sys/socket.h>
#include<sys/un.h>
#include<time.h>
#include<unistd.h>

static int notification_clock_now(void*opaque,uint64_t*milliseconds){
	struct timespec time;
	(void)opaque;
	if(!milliseconds){errno=EINVAL;return -1;}
	if(clock_gettime(CLOCK_MONOTONIC,&time)<0)return -1;
	if(time.tv_sec<0||time.tv_nsec<0||time.tv_nsec>=1000000000){errno=EIO;return -1;}
	if((uint64_t)time.tv_sec>UINT64_MAX/1000){errno=EOVERFLOW;return -1;}
	*milliseconds=(uint64_t)time.tv_sec*1000+(uint64_t)time.tv_nsec/1000000;
	return 0;
}

const notification_clock_ops notification_posix_clock={.now_ms=notification_clock_now};

static int notification_address(const char*path,struct sockaddr_un*address){
	if(!path||!path[0]||strlen(path)>=sizeof(address->sun_path)){errno=ENAMETOOLONG;return -1;}
	memset(address,0,sizeof(*address));
	address->sun_family=AF_UNIX;
	memcpy(address->sun_path,path,strlen(path)+1);
	return 0;
}

static int notification_posix_open_server(void*opaque,const char*path){
	struct sockaddr_un address;
	int fd,saved;
	(void)opaque;
	if(notification_address(path,&address)<0)return -1;
	fd=socket(AF_UNIX,SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);
	if(fd<0)return -1;
	if(bind(fd,(const struct sockaddr*)&address,sizeof(address))<0){
		saved=errno;
		(void)close(fd);
		errno=saved;
		return -1;
	}
	if(listen(fd,NOTIFICATION_CLIENT_MAX)<0){
		saved=errno;
		(void)close(fd),(void)unlink(path);
		errno=saved;
		return -1;
	}
	return fd;
}

static int notification_posix_open_client(void*opaque,const char*path){
	struct sockaddr_un address;
	int fd,saved;
	(void)opaque;
	if(notification_address(path,&address)<0)return -1;
	fd=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0);
	if(fd<0)return -1;
	if(connect(fd,(const struct sockaddr*)&address,sizeof(address))<0){
		saved=errno;
		(void)close(fd),errno=saved;
		return -1;
	}
	return fd;
}

static int notification_posix_accept(void*opaque,int fd){
	(void)opaque;
	return accept4(fd,NULL,NULL,SOCK_NONBLOCK|SOCK_CLOEXEC);
}

static ssize_t notification_posix_read(void*opaque,int fd,void*buffer,size_t length){
	(void)opaque;
	return recv(fd,buffer,length,0);
}

static ssize_t notification_posix_write(void*opaque,int fd,const void*buffer,size_t length){
	(void)opaque;
	return send(fd,buffer,length,MSG_NOSIGNAL);
}

static int notification_posix_close(void*opaque,int fd){
	(void)opaque;
	return close(fd);
}

static int notification_posix_wait(
	void*opaque,struct pollfd*fds,nfds_t count,int timeout_ms
){
	(void)opaque;
	return poll(fds,count,timeout_ms);
}

static int notification_posix_remove(void*opaque,const char*path){
	(void)opaque;
	return unlink(path);
}

const notification_transport_ops notification_posix_transport={
	.open_server=notification_posix_open_server,
	.open_client=notification_posix_open_client,
	.accept=notification_posix_accept,
	.read=notification_posix_read,
	.write=notification_posix_write,
	.close=notification_posix_close,
	.wait=notification_posix_wait,
	.remove=notification_posix_remove,
};

static int notification_stream_wait(
	const notification_transport_ops*ops,void*opaque,int fd,short events
){
	struct pollfd descriptor={.fd=fd,.events=events};
	int result;
	do result=ops->wait(opaque,&descriptor,1,-1);while(result<0&&errno==EINTR);
	if(result<=0)return -1;
	if(descriptor.revents&events)return 0;
	if(descriptor.revents&POLLNVAL){errno=EBADF;return -1;}
	if(descriptor.revents&(POLLERR|POLLHUP|POLLRDHUP)){errno=EPIPE;return -1;}
	errno=EIO;
	return -1;
}

static int notification_stream_all(
	const notification_transport_ops*ops,void*opaque,int fd,
	void*buffer,size_t length,bool writing
){
	uint8_t*cursor=buffer;
	size_t transferred=0;
	if(!ops||!ops->read||!ops->write||!ops->wait||fd<0||(!buffer&&length)){
		errno=EINVAL;
		return -1;
	}
	while(transferred<length){
		ssize_t result=writing?
			ops->write(opaque,fd,cursor+transferred,length-transferred):
			ops->read(opaque,fd,cursor+transferred,length-transferred);
		if(result>0){transferred+=(size_t)result;continue;}
		if(result==0){errno=EPIPE;return -1;}
		if(errno==EINTR)continue;
		if(errno==EAGAIN||errno==EWOULDBLOCK){
			if(notification_stream_wait(ops,opaque,fd,writing?POLLOUT:POLLIN)<0)return -1;
			continue;
		}
		return -1;
	}
	return 0;
}

int notification_stream_write_all(
	const notification_transport_ops*ops,void*opaque,int fd,
	const void*buffer,size_t length
){
	return notification_stream_all(ops,opaque,fd,(void*)buffer,length,true);
}

int notification_stream_read_all(
	const notification_transport_ops*ops,void*opaque,int fd,
	void*buffer,size_t length
){
	return notification_stream_all(ops,opaque,fd,buffer,length,false);
}

int notification_client_submit(
	const notification_transport_ops*ops,void*opaque,const char*path,
	const notification_message*message,uint32_t*id
){
	uint8_t frame[NOTIFICATION_FRAME_MAX];
	notification_wire_reply reply;
	size_t length;
	int fd,status,saved=0,result=-1;
	uint32_t reply_id;
	if(!ops||!ops->open_client||!ops->close||
		notification_protocol_encode(message,frame,sizeof(frame),&length)<0)return -1;
	fd=ops->open_client(opaque,path?:NOTIFICATION_SOCKET_DEFAULT);
	if(fd<0)return -1;
	if(notification_stream_write_all(ops,opaque,fd,frame,length)<0||
		notification_stream_read_all(ops,opaque,fd,&reply,sizeof(reply))<0||
		notification_protocol_reply_decode(&reply,&status,&reply_id)<0)saved=errno;
	else if(status)saved=status;
	else{
		if(id)*id=reply_id;
		result=0;
	}
	if(ops->close(opaque,fd)<0&&!saved)saved=errno,result=-1;
	if(saved)errno=saved;
	return result;
}
