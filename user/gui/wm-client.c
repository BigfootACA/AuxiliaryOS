/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/wm-client.h>
#include<errno.h>
#include<poll.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<sys/socket.h>
#include<sys/un.h>
#include<unistd.h>

#define WM_CLIENT_TIMEOUT_MS 250
/* Composing a whole output again in software takes far longer than any other request. */
#define WM_CLIENT_SCREENSHOT_TIMEOUT_MS 10000

static int wm_wait_for(int fd,short events,int timeout_ms){
	struct pollfd p={.fd=fd,.events=events};
	int ready;
	do ready=poll(&p,1,timeout_ms);
	while(ready<0&&errno==EINTR);
	if(ready==0){
		errno=ETIMEDOUT;
		return -1;
	}
	return ready<0?-1:0;
}

static int wm_wait(int fd,short events){
	return wm_wait_for(fd,events,WM_CLIENT_TIMEOUT_MS);
}

static int wm_write_all(int fd,const void*buf,size_t size){
	const unsigned char*bytes=buf;
	size_t done=0;
	while(done<size){
		ssize_t got;
		if(wm_wait(fd,POLLOUT)<0)return -1;
		got=send(fd,bytes+done,size-done,MSG_NOSIGNAL);
		if(got<0){
			if(errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR)continue;
			return -1;
		}
		if(got==0){
			errno=EIO;
			return -1;
		}
		done+=(size_t)got;
	}
	return 0;
}

static int wm_read_all(int fd,void*buf,size_t size){
	unsigned char*bytes=buf;
	size_t done=0;
	while(done<size){
		ssize_t got;
		if(wm_wait(fd,POLLIN)<0)return -1;
		got=read(fd,bytes+done,size-done);
		if(got<0){
			if(errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR)continue;
			return -1;
		}
		if(got==0){
			errno=EIO;
			return -1;
		}
		done+=(size_t)got;
	}
	return 0;
}

static int wm_connect(const char*path){
	struct sockaddr_un address;
	int fd,saved,err=0;
	socklen_t errlen=sizeof(err);
	if(!path||!path[0]||strlen(path)>=sizeof(address.sun_path)){
		errno=ENAMETOOLONG;
		return -1;
	}
	memset(&address,0,sizeof(address));
	address.sun_family=AF_UNIX;
	memcpy(address.sun_path,path,strlen(path)+1);
	fd=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK,0);
	if(fd<0)return -1;
	if(connect(fd,(const struct sockaddr*)&address,sizeof(address))==0)return fd;
	if(errno!=EINPROGRESS&&errno!=EAGAIN){
		saved=errno;
		(void)close(fd);
		errno=saved;
		return -1;
	}
	if(wm_wait(fd,POLLOUT)<0){
		saved=errno;
		(void)close(fd);
		errno=saved;
		return -1;
	}
	if(getsockopt(fd,SOL_SOCKET,SO_ERROR,&err,&errlen)<0||err){
		saved=err?err:errno;
		(void)close(fd);
		errno=saved;
		return -1;
	}
	return fd;
}

