/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<sys/mman.h>
#include<string.h>
#include<unistd.h>
#include<auxmedia-gst.h>
#include<kernel/media/mtcodec.h>

static void source_reset(aux_media_gst_source*source){
	memset(source,0,sizeof(*source));
	source->session.bus=-1;
	source->session.ring_fd=-1;
	source->bitstream_fd=-1;
	source->staging_fd=-1;
	source->staging_fd_alt=-1;
}

static int source_token(aux_media_gst_source*source,uint8_t kind,
	uint64_t public_user_data,uint64_t*token){
	for(unsigned i=0;i<AUX_MEDIA_GST_SOURCE_TOKEN_MAP;i++)
		if(!source->tokens[i].used){
			uint64_t value=0x8000000000000000ULL|
				(uint64_t)++source->token_sequence;
			source->tokens[i]=(aux_media_gst_token_map){
				.token=value,.public_user_data=public_user_data,
				.kind=kind,.used=true};
			*token=value;
			return 0;
		}
	return errno=EBUSY,-1;
}

static aux_media_gst_token_map*source_find_token(
	aux_media_gst_source*source,uint64_t token){
	for(unsigned i=0;i<AUX_MEDIA_GST_SOURCE_TOKEN_MAP;i++)
		if(source->tokens[i].used&&source->tokens[i].token==token)
			return &source->tokens[i];
	return NULL;
}

static int source_make_one_staging(aux_media_gst_source*source,
	uint16_t slot,int*fd,void**map){
	int new_fd;
	void*new_map;
	new_fd=memfd_create("auxmedia-gst-source-staging",MFD_CLOEXEC);
	if(new_fd<0)return -1;
	if(ftruncate(new_fd,(off_t)source->bitstream_size)<0)goto fail;
	new_map=mmap(NULL,source->bitstream_size,PROT_READ|PROT_WRITE,
		MAP_SHARED,new_fd,0);
	if(new_map==MAP_FAILED)goto fail;
	if(aux_media_register(&source->session,slot,"bitstream",new_fd,
		source->bitstream_size)){
		munmap(new_map,source->bitstream_size);
		goto fail;
	}
	*fd=new_fd;*map=new_map;
	return 0;
fail:
	close(new_fd);
	return -1;
}

static int source_make_staging(aux_media_gst_source*source){
	if(source_make_one_staging(source,source->staging_slot,
		&source->staging_fd,&source->staging_map))return -1;
	source->staging_registered=true;
	if(source_make_one_staging(source,source->staging_slot_alt,
		&source->staging_fd_alt,&source->staging_map_alt)){
		(void)aux_media_unregister(&source->session,source->staging_slot);
		munmap(source->staging_map,source->bitstream_size);
		close(source->staging_fd);
		source->staging_map=NULL;source->staging_fd=-1;
		source->staging_registered=false;
		return -1;
	}
	source->staging_alt_registered=true;
	return 0;
}

static void source_finish_staging(aux_media_gst_source*source,bool alternate){
	int*fd=alternate?&source->staging_fd_alt:&source->staging_fd;
	void**map=alternate?&source->staging_map_alt:&source->staging_map;
	bool*registered=alternate?&source->staging_alt_registered:
		&source->staging_registered;
	bool*pending=alternate?&source->staging_alt_release_pending:
		&source->staging_release_pending;
	if(*map)munmap(*map,source->bitstream_size);
	if(*fd>=0)close(*fd);
	*map=NULL;*fd=-1;*registered=false;*pending=false;
}

static void source_finish_bitstream(aux_media_gst_source*source){
	if(source->bitstream_map)munmap(source->bitstream_map,
		source->bitstream_map_size);
	source->bitstream_map=NULL;source->bitstream_map_size=0;
}

static int source_release_staging(aux_media_gst_source*source,bool alternate){
	uint16_t slot=alternate?source->staging_slot_alt:source->staging_slot;
	bool*registered=alternate?&source->staging_alt_registered:
		&source->staging_registered;
	bool*pending=alternate?&source->staging_alt_release_pending:
		&source->staging_release_pending;
	if(!*registered)return 0;
	if(*pending)return errno=EINPROGRESS,-1;
	if(aux_media_unregister(&source->session,slot)){
		if(errno==EINPROGRESS)*pending=true;
		return -1;
	}
	source_finish_staging(source,alternate);
	return 0;
}

static int source_release_all_staging(aux_media_gst_source*source){
	int error=0;
	if(source_release_staging(source,false)&&!error)error=errno?:EIO;
	if(source_release_staging(source,true)&&!error)error=errno?:EIO;
	return error?errno=error,-1:0;
}

