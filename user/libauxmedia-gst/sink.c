/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<sys/mman.h>
#include<string.h>
#include<unistd.h>
#include<auxmedia-gst.h>
#include<kernel/media/mtcodec.h>

static void sink_reset(aux_media_gst_sink*sink){
	memset(sink,0,sizeof(*sink));
	sink->session.bus=-1;
	sink->session.ring_fd=-1;
	sink->frame_fd=-1;
	sink->staging_fd=-1;
}

static int sink_make_staging(aux_media_gst_sink*sink){
	void*map;
	sink->staging_fd=memfd_create("auxmedia-gst-sink-staging",MFD_CLOEXEC);
	if(sink->staging_fd<0)return -1;
	if(ftruncate(sink->staging_fd,(off_t)sink->frame_size)<0)goto fail;
	map=mmap(NULL,sink->frame_size,PROT_READ|PROT_WRITE,
		MAP_SHARED,sink->staging_fd,0);
	if(map==MAP_FAILED)goto fail;
	sink->staging_map=map;
	if(aux_media_register(&sink->session,sink->staging_slot,"frame",
		sink->staging_fd,sink->frame_size))goto fail_map;
	sink->staging_registered=true;
	return 0;
fail_map:
	munmap(sink->staging_map,sink->frame_size);
	sink->staging_map=NULL;
fail:
	close(sink->staging_fd);sink->staging_fd=-1;
	return -1;
}

static void sink_finish_staging(aux_media_gst_sink*sink){
	if(sink->staging_map)munmap(sink->staging_map,sink->frame_size);
	if(sink->staging_fd>=0)close(sink->staging_fd);
	sink->staging_map=NULL;sink->staging_fd=-1;
	sink->staging_registered=false;sink->staging_release_pending=false;
}

static void sink_finish_frame(aux_media_gst_sink*sink){
	if(sink->frame_map)munmap(sink->frame_map,sink->frame_map_size);
	sink->frame_map=NULL;sink->frame_map_size=0;
}

static int sink_release_staging(aux_media_gst_sink*sink){
	if(!sink->staging_registered)return 0;
	if(sink->staging_release_pending)return errno=EINPROGRESS,-1;
	if(aux_media_unregister(&sink->session,sink->staging_slot)){
		if(errno==EINPROGRESS)sink->staging_release_pending=true;
		return -1;
	}
	sink_finish_staging(sink);
	return 0;
}

int aux_media_gst_sink_open(aux_media_gst_sink*sink,
	const char*device,const char*codec,uint32_t width,uint32_t height){
	if(!sink||!device||!*device||!codec||!*codec||!width||!height)
		return errno=EINVAL,-1;
	if(width<16||height<16||width>MTCODEC_MAX_DIMENSION||
		height>MTCODEC_MAX_DIMENSION||(width&7U)||(height&7U)||
		!mtcodec_stream_size_valid(width,height))return errno=EINVAL,-1;
	if(sink->opened)return errno=EBUSY,-1;
	sink_reset(sink);
	if(aux_media_open(&sink->session,device,codec,"encode",width,height))
		return -1;
	sink->width=width;sink->height=height;sink->generation=1;
	sink->frame_slot=64;sink->staging_slot=65;sink->bitstream_slot=0;
	sink->frame_size=(uint64_t)width*height;
	sink->bitstream_size=(uint64_t)width*height*2U+MTCODEC_HEADER_SIZE;
	sink->opened=true;
	return 0;
}

int aux_media_gst_sink_configure(aux_media_gst_sink*sink,
	uint32_t generation){
	if(!sink||!sink->opened||!generation)return errno=EINVAL,-1;
	if(aux_media_configure(&sink->session,generation))return -1;
	sink->generation=generation;sink->configured=true;
	return 0;
}

int aux_media_gst_sink_register(aux_media_gst_sink*sink,
	uint16_t slot,const char*role,int fd,uint64_t size){
	if(!sink||!sink->configured||fd<0||!role||!size||
		(slot!=sink->frame_slot&&slot!=sink->bitstream_slot))
		return errno=EINVAL,-1;
	if((slot==sink->frame_slot&&strcmp(role,"frame"))||
		(slot==sink->bitstream_slot&&strcmp(role,"bitstream")))
		return errno=EINVAL,-1;
	if((slot==sink->frame_slot&&size<sink->frame_size)||
		(slot==sink->bitstream_slot&&size<sink->bitstream_size))
		return errno=EINVAL,-1;
	if(slot==sink->frame_slot&&sink->staging_registered)return errno=EBUSY,-1;
	if(aux_media_register(&sink->session,slot,role,fd,size))return -1;
	if(slot==sink->frame_slot){
		sink->frame_map=mmap(NULL,size,PROT_READ,MAP_SHARED,fd,0);
		if(sink->frame_map==MAP_FAILED){
			sink->frame_map=NULL;
			(void)aux_media_unregister(&sink->session,slot);
			return -1;
		}
		sink->frame_map_size=size;
		if(sink_make_staging(sink)){
			munmap(sink->frame_map,size);
			sink->frame_map=NULL;sink->frame_map_size=0;
			(void)aux_media_unregister(&sink->session,slot);
			return -1;
		}
		sink->frame_registered=true;
	}else sink->bitstream_registered=true;
	return 0;
}

