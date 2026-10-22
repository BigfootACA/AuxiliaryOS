/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/image-client.h>
#include<gui/bus.h>
#include<errno.h>
#include<ipcbus.h>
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

int gui_image_client_attach(
	const char*path,uint32_t type,const char*name,uint32_t size,gui_image_view*view
){
	ipcbus_result result={0};
	ipcbus_shm_ref ref;
	ipcbus_writer writer;
	uint64_t width,height,stride;
	void*pixels;
	int bus,saved;
	if(!name||!name[0]||!view||strlen(name)>=IMAGED_NAME_MAX){errno=EINVAL;return -1;}
	if(type!=IMAGED_REQUEST_ICON&&type!=IMAGED_REQUEST_FILE){errno=EINVAL;return -1;}
	if((bus=gui_bus())<0)return -1;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,type==IMAGED_REQUEST_ICON?"name":"path");
	ipcbus_write_string(&writer,name);
	if(size){
		ipcbus_write_key(&writer,"size");
		ipcbus_write_int(&writer,size);
	}
	ipcbus_write_map_end(&writer);
	if(gui_image_client_call(bus,path,type==IMAGED_REQUEST_ICON?"Icon":"File",&writer,&result)<0)return -1;
	if(!gui_image_client_number(result.value,"width",IMAGED_MAX_SIZE*4U,&width)||!width||
		!gui_image_client_number(result.value,"height",IMAGED_MAX_SIZE*4U,&height)||!height||
		!gui_image_client_number(result.value,"stride",UINT32_MAX,&stride)||stride<width*4U||
		ipcbus_view_take_shm(ipcbus_view_get(result.value,"pixels"),&ref)<0){
		ipcbus_result_release(bus,&result);
		errno=EPROTO;
		return -1;
	}
	ipcbus_result_release(bus,&result);
	if(ref.size<stride*height){
		(void)close(ref.fd);
		errno=EPROTO;
		return -1;
	}
	/* The mapping outlives the descriptor, and imaged evicting the image. */
	if(ipcbus_shm_map(&ref,false,&pixels)<0){
		saved=errno;
		(void)close(ref.fd);
		errno=saved;
		return -1;
	}
	(void)close(ref.fd);
	*view=(gui_image_view){
		.width=(uint32_t)width,
		.height=(uint32_t)height,
		.stride=(size_t)stride,
		.bytes=(size_t)(stride*height),
		.pixels=pixels,
		.map_offset=(size_t)ref.offset,
		.map_size=(size_t)(ref.offset+ref.size),
	};
	return 0;
}

void gui_image_client_detach(gui_image_view*view){
	if(!view)return;
	if(view->pixels)(void)munmap((uint8_t*)view->pixels-view->map_offset,view->map_size);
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
