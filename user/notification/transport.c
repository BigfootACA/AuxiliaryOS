/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"notification-private.h"
#include<errno.h>
#include<fcntl.h>
#include<stdlib.h>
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
	if(listen(fd,NOTIFICATION_LISTEN_BACKLOG)<0){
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

static int notification_client_submit_common(
	const notification_transport_ops*ops,void*opaque,const char*path,
	const notification_message*message,uint32_t*id,
	uint32_t*selected_action,bool wait
){
	uint8_t frame[NOTIFICATION_FRAME_MAX];
	notification_message request;
	notification_wire_reply reply;
	notification_wire_close close;
	notification_close_reason close_reason;
	size_t length;
	int fd,status,saved=0,result=-1;
	uint32_t reply_id,closed_id,close_action;
	if(!message){errno=EINVAL;return -1;}
	if(selected_action)*selected_action=NOTIFICATION_ACTION_NONE;
	request=*message;
	request.flags&=~NOTIFICATION_FLAG_WAIT;
	if(wait)request.flags|=NOTIFICATION_FLAG_WAIT;
	if(!ops||!ops->open_client||!ops->close||
		notification_protocol_encode(&request,frame,sizeof(frame),&length)<0)return -1;
	fd=ops->open_client(opaque,path?:NOTIFICATION_SOCKET_DEFAULT);
	if(fd<0)return -1;
	if(notification_stream_write_all(ops,opaque,fd,frame,length)<0||
		notification_stream_read_all(ops,opaque,fd,&reply,sizeof(reply))<0||
		notification_protocol_reply_decode(&reply,&status,&reply_id)<0)saved=errno;
	else if(status)saved=status;
	else{
		if(id)*id=reply_id;
		if(wait){
			if(notification_stream_read_all(ops,opaque,fd,&close,sizeof(close))<0||
				notification_protocol_close_decode(
					&close,&closed_id,&close_reason,&close_action
				)<0)saved=errno;
			else if(closed_id!=reply_id)saved=EPROTO;
			else{
				if(selected_action&&close_reason==NOTIFICATION_CLOSE_ACTION)
					*selected_action=close_action;
				result=0;
			}
		}else result=0;
	}
	if(ops->close(opaque,fd)<0&&!saved)saved=errno,result=-1;
	if(saved)errno=saved;
	return result;
}

int notification_client_submit(
	const notification_transport_ops*ops,void*opaque,const char*path,
	const notification_message*message,uint32_t*id
){
	return notification_client_submit_common(ops,opaque,path,message,id,NULL,false);
}

int notification_client_submit_wait(
	const notification_transport_ops*ops,void*opaque,const char*path,
	const notification_message*message,uint32_t*id,uint32_t*action_index
){
	return notification_client_submit_common(
		ops,opaque,path,message,id,action_index,true
	);
}

static int notification_client_request(
	const notification_transport_ops*ops,void*opaque,const char*path,
	const notification_wire_header*request,bool expect_snapshot,
	notification_summary*items,size_t capacity,size_t*count
){
	notification_wire_reply response;
	notification_wire_snapshot_header header;
	uint8_t*snapshot=NULL;
	size_t response_size=sizeof(notification_wire_reply);
	int fd,status,saved=0,result=-1;
	uint32_t reply_id,response_output;
	if(!ops||!ops->open_client||!ops->close||!request||
		(expect_snapshot?(!count||(!items&&capacity)):(items||capacity||count))){
		errno=EINVAL;
		return -1;
	}
	fd=ops->open_client(opaque,path?:NOTIFICATION_SOCKET_DEFAULT);
	if(fd<0)return -1;
	if(notification_stream_write_all(ops,opaque,fd,request,sizeof(*request))<0||
		notification_stream_read_all(ops,opaque,fd,&response,response_size)<0)saved=errno;
	else{
		memcpy(&header,&response,sizeof(header));
		if(header.magic!=NOTIFICATION_PROTOCOL_MAGIC||
			header.version!=NOTIFICATION_PROTOCOL_VERSION)saved=EPROTO;
		else if(header.type==NOTIFICATION_PROTOCOL_REPLY){
			if(notification_protocol_reply_decode(&response,&status,&reply_id)<0)
				saved=errno;
			else if(status)saved=status;
			else if(expect_snapshot)saved=EPROTO;
			else if(reply_id!=request->replace_id)saved=EPROTO;
			else result=0;
		}else if(header.type!=NOTIFICATION_PROTOCOL_SNAPSHOT||!expect_snapshot||
			header.size<sizeof(header)||header.size>NOTIFICATION_RESPONSE_MAX)saved=EPROTO;
		else{
			response_size=header.size;
			if(!(snapshot=malloc(response_size)))saved=errno?:ENOMEM;
			else{
				memcpy(snapshot,&response,sizeof(header));
				if(notification_stream_read_all(
					ops,opaque,fd,snapshot+sizeof(header),
					response_size-sizeof(header)
				)<0)saved=errno;
				else if(notification_protocol_snapshot_decode(
					snapshot,response_size,&response_output,items,capacity,count
				)<0)saved=errno;
				else if(request->output!=NOTIFICATION_OUTPUT_DEFAULT&&
					response_output!=request->output)saved=EPROTO;
				else result=0;
			}
		}
	}
	free(snapshot);
	if(ops->close(opaque,fd)<0&&!saved)saved=errno,result=-1;
	if(saved)errno=saved;
	return result;
}

int notification_client_list_with_ops(
	const notification_transport_ops*ops,void*opaque,const char*path,
	uint32_t output,notification_summary*items,size_t capacity,size_t*count
){
	notification_wire_header request;
	if(notification_protocol_request_encode(
		NOTIFICATION_PROTOCOL_LIST,output,0,&request
	)<0)return -1;
	return notification_client_request(
		ops,opaque,path,&request,true,items,capacity,count
	);
}

int notification_client_dismiss_with_ops(
	const notification_transport_ops*ops,void*opaque,const char*path,
	uint32_t output,uint32_t id
){
	notification_wire_header request;
	if(notification_protocol_request_encode(
		NOTIFICATION_PROTOCOL_DISMISS,output,id,&request
	)<0)return -1;
	return notification_client_request(
		ops,opaque,path,&request,false,NULL,0,NULL
	);
}

int notification_client_activate_with_ops(
	const notification_transport_ops*ops,void*opaque,const char*path,
	uint32_t output,uint32_t id,uint32_t action_index
){
	notification_wire_header request;
	if(notification_protocol_activate_encode(
		output,id,action_index,&request
	)<0)return -1;
	return notification_client_request(
		ops,opaque,path,&request,false,NULL,0,NULL
	);
}

int notification_client_list(
	const char*path,uint32_t output,notification_summary*items,
	size_t capacity,size_t*count
){
	return notification_client_list_with_ops(
		&notification_posix_transport,NULL,path,output,items,capacity,count
	);
}

int notification_client_dismiss(
	const char*path,uint32_t output,uint32_t id
){
	return notification_client_dismiss_with_ops(
		&notification_posix_transport,NULL,path,output,id
	);
}

int notification_client_activate(
	const char*path,uint32_t output,uint32_t id,uint32_t action_index
){
	return notification_client_activate_with_ops(
		&notification_posix_transport,NULL,path,output,id,action_index
	);
}