int aux_media_gst_sink_unregister(aux_media_gst_sink*sink,uint16_t slot){
	bool pending=false;
	if(!sink||!sink->opened||
		(slot!=sink->frame_slot&&slot!=sink->bitstream_slot))
		return errno=EINVAL,-1;
	if((slot==sink->frame_slot&&!sink->frame_registered)||
		(slot==sink->bitstream_slot&&!sink->bitstream_registered))
		return errno=EALREADY,-1;
	if(aux_media_unregister(&sink->session,slot)){
		if(errno!=EINPROGRESS)return -1;
		pending=true;
	}
	if(slot==sink->frame_slot){
		if(pending)sink->frame_release_pending=true;
		else sink->frame_registered=false;
		sink_finish_frame(sink);
		int error=sink_release_staging(sink);
		if(pending)return errno=EINPROGRESS,-1;
		return error;
	}
	if(pending){
		sink->bitstream_release_pending=true;
		return errno=EINPROGRESS,-1;
	}
	sink->bitstream_registered=false;
	return 0;
}

int aux_media_gst_sink_submit(aux_media_gst_sink*sink,
	uint16_t frame_slot,uint16_t bitstream_slot,uint64_t pts,uint64_t user_data){
	if(!sink||!sink->configured||!sink->frame_registered||
		!sink->bitstream_registered||frame_slot!=sink->frame_slot||
		bitstream_slot!=sink->bitstream_slot)return errno=EINVAL,-1;
	if(sink->frame_release_pending||sink->bitstream_release_pending)
		return errno=EBUSY,-1;
	if(sink->encode_armed)return errno=EBUSY,-1;
	if(!sink->frame_map||!sink->staging_map)return errno=EPROTO,-1;
	memcpy(sink->staging_map,sink->frame_map,sink->frame_size);
	aux_media_sqe encode={.opcode=AUX_MEDIA_OP_ENCODE,
		.generation=sink->generation,.nr_slots=2,
		.slots={sink->staging_slot,bitstream_slot},.pts=pts,
		.user_data=user_data};
	if(aux_media_submit(&sink->session,&encode))return -1;
	sink->encode_armed=true;sink->encode_user_data=user_data;
	return 0;
}

int aux_media_gst_sink_pull(aux_media_gst_sink*sink,
	aux_media_gst_completion*completion,int timeout_ms){
	aux_media_cqe cqe;
	if(!sink||!completion||!sink->opened)return errno=EINVAL,-1;
	if(aux_media_wait(&sink->session,&cqe,timeout_ms))return -1;
	*completion=(aux_media_gst_completion){.result=cqe.result,
		.flags=cqe.flags,.pts=cqe.pts_or_event,.user_data=cqe.user_data,
		.slot=cqe.slot,.bytes=cqe.aux32,.aux32=cqe.aux32};
	if(sink->encode_armed&&cqe.user_data==sink->encode_user_data&&
		((cqe.flags&AUX_CQE_KEYFRAME)||cqe.result))sink->encode_armed=false;
	if(cqe.flags&AUX_CQE_SLOT_RELEASED){
		if(cqe.slot==sink->frame_slot){
			sink->frame_registered=false;
			sink->frame_release_pending=false;
		}
		if(cqe.slot==sink->bitstream_slot){
			sink->bitstream_registered=false;
			sink->bitstream_release_pending=false;
		}
		if(cqe.slot==sink->staging_slot)sink_finish_staging(sink);
	}
	return 0;
}

void aux_media_gst_sink_close(aux_media_gst_sink*sink){
	if(!sink)return;
	if(sink->opened)aux_media_close(&sink->session);
	sink_finish_frame(sink);
	if(sink->staging_map)munmap(sink->staging_map,sink->frame_size);
	if(sink->staging_fd>=0)close(sink->staging_fd);
	sink_reset(sink);
}