static int wm_transact(
	const char*path,const struct wm_request*request,
	struct wm_window_info*windows,size_t capacity,size_t*count,
	struct wm_request*response
){
	struct wm_request reply;
	int fd,saved;
	size_t filled=0;
	bool single_reply_seen=false;
	if(count)*count=0;
	fd=wm_connect(path?path:WM_SOCKET_DEFAULT);
	if(fd<0)return -1;
	if(wm_write_all(fd,request,sizeof(*request))<0){
		saved=errno?errno:EIO;
		(void)close(fd);
		errno=saved;
		return -1;
	}
	for(;;){
		if(wm_read_all(fd,&reply,sizeof(reply))<0){
			saved=errno?errno:EIO;
			(void)close(fd);
			errno=saved;
			return -1;
		}
		if(reply.type==WM_MSG_REPLY_ERR){
			(void)close(fd);
			errno=reply.window_id?(int)reply.window_id:EIO;
			return -1;
		}
		if(reply.type==WM_MSG_REPLY_END){
			if(request->type!=WM_MSG_LIST&&!single_reply_seen){
				(void)close(fd);
				errno=EPROTO;
				return -1;
			}
			if(count)*count=filled;
			(void)close(fd);
			return 0;
		}
		if(reply.type!=WM_MSG_REPLY_OK){
			(void)close(fd);
			errno=EPROTO;
			return -1;
		}
		if(request->type==WM_MSG_LIST){
			struct wm_window_info info;
			if(wm_read_all(fd,&info,sizeof(info))<0){
				saved=errno?errno:EIO;
				(void)close(fd);
				errno=saved;
				return -1;
			}
			if(windows&&filled<capacity)windows[filled]=info;
			filled++;
		}else{
			if(single_reply_seen){
				(void)close(fd);
				errno=EPROTO;
				return -1;
			}
			if(response)*response=reply;
			single_reply_seen=true;
		}
	}
}

int gui_wm_client_list(
	const char*socket_path,struct wm_window_info*windows,size_t capacity,
	size_t*count
){
	struct wm_request request={.type=WM_MSG_LIST};
	return wm_transact(socket_path,&request,windows,capacity,count,NULL);
}

int gui_wm_client_activate(const char*socket_path,uint32_t window_id){
	struct wm_request request={.type=WM_MSG_ACTIVATE,.window_id=window_id};
	return wm_transact(socket_path,&request,NULL,0,NULL,NULL);
}

int gui_wm_client_close(const char*socket_path,uint32_t window_id){
	struct wm_request request={.type=WM_MSG_CLOSE,.window_id=window_id};
	return wm_transact(socket_path,&request,NULL,0,NULL,NULL);
}

int gui_wm_client_minimize(const char*socket_path,uint32_t window_id){
	struct wm_request request={.type=WM_MSG_MINIMIZE,.window_id=window_id};
	return wm_transact(socket_path,&request,NULL,0,NULL,NULL);
}

int gui_wm_client_toggle_maximize(
	const char*socket_path,uint32_t window_id
){
	struct wm_request request={
		.type=WM_MSG_TOGGLE_MAXIMIZE,
		.window_id=window_id,
	};
	return wm_transact(socket_path,&request,NULL,0,NULL,NULL);
}

int gui_wm_client_snap_left(const char*socket_path,uint32_t window_id){
	struct wm_request request={.type=WM_MSG_SNAP_LEFT,.window_id=window_id};
	return wm_transact(socket_path,&request,NULL,0,NULL,NULL);
}

int gui_wm_client_snap_right(const char*socket_path,uint32_t window_id){
	struct wm_request request={.type=WM_MSG_SNAP_RIGHT,.window_id=window_id};
	return wm_transact(socket_path,&request,NULL,0,NULL,NULL);
}

int gui_wm_client_restore_or_minimize(
	const char*socket_path,uint32_t window_id,bool*minimized
){
	struct wm_request request={
		.type=WM_MSG_RESTORE_OR_MINIMIZE,
		.window_id=window_id,
	};
	struct wm_request response;
	if(minimized)*minimized=false;
	if(wm_transact(socket_path,&request,NULL,0,NULL,&response)<0)return -1;
	if((response.window_id!=WM_RESTORE_RESULT_RESTORED&&
		response.window_id!=WM_RESTORE_RESULT_MINIMIZED)||
		response.reserved[0]||response.reserved[1]){
		errno=EPROTO;
		return -1;
	}
	if(minimized)*minimized=response.window_id==WM_RESTORE_RESULT_MINIMIZED;
	return 0;
}

int gui_wm_client_show_desktop(const char*socket_path){
	struct wm_request request={.type=WM_MSG_SHOW_DESKTOP};
	return wm_transact(socket_path,&request,NULL,0,NULL,NULL);
}

