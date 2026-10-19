/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/image-client.h>
#include<errno.h>
#include<poll.h>
#include<stdbool.h>
#include<string.h>
#include<unistd.h>
#include<sys/shm.h>
#include<sys/socket.h>
#include<sys/un.h>

/* imaged decodes inline; a large photograph may take this long. */
#define GUI_IMAGE_CLIENT_TIMEOUT_MS 5000

static int gui_image_client_wait(int fd,short events){
	struct pollfd p={.fd=fd,.events=events};
	int ready;
	do ready=poll(&p,1,GUI_IMAGE_CLIENT_TIMEOUT_MS);
	while(ready<0&&errno==EINTR);
	if(ready==0){errno=ETIMEDOUT;return -1;}
	return ready<0?-1:0;
}

static int gui_image_client_transfer(int fd,void*buffer,size_t size,bool sending){
	uint8_t*bytes=buffer;
	size_t done=0;
	while(done<size){
		ssize_t got;
		if(gui_image_client_wait(fd,sending?POLLOUT:POLLIN)<0)return -1;
		got=sending?
			send(fd,bytes+done,size-done,MSG_NOSIGNAL|MSG_DONTWAIT):
			recv(fd,bytes+done,size-done,MSG_DONTWAIT);
		if(got<0){
			if(errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR)continue;
			return -1;
		}
		if(got==0){errno=EPIPE;return -1;}
		done+=(size_t)got;
	}
	return 0;
}

static int gui_image_client_connect(const char*path){
	struct sockaddr_un address;
	int fd,saved;
	if(!path)path=IMAGED_SOCKET_DEFAULT;
	if(!path[0]||strlen(path)>=sizeof(address.sun_path)){errno=ENAMETOOLONG;return -1;}
	memset(&address,0,sizeof(address));
	address.sun_family=AF_UNIX;
	strlcpy(address.sun_path,path,sizeof(address.sun_path));
	if((fd=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0))<0)return -1;
	if(connect(fd,(const struct sockaddr*)&address,sizeof(address))<0){
		saved=errno;
		(void)close(fd);
		errno=saved;
		return -1;
	}
	return fd;
}

int gui_image_client_request(
	const char*socket_path,const struct imaged_request*request,
	struct imaged_reply*reply,void*extra,size_t extra_size
){
	struct imaged_request copy;
	int fd,saved;
	if(!request||!reply||(extra_size&&!extra)){errno=EINVAL;return -1;}
	copy=*request;
	if((fd=gui_image_client_connect(socket_path))<0)return -1;
	if(gui_image_client_transfer(fd,&copy,sizeof(copy),true)<0||
		gui_image_client_transfer(fd,reply,sizeof(*reply),false)<0)goto fail;
	if(reply->version!=IMAGED_PROTOCOL_VERSION){errno=EPROTO;goto fail;}
	if(reply->error){
		(void)close(fd);
		errno=reply->error;
		return -1;
	}
	if(extra_size&&gui_image_client_transfer(fd,extra,extra_size,false)<0)goto fail;
	(void)close(fd);
	return 0;
fail:
	saved=errno;
	(void)close(fd);
	errno=saved;
	return -1;
}

int gui_image_client_attach(
	const char*socket_path,uint32_t type,const char*name,uint32_t size,gui_image_view*view
){
	struct imaged_request request={
		.version=IMAGED_PROTOCOL_VERSION,
		.type=type,
		.size=size,
	};
	struct imaged_reply reply;
	void*pixels;
	if(!name||!name[0]||!view||strlen(name)>=sizeof(request.name)){errno=EINVAL;return -1;}
	if(type!=IMAGED_REQUEST_ICON&&type!=IMAGED_REQUEST_FILE){errno=EINVAL;return -1;}
	strlcpy(request.name,name,sizeof(request.name));
	/* An image evicted between the reply and the attach is simply asked for again. */
	for(unsigned attempt=0;;attempt++){
		if(gui_image_client_request(socket_path,&request,&reply,NULL,0)<0)return -1;
		if(reply.format!=IMAGED_FORMAT_ARGB8888||!reply.width||!reply.height||
			reply.stride<(uint64_t)reply.width*4U||reply.bytes<(uint64_t)reply.stride*reply.height){
			errno=EPROTO;
			return -1;
		}
		if((pixels=shmat(reply.segment,NULL,SHM_RDONLY))!=(void*)-1)break;
		if((errno!=EINVAL&&errno!=EIDRM)||attempt>=2)return -1;
	}
	*view=(gui_image_view){
		.width=reply.width,
		.height=reply.height,
		.stride=reply.stride,
		.bytes=(size_t)reply.bytes,
		.pixels=pixels,
	};
	return 0;
}

void gui_image_client_detach(gui_image_view*view){
	if(!view)return;
	if(view->pixels)(void)shmdt(view->pixels);
	memset(view,0,sizeof(*view));
}

int gui_image_client_stats(const char*socket_path,struct imaged_stats*stats){
	struct imaged_request request={
		.version=IMAGED_PROTOCOL_VERSION,
		.type=IMAGED_REQUEST_STATS,
	};
	struct imaged_reply reply;
	if(!stats){errno=EINVAL;return -1;}
	return gui_image_client_request(socket_path,&request,&reply,stats,sizeof(*stats));
}
