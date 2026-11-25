/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<string.h>
#include<auxmedia-gst.h>
#include<kernel/media/mtcodec.h>

static void source_reset(aux_media_gst_source*source){
	memset(source,0,sizeof(*source));
	source->session.bus=-1;
	source->session.ring_fd=-1;
}

int aux_media_gst_source_open(aux_media_gst_source*source,
	const char*device,const char*codec,uint32_t width,uint32_t height){
	if(!source||!device||!*device||!codec||!*codec||!width||!height)
		return errno=EINVAL,-1;
	if(width<16||height<16||width>4096||height>4096||
		(width&7U)||(height&7U))return errno=EINVAL,-1;
	source_reset(source);
	if(aux_media_open(&source->session,device,codec,"decode",width,height))
		return -1;
	source->width=width;source->height=height;source->generation=1;
	source->bitstream_slot=0;source->frame_slot=64;
	source->bitstream_size=(uint64_t)width*height*2U+MTCODEC_HEADER_SIZE;
	source->frame_size=(uint64_t)width*height;
	source->opened=true;
	return 0;
}

int aux_media_gst_source_configure(aux_media_gst_source*source,
	uint32_t generation){
	if(!source||!source->opened||!generation)return errno=EINVAL,-1;
	if(aux_media_configure(&source->session,generation))return -1;
	source->generation=generation;source->configured=true;
	return 0;
}

int aux_media_gst_source_register(aux_media_gst_source*source,
	uint16_t slot,const char*role,int fd,uint64_t size){
	if(!source||!source->configured||fd<0||!role||!size||
		(slot!=source->bitstream_slot&&slot!=source->frame_slot))
		return errno=EINVAL,-1;
	if((slot==source->bitstream_slot&&strcmp(role,"bitstream"))||
		(slot==source->frame_slot&&strcmp(role,"frame")))
		return errno=EINVAL,-1;
	if((slot==source->bitstream_slot&&size<source->bitstream_size)||
		(slot==source->frame_slot&&size<source->frame_size))
		return errno=EINVAL,-1;
	if(aux_media_register(&source->session,slot,role,fd,size))return -1;
	if(slot==source->bitstream_slot)source->bitstream_registered=true;
	else source->frame_registered=true;
	return 0;
}

int aux_media_gst_source_unregister(aux_media_gst_source*source,uint16_t slot){
	if(!source||!source->opened||
		(slot!=source->bitstream_slot&&slot!=source->frame_slot))
		return errno=EINVAL,-1;
	if(aux_media_unregister(&source->session,slot))return -1;
	if(slot==source->bitstream_slot)source->bitstream_registered=false;
	else source->frame_registered=false;
	return 0;
}

int aux_media_gst_source_submit(aux_media_gst_source*source,
	uint16_t bitstream_slot,uint16_t frame_slot,uint32_t bytes,uint64_t pts,
	uint64_t user_data){
	if(!source||!source->configured||!source->bitstream_registered||
		!source->frame_registered||bitstream_slot!=source->bitstream_slot||
		frame_slot!=source->frame_slot||!bytes||bytes>source->bitstream_size)
		return errno=EINVAL,-1;
	aux_media_sqe give={.opcode=AUX_MEDIA_OP_GIVE_FRAME,
		.generation=source->generation,.nr_slots=1,.slots={frame_slot},
		.user_data=user_data};
	aux_media_sqe decode={.opcode=AUX_MEDIA_OP_DECODE,
		.generation=source->generation,.nr_slots=1,.slots={bitstream_slot},
		.bytes=bytes,.pts=pts,.user_data=user_data+1};
	if(aux_media_submit(&source->session,&give)||
		aux_media_submit(&source->session,&decode))return -1;
	return 0;
}

int aux_media_gst_source_pull(aux_media_gst_source*source,
	aux_media_gst_completion*completion,int timeout_ms){
	aux_media_cqe cqe;
	if(!source||!completion||!source->opened)return errno=EINVAL,-1;
	if(aux_media_wait(&source->session,&cqe,timeout_ms))return -1;
	*completion=(aux_media_gst_completion){.result=cqe.result,
		.flags=cqe.flags,.pts=cqe.pts_or_event,.slot=cqe.slot,
		.bytes=cqe.aux32,.aux32=cqe.aux32};
	return 0;
}

void aux_media_gst_source_close(aux_media_gst_source*source){
	if(!source)return;
	if(source->opened)aux_media_close(&source->session);
	source_reset(source);
}
