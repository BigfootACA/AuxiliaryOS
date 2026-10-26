/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/image-client.h>
#include<gui/bus.h>
#include<errno.h>
#include<ipcbus.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/mman.h>

/* imaged decodes inline; a large photograph may take this long. */
#define GUI_IMAGE_CLIENT_TIMEOUT_MS 5000

/* Calls name at path with what writer holds, which it finishes with; the answer stays in result. */
static int gui_image_client_call(
	int bus,const char*path,const char*name,ipcbus_writer*writer,ipcbus_result*result
){
	int called;
	if(writer->error){
		errno=writer->error;
		ipcbus_writer_fini(writer);
		return -1;
	}
	result->timeout_ms=GUI_IMAGE_CLIENT_TIMEOUT_MS;
	called=ipcbus_call_method_writer(bus,path?:IMAGED_BUS_PATH,name,writer,result);
	ipcbus_writer_fini(writer);
	if(called<0)return -1;
	if(result->status<0){
		errno=-result->status;
		ipcbus_result_release(bus,result);
		return -1;
	}
	return 0;
}

static bool gui_image_client_number(ipcbus_view map,const char*key,uint64_t maximum,uint64_t*value){
	int64_t number;
	if(!ipcbus_view_int(ipcbus_view_get(map,key),&number)||number<0||(uint64_t)number>maximum)return false;
	*value=(uint64_t)number;
	return true;
}

static int gui_image_client_frames(
	ipcbus_view result,uint32_t*frame_count,uint32_t*loop_count,
	uint64_t*duration_ms,image_frame**frames
){
	ipcbus_view offsets=ipcbus_view_get(result,"frame_offsets");
	ipcbus_view delays=ipcbus_view_get(result,"frame_delays_ms");
	uint64_t count=1,loops=0,duration=0,total=0;
	image_frame*parsed;
	if(!frame_count||!loop_count||!duration_ms||!frames)return EINVAL;
	if(!gui_image_client_number(result,"frame_count",IMAGED_MAX_FRAMES,&count)||
		!gui_image_client_number(result,"loop_count",IMAGE_LOOP_LIMIT,&loops)||
		!gui_image_client_number(result,"duration_ms",IMAGE_DURATION_LIMIT,&duration)||
		!count||IMAGED_MAX_FRAMES<count)return EPROTO;
	if(!offsets.at||!delays.at||ipcbus_view_count(offsets)!=count||
		ipcbus_view_count(delays)!=count)return EPROTO;
	if(!(parsed=calloc((size_t)count,sizeof(*parsed))))return ENOMEM;
	for(size_t index=0;index<count;index++){
		int64_t offset=0,delay=0;
		if(!ipcbus_view_int(ipcbus_view_at(offsets,index),&offset)||
			offset<0||offset>UINT32_MAX)goto bad;
		if(!ipcbus_view_int(ipcbus_view_at(delays,index),&delay)||
			delay<0||(uint64_t)delay>IMAGE_FRAME_DELAY_LIMIT)goto bad;
		if(count>1&&delay<IMAGE_FRAME_DELAY_MIN)goto bad;
		parsed[index]=(image_frame){(uint32_t)offset,(uint32_t)delay};
		total+=parsed[index].delay_ms;
		if(total>IMAGE_DURATION_LIMIT)goto bad;
	}
	if(total!=duration)goto bad;
	*frame_count=(uint32_t)count;
	*loop_count=(uint32_t)loops;
	*duration_ms=duration;
	*frames=parsed;
	return 0;
bad:
	free(parsed);
	return EPROTO;
}