int gui_wm_client_reload_prefs(const char*socket_path){
	struct wm_request request={.type=WM_MSG_RELOAD_PREFS};
	return wm_transact(socket_path,&request,NULL,0,NULL,NULL);
}

int gui_wm_client_ime_show(const char*socket_path,uint32_t window_id){
	struct wm_request request={.type=WM_MSG_IME_SHOW,.window_id=window_id};
	return wm_transact(socket_path,&request,NULL,0,NULL,NULL);
}

int gui_wm_client_ime_hide(const char*socket_path){
	struct wm_request request={.type=WM_MSG_IME_HIDE};
	return wm_transact(socket_path,&request,NULL,0,NULL,NULL);
}

int gui_wm_client_inject_key(
	const char*socket_path,uint32_t keycode,bool pressed
){
	struct wm_request request={
		.type=WM_MSG_INJECT_KEY,
		.reserved={keycode,pressed?1U:0U},
	};
	return wm_transact(socket_path,&request,NULL,0,NULL,NULL);
}

int gui_wm_client_ime_status(
	const char*socket_path,uint32_t*window_id,bool*visible
){
	struct wm_request request={.type=WM_MSG_IME_STATUS},reply;
	int fd,saved;
	if(window_id)*window_id=0;
	if(visible)*visible=false;
	fd=wm_connect(socket_path?socket_path:WM_SOCKET_DEFAULT);
	if(fd<0)return -1;
	if(wm_write_all(fd,&request,sizeof(request))<0){
		saved=errno?errno:EIO;
		(void)close(fd);
		errno=saved;
		return -1;
	}
	if(wm_read_all(fd,&reply,sizeof(reply))<0){
		saved=errno?errno:EIO;
		(void)close(fd);
		errno=saved;
		return -1;
	}
	if(reply.type==WM_MSG_REPLY_ERR){
		(void)close(fd);
		errno=reply.window_id?(int)reply.window_id:EIO;
		return -1;
	}
	if(reply.type!=WM_MSG_REPLY_OK){
		(void)close(fd);
		errno=EPROTO;
		return -1;
	}
	if(window_id)*window_id=reply.window_id;
	if(visible)*visible=reply.reserved[0]!=0;
	if(wm_read_all(fd,&reply,sizeof(reply))<0){
		saved=errno?errno:EIO;
		(void)close(fd);
		errno=saved;
		return -1;
	}
	(void)close(fd);
	if(reply.type!=WM_MSG_REPLY_END){
		errno=EPROTO;
		return -1;
	}
	return 0;
}

int gui_wm_client_activity_status(
	const char*socket_path,uint64_t*timestamp_ms,uint32_t*launcher_requests
){
	struct wm_request request={
		.type=WM_MSG_ACTIVITY_STATUS,
		.window_id=WM_ACTIVITY_VERSION,
	};
	struct wm_request reply;
	struct wm_activity_info info;
	int fd,saved;
	if(timestamp_ms)*timestamp_ms=0;
	if(launcher_requests)*launcher_requests=0;
	fd=wm_connect(socket_path?socket_path:WM_SOCKET_DEFAULT);
	if(fd<0)return -1;
	if(wm_write_all(fd,&request,sizeof(request))<0){
		saved=errno?errno:EIO;
		(void)close(fd);
		errno=saved;
		return -1;
	}
	if(wm_read_all(fd,&reply,sizeof(reply))<0){
		saved=errno?errno:EIO;
		(void)close(fd);
		errno=saved;
		return -1;
	}
	if(reply.type==WM_MSG_REPLY_ERR){
		(void)close(fd);
		errno=reply.window_id?(int)reply.window_id:EIO;
		return -1;
	}
	if(reply.type!=WM_MSG_REPLY_OK||reply.window_id||
		reply.reserved[0]||reply.reserved[1]){
		(void)close(fd);
		errno=EPROTO;
		return -1;
	}
	if(wm_read_all(fd,&info,sizeof(info))<0){
		saved=errno?errno:EIO;
		(void)close(fd);
		errno=saved;
		return -1;
	}
	if(info.version!=WM_ACTIVITY_VERSION||info.size!=sizeof(info)){
		(void)close(fd);
		errno=EPROTO;
		return -1;
	}
	if(wm_read_all(fd,&reply,sizeof(reply))<0){
		saved=errno?errno:EIO;
		(void)close(fd);
		errno=saved;
		return -1;
	}
	(void)close(fd);
	if(reply.type!=WM_MSG_REPLY_END||reply.window_id||
		reply.reserved[0]||reply.reserved[1]){
		errno=EPROTO;
		return -1;
	}
	if(timestamp_ms)*timestamp_ms=info.timestamp_ms;
	if(launcher_requests)*launcher_requests=info.launcher_requests;
	return 0;
}

