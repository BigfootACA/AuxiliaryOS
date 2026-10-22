/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/window-client.h>
#include<gui/bus.h>
#include<gui/style.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<linux/input-event-codes.h>
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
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

static uint64_t gui_window_now_ms(void){
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC,&now);
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}

/*
 * Waits for the window, serving the process's bus meanwhile: what arrives on
 * it is dispatched, and its calls that run out of time fail. A callback that
 * ran ends the wait with nothing from the window, so the caller's loop draws
 * what it changed; otherwise the wait goes on for whatever time is left.
 */
static int gui_window_system_wait(void*opaque,int fd,int timeout_ms){
	uint64_t deadline=timeout_ms>0?gui_window_now_ms()+(uint64_t)timeout_ms:0;
	(void)opaque;
	for(;;){
		struct pollfd ready[2]={{.fd=fd,.events=POLLIN},{.fd=gui_bus_current(),.events=POLLIN}};
		int left=timeout_ms,result,served=0;
		if(timeout_ms>0){
			uint64_t now=gui_window_now_ms();
			left=now>=deadline?0:(int)(deadline-now);
		}
		result=poll(ready,2,gui_bus_wait_limit(left));
		if(result<0)return result;
		if(ready[1].fd>=0)served=gui_bus_dispatch();
		if(ready[0].revents&POLLNVAL){errno=EBADF;return -1;}
		if(ready[0].revents&POLLIN)return 1;
		if(ready[0].revents&POLLHUP){errno=EPIPE;return -1;}
		if(ready[0].revents&POLLERR){errno=EIO;return -1;}
		if(!left||served>0)return 0;
	}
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
	client->accessibility_claimed=false;
	client->mapping_stale=false;
	client->caps=(struct window_ioctl_caps){0};
	client->info=(struct window_ioctl_info){0};
	client->mapped_info=(struct window_ioctl_info){0};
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

int gui_window_caps_dpi(const struct window_ioctl_caps*caps,uint32_t*dpi){
	if(!caps||!dpi){errno=EINVAL;return -1;}
	if(!(caps->features&WINDOW_FEATURE_PHYSICAL_SIZE)||!caps->dpi_x||!caps->dpi_y){errno=ENODATA;return -1;}
	/* One density for both axes: square pixels differ only by rounding. */
	*dpi=(caps->dpi_x+caps->dpi_y+1U)/2U;
	return 0;
}

int gui_window_output_caps(unsigned output,struct window_ioctl_caps*caps){
	gui_window_client client;
	int r,saved;
	if(!caps){errno=EINVAL;return -1;}
	gui_window_client_init(&client);
	if(gui_window_client_open(&client,output,false)<0)return -1;
	r=gui_window_client_get_caps(&client,caps);
	saved=errno;
	(void)gui_window_client_close(&client);
	errno=saved;
	return r;
}

int gui_window_output_boot_logo(unsigned output,uint32_t flags,int64_t x,int64_t y,uint32_t size){
	gui_window_client client;
	int r,saved;
	gui_window_client_init(&client);
	if(gui_window_client_open(&client,output,false)<0)return -1;
	r=gui_window_client_boot_logo(&client,flags,x,y,size);
	saved=errno;
	(void)gui_window_client_close(&client);
	errno=saved;
	return r;
}

int gui_window_output_dpi(unsigned output,uint32_t*dpi){
	struct window_ioctl_caps caps;
	if(!dpi){errno=EINVAL;return -1;}
	if(gui_window_output_caps(output,&caps)<0)return -1;
	return gui_window_caps_dpi(&caps,dpi);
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
	if(gui_window_client_get_caps(client,NULL)==0){
		uint32_t dpi;
		/* An automatic style density follows the output the process draws on. */
		if(gui_window_caps_dpi(&client->caps,&dpi)==0)gui_style_set_output_dpi(dpi);
		return 0;
	}
	saved=errno;
	(void)client->ops->close(client->opaque,client->fd);
	gui_window_client_reset_state(client);
	errno=saved;
	return -1;
}

int gui_window_client_open(gui_window_client*client,unsigned output,bool nonblocking){
	char path[32];
	int length;
	if(output>WINDOW_OUTPUT_INDEX_MAX){errno=ERANGE;return -1;}
	length=snprintf(path,sizeof(path),"/dev/window%u",output);
	if(length<0||(size_t)length>=sizeof(path)){errno=EINVAL;return -1;}
	return gui_window_client_open_path(client,path,nonblocking);
}

int gui_window_client_unmap(gui_window_client*client){
	if(!client||!gui_window_ops_valid(client->ops)){errno=EINVAL;return -1;}
	if(!client->mapping)return 0;
	if(client->ops->unmap(client->opaque,client->mapping,client->mapping_size)<0)return -1;
	client->mapping=NULL,client->mapping_size=0;
	client->mapped_info=(struct window_ioctl_info){0};
	client->mapping_stale=false;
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
		(options->flags&~WINDOW_CREATE_FLAGS)||!gui_window_format_supported(client,options->format)){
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
	size_t attempted_size;
	int saved;
	unsigned attempt=0;
	if(gui_window_client_require_window(client)<0)return -1;
	if(client->mapping){errno=EALREADY;return -1;}
	for(;;){
		if(!client->info_valid&&gui_window_client_get_info(client,NULL)<0)return -1;
		if(!client->info.map_size||client->info.map_size>SIZE_MAX){errno=EOVERFLOW;return -1;}
		attempted_size=(size_t)client->info.map_size;
		address=client->ops->map(client->opaque,client->fd,attempted_size);
		if(address!=MAP_FAILED){
			if(!address){errno=ENOMEM;return -1;}
			client->mapping=address,client->mapping_size=attempted_size;
			client->mapped_info=client->info;
			client->mapping_stale=false;
			return 0;
		}
		saved=errno;
		if(saved!=EINVAL||attempt++>=3U){errno=saved;return -1;}
		client->info_valid=false;
		if(gui_window_client_get_info(client,NULL)<0)return -1;
		if(client->info.map_size==attempted_size){errno=saved;return -1;}
	}
}

int gui_window_client_remap(gui_window_client*client){
	if(gui_window_client_require_window(client)<0)return -1;
	if(gui_window_client_unmap(client)<0)return -1;
	client->info_valid=false;
	return gui_window_client_map(client);
}

/*
 * A manager can resize a window between its creation and the client's first
 * frame, and the kernel drops the old mapping when it does. A client that
 * draws before it has read the configure event out of its queue therefore
 * writes into pages that are no longer there. Comparing the live geometry
 * against the one the current mapping was made for catches that without
 * touching the event queue, and the configure that follows is then a no-op.
 */
int gui_window_client_sync_mapping(gui_window_client*client){
	struct window_ioctl_info info;
	if(gui_window_client_require_window(client)<0)return -1;
	if(!client->mapping)return 0;
	if(gui_window_client_get_info(client,&info)<0)return -1;
	if(info.width==client->mapped_info.width&&
		info.height==client->mapped_info.height&&
		info.stride==client->mapped_info.stride&&
		info.map_size==client->mapped_info.map_size)return 0;
	return gui_window_client_remap(client);
}

void*gui_window_client_pixels(const gui_window_client*client){
	return client?client->mapping:NULL;
}

size_t gui_window_client_mapping_size(const gui_window_client*client){
	return client?client->mapping_size:0;
}

bool gui_window_client_event_replaces_buffer(
	const gui_window_client*client,const struct window_event*event
){
	if(!event||event->version!=WINDOW_ABI_VERSION||
		event->type!=WINDOW_EVENT_CONFIGURE)return false;
	if(!client||!client->caps_valid||
		!(client->caps.features&WINDOW_FEATURE_CONFIGURE_BUFFER_EVENTS))return true;
	/* A dropped event may have been the one that carried the new buffer. */
	if(event->flags&WINDOW_EVENT_OVERFLOW)return true;
	return (event->flags&WINDOW_EVENT_CONFIGURE_BUFFER_CHANGED)!=0;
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

int gui_window_client_boot_logo(
	gui_window_client*client,uint32_t flags,int64_t x,int64_t y,uint32_t size
){
	struct window_ioctl_boot_logo request={
		.version=WINDOW_ABI_VERSION,.flags=flags,.x=x,.y=y,.size=size,
	};
	return gui_window_client_ioctl(client,WINDOW_IOC_BOOT_LOGO,&request);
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
	int saved;
	if(gui_window_client_require_window(client)<0)return -1;
	if(client->mapping_stale){errno=EAGAIN;return -1;}
	if(!rect)request.flags=WINDOW_DAMAGE_FULL;
	else{
		if(rect->x<0||rect->y<0||!rect->width||!rect->height){errno=EINVAL;return -1;}
		request.x=(uint32_t)rect->x,request.y=(uint32_t)rect->y;
		request.width=rect->width,request.height=rect->height;
	}
	if(gui_window_client_ioctl(client,WINDOW_IOC_DAMAGE,&request)==0)return 0;
	saved=errno;
	if(saved==EINVAL&&client->mapping){
		const struct window_ioctl_info mapped=client->mapped_info;
		client->info_valid=false;
		if(gui_window_client_get_info(client,NULL)==0&&(
			client->info.width!=mapped.width||client->info.height!=mapped.height||
			client->info.format!=mapped.format||client->info.stride!=mapped.stride||
			client->info.buffer_size!=mapped.buffer_size||client->info.map_size!=mapped.map_size
		)){
			client->mapping_stale=true;
			errno=EAGAIN;
			return -1;
		}
	}
	errno=saved;
	return -1;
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
	if(client->mapping_stale){errno=EAGAIN;return -1;}
	if(gui_window_client_ioctl(client,WINDOW_IOC_PRESENT,&request)<0)return -1;
	if(frame)*frame=request.frame;
	if(client->info_valid)client->info.frame=request.frame;
	return 0;
}

int gui_window_client_blit2d_fill(
	gui_window_client*client,const gui_rect*rect,uint32_t argb,uint64_t cookie
){
	struct window_ioctl_blit2d request={
		.version=WINDOW_ABI_VERSION,
		.cookie=cookie,
		.argb=argb,
	};
	if(gui_window_client_require_window(client)<0)return -1;
	if(!(client->caps.features&WINDOW_FEATURE_BLIT2D)){errno=ENOTSUP;return -1;}
	if(!rect)request.flags=WINDOW_BLIT2D_FILL_FULL;
	else{
		if(rect->x<0||rect->y<0||!rect->width||!rect->height){errno=EINVAL;return -1;}
		request.x=(uint32_t)rect->x,request.y=(uint32_t)rect->y;
		request.width=rect->width,request.height=rect->height;
	}
	return gui_window_client_ioctl(client,WINDOW_IOC_BLIT2D_FILL,&request);
}

int gui_window_client_blit2d_status(
	gui_window_client*client,struct window_ioctl_blit2d_status*status
){
	if(!status){errno=EINVAL;return -1;}
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(!client->caps_valid&&gui_window_client_get_caps(client,NULL)<0)return -1;
	if(!(client->caps.features&WINDOW_FEATURE_BLIT2D)){errno=ENOTSUP;return -1;}
	return gui_window_client_ioctl(client,WINDOW_IOC_BLIT2D_STATUS,status);
}

static void gui_window_client_apply_event(
	gui_window_client*client,const struct window_event*event
){
	if(event->type==WINDOW_EVENT_CONFIGURE){
		client->info_valid=false;
		if(gui_window_client_event_replaces_buffer(client,event))client->mapping_stale=true;
	}
	else if(event->type==WINDOW_EVENT_FRAME&&client->info_valid)client->info.frame=event->frame;
	else if(event->type==WINDOW_EVENT_DESTROYED){
		/* Keep the VMA reachable so close() can release an external destroy. */
		client->created=false,client->info_valid=false;
		client->info=(struct window_ioctl_info){0};
	}
}

/*
 * Alt+Tab belongs to the window manager, which only observes the global copy
 * of every key and cannot stop delivery. Drop the Tab here so switching
 * windows does not also type into the focused application. The manager's own
 * global copies keep the flag and pass straight through.
 */
static bool gui_window_client_reserved_key(
	gui_window_client*client,const struct window_event*event
){
	if(event->flags&WINDOW_EVENT_GLOBAL)return false;
	if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT||
		event->type==WINDOW_EVENT_KEYBOARD_RESET){
		client->alt_held=false;
		return false;
	}
	if(event->type!=WINDOW_EVENT_KEYBOARD_KEY)return false;
	switch(event->input.input_code){
	case KEY_LEFTALT:
	case KEY_RIGHTALT:
		client->alt_held=event->input.input_value!=0;
		return false;
	case KEY_TAB:return client->alt_held;
	default:return false;
	}
}

static int gui_window_client_read_event(
	gui_window_client*client,struct window_event*event
){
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

int gui_window_client_next_event(
	gui_window_client*client,struct window_event*event
){
	int result;
	if(!event){errno=EINVAL;return -1;}
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	while((result=gui_window_client_read_event(client,event))>0)
		if(!gui_window_client_reserved_key(client,event))return result;
	return result;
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
	gui_window_client*client,unsigned long action,uint32_t flags,uint32_t id,
	struct window_ioctl_desktop*desktop
){
	struct window_ioctl_desktop request={
		.version=WINDOW_ABI_VERSION,
		.flags=flags,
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
	return gui_window_client_desktop_ioctl(client,WINDOW_IOC_DESKTOP_CREATE,0,requested,desktop);
}

int gui_window_client_desktop_destroy(gui_window_client*client,uint32_t id){
	return gui_window_client_desktop_ioctl(client,WINDOW_IOC_DESKTOP_DESTROY,0,id,NULL);
}

int gui_window_client_desktop_get(
	gui_window_client*client,uint32_t id,struct window_ioctl_desktop*desktop
){
	if(!desktop){errno=EINVAL;return -1;}
	return gui_window_client_desktop_ioctl(client,WINDOW_IOC_DESKTOP_GET,0,id,desktop);
}

int gui_window_client_desktop_get_index(
	gui_window_client*client,uint32_t index,struct window_ioctl_desktop*desktop
){
	if(!desktop){errno=EINVAL;return -1;}
	return gui_window_client_desktop_ioctl(
		client,WINDOW_IOC_DESKTOP_GET,WINDOW_DESKTOP_QUERY_BY_INDEX,index,desktop
	);
}

int gui_window_client_desktop_activate(gui_window_client*client,uint32_t id){
	return gui_window_client_desktop_ioctl(client,WINDOW_IOC_DESKTOP_ACTIVATE,0,id,NULL);
}

int gui_window_client_set_desktop(gui_window_client*client,uint32_t id){
	int result;
	if(gui_window_client_require_window(client)<0)return -1;
	result=gui_window_client_desktop_ioctl(client,WINDOW_IOC_SET_DESKTOP,0,id,NULL);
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

int gui_window_client_manager_snapshot(
	gui_window_client*client,uint32_t id,uint64_t generation,
	uint32_t width,uint32_t height,uint32_t format,void*buffer,size_t capacity,
	struct window_ioctl_manager_snapshot*result
){
	struct window_ioctl_manager_snapshot request={
		.version=WINDOW_ABI_VERSION,
		.id=id,
		.format=format,
		.width=width,
		.height=height,
		.data=(uintptr_t)buffer,
		.capacity=capacity,
		.generation=generation,
	};
	uint64_t expected;
	if(!id||id==WINDOW_UAPI_ID_AUTO||!width||!height||!buffer){errno=EINVAL;return -1;}
	if(width>WINDOW_MANAGER_SNAPSHOT_MAX_WIDTH||height>WINDOW_MANAGER_SNAPSHOT_MAX_HEIGHT||
		(uint64_t)width*height>WINDOW_MANAGER_SNAPSHOT_MAX_PIXELS){errno=E2BIG;return -1;}
	switch(format){
	case WINDOW_FORMAT_RGB565:case WINDOW_FORMAT_BGR565:
		expected=(uint64_t)width*height*2U;
		break;
	case WINDOW_FORMAT_RGB888:case WINDOW_FORMAT_BGR888:
		expected=(uint64_t)width*height*3U;
		break;
	case WINDOW_FORMAT_ARGB8888:case WINDOW_FORMAT_ABGR8888:
	case WINDOW_FORMAT_BGRA8888:case WINDOW_FORMAT_RGBA8888:
		expected=(uint64_t)width*height*4U;
		break;
	default:errno=ENOTSUP;return -1;
	}
	if(expected>capacity){errno=ENOSPC;return -1;}
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(client->caps_valid&&!(client->caps.features&WINDOW_FEATURE_MANAGER_SNAPSHOT)){
		errno=ENOTSUP;
		return -1;
	}
	if(gui_window_client_ioctl(client,WINDOW_IOC_MANAGER_SNAPSHOT,&request)<0)return -1;
	if(request.version!=WINDOW_ABI_VERSION||request.flags||request.id!=id||
		request.format!=format||request.width!=width||request.height!=height||
		request.stride!=expected/height||request.data!=(uintptr_t)buffer||
		request.capacity!=capacity||request.copied!=expected||
		request.reserved0||request.reserved[0]||request.reserved[1]||request.reserved[2]){
		errno=EPROTO;
		return -1;
	}
	if(result)*result=request;
	return 0;
}

int gui_window_client_manager_capture(
	gui_window_client*client,uint32_t format,void*buffer,size_t capacity,
	struct window_ioctl_manager_capture*result
){
	struct window_ioctl_manager_capture request={
		.version=WINDOW_ABI_VERSION,
		.format=format,
		.data=(uintptr_t)buffer,
		.capacity=buffer?capacity:0,
	};
	uint64_t size;
	if(!result){errno=EINVAL;return -1;}
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(client->caps_valid&&!(client->caps.features&WINDOW_FEATURE_MANAGER_CAPTURE)){
		errno=ENOTSUP;
		return -1;
	}
	if(gui_window_client_ioctl(client,WINDOW_IOC_MANAGER_CAPTURE,&request)<0)return -1;
	size=(uint64_t)request.stride*request.height;
	if(request.version!=WINDOW_ABI_VERSION||request.flags||request.format!=format||
		!request.width||!request.height||request.stride<request.width||
		request.data!=(uintptr_t)buffer||request.copied!=(buffer?size:0)||
		request.reserved[0]||request.reserved[1]||request.reserved[2]||request.reserved[3]){
		errno=EPROTO;
		return -1;
	}
	*result=request;
	return 0;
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
	return gui_window_client_manager_move_deferred(client,id,x,y,cookie,false);
}

int gui_window_client_manager_move_deferred(
	gui_window_client*client,uint32_t id,int64_t x,int64_t y,uint64_t cookie,
	bool defer
){
	struct window_ioctl_manager_action action={
		.action=WINDOW_MANAGER_MOVE,
		.id=id,
		.value=defer?WINDOW_MANAGER_MOVE_DEFER:0,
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

int gui_window_client_manager_set_border(
	gui_window_client*client,uint32_t id,uint32_t width,uint32_t argb,
	uint64_t cookie
){
	struct window_ioctl_manager_action action={
		.action=WINDOW_MANAGER_SET_BORDER,
		.id=id,
		.value=argb,
		.width=width,
		.cookie=cookie,
	};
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

int gui_window_client_manager_inject_key(
	gui_window_client*client,uint32_t window_id,uint32_t keycode,bool pressed,
	uint64_t cookie
){
	struct window_ioctl_manager_action action={
		.action=WINDOW_MANAGER_INJECT_KEY,
		.id=window_id,
		.value=keycode,
		.x=pressed?1:0,
		.cookie=cookie,
	};
	return gui_window_client_manager_action(client,&action);
}

static int gui_window_client_require_accessibility(gui_window_client*client){
	if(!gui_window_client_is_open(client)){errno=EBADF;return -1;}
	if(client->caps_valid&&!(client->caps.features&WINDOW_FEATURE_ACCESSIBILITY)){
		errno=ENOTSUP;
		return -1;
	}
	return 0;
}

static int gui_window_accessibility_add_text(
	const char*value,size_t length,size_t*total
){
	if(length&&!value){errno=EINVAL;return -1;}
	if(length>UINT32_MAX||length>WINDOW_ACCESSIBILITY_TEXT_MAX||
		*total>WINDOW_ACCESSIBILITY_TEXT_MAX-length){
		errno=E2BIG;
		return -1;
	}
	*total+=length;
	return 0;
}

static int gui_window_accessibility_copy_text(
	char*text,size_t capacity,size_t*offset,const char*value,size_t length,
	uint32_t*start
){
	if(*offset>capacity||*offset>UINT32_MAX||length>capacity-*offset){errno=EOVERFLOW;return -1;}
	*start=(uint32_t)*offset;
	if(length)memcpy(text+*offset,value,length);
	*offset+=length;
	return 0;
}

int gui_window_client_accessibility_set(
	gui_window_client*client,const gui_accessibility_tree*tree,uint64_t*generation
){
	struct window_accessibility_node*packed_nodes=NULL;
	char*packed_text=NULL;
	struct window_ioctl_accessibility_set request;
	size_t text_length=0,offset=0;
	int r;
	if(!tree||tree->count>tree->capacity||tree->count>WINDOW_ACCESSIBILITY_NODE_MAX||
		(tree->count&&!tree->nodes)){errno=EINVAL;return -1;}
	if(gui_window_client_require_window(client)<0||
		gui_window_client_require_accessibility(client)<0)return -1;
	for(size_t index=0;index<tree->count;index++){
		const gui_accessibility_node*node=&tree->nodes[index];
		if(node->id==GUI_ACCESSIBILITY_ID_NONE||node->role>=GUI_ACCESSIBILITY_ROLE_COUNT||
			node->state&~UINT32_C(0x000001ff)||
			node->actions&~((UINT32_C(1)<<GUI_ACCESSIBILITY_ACTION_COUNT)-1U)||
			(node->numeric&&(node->value_minimum>node->value_maximum||
				node->value_now<node->value_minimum||node->value_now>node->value_maximum||
				node->value_step<=0))||
			(!node->numeric&&(node->value_now||node->value_minimum||node->value_maximum||node->value_step))){
			errno=EINVAL;
			return -1;
		}
		if(gui_window_accessibility_add_text(node->name,node->name_length,&text_length)<0||
			gui_window_accessibility_add_text(node->value,node->value_length,&text_length)<0||
			gui_window_accessibility_add_text(
				node->description,node->description_length,&text_length
			)<0)return -1;
	}
	if(tree->count&&!(packed_nodes=calloc(tree->count,sizeof(*packed_nodes))))return -1;
	if(text_length&&!(packed_text=malloc(text_length))){free(packed_nodes);return -1;}
	for(size_t index=0;index<tree->count;index++){
		const gui_accessibility_node*source=&tree->nodes[index];
		struct window_accessibility_node*node=&packed_nodes[index];
		node->id=source->id,node->parent_id=source->parent_id;
		node->role=(uint32_t)source->role,node->state=source->state;
		node->actions=source->actions,node->flags=source->numeric?WINDOW_ACCESSIBILITY_NODE_NUMERIC:0;
		node->x=source->frame.x,node->y=source->frame.y;
		node->width=source->frame.width,node->height=source->frame.height;
		node->value_now=source->value_now,node->value_minimum=source->value_minimum;
		node->value_maximum=source->value_maximum,node->value_step=source->value_step;
		r=gui_window_accessibility_copy_text(
			packed_text,text_length,&offset,source->name,source->name_length,&node->name_offset
		);
		if(r<0)goto out;
		node->name_length=(uint32_t)source->name_length;
		r=gui_window_accessibility_copy_text(
			packed_text,text_length,&offset,source->value,source->value_length,&node->value_offset
		);
		if(r<0)goto out;
		node->value_length=(uint32_t)source->value_length;
		r=gui_window_accessibility_copy_text(
			packed_text,text_length,&offset,source->description,source->description_length,
			&node->description_offset
		);
		if(r<0)goto out;
		node->description_length=(uint32_t)source->description_length;
	}
	request=(struct window_ioctl_accessibility_set){
		.version=WINDOW_ABI_VERSION,
		.nodes=(uintptr_t)packed_nodes,
		.node_count=(uint32_t)tree->count,
		.text=(uintptr_t)packed_text,
		.text_length=text_length,
	};
	if(gui_window_client_ioctl(client,WINDOW_IOC_ACCESSIBILITY_SET,&request)<0){r=-1;goto out;}
	if(request.version!=WINDOW_ABI_VERSION||request.generation==0||request.node_count!=tree->count||
		request.text_length!=text_length){errno=EPROTO;r=-1;goto out;}
	if(generation)*generation=request.generation;
	r=0;
out:
	free(packed_nodes);
	free(packed_text);
	return r;
}

int gui_window_client_accessibility_claim(
	gui_window_client*client,struct window_ioctl_accessibility_owner*status
){
	struct window_ioctl_accessibility_owner request={.version=WINDOW_ABI_VERSION};
	if(gui_window_client_require_accessibility(client)<0)return -1;
	if(gui_window_client_ioctl(client,WINDOW_IOC_ACCESSIBILITY_CLAIM,&request)<0)return -1;
	if(request.version!=WINDOW_ABI_VERSION||request.flags&~WINDOW_ACCESSIBILITY_OWNER_CLAIMED||
		!request.generation){errno=EPROTO;return -1;}
	client->accessibility_claimed=true;
	if(status)*status=request;
	return 0;
}

int gui_window_client_accessibility_release(gui_window_client*client){
	struct window_ioctl_accessibility_owner request={.version=WINDOW_ABI_VERSION};
	if(gui_window_client_require_accessibility(client)<0)return -1;
	if(gui_window_client_ioctl(client,WINDOW_IOC_ACCESSIBILITY_RELEASE,&request)<0)return -1;
	client->accessibility_claimed=false;
	return 0;
}

int gui_window_client_accessibility_status(
	gui_window_client*client,struct window_ioctl_accessibility_owner*status
){
	struct window_ioctl_accessibility_owner request={0};
	if(!status){errno=EINVAL;return -1;}
	if(gui_window_client_require_accessibility(client)<0)return -1;
	if(gui_window_client_ioctl(client,WINDOW_IOC_ACCESSIBILITY_STATUS,&request)<0)return -1;
	if(request.version!=WINDOW_ABI_VERSION||request.flags&~WINDOW_ACCESSIBILITY_OWNER_CLAIMED||
		!request.generation){errno=EPROTO;return -1;}
	client->accessibility_claimed=(request.flags&WINDOW_ACCESSIBILITY_OWNER_CLAIMED)!=0;
	*status=request;
	return 0;
}

int gui_window_client_accessibility_window(
	gui_window_client*client,uint32_t flags,uint32_t index,uint32_t id,
	uint64_t generation,struct window_ioctl_accessibility_window*window
){
	struct window_ioctl_accessibility_window request={
		.version=WINDOW_ABI_VERSION,
		.flags=flags,
		.index=index,
		.id=id,
		.generation=generation,
	};
	if(!window||flags&~WINDOW_ACCESSIBILITY_QUERY_BY_ID){errno=EINVAL;return -1;}
	if(gui_window_client_require_accessibility(client)<0)return -1;
	if(gui_window_client_ioctl(client,WINDOW_IOC_ACCESSIBILITY_WINDOW,&request)<0)return -1;
	if(request.version!=WINDOW_ABI_VERSION||request.generation==0||
		request.node_count>WINDOW_ACCESSIBILITY_NODE_MAX||
		request.text_length>WINDOW_ACCESSIBILITY_TEXT_MAX){errno=EPROTO;return -1;}
	*window=request;
	return 0;
}

int gui_window_client_accessibility_read(
	gui_window_client*client,uint32_t flags,uint32_t id,uint64_t generation,
	struct window_accessibility_node*nodes,size_t node_capacity,char*text,
	size_t text_capacity,struct window_ioctl_accessibility_read*result
){
	struct window_ioctl_accessibility_read request={
		.version=WINDOW_ABI_VERSION,
		.flags=flags,
		.id=id,
		.generation=generation,
		.nodes=(uintptr_t)nodes,
		.node_capacity=node_capacity,
		.text=(uintptr_t)text,
		.text_capacity=text_capacity,
	};
	int saved=0;
	if(!result||flags&~WINDOW_ACCESSIBILITY_QUERY_BY_ID||!generation||
		node_capacity>WINDOW_ACCESSIBILITY_NODE_MAX||text_capacity>WINDOW_ACCESSIBILITY_TEXT_MAX||
		(node_capacity&&!nodes)||(text_capacity&&!text)){errno=EINVAL;return -1;}
	if(gui_window_client_require_accessibility(client)<0)return -1;
	if(gui_window_client_ioctl(client,WINDOW_IOC_ACCESSIBILITY_READ,&request)<0){
		saved=errno;
		if(saved!=ENOSPC&&saved!=EAGAIN)return -1;
	}
	if(request.version!=WINDOW_ABI_VERSION||request.id!=id||
		request.nodes!=(uintptr_t)nodes||request.node_capacity!=node_capacity||
		request.text!=(uintptr_t)text||request.text_capacity!=text_capacity||
		request.node_count>WINDOW_ACCESSIBILITY_NODE_MAX||
		request.text_length>WINDOW_ACCESSIBILITY_TEXT_MAX||!request.generation){
		errno=EPROTO;
		return -1;
	}
	*result=request;
	if(saved){errno=saved;return -1;}
	return 0;
}

int gui_window_client_accessibility_action(
	gui_window_client*client,uint32_t id,uint64_t generation,uint64_t node_id,
	gui_accessibility_action action,int64_t value,uint64_t cookie
){
	struct window_ioctl_accessibility_action request={
		.version=WINDOW_ABI_VERSION,
		.id=id,
		.action=(uint32_t)action,
		.generation=generation,
		.node_id=node_id,
		.value=value,
		.cookie=cookie,
	};
	if(action>=GUI_ACCESSIBILITY_ACTION_COUNT||!generation||!node_id){errno=EINVAL;return -1;}
	if(gui_window_client_require_accessibility(client)<0)return -1;
	return gui_window_client_ioctl(client,WINDOW_IOC_ACCESSIBILITY_ACTION,&request);
}