int aux_media_gst_source_open(aux_media_gst_source*source,
	const char*device,const char*codec,uint32_t width,uint32_t height){
	if(!source||!device||!*device||!codec||!*codec||!width||!height)
		return errno=EINVAL,-1;
	if(width<16||height<16||width>MTCODEC_MAX_DIMENSION||
		height>MTCODEC_MAX_DIMENSION||(width&7U)||(height&7U)||
		!mtcodec_stream_size_valid(width,height))return errno=EINVAL,-1;
	if(source->opened)return errno=EBUSY,-1;
	source_reset(source);
	if(aux_media_open(&source->session,device,codec,"decode",width,height))
		return -1;
	source->width=width;source->height=height;source->generation=1;
	source->bitstream_slot=0;source->staging_slot=1;
	source->staging_slot_alt=2;source->frame_slot=64;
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
	if(slot==source->bitstream_slot&&(source->staging_registered||
		source->staging_alt_registered))return errno=EBUSY,-1;
	if(aux_media_register(&source->session,slot,role,fd,size))return -1;
	if(slot==source->bitstream_slot){
		source->bitstream_map=mmap(NULL,size,PROT_READ,MAP_SHARED,fd,0);
		if(source->bitstream_map==MAP_FAILED){
			source->bitstream_map=NULL;
			(void)aux_media_unregister(&source->session,slot);
			return -1;
		}
		source->bitstream_map_size=size;
		if(source_make_staging(source)){
			munmap(source->bitstream_map,size);
			source->bitstream_map=NULL;source->bitstream_map_size=0;
			(void)aux_media_unregister(&source->session,slot);
			return -1;
		}
		source->bitstream_registered=true;
	}else source->frame_registered=true;
	return 0;
}

int aux_media_gst_source_unregister(aux_media_gst_source*source,uint16_t slot){
	bool pending=false;
	if(!source||!source->opened||
		(slot!=source->bitstream_slot&&slot!=source->frame_slot))
		return errno=EINVAL,-1;
	if((slot==source->bitstream_slot&&!source->bitstream_registered)||
		(slot==source->frame_slot&&!source->frame_registered))
		return errno=EALREADY,-1;
	if(aux_media_unregister(&source->session,slot)){
		if(errno!=EINPROGRESS)return -1;
		pending=true;
	}
	if(slot==source->bitstream_slot){
		if(pending)source->bitstream_release_pending=true;
		else source->bitstream_registered=false;
		source_finish_bitstream(source);
		int error=source_release_all_staging(source);
		if(pending)return errno=EINPROGRESS,-1;
		return error;
	}
	if(pending){
		source->frame_release_pending=true;
		return errno=EINPROGRESS,-1;
	}
	source->frame_registered=false;
	return 0;
}