int gui_wm_client_set_workarea(
	const char*socket_path,uint32_t window_id,uint32_t top,uint32_t bottom
){
	struct wm_request request={
		.type=WM_MSG_SET_WORKAREA,
		.window_id=window_id,
		.reserved={top,bottom},
	};
	if(!window_id||window_id==WINDOW_UAPI_ID_AUTO){errno=EINVAL;return -1;}
	return wm_transact(socket_path,&request,NULL,0,NULL,NULL);
}

int gui_wm_client_snapshot(
	const char*socket_path,uint32_t window_id,uint32_t width,uint32_t height,
	void*pixels,size_t capacity,struct wm_snapshot_info*result
){
	struct wm_request request={
		.type=WM_MSG_SNAPSHOT,
		.window_id=window_id,
		.reserved={width,height},
	};
	struct wm_request reply;
	struct wm_snapshot_info info;
	size_t expected;
	int fd,saved;
	if(result)memset(result,0,sizeof(*result));
	if(!window_id||window_id==WINDOW_UAPI_ID_AUTO||!width||!height||!pixels){
		errno=EINVAL;
		return -1;
	}
	if(width>WINDOW_MANAGER_SNAPSHOT_MAX_WIDTH||height>WINDOW_MANAGER_SNAPSHOT_MAX_HEIGHT||
		(uint64_t)width*height>WINDOW_MANAGER_SNAPSHOT_MAX_PIXELS){
		errno=E2BIG;
		return -1;
	}
	if(width>SIZE_MAX/4U||(size_t)width*4U>SIZE_MAX/height){
		errno=EOVERFLOW;
		return -1;
	}
	expected=(size_t)width*height*4U;
	if(capacity<expected){errno=ENOSPC;return -1;}
	fd=wm_connect(socket_path?socket_path:WM_SOCKET_DEFAULT);
	if(fd<0)return -1;
	if(wm_write_all(fd,&request,sizeof(request))<0)goto fail;
	if(wm_read_all(fd,&reply,sizeof(reply))<0)goto fail;
	if(reply.type==WM_MSG_REPLY_ERR){
		saved=reply.window_id?(int)reply.window_id:EIO;
		(void)close(fd);
		errno=saved;
		return -1;
	}
	if(reply.type!=WM_MSG_REPLY_OK||reply.window_id||reply.reserved[0]||reply.reserved[1]){
		errno=EPROTO;
		goto fail;
	}
	if(wm_read_all(fd,&info,sizeof(info))<0)goto fail;
	if(info.version!=WM_SNAPSHOT_VERSION||info.size!=sizeof(info)||
		info.window_id!=window_id||info.format!=WINDOW_FORMAT_BGRA8888||
		info.width!=width||info.height!=height||info.stride!=width*4U||
		info.reserved0||info.data_size!=expected||info.reserved[0]||info.reserved[1]){
		errno=EPROTO;
		goto fail;
	}
	if(wm_read_all(fd,pixels,expected)<0||wm_read_all(fd,&reply,sizeof(reply))<0)goto fail;
	if(reply.type!=WM_MSG_REPLY_END||reply.window_id||reply.reserved[0]||reply.reserved[1]){
		errno=EPROTO;
		goto fail;
	}
	(void)close(fd);
	if(result)*result=info;
	return 0;
fail:
	saved=errno?errno:EIO;
	(void)close(fd);
	errno=saved;
	return -1;
}

