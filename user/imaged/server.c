/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * imaged on the bus. Each call is answered as it is dispatched, decoding
 * inline, so the cache never needs a lock; the answer shares the cached
 * memfd, which the kernel passes on read only.
 */

#include"imaged.h"
#include<errno.h>
#include<ipcbus.h>
#include<poll.h>
#include<string.h>
#include<unistd.h>

static int32_t imaged_reply_error(ipcbus_call*call,int error){
	const char*name;
	if(error<=0)error=EIO;
	switch(error){
		case ENOENT:name=IMAGED_ERROR "NotFound";break;
		case EINVAL:name=IMAGED_ERROR "InvalidArguments";break;
		case ENOTSUP:name=IMAGED_ERROR "UnknownFormat";break;
		case E2BIG:
		case EFBIG:name=IMAGED_ERROR "TooLarge";break;
		default:name=IMAGED_ERROR "Failed";break;
	}
	(void)ipcbus_reply_error(call,-error,name,strerror(error));
	return -error;
}

static int32_t imaged_reply_writer(ipcbus_call*call,ipcbus_writer*writer){
	int32_t result;
	if(writer->error)result=imaged_reply_error(call,writer->error);
	else if(ipcbus_reply_writer(call,0,writer)<0)result=-errno;
	else result=0;
	ipcbus_writer_fini(writer);
	return result;
}

static void imaged_write_int(ipcbus_writer*writer,const char*key,uint64_t value){
	ipcbus_write_key(writer,key);
	ipcbus_write_int(writer,(int64_t)value);
}

/* {key: name, size} as a request of type: -1 and errno for one that is not. */
static int imaged_request_read(
	ipcbus_view value,const char*key,uint32_t type,struct imaged_request*request
){
	const char*name;
	size_t length;
	int64_t size=0;
	ipcbus_view field;
	bool animate=false;
	memset(request,0,sizeof(*request));
	request->type=type;
	name=ipcbus_view_string(ipcbus_view_get(value,key),&length);
	if(!name||!length||length>=sizeof(request->name)||memchr(name,0,length)){errno=EINVAL;return -1;}
	memcpy(request->name,name,length);
	field=ipcbus_view_get(value,"size");
	if(field.at&&(!ipcbus_view_int(field,&size)||size<0)){errno=EINVAL;return -1;}
	if(size>IMAGED_MAX_SIZE){errno=E2BIG;return -1;}
	request->size=(uint32_t)size;
	field=ipcbus_view_get(value,"animate");
	if(field.at&&!ipcbus_view_bool(field,&animate)){errno=EINVAL;return -1;}
	request->animate=animate;
	return 0;
}

static int imaged_image_check(const imaged_image*image,int animate){
	uint64_t frame;
	if(!image->width||!image->height||!image->stride||!image->frame_count||
		image->frame_count>IMAGED_MAX_FRAMES||!image->frames)return EPROTO;
	if(!animate&&image->frame_count!=1)return EPROTO;
	if(imaged_layout_check(
		image->width,image->height,image->stride,image->frame_count,
		image->bytes,&frame
	))return EPROTO;
	for(uint32_t index=0;index<image->frame_count;index++)
		if(image->frames[index].offset!=frame*index)return EPROTO;
	return 0;
}

static int32_t imaged_answer(ipcbus_call*call,const ipcbus_message*message,imaged_cache*cache,const char*key,uint32_t type){
	struct imaged_request request;
	imaged_image image;
	ipcbus_writer writer;
	if(imaged_request_read(message->value,key,type,&request)<0){
		cache->stats.failures++;
		return imaged_reply_error(call,errno);
	}
	if(imaged_cache_lookup(cache,&request,&image)<0)return imaged_reply_error(call,errno);
	if(imaged_image_check(&image,request.animate)<0)return imaged_reply_error(call,EPROTO);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	imaged_write_int(&writer,"width",image.width);
	imaged_write_int(&writer,"height",image.height);
	imaged_write_int(&writer,"stride",image.stride);
	imaged_write_int(&writer,"bytes",image.bytes);
	if(request.animate){
		imaged_write_int(&writer,"frame_count",image.frame_count);
		imaged_write_int(&writer,"loop_count",image.loop_count);
		imaged_write_int(&writer,"duration_ms",image.duration_ms);
		ipcbus_write_key(&writer,"frame_offsets");
		ipcbus_write_array_begin(&writer);
		for(uint32_t index=0;index<image.frame_count;index++)
			ipcbus_write_int(&writer,image.frames[index].offset);
		ipcbus_write_array_end(&writer);
		ipcbus_write_key(&writer,"frame_delays_ms");
		ipcbus_write_array_begin(&writer);
		for(uint32_t index=0;index<image.frame_count;index++)
			ipcbus_write_int(&writer,image.frames[index].delay_ms);
		ipcbus_write_array_end(&writer);
	}
	ipcbus_write_key(&writer,"pixels");
	ipcbus_write_shm(&writer,image.fd,0,image.bytes,false);
	ipcbus_write_map_end(&writer);
	return imaged_reply_writer(call,&writer);
}

static int32_t imaged_on_icon(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	(void)bus;
	return imaged_answer(call,message,userdata,"name",IMAGED_REQUEST_ICON);
}

static int32_t imaged_on_file(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	(void)bus;
	if(message->uid!=geteuid())return imaged_reply_error(call,EACCES);
	return imaged_answer(call,message,userdata,"path",IMAGED_REQUEST_FILE);
}

static int32_t imaged_on_stats(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	struct imaged_stats stats={0};
	ipcbus_writer writer;
	(void)bus;
	if(message->uid!=geteuid())return imaged_reply_error(call,EACCES);
	imaged_cache_stats(userdata,&stats);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	imaged_write_int(&writer,"hits",stats.hits);
	imaged_write_int(&writer,"misses",stats.misses);
	imaged_write_int(&writer,"failures",stats.failures);
	imaged_write_int(&writer,"evictions",stats.evictions);
	imaged_write_int(&writer,"entries",stats.entries);
	imaged_write_int(&writer,"bytes",stats.bytes);
	imaged_write_int(&writer,"budget",stats.budget);
	ipcbus_write_map_end(&writer);
	return imaged_reply_writer(call,&writer);
}

int imaged_open(int bus,const char*path,imaged_cache*cache){
	if(bus<0||!path||path[0]!='/'||!cache){errno=EINVAL;return -1;}
	if(ipcbus_set_mode(bus,0555)<0||
		ipcbus_create_method(bus,path,"Icon",imaged_on_icon,cache)<0||
		ipcbus_set_mode(bus,0500)<0||
		ipcbus_create_method(bus,path,"File",imaged_on_file,cache)<0||
		ipcbus_create_method(bus,path,"Stats",imaged_on_stats,cache)<0)return -1;
	return 0;
}

int imaged_serve(const char*path,imaged_cache*cache,volatile sig_atomic_t*stop){
	int bus,result=0,saved=0;
	if(!stop){errno=EINVAL;return -1;}
	if((bus=ipcbus_create())<0)return -1;
	if(imaged_open(bus,path,cache)<0)result=-1,saved=errno;
	while(!result&&!*stop){
		struct pollfd ready={.fd=bus,.events=POLLIN};
		/* A signal ends the wait, and the loop sees *stop. */
		if(poll(&ready,1,-1)<0){
			if(errno==EINTR)continue;
			result=-1,saved=errno;
			break;
		}
		if(ipcbus_poll(bus,0)<0&&errno!=EINTR)result=-1,saved=errno;
	}
	(void)ipcbus_destroy(bus);
	if(result<0)errno=saved;
	return result;
}