static int gui_image_client_attach_mode(
	const char*path,uint32_t type,const char*name,uint32_t size,bool animate,
	gui_image_view*view,uint32_t*frame_count,uint32_t*loop_count,
	uint64_t*duration_ms,image_frame**frames
){
	ipcbus_result result={0};
	ipcbus_shm_ref ref;
	ipcbus_writer writer;
	uint64_t width,height,stride,total,frame,bytes;
	image_frame*parsed=NULL;
	void*pixels;
	int bus,saved;
	if(!name||!name[0]||!view||strlen(name)>=IMAGED_NAME_MAX){errno=EINVAL;return -1;}
	if(type!=IMAGED_REQUEST_ICON&&type!=IMAGED_REQUEST_FILE){errno=EINVAL;return -1;}
	if(animate&&(!frame_count||!loop_count||!duration_ms||!frames)){errno=EINVAL;return -1;}
	if((bus=gui_bus())<0)return -1;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,type==IMAGED_REQUEST_ICON?"name":"path");
	ipcbus_write_string(&writer,name);
	if(size){
		ipcbus_write_key(&writer,"size");
		ipcbus_write_int(&writer,size);
	}
	if(animate){
		ipcbus_write_key(&writer,"animate");
		ipcbus_write_bool(&writer,true);
	}
	ipcbus_write_map_end(&writer);
	if(gui_image_client_call(bus,path,type==IMAGED_REQUEST_ICON?"Icon":"File",&writer,&result)<0)return -1;
	if(!gui_image_client_number(result.value,"width",IMAGE_WIDTH_LIMIT,&width)||!width||
		!gui_image_client_number(result.value,"height",IMAGE_HEIGHT_LIMIT,&height)||!height||
		width*height>IMAGE_PIXEL_LIMIT||
		!gui_image_client_number(result.value,"stride",UINT32_MAX,&stride)||
		!gui_image_client_number(result.value,"bytes",IMAGE_OUTPUT_LIMIT,&bytes)){
		ipcbus_result_release(bus,&result);
		errno=EPROTO;
		return -1;
	}
	if(animate){
		int error=gui_image_client_frames(
			result.value,frame_count,loop_count,duration_ms,&parsed
		);
		if(error){
			ipcbus_result_release(bus,&result);
			errno=error;
			return -1;
		}
	}else{
		if(frame_count)*frame_count=1;
		if(loop_count)*loop_count=0;
		if(duration_ms)*duration_ms=0;
	}
	if(imaged_layout_check(
		width,height,stride,animate?*frame_count:1U,bytes,&frame
	)){
		free(parsed);
		ipcbus_result_release(bus,&result);
		errno=EPROTO;
		return -1;
	}
	total=bytes;
	if(!total||total>SIZE_MAX||
		ipcbus_view_take_shm(ipcbus_view_get(result.value,"pixels"),&ref)<0){
		free(parsed);
		ipcbus_result_release(bus,&result);
		errno=EPROTO;
		return -1;
	}
	ipcbus_result_release(bus,&result);
	if(ref.size<total||ref.offset>SIZE_MAX||ref.size>SIZE_MAX-ref.offset){
		(void)close(ref.fd);
		free(parsed);
		errno=EPROTO;
		return -1;
	}
	/* The mapping outlives the descriptor, and imaged evicting the image. */
	if(ipcbus_shm_map(&ref,false,&pixels)<0){
		saved=errno;
		(void)close(ref.fd);
		free(parsed);
		errno=saved;
		return -1;
	}
	(void)close(ref.fd);
	if(animate){
		for(uint32_t index=0;index<*frame_count;index++){
			if(parsed[index].offset!=(uint64_t)frame*index){
				free(parsed);
				(void)munmap((uint8_t*)pixels-(size_t)ref.offset,(size_t)(ref.offset+ref.size));
				errno=EPROTO;
				return -1;
			}
		}
	}
	*view=(gui_image_view){
		.width=(uint32_t)width,
		.height=(uint32_t)height,
		.stride=(size_t)stride,
		.bytes=(size_t)total,
		.pixels=pixels,
		.map_offset=(size_t)ref.offset,
		.map_size=(size_t)(ref.offset+ref.size),
	};
	if(frames)*frames=parsed;
	else free(parsed);
	return 0;
}

int gui_image_client_attach(
	const char*path,uint32_t type,const char*name,uint32_t size,gui_image_view*view
){
	return gui_image_client_attach_mode(path,type,name,size,false,view,NULL,NULL,NULL,NULL);
}

int gui_image_client_attach_animation(
	const char*path,uint32_t type,const char*name,uint32_t size,
	gui_image_animation_view*view
){
	if(!view){errno=EINVAL;return -1;}
	memset(view,0,sizeof(*view));
	if(gui_image_client_attach_mode(
		path,type,name,size,true,&view->image,&view->frame_count,
		&view->loop_count,&view->duration_ms,&view->frames
	)<0)return -1;
	return 0;
}

void gui_image_client_detach(gui_image_view*view){
	if(!view)return;
	if(view->pixels&&view->map_size)
		(void)munmap((uint8_t*)view->pixels-view->map_offset,view->map_size);
	memset(view,0,sizeof(*view));
}

void gui_image_client_detach_animation(gui_image_animation_view*view){
	if(!view)return;
	free(view->frames);
	gui_image_client_detach(&view->image);
	memset(view,0,sizeof(*view));
}

int gui_image_client_stats(const char*path,struct imaged_stats*stats){
	ipcbus_result result={0};
	ipcbus_writer writer;
	int bus;
	if(!stats){errno=EINVAL;return -1;}
	if((bus=gui_bus())<0)return -1;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_map_end(&writer);
	if(gui_image_client_call(bus,path,"Stats",&writer,&result)<0)return -1;
	if(!gui_image_client_number(result.value,"hits",INT64_MAX,&stats->hits)||
		!gui_image_client_number(result.value,"misses",INT64_MAX,&stats->misses)||
		!gui_image_client_number(result.value,"failures",INT64_MAX,&stats->failures)||
		!gui_image_client_number(result.value,"evictions",INT64_MAX,&stats->evictions)||
		!gui_image_client_number(result.value,"entries",INT64_MAX,&stats->entries)||
		!gui_image_client_number(result.value,"bytes",INT64_MAX,&stats->bytes)||
		!gui_image_client_number(result.value,"budget",INT64_MAX,&stats->budget)){
		ipcbus_result_release(bus,&result);
		errno=EPROTO;
		return -1;
	}
	ipcbus_result_release(bus,&result);
	return 0;
}