int gui_wm_client_screenshot(
	const char*socket_path,void**pixels,struct wm_snapshot_info*result
){
	struct wm_request request={.type=WM_MSG_SCREENSHOT};
	struct wm_request reply;
	struct wm_snapshot_info info;
	void*buffer=NULL;
	int fd,saved;
	if(!pixels||!result){errno=EINVAL;return -1;}
	*pixels=NULL;
	memset(result,0,sizeof(*result));
	fd=wm_connect(socket_path?socket_path:WM_SOCKET_DEFAULT);
	if(fd<0)return -1;
	if(wm_write_all(fd,&request,sizeof(request))<0)goto fail;
	if(wm_wait_for(fd,POLLIN,WM_CLIENT_SCREENSHOT_TIMEOUT_MS)<0)goto fail;
	if(wm_read_all(fd,&reply,sizeof(reply))<0)goto fail;
	if(reply.type==WM_MSG_REPLY_ERR){
		saved=reply.window_id?(int)reply.window_id:EIO;
		(void)close(fd);
		errno=saved;
		return -1;
	}
	if(reply.type!=WM_MSG_REPLY_OK||reply.window_id||reply.reserved[0]||reply.reserved[1]){
		errno=EPROTO;
		goto fail;
	}
	if(wm_read_all(fd,&info,sizeof(info))<0)goto fail;
	if(info.version!=WM_SNAPSHOT_VERSION||info.size!=sizeof(info)||info.window_id||
		info.format!=WINDOW_FORMAT_BGRA8888||!info.width||!info.height||
		info.stride<info.width*4U||info.data_size!=(uint64_t)info.stride*info.height||
		info.reserved0||info.reserved[0]||info.reserved[1]){
		errno=EPROTO;
		goto fail;
	}
	if(!(buffer=malloc((size_t)info.data_size)))goto fail;
	if(wm_read_all(fd,buffer,(size_t)info.data_size)<0||wm_read_all(fd,&reply,sizeof(reply))<0)goto fail;
	if(reply.type!=WM_MSG_REPLY_END||reply.window_id||reply.reserved[0]||reply.reserved[1]){
		errno=EPROTO;
		goto fail;
	}
	(void)close(fd);
	*pixels=buffer;
	*result=info;
	return 0;
fail:
	saved=errno?errno:EIO;
	free(buffer);
	(void)close(fd);
	errno=saved;
	return -1;
}

/* Receive one descriptor sent alongside a reply body. */
static int wm_read_with_fd(int fd,void*buffer,size_t size,int*received){
	union{
		struct cmsghdr align;
		unsigned char data[CMSG_SPACE(sizeof(int))];
	}control;
	struct iovec vector={.iov_base=buffer,.iov_len=size};
	struct msghdr message={
		.msg_iov=&vector,
		.msg_iovlen=1,
		.msg_control=control.data,
		.msg_controllen=sizeof(control.data),
	};
	struct cmsghdr*header;
	ssize_t got;
	*received=-1;
	memset(&control,0,sizeof(control));
	for(;;){
		if(wm_wait(fd,POLLIN)<0)return -1;
		got=recvmsg(fd,&message,0);
		if(got<0){
			if(errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR)continue;
			return -1;
		}
		break;
	}
	if((size_t)got!=size){errno=EPROTO;return -1;}
	for(header=CMSG_FIRSTHDR(&message);header;header=CMSG_NXTHDR(&message,header)){
		if(header->cmsg_level!=SOL_SOCKET||header->cmsg_type!=SCM_RIGHTS)continue;
		if(header->cmsg_len<CMSG_LEN(sizeof(int)))continue;
		memcpy(received,CMSG_DATA(header),sizeof(int));
		break;
	}
	if(*received<0){errno=EPROTO;return -1;}
	return 0;
}

