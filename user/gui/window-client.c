/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/window-client.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<poll.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>
#include<sys/ioctl.h>
#include<sys/mman.h>

static int gui_window_system_open(void*opaque,const char*path,int flags){
	(void)opaque;
	return open(path,flags);
}

static int gui_window_system_close(void*opaque,int fd){
	(void)opaque;
	return close(fd);
}

static int gui_window_system_ioctl(
	void*opaque,int fd,unsigned long action,void*value
){
	(void)opaque;
	return ioctl(fd,action,value);
}

static void*gui_window_system_map(void*opaque,int fd,size_t length){
	(void)opaque;
	return mmap(NULL,length,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
}

static int gui_window_system_unmap(void*opaque,void*address,size_t length){
	(void)opaque;
	return munmap(address,length);
}

static ssize_t gui_window_system_read(
	void*opaque,int fd,void*buffer,size_t length
){
	(void)opaque;
	return read(fd,buffer,length);
}

static int gui_window_system_wait(void*opaque,int fd,int timeout_ms){
	struct pollfd ready={.fd=fd,.events=POLLIN};
	int result;
	(void)opaque;
	result=poll(&ready,1,timeout_ms);
	if(result<=0)return result;
	if(ready.revents&POLLNVAL){errno=EBADF;return -1;}
	if(ready.revents&POLLIN)return 1;
	if(ready.revents&POLLHUP){errno=EPIPE;return -1;}
	if(ready.revents&POLLERR){errno=EIO;return -1;}
	return 0;
}

static const gui_window_client_ops gui_window_default_ops={
	.open=gui_window_system_open,
	.close=gui_window_system_close,
	.ioctl=gui_window_system_ioctl,
	.map=gui_window_system_map,
	.unmap=gui_window_system_unmap,
	.read=gui_window_system_read,
	.wait=gui_window_system_wait,
};

static bool gui_window_ops_valid(const gui_window_client_ops*ops){
	return ops&&ops->open&&ops->close&&ops->ioctl&&ops->map&&
		ops->unmap&&ops->read&&ops->wait;
}

static void gui_window_client_reset_state(gui_window_client*client){
	client->fd=-1,client->nonblocking=false;
	client->caps_valid=false,client->created=false,client->info_valid=false;
	client->manager_claimed=false;
	client->caps=(struct window_ioctl_caps){0};
	client->info=(struct window_ioctl_info){0};
	client->mapping=NULL,client->mapping_size=0;
	client->event_partial_size=0;
}

void gui_window_client_init(gui_window_client*client){
	if(!client)return;
	*client=(gui_window_client){
		.ops=&gui_window_default_ops,
		.fd=-1,
	};
}

int gui_window_client_set_ops(
	gui_window_client*client,const gui_window_client_ops*ops,void*opaque
){
	if(!client||!gui_window_ops_valid(ops)){errno=EINVAL;return -1;}
	if(client->fd>=0||client->mapping){errno=EBUSY;return -1;}
	client->ops=ops,client->opaque=opaque;
	gui_window_client_reset_state(client);
	return 0;
}

bool gui_window_client_is_open(const gui_window_client*client){
	return client&&gui_window_ops_valid(client->ops)&&client->fd>=0;
}

static int gui_window_client_ioctl(
	gui_window_client*client,unsigned long action,void*value
){
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	return client->ops->ioctl(client->opaque,client->fd,action,value);
}

static int gui_window_client_require_window(gui_window_client*client){
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(!client->created){errno=ENODEV;return -1;}
	return 0;
}

int gui_window_client_get_caps(
	gui_window_client*client,struct window_ioctl_caps*caps
){
	struct window_ioctl_caps result={0};
	if(gui_window_client_ioctl(client,WINDOW_IOC_GET_CAPS,&result)<0)return -1;
	if(result.version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	client->caps=result,client->caps_valid=true;
	if(caps)*caps=result;
	return 0;
}

int gui_window_client_open_path(
	gui_window_client*client,const char*path,bool nonblocking
){
	int fd,flags=O_RDWR|O_CLOEXEC,saved;
	if(!client||!path||!path[0]||!gui_window_ops_valid(client->ops)){errno=EINVAL;return -1;}
	if(client->fd>=0){errno=EBUSY;return -1;}
	if(nonblocking)flags|=O_NONBLOCK;
	if((fd=client->ops->open(client->opaque,path,flags))<0)return -1;
	gui_window_client_reset_state(client);
	client->fd=fd,client->nonblocking=nonblocking;
	if(gui_window_client_get_caps(client,NULL)==0)return 0;
	saved=errno;
	(void)client->ops->close(client->opaque,client->fd);
	gui_window_client_reset_state(client);
	errno=saved;
	return -1;
}

int gui_window_client_open(gui_window_client*client,unsigned output,bool nonblocking){
	char path[32];
	int length;
	if(output>=WINDOW_DEVICE_MAX){errno=ERANGE;return -1;}
	length=snprintf(path,sizeof(path),"/dev/window%u",output);
	if(length<0||(size_t)length>=sizeof(path)){errno=EINVAL;return -1;}
	return gui_window_client_open_path(client,path,nonblocking);
}

int gui_window_client_unmap(gui_window_client*client){
	if(!client||!gui_window_ops_valid(client->ops)){errno=EINVAL;return -1;}
	if(!client->mapping)return 0;
	if(client->ops->unmap(client->opaque,client->mapping,client->mapping_size)<0)return -1;
	client->mapping=NULL,client->mapping_size=0;
	return 0;
}

int gui_window_client_close(gui_window_client*client){
	int saved=0;
	if(!client||!gui_window_ops_valid(client->ops)){errno=EINVAL;return -1;}
	if(client->mapping&&gui_window_client_unmap(client)<0)saved=errno;
	if(client->fd>=0&&client->ops->close(client->opaque,client->fd)<0&&!saved)saved=errno;
	gui_window_client_reset_state(client);
	if(saved){errno=saved;return -1;}
	return 0;
}

int gui_window_client_get_info(
	gui_window_client*client,struct window_ioctl_info*info
){
	struct window_ioctl_info result={0};
	if(gui_window_client_require_window(client)<0)return -1;
	if(gui_window_client_ioctl(client,WINDOW_IOC_GET_INFO,&result)<0)return -1;
	if(result.version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	client->info=result,client->info_valid=true;
	if(info)*info=result;
	return 0;
}

static bool gui_window_format_supported(
	const gui_window_client*client,uint32_t format
){
	if(!format||format>=32)return false;
	if(!client->caps_valid)return true;
	return (client->caps.supported_formats&WINDOW_FORMAT_BIT(format))!=0;
}

int gui_window_client_create(
	gui_window_client*client,const gui_window_create_options*options,uint32_t*id
){
	struct window_ioctl_create request;
	if(!options){errno=EINVAL;return -1;}
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(client->created){errno=EBUSY;return -1;}
	if(!options->width||!options->height||options->opacity>UINT8_MAX||
		(options->flags&~WINDOW_CREATE_VISIBLE)||!gui_window_format_supported(client,options->format)){
		errno=EINVAL;
		return -1;
	}
	request=(struct window_ioctl_create){
		.version=WINDOW_ABI_VERSION,
		.flags=options->flags,
		.id=options->id,
		.desktop_id=options->desktop_id,
		.x=options->x,
		.y=options->y,
		.width=options->width,
		.height=options->height,
		.border_width=options->border_width,
		.format=options->format,
		.border_argb=options->border_argb,
		.opacity=options->opacity,
		.cookie=options->cookie,
	};
	if(gui_window_client_ioctl(client,WINDOW_IOC_CREATE,&request)<0)return -1;
	client->created=true,client->info_valid=false;
	if(id)*id=request.id;
	return gui_window_client_get_info(client,NULL);
}

int gui_window_client_map(gui_window_client*client){
	void*address;
	if(gui_window_client_require_window(client)<0)return -1;
	if(client->mapping){errno=EALREADY;return -1;}
	if(!client->info_valid&&gui_window_client_get_info(client,NULL)<0)return -1;
	if(!client->info.map_size||client->info.map_size>SIZE_MAX){errno=EOVERFLOW;return -1;}
	address=client->ops->map(client->opaque,client->fd,(size_t)client->info.map_size);
	if(address==MAP_FAILED)return -1;
	if(!address){errno=ENOMEM;return -1;}
	client->mapping=address,client->mapping_size=(size_t)client->info.map_size;
	return 0;
}

int gui_window_client_remap(gui_window_client*client){
	if(gui_window_client_require_window(client)<0)return -1;
	if(gui_window_client_unmap(client)<0)return -1;
	client->info_valid=false;
	return gui_window_client_map(client);
}

void*gui_window_client_pixels(const gui_window_client*client){
	return client?client->mapping:NULL;
}

size_t gui_window_client_mapping_size(const gui_window_client*client){
	return client?client->mapping_size:0;
}

int gui_window_client_destroy(gui_window_client*client){
	bool mapped;
	int saved;
	if(gui_window_client_require_window(client)<0)return -1;
	mapped=client->mapping!=NULL;
	if(mapped&&gui_window_client_unmap(client)<0)return -1;
	if(gui_window_client_ioctl(client,WINDOW_IOC_DESTROY,NULL)<0){
		saved=errno;
		if(mapped)(void)gui_window_client_map(client);
		errno=saved;
		return -1;
	}
	client->created=false,client->info_valid=false;
	client->info=(struct window_ioctl_info){0};
	return 0;
}

int gui_window_client_move(
	gui_window_client*client,int64_t x,int64_t y,uint64_t cookie
){
	struct window_ioctl_position request={
		.version=WINDOW_ABI_VERSION,
		.x=x,
		.y=y,
		.cookie=cookie,
	};
	if(gui_window_client_require_window(client)<0)return -1;
	if(gui_window_client_ioctl(client,WINDOW_IOC_MOVE,&request)<0)return -1;
	client->info_valid=false;
	return 0;
}

int gui_window_client_resize(
	gui_window_client*client,uint32_t width,uint32_t height,uint64_t cookie
){
	struct window_ioctl_resize request={
		.version=WINDOW_ABI_VERSION,
		.width=width,
		.height=height,
		.cookie=cookie,
	};
	bool mapped;
	int saved;
	if(gui_window_client_require_window(client)<0)return -1;
	if(!width||!height){errno=EINVAL;return -1;}
	mapped=client->mapping!=NULL;
	if(mapped&&gui_window_client_unmap(client)<0)return -1;
	if(gui_window_client_ioctl(client,WINDOW_IOC_RESIZE,&request)<0){
		saved=errno;
		if(mapped)(void)gui_window_client_map(client);
		errno=saved;
		return -1;
	}
	client->info_valid=false;
	if(gui_window_client_get_info(client,NULL)<0)return -1;
	if(mapped)return gui_window_client_map(client);
	return 0;
}

int gui_window_client_set_border(
	gui_window_client*client,uint32_t width,uint32_t argb,uint64_t cookie
){
	struct window_ioctl_border request={
		.version=WINDOW_ABI_VERSION,
		.width=width,
		.argb=argb,
		.cookie=cookie,
	};
	if(gui_window_client_require_window(client)<0)return -1;
	if(gui_window_client_ioctl(client,WINDOW_IOC_SET_BORDER,&request)<0)return -1;
	client->info_valid=false;
	return 0;
}

static int gui_window_client_set_value(
	gui_window_client*client,unsigned long action,uint32_t value,uint64_t cookie
){
	struct window_ioctl_value request={
		.version=WINDOW_ABI_VERSION,
		.value=value,
		.cookie=cookie,
	};
	if(gui_window_client_require_window(client)<0)return -1;
	if(gui_window_client_ioctl(client,action,&request)<0)return -1;
	client->info_valid=false;
	return 0;
}

int gui_window_client_set_visible(
	gui_window_client*client,bool visible,uint64_t cookie
){
	return gui_window_client_set_value(client,WINDOW_IOC_SET_VISIBLE,visible?1:0,cookie);
}

int gui_window_client_set_opacity(
	gui_window_client*client,uint8_t opacity,uint64_t cookie
){
	return gui_window_client_set_value(client,WINDOW_IOC_SET_OPACITY,opacity,cookie);
}

int gui_window_client_restack(
	gui_window_client*client,uint32_t operation,uint64_t cookie
){
	if(operation!=WINDOW_RESTACK_RAISE&&operation!=WINDOW_RESTACK_LOWER){errno=EINVAL;return -1;}
	return gui_window_client_set_value(client,WINDOW_IOC_RESTACK,operation,cookie);
}

int gui_window_client_damage(
	gui_window_client*client,const gui_rect*rect,uint64_t cookie
){
	struct window_ioctl_damage request={
		.version=WINDOW_ABI_VERSION,
		.cookie=cookie,
	};
	if(gui_window_client_require_window(client)<0)return -1;
	if(!rect)request.flags=WINDOW_DAMAGE_FULL;
	else{
		if(rect->x<0||rect->y<0||!rect->width||!rect->height){errno=EINVAL;return -1;}
		request.x=(uint32_t)rect->x,request.y=(uint32_t)rect->y;
		request.width=rect->width,request.height=rect->height;
	}
	return gui_window_client_ioctl(client,WINDOW_IOC_DAMAGE,&request);
}

int gui_window_client_present(
	gui_window_client*client,bool upload_full,uint64_t cookie,uint64_t*frame
){
	struct window_ioctl_present request={
		.version=WINDOW_ABI_VERSION,
		.flags=upload_full?WINDOW_PRESENT_UPLOAD_FULL:0,
		.cookie=cookie,
	};
	if(gui_window_client_require_window(client)<0)return -1;
	if(gui_window_client_ioctl(client,WINDOW_IOC_PRESENT,&request)<0)return -1;
	if(frame)*frame=request.frame;
	if(client->info_valid)client->info.frame=request.frame;
	return 0;
}

static void gui_window_client_apply_event(
	gui_window_client*client,const struct window_event*event
){
	if(event->type==WINDOW_EVENT_CONFIGURE)client->info_valid=false;
	else if(event->type==WINDOW_EVENT_FRAME&&client->info_valid)client->info.frame=event->frame;
	else if(event->type==WINDOW_EVENT_DESTROYED){
		client->mapping=NULL,client->mapping_size=0;
		client->created=false,client->info_valid=false;
		client->info=(struct window_ioctl_info){0};
	}
}

int gui_window_client_next_event(
	gui_window_client*client,struct window_event*event
){
	if(!event){errno=EINVAL;return -1;}
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	while(client->event_partial_size<sizeof(*event)){
		size_t remaining=sizeof(*event)-client->event_partial_size;
		ssize_t length=client->ops->read(
			client->opaque,client->fd,
			client->event_partial+client->event_partial_size,remaining
		);
		if(length<0){
			if(errno==EINTR)continue;
			if(errno==EAGAIN||errno==EWOULDBLOCK)return 0;
			client->event_partial_size=0;
			return -1;
		}
		if(!length){client->event_partial_size=0;errno=EPIPE;return -1;}
		if((size_t)length>remaining){client->event_partial_size=0;errno=EPROTO;return -1;}
		client->event_partial_size+=(size_t)length;
	}
	memcpy(event,client->event_partial,sizeof(*event));
	client->event_partial_size=0;
	if(event->version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	gui_window_client_apply_event(client,event);
	return 1;
}

int gui_window_client_wait_event(
	gui_window_client*client,struct window_event*event,int timeout_ms
){
	int result;
	if(!event||timeout_ms<-1){errno=EINVAL;return -1;}
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	do result=client->ops->wait(client->opaque,client->fd,timeout_ms);
	while(result<0&&errno==EINTR);
	if(result<=0)return result;
	return gui_window_client_next_event(client,event);
}

static int gui_window_client_desktop_ioctl(
	gui_window_client*client,unsigned long action,uint32_t id,
	struct window_ioctl_desktop*desktop
){
	struct window_ioctl_desktop request={
		.version=WINDOW_ABI_VERSION,
		.id=id,
	};
	if(gui_window_client_ioctl(client,action,&request)<0)return -1;
	if(request.version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	if(desktop)*desktop=request;
	return 0;
}

int gui_window_client_desktop_create(
	gui_window_client*client,uint32_t requested,struct window_ioctl_desktop*desktop
){
	return gui_window_client_desktop_ioctl(client,WINDOW_IOC_DESKTOP_CREATE,requested,desktop);
}

int gui_window_client_desktop_destroy(gui_window_client*client,uint32_t id){
	return gui_window_client_desktop_ioctl(client,WINDOW_IOC_DESKTOP_DESTROY,id,NULL);
}

int gui_window_client_desktop_get(
	gui_window_client*client,uint32_t id,struct window_ioctl_desktop*desktop
){
	if(!desktop){errno=EINVAL;return -1;}
	return gui_window_client_desktop_ioctl(client,WINDOW_IOC_DESKTOP_GET,id,desktop);
}

int gui_window_client_desktop_activate(gui_window_client*client,uint32_t id){
	return gui_window_client_desktop_ioctl(client,WINDOW_IOC_DESKTOP_ACTIVATE,id,NULL);
}

int gui_window_client_set_desktop(gui_window_client*client,uint32_t id){
	int result;
	if(gui_window_client_require_window(client)<0)return -1;
	result=gui_window_client_desktop_ioctl(client,WINDOW_IOC_SET_DESKTOP,id,NULL);
	if(!result)client->info_valid=false;
	return result;
}

int gui_window_client_set_title(gui_window_client*client,const char*title){
	struct window_ioctl_title request;
	size_t length;
	if(!title){errno=EINVAL;return -1;}
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	length=strlen(title);
	if(length>=sizeof(request.title)){errno=ENAMETOOLONG;return -1;}
	request=(struct window_ioctl_title){.version=WINDOW_ABI_VERSION};
	memcpy(request.title,title,length+1);
	return gui_window_client_ioctl(client,WINDOW_IOC_SET_TITLE,&request);
}

static bool gui_window_clipboard_reserved_zero(const uint64_t*reserved,size_t count){
	for(size_t index=0;index<count;index++)if(reserved[index])return false;
	return true;
}

static int gui_window_client_require_clipboard(gui_window_client*client){
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(client->caps_valid&&!(client->caps.features&WINDOW_FEATURE_CLIPBOARD)){
		errno=ENOTSUP;
		return -1;
	}
	return 0;
}

static bool gui_window_clipboard_status_valid(
	const struct window_ioctl_clipboard_status*status
){
	if(status->version!=WINDOW_ABI_VERSION||status->selection!=WINDOW_SELECTION_CLIPBOARD||
		(status->flags&~WINDOW_CLIPBOARD_STATUS_OWNED)||!status->generation||
		status->length>WINDOW_CLIPBOARD_MAX_SIZE||
		!gui_window_clipboard_reserved_zero(status->reserved,3))return false;
	if(status->flags&WINDOW_CLIPBOARD_STATUS_OWNED)
		return status->format==WINDOW_CLIPBOARD_FORMAT_UTF8;
	return status->format==WINDOW_CLIPBOARD_FORMAT_NONE&&!status->length&&
		status->owner_window_id==WINDOW_UAPI_ID_AUTO&&!status->owner_pid;
}

int gui_window_client_clipboard_set_text(
	gui_window_client*client,const char*text,size_t length,uint64_t*generation
){
	struct window_ioctl_clipboard_set request={
		.version=WINDOW_ABI_VERSION,
		.selection=WINDOW_SELECTION_CLIPBOARD,
		.format=WINDOW_CLIPBOARD_FORMAT_UTF8,
		.data=length?(uintptr_t)text:0,
		.length=length,
	};
	if(length>WINDOW_CLIPBOARD_MAX_SIZE){errno=E2BIG;return -1;}
	if(length&&!text){errno=EINVAL;return -1;}
	if(gui_window_client_require_clipboard(client)<0)return -1;
	if(gui_window_client_ioctl(client,WINDOW_IOC_CLIPBOARD_SET,&request)<0)return -1;
	if(request.version!=WINDOW_ABI_VERSION||request.flags||
		request.selection!=WINDOW_SELECTION_CLIPBOARD||request.format!=WINDOW_CLIPBOARD_FORMAT_UTF8||
		request.data!=(length?(uintptr_t)text:0)||request.length!=length||!request.generation||
		!gui_window_clipboard_reserved_zero(request.reserved,3)){
		errno=EPROTO;
		return -1;
	}
	if(generation)*generation=request.generation;
	return 0;
}

int gui_window_client_clipboard_query(
	gui_window_client*client,struct window_ioctl_clipboard_status*status
){
	struct window_ioctl_clipboard_status request={
		.version=WINDOW_ABI_VERSION,
		.selection=WINDOW_SELECTION_CLIPBOARD,
	};
	if(!status){errno=EINVAL;return -1;}
	if(gui_window_client_require_clipboard(client)<0)return -1;
	if(gui_window_client_ioctl(client,WINDOW_IOC_CLIPBOARD_QUERY,&request)<0)return -1;
	if(!gui_window_clipboard_status_valid(&request)){errno=EPROTO;return -1;}
	*status=request;
	return 0;
}

static bool gui_window_clipboard_read_valid(
	const struct window_ioctl_clipboard_read*request,uint64_t address,size_t capacity,
	uint32_t flags
){
	if(request->version!=WINDOW_ABI_VERSION||request->selection!=WINDOW_SELECTION_CLIPBOARD||
		request->flags!=flags||!request->generation||
		request->data!=address||request->capacity!=capacity||
		request->length>WINDOW_CLIPBOARD_MAX_SIZE||request->copied>request->length||
		request->copied>capacity||!gui_window_clipboard_reserved_zero(request->reserved,2))return false;
	if(request->format==WINDOW_CLIPBOARD_FORMAT_NONE)
		return !request->length&&!request->copied;
	return request->format==WINDOW_CLIPBOARD_FORMAT_UTF8;
}

int gui_window_client_clipboard_read_text(
	gui_window_client*client,uint64_t generation,char*text,size_t capacity,
	bool truncate,struct window_ioctl_clipboard_read*result
){
	uint64_t address=capacity?(uintptr_t)text:0;
	struct window_ioctl_clipboard_read request={
		.version=WINDOW_ABI_VERSION,
		.flags=truncate?WINDOW_CLIPBOARD_READ_TRUNCATE:0,
		.selection=WINDOW_SELECTION_CLIPBOARD,
		.generation=generation,
		.data=address,
		.capacity=capacity,
	};
	int saved=0;
	if(capacity>WINDOW_CLIPBOARD_MAX_SIZE){errno=E2BIG;return -1;}
	if(capacity&&!text){errno=EINVAL;return -1;}
	if(gui_window_client_require_clipboard(client)<0)return -1;
	if(gui_window_client_ioctl(client,WINDOW_IOC_CLIPBOARD_READ,&request)<0){
		saved=errno;
		if(saved!=ENOSPC&&saved!=EAGAIN&&saved!=ENODATA)return -1;
	}
	if(!gui_window_clipboard_read_valid(&request,address,capacity,truncate?WINDOW_CLIPBOARD_READ_TRUNCATE:0)){
		errno=EPROTO;
		return -1;
	}
	if(result)*result=request;
	if(saved){errno=saved;return -1;}
	return 0;
}

int gui_window_client_manager_claim(
	gui_window_client*client,struct window_ioctl_manager*status
){
	struct window_ioctl_manager request={.version=WINDOW_ABI_VERSION};
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(gui_window_client_ioctl(client,WINDOW_IOC_MANAGER_CLAIM,&request)<0)return -1;
	if(request.version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	client->manager_claimed=(request.flags&WINDOW_MANAGER_CLAIMED)!=0;
	if(status)*status=request;
	return 0;
}

int gui_window_client_manager_release(gui_window_client*client){
	struct window_ioctl_manager request={.version=WINDOW_ABI_VERSION};
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(gui_window_client_ioctl(client,WINDOW_IOC_MANAGER_RELEASE,&request)<0)return -1;
	client->manager_claimed=false;
	return 0;
}

int gui_window_client_manager_status(
	gui_window_client*client,struct window_ioctl_manager*status
){
	struct window_ioctl_manager request={0};
	if(!status){errno=EINVAL;return -1;}
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(gui_window_client_ioctl(client,WINDOW_IOC_MANAGER_STATUS,&request)<0)return -1;
	if(request.version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	client->manager_claimed=(request.flags&WINDOW_MANAGER_CLAIMED)!=0;
	*status=request;
	return 0;
}

int gui_window_client_manager_window(
	gui_window_client*client,uint32_t flags,uint32_t index,uint32_t id,
	uint64_t generation,struct window_ioctl_window*window
){
	struct window_ioctl_window request={
		.version=WINDOW_ABI_VERSION,
		.flags=flags,
		.index=index,
		.id=id,
		.generation=generation,
	};
	if(!window||flags&~WINDOW_QUERY_BY_ID){errno=EINVAL;return -1;}
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(gui_window_client_ioctl(client,WINDOW_IOC_MANAGER_WINDOW,&request)<0)return -1;
	if(request.version!=WINDOW_ABI_VERSION){errno=EPROTO;return -1;}
	*window=request;
	return 0;
}

int gui_window_client_manager_action(
	gui_window_client*client,const struct window_ioctl_manager_action*action
){
	struct window_ioctl_manager_action request;
	if(!action||(action->version&&action->version!=WINDOW_ABI_VERSION)){errno=EINVAL;return -1;}
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	request=*action;
	request.version=WINDOW_ABI_VERSION;
	return gui_window_client_ioctl(client,WINDOW_IOC_MANAGER_ACTION,&request);
}

int gui_window_client_manager_activate(
	gui_window_client*client,uint32_t id,bool activate_desktop,uint64_t cookie
){
	struct window_ioctl_manager_action action={
		.action=WINDOW_MANAGER_ACTIVATE,
		.id=id,
		.value=activate_desktop?WINDOW_MANAGER_ACTIVATE_DESKTOP:0,
		.cookie=cookie,
	};
	return gui_window_client_manager_action(client,&action);
}

int gui_window_client_manager_move(
	gui_window_client*client,uint32_t id,int64_t x,int64_t y,uint64_t cookie
){
	struct window_ioctl_manager_action action={
		.action=WINDOW_MANAGER_MOVE,
		.id=id,
		.x=x,
		.y=y,
		.cookie=cookie,
	};
	return gui_window_client_manager_action(client,&action);
}

int gui_window_client_manager_resize(
	gui_window_client*client,uint32_t id,uint32_t width,uint32_t height,
	uint64_t cookie
){
	struct window_ioctl_manager_action action={
		.action=WINDOW_MANAGER_RESIZE,
		.id=id,
		.width=width,
		.height=height,
		.cookie=cookie,
	};
	if(!width||!height){errno=EINVAL;return -1;}
	return gui_window_client_manager_action(client,&action);
}

int gui_window_client_manager_set_desktop(
	gui_window_client*client,uint32_t id,uint32_t desktop_id,uint64_t cookie
){
	struct window_ioctl_manager_action action={
		.action=WINDOW_MANAGER_SET_DESKTOP,
		.id=id,
		.value=desktop_id,
		.cookie=cookie,
	};
	return gui_window_client_manager_action(client,&action);
}

int gui_window_client_manager_restack(
	gui_window_client*client,uint32_t id,uint32_t operation,uint64_t cookie
){
	struct window_ioctl_manager_action action={
		.action=operation==WINDOW_RESTACK_RAISE?WINDOW_MANAGER_RAISE:WINDOW_MANAGER_LOWER,
		.id=id,
		.cookie=cookie,
	};
	if(operation!=WINDOW_RESTACK_RAISE&&operation!=WINDOW_RESTACK_LOWER){errno=EINVAL;return -1;}
	return gui_window_client_manager_action(client,&action);
}

int gui_window_client_manager_set_visible(
	gui_window_client*client,uint32_t id,bool visible,uint64_t cookie
){
	struct window_ioctl_manager_action action={
		.action=WINDOW_MANAGER_SET_VISIBLE,
		.id=id,
		.value=visible?1:0,
		.cookie=cookie,
	};
	return gui_window_client_manager_action(client,&action);
}

int gui_window_client_manager_close_window(
	gui_window_client*client,uint32_t id
){
	struct window_ioctl_manager_action action={
		.action=WINDOW_MANAGER_CLOSE,
		.id=id,
	};
	return gui_window_client_manager_action(client,&action);
}