int aux_media_gst_source_submit(aux_media_gst_source*source,
	uint16_t bitstream_slot,uint16_t frame_slot,uint32_t bytes,uint64_t pts,
	uint64_t user_data,uint32_t flags){
	bool continuation=flags&AUX_MEDIA_GST_SOURCE_CONTINUE;
	if(!source||!source->configured||!source->bitstream_registered||
		!source->frame_registered||bitstream_slot!=source->bitstream_slot||
		frame_slot!=source->frame_slot||!bytes||
		bytes>source->bitstream_size||flags&~AUX_MEDIA_GST_SOURCE_CONTINUE)
		return errno=EINVAL,-1;
	if(source->bitstream_release_pending||
		(!source->frame_armed&&source->frame_release_pending))
		return errno=EBUSY,-1;
	if(continuation&&!source->frame_armed)return errno=EINVAL,-1;
	if(source->decode_armed&&
		aux_media_completion_pending(&source->session,source->decode_token,0))
		source->decode_armed=false;
	if(source->decode_armed_alt&&
		aux_media_completion_pending(&source->session,
			source->decode_token_alt,0))source->decode_armed_alt=false;
	uint16_t staging_slot;
	void*staging_map;
	bool alternate;
	if(source->decode_armed&&source->decode_armed_alt)return errno=EBUSY,-1;
	alternate=source->decode_armed;
	staging_slot=alternate?source->staging_slot_alt:source->staging_slot;
	staging_map=alternate?source->staging_map_alt:source->staging_map;
	if(continuation&&source->frame_armed&&
		aux_media_completion_pending(&source->session,source->frame_token,
			AUX_CQE_FRAME))return errno=EBUSY,-1;
	if(!continuation&&source->frame_armed)return errno=EBUSY,-1;
	if(!source->bitstream_map||!source->staging_map)return errno=EPROTO,-1;
	memcpy(staging_map,source->bitstream_map,bytes);
	uint64_t frame_token=0,decode_token=0;
	if(!continuation&&source_token(source,1,user_data,&frame_token))return -1;
	if(source_token(source,alternate?3:2,user_data+1,&decode_token)){
		if(frame_token){
			aux_media_gst_token_map*map=source_find_token(source,frame_token);
			if(map)map->used=false;
		}
		return -1;
	}
	aux_media_sqe give={.opcode=AUX_MEDIA_OP_GIVE_FRAME,
		.generation=source->generation,.nr_slots=1,.slots={frame_slot},
		.pts=pts,.user_data=frame_token};
	aux_media_sqe decode={.opcode=AUX_MEDIA_OP_DECODE,
		.generation=source->generation,.nr_slots=1,
		.slots={staging_slot},.bytes=bytes,.pts=pts,
		.user_data=decode_token};
	if(!continuation){
		if(aux_media_submit(&source->session,&give))goto fail_tokens;
		source->frame_armed=true;
		source->frame_token=frame_token;
		source->frame_user_data=user_data;
	}
	if(aux_media_submit(&source->session,&decode)){
		aux_media_gst_token_map*map=source_find_token(source,decode_token);
		if(map)map->used=false;
		if(!continuation)return errno=EINPROGRESS,-1;
		return -1;
	}
	if(alternate){
		source->decode_token_alt=decode_token;
		source->decode_armed_alt=true;
	}else{
		source->decode_token=decode_token;
		source->decode_user_data=user_data;
		source->decode_armed=true;
	}
	return 0;
fail_tokens:
	{
		aux_media_gst_token_map*map=source_find_token(source,frame_token);
		if(map)map->used=false;
		map=source_find_token(source,decode_token);
		if(map)map->used=false;
	}
	return -1;
}

int aux_media_gst_source_pull(aux_media_gst_source*source,
	aux_media_gst_completion*completion,int timeout_ms){
	aux_media_cqe cqe;
	if(!source||!completion||!source->opened)return errno=EINVAL,-1;
	if(aux_media_wait(&source->session,&cqe,timeout_ms))return -1;
	aux_media_gst_token_map*map=source_find_token(source,cqe.user_data);
	uint8_t kind=map?map->kind:0;
	uint64_t public_user_data=map?map->public_user_data:cqe.user_data;
	*completion=(aux_media_gst_completion){.result=cqe.result,
		.flags=cqe.flags,.pts=cqe.pts_or_event,.user_data=cqe.user_data,
		.slot=cqe.slot,.bytes=(cqe.flags&AUX_CQE_FRAME)?
			(uint32_t)source->frame_size:cqe.aux32,.aux32=cqe.aux32};
	completion->user_data=public_user_data;
	if(kind==1&&((cqe.flags&AUX_CQE_FRAME)||cqe.result))
		source->frame_armed=false,source->frame_token=0;
	if(kind==2&&cqe.user_data==source->decode_token)
		source->decode_armed=false,source->decode_token=0;
	if(kind==3&&cqe.user_data==source->decode_token_alt)
		source->decode_armed_alt=false,source->decode_token_alt=0;
	if(map)map->used=false;
	if(cqe.flags&AUX_CQE_SLOT_RELEASED){
		if(cqe.slot==source->bitstream_slot){
			source->bitstream_registered=false;
			source->bitstream_release_pending=false;
		}
		if(cqe.slot==source->frame_slot){
			source->frame_registered=false;
			source->frame_release_pending=false;
		}
		if(cqe.slot==source->staging_slot)
			source_finish_staging(source,false);
		if(cqe.slot==source->staging_slot_alt)
			source_finish_staging(source,true);
	}
	if(!source->bitstream_registered&&(source->staging_registered||
		source->staging_alt_registered))
		(void)source_release_all_staging(source);
	return 0;
}

void aux_media_gst_source_close(aux_media_gst_source*source){
	if(!source)return;
	if(source->opened)aux_media_close(&source->session);
	source_finish_bitstream(source);
	if(source->staging_map)munmap(source->staging_map,source->bitstream_size);
	if(source->staging_fd>=0)close(source->staging_fd);
	if(source->staging_map_alt)munmap(source->staging_map_alt,
		source->bitstream_size);
	if(source->staging_fd_alt>=0)close(source->staging_fd_alt);
	source_reset(source);
}