int gui_wm_client_icon(
	const char*socket_path,const char*name,uint32_t size,
	struct wm_icon_info*info,int*fd
){
	struct wm_request request={.type=WM_MSG_ICON};
	struct wm_icon_request payload={.size=size};
	struct wm_request reply;
	struct wm_icon_info received;
	int socket_fd,icon_fd=-1,saved;
	if(!name||!name[0]||!info||!fd||strlen(name)>=sizeof(payload.name)){
		errno=EINVAL;
		return -1;
	}
	memcpy(payload.name,name,strlen(name)+1);
	if((socket_fd=wm_connect(socket_path?socket_path:WM_SOCKET_DEFAULT))<0)return -1;
	if(wm_write_all(socket_fd,&request,sizeof(request))<0)goto fail;
	if(wm_write_all(socket_fd,&payload,sizeof(payload))<0)goto fail;
	if(wm_read_all(socket_fd,&reply,sizeof(reply))<0)goto fail;
	if(reply.type==WM_MSG_REPLY_ERR){
		saved=reply.window_id?(int)reply.window_id:EIO;
		(void)close(socket_fd);
		errno=saved;
		return -1;
	}
	if(reply.type!=WM_MSG_REPLY_OK){errno=EPROTO;goto fail;}
	if(wm_read_with_fd(socket_fd,&received,sizeof(received),&icon_fd)<0)goto fail;
	if(received.format!=WM_ICON_FORMAT_ARGB8888||!received.width||!received.height||
		received.stride<(uint64_t)received.width*4U||
		received.bytes<(uint64_t)received.stride*received.height){
		errno=EPROTO;
		goto fail;
	}
	(void)close(socket_fd);
	*info=received;
	*fd=icon_fd;
	return 0;
fail:
	saved=errno;
	if(icon_fd>=0)(void)close(icon_fd);
	(void)close(socket_fd);
	errno=saved;
	return -1;
}

int gui_wm_client_subscribe(const char*socket_path){
	struct wm_request request={.type=WM_MSG_SUBSCRIBE},reply;
	int fd,saved;
	if((fd=wm_connect(socket_path?socket_path:WM_SOCKET_DEFAULT))<0)return -1;
	if(wm_write_all(fd,&request,sizeof(request))<0)goto fail;
	if(wm_read_all(fd,&reply,sizeof(reply))<0)goto fail;
	if(reply.type==WM_MSG_REPLY_ERR){
		errno=reply.window_id?(int)reply.window_id:EIO;
		goto fail;
	}
	if(reply.type!=WM_MSG_REPLY_OK){errno=EPROTO;goto fail;}
	if(wm_read_all(fd,&reply,sizeof(reply))<0)goto fail;
	if(reply.type!=WM_MSG_REPLY_END){errno=EPROTO;goto fail;}
	return fd;
fail:
	saved=errno;
	(void)close(fd);
	errno=saved;
	return -1;
}

int gui_wm_client_read_changes(int fd,uint32_t*changes){
	struct wm_request notices[8];
	if(fd<0||!changes){errno=EINVAL;return -1;}
	for(;;){
		ssize_t got=read(fd,notices,sizeof(notices));
		size_t whole;
		if(got<0){
			if(errno==EINTR)continue;
			if(errno==EAGAIN||errno==EWOULDBLOCK)return 0;
			return -1;
		}
		if(!got){errno=EPIPE;return -1;}
		whole=(size_t)got/sizeof(notices[0]);
		/* The manager writes whole notices; finish one cut by the read. */
		if((size_t)got%sizeof(notices[0])&&wm_read_all(
			fd,(unsigned char*)notices+got,sizeof(notices[0])-(size_t)got%sizeof(notices[0])
		)<0)return -1;
		if((size_t)got%sizeof(notices[0]))whole++;
		for(size_t index=0;index<whole;index++){
			if(notices[index].type!=WM_MSG_NOTIFY){errno=EPROTO;return -1;}
			*changes|=notices[index].window_id;
		}
	}
}
