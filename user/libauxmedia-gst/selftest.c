/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<poll.h>
#include<signal.h>
#include<string.h>
#include<sys/wait.h>
#include<unistd.h>
#include<sys/mman.h>
#include<auxmedia-gst.h>
#include<kernel/media/mtcodec.h>

extern int aux_media_ring_fd_validate(int fd,size_t ring_size)
	__attribute__((weak));

#define WIDTH 32U
#define HEIGHT 32U
#define PIXELS ((size_t)WIDTH*HEIGHT)
#define BITSTREAM (MTCODEC_HEADER_SIZE+PIXELS*sizeof(int16_t))

static unsigned passed,failed;

static void check(bool good,const char*message){
	if(good)passed++;
	else{failed++;printf("FAIL: auxmedia-gst: %s\n",message);}
}

static int buffer(const char*name,size_t size,void**map){
	int fd=memfd_create(name,MFD_CLOEXEC);
	if(fd<0||ftruncate(fd,(off_t)size)<0){
		if(fd>=0)close(fd);
		return -1;
	}
	*map=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
	if(*map==MAP_FAILED){close(fd);return -1;}
	return fd;
}

static bool wait_frame_source(aux_media_gst_source*source,uint64_t pts,
	uint32_t bytes){
	for(unsigned count=0;count<4;count++){
		aux_media_gst_completion completion;
		if(aux_media_gst_source_pull(source,&completion,2000))return false;
		if(completion.result)return false;
		if(completion.flags&AUX_CQE_FRAME)
			return completion.slot==source->frame_slot&&
				completion.pts==pts&&completion.bytes==bytes&&
				completion.aux32!=0;
	}
	return false;
}

static bool descriptor_pair_is_compatible(void){
	const aux_media_gst_plugin*plugin=aux_media_gst_plugin_entry_v1();
	const aux_media_gst_caps*source=plugin->source->output_caps;
	const aux_media_gst_caps*sink=plugin->sink->input_caps;
	return !strcmp(source->media_type,sink->media_type)&&
		!strcmp(source->codec,sink->codec)&&
		!strcmp(source->format,sink->format)&&
		source->width==sink->width&&source->height==sink->height;
}

static bool run_roundtrip(void){
	aux_media_gst_sink sink={0};
	aux_media_gst_source source={0};
	void*raw=NULL,*encoded=NULL,*decoded=NULL;
	int raw_fd=-1,encoded_fd=-1,decoded_fd=-1;
	bool good=false;
	raw_fd=buffer("gst-roundtrip-raw",PIXELS,&raw);
	encoded_fd=buffer("gst-roundtrip-bitstream",BITSTREAM,&encoded);
	decoded_fd=buffer("gst-roundtrip-decoded",PIXELS,&decoded);
	if(raw_fd<0||encoded_fd<0||decoded_fd<0)goto out;
	for(size_t i=0;i<PIXELS;i++)((uint8_t*)raw)[i]=(uint8_t)(i*7U+i/17U);
	if(aux_media_gst_sink_open(&sink,"/kernel/media/mtcodec-stateful0",
		"fwht",WIDTH,HEIGHT)||
		aux_media_gst_sink_configure(&sink,1)||
		(aux_media_gst_sink_register(&sink,sink.frame_slot,"bitstream",
			raw_fd,PIXELS)>=0||errno!=EINVAL)||
		(aux_media_gst_sink_register(&sink,sink.frame_slot,"frame",raw_fd,
			PIXELS-1)>=0||errno!=EINVAL)||
		(aux_media_gst_sink_unregister(&sink,1)>=0||errno!=EINVAL)||
		aux_media_gst_sink_register(&sink,sink.frame_slot,"frame",raw_fd,
			PIXELS)||
		aux_media_gst_sink_register(&sink,sink.bitstream_slot,"bitstream",
			encoded_fd,BITSTREAM)||
		aux_media_gst_sink_submit(&sink,sink.frame_slot,sink.bitstream_slot,
			123,100))goto out;
	{
		aux_media_gst_completion completion;
		if(aux_media_gst_sink_pull(&sink,&completion,2000)||completion.result||
			!(completion.flags&AUX_CQE_KEYFRAME)||completion.slot!=sink.bitstream_slot||
			completion.bytes!=BITSTREAM)goto out;
	}
	aux_media_gst_sink_close(&sink);
	if(aux_media_gst_source_open(&source,"/kernel/media/mtcodec-stateful0",
		"fwht",WIDTH,HEIGHT)||
		aux_media_gst_source_configure(&source,1)||
		(aux_media_gst_source_register(&source,source.bitstream_slot,"frame",
			encoded_fd,BITSTREAM)>=0||errno!=EINVAL)||
		(aux_media_gst_source_register(&source,source.frame_slot,"frame",
			decoded_fd,source.frame_size-1)>=0||errno!=EINVAL)||
		(aux_media_gst_source_unregister(&source,1)>=0||errno!=EINVAL)||
		aux_media_gst_source_register(&source,source.bitstream_slot,
			"bitstream",encoded_fd,BITSTREAM)||
		aux_media_gst_source_register(&source,source.frame_slot,"frame",
			decoded_fd,PIXELS)||
		aux_media_gst_source_submit(&source,source.bitstream_slot,
			source.frame_slot,BITSTREAM,456,200,0)||
		!wait_frame_source(&source,456,PIXELS))goto out;
	{
		uint64_t mse=0;
		for(size_t i=0;i<PIXELS;i++){
			int difference=(int)((uint8_t*)raw)[i]-((uint8_t*)decoded)[i];
			mse+=(uint64_t)(difference*difference);
		}
		good=mse<=PIXELS*20U;
	}
out:
	aux_media_gst_source_close(&source);
	aux_media_gst_sink_close(&sink);
	if(raw&&raw!=MAP_FAILED)munmap(raw,PIXELS);
	if(encoded&&encoded!=MAP_FAILED)munmap(encoded,BITSTREAM);
	if(decoded&&decoded!=MAP_FAILED)munmap(decoded,PIXELS);
	if(raw_fd>=0)close(raw_fd);
	if(encoded_fd>=0)close(encoded_fd);
	if(decoded_fd>=0)close(decoded_fd);
	return good;
}

static bool two_frames_before_pull_test(void){
	aux_media_gst_source source={0};
	void*encoded=NULL,*frame=NULL;
	int encoded_fd=-1,frame_fd=-1;
	uint8_t before[PIXELS];
	bool good=false,first=false,second=false,unchanged=false,rejected=false;
	encoded_fd=buffer("gst-two-frames-bitstream",BITSTREAM,&encoded);
	frame_fd=buffer("gst-two-frames-frame",PIXELS,&frame);
	if(encoded_fd<0||frame_fd<0)goto out;
	memset((uint8_t*)encoded+MTCODEC_HEADER_SIZE,0,PIXELS*sizeof(int16_t));
	mtcodec_frame_header header={.magic=MTCODEC_MAGIC,
		.version=MTCODEC_VERSION,.header_size=sizeof(header),
		.width=WIDTH,.height=HEIGHT,.payload_size=PIXELS*sizeof(int16_t),
		.checksum=mtcodec_checksum((uint8_t*)encoded+MTCODEC_HEADER_SIZE,
			PIXELS*sizeof(int16_t)),.flags=1};
	memcpy(encoded,&header,sizeof(header));
	if(aux_media_gst_source_open(&source,"/kernel/media/mtcodec-stateful0",
		"fwht",WIDTH,HEIGHT)||aux_media_gst_source_configure(&source,1)||
		aux_media_gst_source_register(&source,source.bitstream_slot,
			"bitstream",encoded_fd,BITSTREAM)||
		aux_media_gst_source_register(&source,source.frame_slot,"frame",
			frame_fd,PIXELS)||
		aux_media_gst_source_submit(&source,source.bitstream_slot,
			source.frame_slot,BITSTREAM,0x1001,600,0))goto out;
	{
		struct pollfd pollfd={.fd=source.session.ring_fd,.events=POLLIN};
		if(poll(&pollfd,1,2000)<=0)goto out;
	}
	memcpy(before,frame,sizeof(before));
	for(size_t i=0;i<PIXELS;i++)
		((int16_t*)((uint8_t*)encoded+MTCODEC_HEADER_SIZE))[i]=1;
	header.checksum=mtcodec_checksum((uint8_t*)encoded+MTCODEC_HEADER_SIZE,
		PIXELS*sizeof(int16_t));
	memcpy(encoded,&header,sizeof(header));
	int submit_result=aux_media_gst_source_submit(&source,source.bitstream_slot,
		source.frame_slot,BITSTREAM,0x1002,601,0);
	if(submit_result<0&&errno==EBUSY)rejected=true;
	unchanged=!memcmp(before,frame,sizeof(before));
	for(unsigned count=0;count<8&&(!first||(!rejected&&!second));count++){
		aux_media_gst_completion completion;
		if(aux_media_gst_source_pull(&source,&completion,2000)||
			completion.result)goto out;
		if(!(completion.flags&AUX_CQE_FRAME))continue;
		if(completion.user_data==600&&completion.pts==0x1001)first=true;
		if(completion.user_data==601&&completion.pts==0x1002)second=true;
	}
	good=rejected&&unchanged&&first&&
		!memcmp(before,frame,sizeof(before));
out:
	aux_media_gst_source_close(&source);
	if(encoded&&encoded!=MAP_FAILED)munmap(encoded,BITSTREAM);
	if(frame&&frame!=MAP_FAILED)munmap(frame,PIXELS);
	if(encoded_fd>=0)close(encoded_fd);
	if(frame_fd>=0)close(frame_fd);
	return good;
}

static bool duplicate_unregister_test(void){
	aux_media_gst_source source={0};
	void*encoded=NULL,*frame=NULL;
	int encoded_fd=-1,frame_fd=-1;
	bool good=false;
	encoded_fd=buffer("gst-duplicate-unregister",BITSTREAM,&encoded);
	frame_fd=buffer("gst-unregister-frame",PIXELS,&frame);
	if(encoded_fd<0||frame_fd<0)goto out;
	memset(encoded,0,BITSTREAM);
	mtcodec_frame_header header={.magic=MTCODEC_MAGIC,
		.version=MTCODEC_VERSION,.header_size=sizeof(header),
		.width=WIDTH,.height=HEIGHT,.payload_size=PIXELS*sizeof(int16_t),
		.checksum=mtcodec_checksum((uint8_t*)encoded+MTCODEC_HEADER_SIZE,
			PIXELS*sizeof(int16_t)),.flags=1};
	memcpy(encoded,&header,sizeof(header));
	if(aux_media_gst_source_open(&source,"/kernel/media/mtcodec-stateful0",
		"fwht",WIDTH,HEIGHT)||
		aux_media_gst_source_configure(&source,1)||
		aux_media_gst_source_register(&source,source.bitstream_slot,
			"bitstream",encoded_fd,BITSTREAM)||
		aux_media_gst_source_register(&source,source.frame_slot,"frame",
			frame_fd,PIXELS)||
		aux_media_gst_source_submit(&source,source.bitstream_slot,
			source.frame_slot,BITSTREAM/2,0x7788,300,0))goto out;
	{
		aux_media_gst_completion completion;
		if(aux_media_gst_source_pull(&source,&completion,2000)||
			completion.result||completion.flags&AUX_CQE_FRAME)goto out;
	}
	if(aux_media_gst_source_unregister(&source,source.frame_slot)>=0||
		errno!=EINPROGRESS||!source.frame_registered||
		aux_media_gst_source_unregister(&source,source.frame_slot)>=0||
		errno!=EALREADY)goto out;
	memmove(encoded,(uint8_t*)encoded+BITSTREAM/2,
		BITSTREAM-BITSTREAM/2);
	if(aux_media_gst_source_submit(&source,source.bitstream_slot,
		source.frame_slot,BITSTREAM-BITSTREAM/2,0x7788,301,
		AUX_MEDIA_GST_SOURCE_CONTINUE))goto out;
	{
		aux_media_gst_completion completion;
		bool frame_done=false,slot_released=false;
		for(unsigned i=0;i<4;i++){
			if(aux_media_gst_source_pull(&source,&completion,2000)||
				completion.result)goto out;
			if(completion.flags&AUX_CQE_FRAME)
				frame_done=completion.pts==0x7788&&
					completion.bytes==PIXELS;
			if(completion.flags&AUX_CQE_SLOT_RELEASED)
				slot_released=completion.slot==source.frame_slot;
			if(frame_done&&slot_released)break;
		}
		good=frame_done&&slot_released&&!source.frame_registered;
	}
out:
	aux_media_gst_source_close(&source);
	if(encoded&&encoded!=MAP_FAILED)munmap(encoded,BITSTREAM);
	if(frame&&frame!=MAP_FAILED)munmap(frame,PIXELS);
	if(encoded_fd>=0)close(encoded_fd);
	if(frame_fd>=0)close(frame_fd);
	return good;
}

static bool staging_cycle_test(void){
	aux_media_gst_source source={0};
	aux_media_gst_sink sink={0};
	void*source_bitstream=NULL,*source_frame=NULL,*sink_frame=NULL,*sink_out=NULL;
	int source_bitstream_fd=-1,source_frame_fd=-1,sink_frame_fd=-1,sink_out_fd=-1;
	bool source_reopened=false,sink_reopened=false;
	bool source_size_tracked=false,sink_size_tracked=false;
	bool good=false;
	const size_t source_size=BITSTREAM+PAGE_SIZE;
	const size_t sink_frame_size=PIXELS+PAGE_SIZE;
	const size_t sink_out_size=BITSTREAM+PAGE_SIZE;
	source_bitstream_fd=buffer("gst-source-cycle-bitstream",source_size,
		&source_bitstream);
	source_frame_fd=buffer("gst-source-cycle-frame",PIXELS+PAGE_SIZE,
		&source_frame);
	sink_frame_fd=buffer("gst-sink-cycle-frame",sink_frame_size,&sink_frame);
	sink_out_fd=buffer("gst-sink-cycle-bitstream",sink_out_size,&sink_out);
	if(source_bitstream_fd<0||source_frame_fd<0||sink_frame_fd<0||sink_out_fd<0)
		goto out;
	if(aux_media_gst_source_open(&source,"/kernel/media/mtcodec-stateful0",
		"fwht",WIDTH,HEIGHT)||aux_media_gst_source_configure(&source,1)||
		aux_media_gst_source_register(&source,source.bitstream_slot,
			"bitstream",source_bitstream_fd,source_size)||
		aux_media_gst_source_register(&source,source.frame_slot,"frame",
			source_frame_fd,PIXELS+PAGE_SIZE))goto out;
	source_size_tracked=source.bitstream_map_size==source_size;
	source_reopened=aux_media_gst_source_open(&source,
		"/kernel/media/mtcodec-stateful0","fwht",WIDTH,HEIGHT)==-1&&
		errno==EBUSY;
	if(aux_media_gst_source_unregister(&source,source.bitstream_slot)||
		aux_media_gst_source_register(&source,source.bitstream_slot,
			"bitstream",source_bitstream_fd,source_size)||
		aux_media_gst_source_unregister(&source,source.bitstream_slot)||
		aux_media_gst_source_unregister(&source,source.frame_slot))goto out;
	aux_media_gst_source_close(&source);
	if(aux_media_gst_sink_open(&sink,"/kernel/media/mtcodec-stateful0",
		"fwht",WIDTH,HEIGHT)||aux_media_gst_sink_configure(&sink,1)||
		aux_media_gst_sink_register(&sink,sink.frame_slot,"frame",
			sink_frame_fd,sink_frame_size)||
		aux_media_gst_sink_register(&sink,sink.bitstream_slot,"bitstream",
			sink_out_fd,sink_out_size))goto out;
	sink_size_tracked=sink.frame_map_size==sink_frame_size;
	sink_reopened=aux_media_gst_sink_open(&sink,
		"/kernel/media/mtcodec-stateful0","fwht",WIDTH,HEIGHT)==-1&&
		errno==EBUSY;
	if(aux_media_gst_sink_unregister(&sink,sink.frame_slot)||
		aux_media_gst_sink_register(&sink,sink.frame_slot,"frame",
			sink_frame_fd,sink_frame_size)||
		aux_media_gst_sink_unregister(&sink,sink.frame_slot)||
		aux_media_gst_sink_unregister(&sink,sink.bitstream_slot))goto out;
	aux_media_gst_sink_close(&sink);
	good=source_reopened&&sink_reopened&&source_size_tracked&&sink_size_tracked;
out:
	aux_media_gst_source_close(&source);
	aux_media_gst_sink_close(&sink);
	if(source_bitstream&&source_bitstream!=MAP_FAILED)munmap(source_bitstream,
		source_size);
	if(source_frame&&source_frame!=MAP_FAILED)munmap(source_frame,
		PIXELS+PAGE_SIZE);
	if(sink_frame&&sink_frame!=MAP_FAILED)munmap(sink_frame,sink_frame_size);
	if(sink_out&&sink_out!=MAP_FAILED)munmap(sink_out,sink_out_size);
	if(source_bitstream_fd>=0)close(source_bitstream_fd);
	if(source_frame_fd>=0)close(source_frame_fd);
	if(sink_frame_fd>=0)close(sink_frame_fd);
	if(sink_out_fd>=0)close(sink_out_fd);
	return good;
}

static bool source_staging_release_test(void){
	const char*stage="setup";
	aux_media_gst_source source={0};
	void*bitstream=NULL,*frame=NULL;
	int bitstream_fd=-1,frame_fd=-1;
	aux_media_sqe nop={.opcode=AUX_MEDIA_OP_NOP,.generation=1};
	bool good=false;
	bitstream_fd=buffer("gst-source-release",BITSTREAM,&bitstream);
	frame_fd=buffer("gst-source-release-frame",PIXELS,&frame);
	if(bitstream_fd<0||frame_fd<0)goto out;
	memset(bitstream,0,BITSTREAM);
	mtcodec_frame_header header={.magic=MTCODEC_MAGIC,
		.version=MTCODEC_VERSION,.header_size=sizeof(header),
		.width=WIDTH,.height=HEIGHT,.payload_size=PIXELS*sizeof(int16_t),
		.checksum=mtcodec_checksum((uint8_t*)bitstream+MTCODEC_HEADER_SIZE,
			PIXELS*sizeof(int16_t)),.flags=1};
	memcpy(bitstream,&header,sizeof(header));
	stage="open and register";
	if(aux_media_gst_source_open(&source,"/kernel/media/mtcodec-stateful0",
		"fwht",WIDTH,HEIGHT)||aux_media_gst_source_configure(&source,1)||
		aux_media_gst_source_register(&source,source.bitstream_slot,
			"bitstream",bitstream_fd,BITSTREAM)||
		aux_media_gst_source_register(&source,source.frame_slot,"frame",
			frame_fd,PIXELS))goto out;
	stage="fill ring";
	for(unsigned i=0;i<246;i++){
		nop.user_data=0x9000000+i;
		if(aux_media_submit(&source.session,&nop))goto out;
	}
	if(aux_media_gst_source_submit(&source,source.bitstream_slot,
		source.frame_slot,BITSTREAM,0x9001,0,0))goto out;
	stage="unregister bitstream";
	if(aux_media_gst_source_unregister(&source,source.bitstream_slot)>=0||
		errno!=EINPROGRESS||!source.staging_registered||
		!source.staging_release_pending||
		aux_media_gst_source_register(&source,source.bitstream_slot,
			"bitstream",bitstream_fd,BITSTREAM)>=0||errno!=EBUSY)goto out;
	stage="pull staging release";
	for(unsigned i=0;i<252&&source.staging_release_pending;i++){
		aux_media_gst_completion completion;
		if(aux_media_gst_source_pull(&source,&completion,2000))goto out;
	}
	stage="re-register bitstream";
	if(source.staging_release_pending||source.staging_registered||
		source.staging_alt_registered||
		aux_media_gst_source_register(&source,source.bitstream_slot,
			"bitstream",bitstream_fd,BITSTREAM))goto out;
	good=true;
out:
	if(!good)printf("FAIL: source staging detail stage=%s errno=%d "
		"bits=%d/%d stage=%d/%d alt=%d/%d\n",stage,errno,
		source.bitstream_registered,source.bitstream_release_pending,
		source.staging_registered,source.staging_release_pending,
		source.staging_alt_registered,source.staging_alt_release_pending);
	aux_media_gst_source_close(&source);
	if(bitstream&&bitstream!=MAP_FAILED)munmap(bitstream,BITSTREAM);
	if(frame&&frame!=MAP_FAILED)munmap(frame,PIXELS);
	if(bitstream_fd>=0)close(bitstream_fd);
	if(frame_fd>=0)close(frame_fd);
	return good;
}

static bool sink_staging_release_test(void){
	aux_media_gst_sink sink={0};
	void*frame=NULL,*bitstream=NULL;
	int frame_fd=-1,bitstream_fd=-1;
	aux_media_sqe nop={.opcode=AUX_MEDIA_OP_NOP,.generation=1};
	bool good=false;
	frame_fd=buffer("gst-sink-release-frame",PIXELS,&frame);
	bitstream_fd=buffer("gst-sink-release-bitstream",BITSTREAM,&bitstream);
	if(frame_fd<0||bitstream_fd<0)goto out;
	memset(frame,0,PIXELS);
	if(aux_media_gst_sink_open(&sink,"/kernel/media/mtcodec-stateful0",
		"fwht",WIDTH,HEIGHT)||aux_media_gst_sink_configure(&sink,1)||
		aux_media_gst_sink_register(&sink,sink.frame_slot,"frame",frame_fd,
			PIXELS)||aux_media_gst_sink_register(&sink,sink.bitstream_slot,
			"bitstream",bitstream_fd,BITSTREAM))goto out;
	for(unsigned i=0;i<246;i++){
		nop.user_data=0xa000000+i;
		if(aux_media_submit(&sink.session,&nop))goto out;
	}
	if(aux_media_gst_sink_submit(&sink,sink.frame_slot,sink.bitstream_slot,
		0xa001,0))goto out;
	if(aux_media_gst_sink_unregister(&sink,sink.frame_slot)>=0||
		errno!=EINPROGRESS||!sink.staging_registered||
		!sink.staging_release_pending||aux_media_gst_sink_register(&sink,
			sink.frame_slot,"frame",frame_fd,PIXELS)>=0||errno!=EBUSY)goto out;
	for(unsigned i=0;i<252&&sink.staging_release_pending;i++){
		aux_media_gst_completion completion;
		if(aux_media_gst_sink_pull(&sink,&completion,2000))goto out;
	}
	if(sink.staging_release_pending||aux_media_gst_sink_register(&sink,
		sink.frame_slot,"frame",frame_fd,PIXELS))goto out;
	good=true;
out:
	aux_media_gst_sink_close(&sink);
	if(frame&&frame!=MAP_FAILED)munmap(frame,PIXELS);
	if(bitstream&&bitstream!=MAP_FAILED)munmap(bitstream,BITSTREAM);
	if(frame_fd>=0)close(frame_fd);
	if(bitstream_fd>=0)close(bitstream_fd);
	return good;
}

static bool sink_reuse_test(void){
	aux_media_gst_sink sink={0};
	void*raw=NULL,*encoded=NULL;
	int raw_fd=-1,encoded_fd=-1;
	static const uint8_t expected[PIXELS*sizeof(int16_t)];
	bool good=false;
	raw_fd=buffer("gst-sink-reuse-raw",PIXELS,&raw);
	encoded_fd=buffer("gst-sink-reuse-bitstream",BITSTREAM,&encoded);
	if(raw_fd<0||encoded_fd<0)goto out;
	memset(raw,0,PIXELS);
	if(aux_media_gst_sink_open(&sink,"/kernel/media/mtcodec-stateful0",
		"fwht",WIDTH,HEIGHT)||aux_media_gst_sink_configure(&sink,1)||
		aux_media_gst_sink_register(&sink,sink.frame_slot,"frame",raw_fd,
			PIXELS)||aux_media_gst_sink_register(&sink,sink.bitstream_slot,
			"bitstream",encoded_fd,BITSTREAM)||
		aux_media_gst_sink_submit(&sink,sink.frame_slot,sink.bitstream_slot,
			0x2001,700))goto out;
	memset(raw,1,PIXELS);
	if(aux_media_gst_sink_submit(&sink,sink.frame_slot,sink.bitstream_slot,
		0x2002,701)>=0||errno!=EBUSY)goto out;
	{
		aux_media_gst_completion completion;
		mtcodec_frame_header header;
		if(aux_media_gst_sink_pull(&sink,&completion,2000)||completion.result||
			!(completion.flags&AUX_CQE_KEYFRAME)||completion.user_data!=700||
			completion.bytes!=BITSTREAM)goto out;
		memcpy(&header,encoded,sizeof(header));
		good=header.magic==MTCODEC_MAGIC&&header.width==WIDTH&&
			header.height==HEIGHT&&header.checksum==mtcodec_checksum(
			(uint8_t*)encoded+MTCODEC_HEADER_SIZE,
			PIXELS*sizeof(int16_t))&&
			!memcmp((uint8_t*)encoded+MTCODEC_HEADER_SIZE,expected,
				sizeof(expected));
	}
out:
	aux_media_gst_sink_close(&sink);
	if(raw&&raw!=MAP_FAILED)munmap(raw,PIXELS);
	if(encoded&&encoded!=MAP_FAILED)munmap(encoded,BITSTREAM);
	if(raw_fd>=0)close(raw_fd);
	if(encoded_fd>=0)close(encoded_fd);
	return good;
}

static bool split_input_test(void){
	aux_media_gst_source source={0};
	void*encoded=NULL,*frame=NULL;
	int encoded_fd=-1,frame_fd=-1;
	aux_media_sqe nop={.opcode=AUX_MEDIA_OP_NOP,.generation=1};
	aux_media_cqe completion;
	bool good=false;
	encoded_fd=buffer("gst-split-bitstream",BITSTREAM,&encoded);
	frame_fd=buffer("gst-split-frame",PIXELS,&frame);
	if(encoded_fd<0||frame_fd<0)goto out;
	memset(encoded,0,BITSTREAM);
	mtcodec_frame_header header={.magic=MTCODEC_MAGIC,
		.version=MTCODEC_VERSION,.header_size=sizeof(header),
		.width=WIDTH,.height=HEIGHT,.payload_size=PIXELS*sizeof(int16_t),
		.checksum=mtcodec_checksum((uint8_t*)encoded+MTCODEC_HEADER_SIZE,
			PIXELS*sizeof(int16_t)),.flags=1};
	memcpy(encoded,&header,sizeof(header));
	if(aux_media_gst_source_open(&source,"/kernel/media/mtcodec-stateful0",
		"fwht",WIDTH,HEIGHT)||aux_media_gst_source_configure(&source,1)||
		aux_media_gst_source_register(&source,source.bitstream_slot,
			"bitstream",encoded_fd,BITSTREAM)||
		aux_media_gst_source_register(&source,source.frame_slot,"frame",
			frame_fd,PIXELS)||
		0)goto out;
	for(unsigned i=0;i<246;i++){
		nop.user_data=0x7000000+i;
		if(aux_media_submit(&source.session,&nop))goto out;
	}
	if(aux_media_gst_source_submit(&source,source.bitstream_slot,
		source.frame_slot,16,1234,500,0))goto out;
	memmove(encoded,(uint8_t*)encoded+16,BITSTREAM-16);
	if(aux_media_gst_source_submit(&source,source.bitstream_slot,
		source.frame_slot,BITSTREAM-16,1234,501,
		AUX_MEDIA_GST_SOURCE_CONTINUE)>=0||errno!=EBUSY)goto out;
	for(unsigned i=0;i<247;i++){
		if(aux_media_wait(&source.session,&completion,2000)||
			completion.result)goto out;
	}
	if(aux_media_gst_source_submit(&source,source.bitstream_slot,
		source.frame_slot,BITSTREAM-16,1234,501,
		AUX_MEDIA_GST_SOURCE_CONTINUE))goto out;
	{
		if(!wait_frame_source(&source,1234,PIXELS))goto out;
		good=true;
	}
out:
	aux_media_gst_source_close(&source);
	if(encoded&&encoded!=MAP_FAILED)munmap(encoded,BITSTREAM);
	if(frame&&frame!=MAP_FAILED)munmap(frame,PIXELS);
	if(encoded_fd>=0)close(encoded_fd);
	if(frame_fd>=0)close(frame_fd);
	return good;
}

static bool bad_frame_recovery_test(void){
	aux_media_gst_source source={0};
	void*encoded=NULL,*frame=NULL;
	int encoded_fd=-1,frame_fd=-1;
	bool good=false,frame_error=false,decode_error=false;
	encoded_fd=buffer("gst-bad-frame-bitstream",BITSTREAM,&encoded);
	frame_fd=buffer("gst-bad-frame-output",PIXELS,&frame);
	if(encoded_fd<0||frame_fd<0)goto out;
	memset(encoded,0,BITSTREAM);
	mtcodec_frame_header header={.magic=MTCODEC_MAGIC,
		.version=MTCODEC_VERSION,.header_size=sizeof(header),
		.width=WIDTH,.height=HEIGHT,.payload_size=PIXELS*sizeof(int16_t),
		.checksum=0,.flags=1};
	memcpy(encoded,&header,sizeof(header));
	if(aux_media_gst_source_open(&source,"/kernel/media/mtcodec-stateful0",
		"fwht",WIDTH,HEIGHT)||aux_media_gst_source_configure(&source,1)||
		aux_media_gst_source_register(&source,source.bitstream_slot,
			"bitstream",encoded_fd,BITSTREAM)||
		aux_media_gst_source_register(&source,source.frame_slot,"frame",
			frame_fd,PIXELS)||
		aux_media_gst_source_submit(&source,source.bitstream_slot,
			source.frame_slot,BITSTREAM,0x3001,800,0))goto out;
	{
		struct pollfd pollfd={.fd=source.session.ring_fd,.events=POLLIN};
		if(poll(&pollfd,1,2000)<=0)goto out;
	}
	if(aux_media_gst_source_submit(&source,source.bitstream_slot,
		source.frame_slot,8,0x3001,801,AUX_MEDIA_GST_SOURCE_CONTINUE)>=0||
		errno!=EBUSY)goto out;
	for(unsigned i=0;i<4&&!frame_error;i++){
		aux_media_gst_completion completion;
		if(aux_media_gst_source_pull(&source,&completion,2000))goto out;
		if(completion.user_data==800&&completion.result)frame_error=true;
	}
	if(!frame_error||source.frame_armed)goto out;
	memset((uint8_t*)encoded+MTCODEC_HEADER_SIZE,0,
		PIXELS*sizeof(int16_t));
	header.checksum=mtcodec_checksum((uint8_t*)encoded+MTCODEC_HEADER_SIZE,
		PIXELS*sizeof(int16_t));
	memcpy(encoded,&header,sizeof(header));
	if(aux_media_gst_source_submit(&source,source.bitstream_slot,
		source.frame_slot,BITSTREAM,0x3002,801,0))goto out;
	for(unsigned i=0;i<4&&!decode_error;i++){
		aux_media_gst_completion completion;
		if(aux_media_gst_source_pull(&source,&completion,2000))goto out;
		if(completion.user_data==801&&completion.result)decode_error=true;
	}
	if(!decode_error)goto out;
	if(aux_media_gst_source_submit(&source,source.bitstream_slot,
		source.frame_slot,BITSTREAM,0x3003,900,0)>=0||errno!=EBUSY)
		goto out;
	if(!wait_frame_source(&source,0x3002,PIXELS))goto out;
	good=true;
out:
	aux_media_gst_source_close(&source);
	if(encoded&&encoded!=MAP_FAILED)munmap(encoded,BITSTREAM);
	if(frame&&frame!=MAP_FAILED)munmap(frame,PIXELS);
	if(encoded_fd>=0)close(encoded_fd);
	if(frame_fd>=0)close(frame_fd);
	return good;
}

static bool partial_submit_test(void){
	aux_media_gst_source source={0};
	void*bitstream=NULL,*frame=NULL;
	int bitstream_fd=-1,frame_fd=-1;
	aux_media_sqe nop={.opcode=AUX_MEDIA_OP_NOP,.generation=1};
	aux_media_cqe completion;
	bool good=false;
	bitstream_fd=buffer("gst-partial-bitstream",BITSTREAM,&bitstream);
	frame_fd=buffer("gst-partial-frame",PIXELS,&frame);
	if(bitstream_fd<0||frame_fd<0)goto out;
	memset(bitstream,0,BITSTREAM);
	mtcodec_frame_header header={.magic=MTCODEC_MAGIC,
		.version=MTCODEC_VERSION,.header_size=sizeof(header),
		.width=WIDTH,.height=HEIGHT,.payload_size=PIXELS*sizeof(int16_t),
		.checksum=mtcodec_checksum((uint8_t*)bitstream+MTCODEC_HEADER_SIZE,
			PIXELS*sizeof(int16_t)),.flags=1};
	memcpy(bitstream,&header,sizeof(header));
	if(aux_media_gst_source_open(&source,"/kernel/media/mtcodec-stateful0",
		"fwht",WIDTH,HEIGHT)||aux_media_gst_source_configure(&source,1)||
		aux_media_gst_source_register(&source,source.bitstream_slot,
			"bitstream",bitstream_fd,BITSTREAM)||
		aux_media_gst_source_register(&source,source.frame_slot,"frame",
			frame_fd,PIXELS))goto out;
	for(unsigned i=0;i<247;i++){
		nop.user_data=0x6000000+i;
		if(aux_media_submit(&source.session,&nop))goto out;
	}
	if(aux_media_gst_source_submit(&source,source.bitstream_slot,
			source.frame_slot,8,789,400,0)>=0||errno!=EINPROGRESS)goto out;
	for(unsigned i=0;i<247;i++){
		if(aux_media_wait(&source.session,&completion,2000)||
			completion.result||completion.user_data!=0x6000000+i)goto out;
	}
	if(aux_media_gst_source_submit(&source,source.bitstream_slot,
		source.frame_slot,8,789,401,AUX_MEDIA_GST_SOURCE_CONTINUE)||
		aux_media_wait(&source.session,&completion,2000)||completion.result)goto out;
	memmove(bitstream,(uint8_t*)bitstream+8,BITSTREAM-8);
	if(aux_media_gst_source_submit(&source,source.bitstream_slot,
		source.frame_slot,BITSTREAM-8,789,402,
		AUX_MEDIA_GST_SOURCE_CONTINUE)||
		!wait_frame_source(&source,789,PIXELS))goto out;
	good=true;
out:
	aux_media_gst_source_close(&source);
	if(bitstream&&bitstream!=MAP_FAILED)munmap(bitstream,BITSTREAM);
	if(frame&&frame!=MAP_FAILED)munmap(frame,PIXELS);
	if(bitstream_fd>=0)close(bitstream_fd);
	if(frame_fd>=0)close(frame_fd);
	return good;
}

static bool ring_backpressure_test(void){
	aux_media_gst_sink sink={0};
	aux_media_cqe completion;
	aux_media_sqe nop={.opcode=AUX_MEDIA_OP_NOP,.generation=1};
	bool good=false;
	if(aux_media_gst_sink_open(&sink,"/kernel/media/mtcodec-stateful0",
		"fwht",WIDTH,HEIGHT)||aux_media_gst_sink_configure(&sink,1))goto out;
	for(unsigned i=0;i<248;i++){
		nop.user_data=0x5000000+i;
		if(aux_media_submit(&sink.session,&nop))goto out;
	}
	nop.user_data=0x5000100;
	if(aux_media_submit(&sink.session,&nop)>=0||errno!=EBUSY)goto out;
	for(unsigned i=0;i<248;i++){
		if(aux_media_wait(&sink.session,&completion,2000)||
			completion.result||completion.user_data!=0x5000000+i)goto out;
	}
	nop.user_data=0x5000101;
	if(aux_media_submit(&sink.session,&nop)||
		aux_media_wait(&sink.session,&completion,2000)||completion.result||
		completion.user_data!=0x5000101||
		__atomic_load_n(&sink.session.hdr->sq_tail,__ATOMIC_ACQUIRE)!=
		__atomic_load_n(&sink.session.hdr->sq_head,__ATOMIC_ACQUIRE))goto out;
	good=true;
out:
	aux_media_gst_sink_close(&sink);
	return good;
}

static bool ring_geometry_test(void){
	pid_t pid=fork();
	int status=0;
	if(pid<0)return false;
	if(!pid){
		aux_media_ring_hdr*hdr=mmap(NULL,PAGE_SIZE,PROT_READ|PROT_WRITE,
			MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		aux_media_session session={.ring_fd=-1,.ring=hdr,.hdr=hdr,
			.ring_size=PAGE_SIZE};
		aux_media_sqe sqe={.opcode=AUX_MEDIA_OP_NOP};
		if(hdr==MAP_FAILED)_exit(2);
		*hdr=(aux_media_ring_hdr){.magic=AUX_MEDIA_RING_MAGIC,
			.abi_version=AUX_MEDIA_ABI_VERSION,.hdr_size=AUX_MEDIA_HDR_SIZE,
			.sqe_size=AUX_MEDIA_SQE_SIZE,.cqe_size=AUX_MEDIA_CQE_SIZE,
			.sq_entries=64,.cq_entries=256};
		int r=aux_media_submit(&session,&sqe);
		_exit(r<0&&errno==EPROTO?0:1);
	}
	sleep(1);
	if(waitpid(pid,&status,WNOHANG)==0){
		kill(pid,SIGKILL);
		waitpid(pid,&status,0);
		return false;
	}
	return WIFEXITED(status)&&WEXITSTATUS(status)==0;
}

static bool wait_error_test(void){
	int pipefd[2];
	pid_t pid;
	int status=0;
	if(pipe(pipefd))return false;
	close(pipefd[1]);
	pid=fork();
	if(pid<0){close(pipefd[0]);return false;}
	if(!pid){
		uint8_t*ring=mmap(NULL,PAGE_SIZE*4,PROT_READ|PROT_WRITE,
			MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
		aux_media_session session={.ring_fd=pipefd[0],.ring=ring,
			.hdr=(aux_media_ring_hdr*)ring,.ring_size=PAGE_SIZE*4};
		aux_media_cqe cqe;
		if(ring==MAP_FAILED)_exit(2);
		*session.hdr=(aux_media_ring_hdr){.magic=AUX_MEDIA_RING_MAGIC,
			.abi_version=AUX_MEDIA_ABI_VERSION,.hdr_size=AUX_MEDIA_HDR_SIZE,
			.sqe_size=AUX_MEDIA_SQE_SIZE,.cqe_size=AUX_MEDIA_CQE_SIZE,
			.sq_entries=2,.cq_entries=2,.param_offset=PAGE_SIZE*2,
			.param_size=PAGE_SIZE,.meta_offset=PAGE_SIZE*3,
			.meta_size=PAGE_SIZE};
		int r=aux_media_wait(&session,&cqe,1000);
		_exit(r<0&&errno==EPIPE?0:1);
	}
	sleep(1);
	if(waitpid(pid,&status,WNOHANG)==0){
		kill(pid,SIGKILL);
		waitpid(pid,&status,0);
		close(pipefd[0]);
		return false;
	}
	close(pipefd[0]);
	return WIFEXITED(status)&&WEXITSTATUS(status)==0;
}

static bool ring_fd_size_test(void){
	int fd=memfd_create("gst-ring-short",MFD_CLOEXEC);
	bool good=false;
	if(!aux_media_ring_fd_validate)goto out;
	if(fd<0||ftruncate(fd,PAGE_SIZE)<0)goto out;
	good=aux_media_ring_fd_validate(fd,PAGE_SIZE*2)==EPROTO&&
		aux_media_ring_fd_validate(fd,PAGE_SIZE)==0;
out:
	if(fd>=0)close(fd);
	return good;
}

static bool dimension_limit_test(void){
	const aux_media_gst_plugin*plugin=aux_media_gst_plugin_entry_v1();
	aux_media_gst_source source={0};
	aux_media_gst_sink sink={0};
	bool good=false;
	if(plugin->source->output_caps->width<3840||
		plugin->source->output_caps->height<2160||
		plugin->sink->input_caps->width<3840||
		plugin->sink->input_caps->height<2160||
		plugin->source->output_caps->max_coded_size!=MTCODEC_MAX_STREAM||
		plugin->sink->input_caps->max_coded_size!=MTCODEC_MAX_STREAM)goto out;
	if(aux_media_gst_source_open(&source,"/kernel/media/mtcodec-stateful0",
		"fwht",3840,2160)||aux_media_gst_source_configure(&source,1))goto out;
	aux_media_gst_source_close(&source);
	if(aux_media_gst_sink_open(&sink,"/kernel/media/mtcodec-stateful0",
		"fwht",2896,2896)||aux_media_gst_sink_configure(&sink,1))goto out;
	aux_media_gst_sink_close(&sink);
	if(aux_media_gst_sink_open(&sink,"/kernel/media/mtcodec-stateful0",
		"fwht",2904,2904)>=0||errno!=EINVAL)goto out;
	if(aux_media_gst_sink_open(&sink,"/kernel/media/mtcodec-stateful0",
		"fwht",4096,2160)>=0||errno!=EINVAL)goto out;
	good=true;
out:
	aux_media_gst_source_close(&source);
	aux_media_gst_sink_close(&sink);
	return good;
}

int main(void){
	const aux_media_gst_plugin*plugin=aux_media_gst_plugin_entry_v1();
	aux_media_gst_plugin bad;
	aux_media_gst_source source={0};
	aux_media_gst_sink sink={0};
	aux_media_gst_caps caps={
		.struct_size=sizeof(caps),.media_type="video/x-raw",
		.codec="fwht",.format="FWHT",.width=WIDTH,.height=HEIGHT,
		.max_coded_size=MTCODEC_MAX_STREAM,
		.flags=0,
		.framerate_den=1,
	};
	check(aux_media_gst_plugin_check(plugin)==0,
		"the native source and sink descriptor is accepted");
	check(descriptor_pair_is_compatible(),
		"source output caps match sink input caps");
	{
		aux_media_gst_element mismatched=*plugin->sink;
		aux_media_gst_caps wrong=*plugin->sink->input_caps;
		wrong.media_type="video/x-fwht";
		mismatched.input_caps=&wrong;
		bad=*plugin;bad.sink=&mismatched;
		check(aux_media_gst_plugin_check(&bad)==EINVAL,
			"a source and sink with incompatible caps are refused");
	}
	check(aux_media_gst_caps_check(&caps)==0,"valid caps are accepted");
	caps.width=0;
	check(aux_media_gst_caps_check(&caps)==EINVAL,
		"zero-sized caps are refused");
	caps.width=WIDTH;
	caps.width=2904;
	caps.height=2904;
	check(aux_media_gst_caps_check(&caps)==EINVAL,
		"square caps beyond the coded area are refused");
	caps.flags=AUX_MEDIA_GST_CAPS_INDEPENDENT_MAX;
	caps.max_coded_size=MTCODEC_HEADER_SIZE;
	check(aux_media_gst_caps_check(&caps)==EINVAL,
		"independent caps below the minimum coded mode are refused");
	caps.width=16;
	caps.height=16;
	check(aux_media_gst_caps_check(&caps)==EINVAL,
		"independent caps with a short coded limit are refused");
	caps.width=2904;
	caps.height=2904;
	caps.max_coded_size=MTCODEC_HEADER_SIZE+16U*16U*sizeof(int16_t);
	check(aux_media_gst_caps_check(&caps)==0,
		"independent caps describe per-axis maxima");
	caps.width=8;
	caps.height=8;
	check(aux_media_gst_caps_check(&caps)==EINVAL,
		"caps below the adapter minimum are refused");
	caps.width=WIDTH;
	caps.height=HEIGHT;
	caps.flags=0;
	caps.max_coded_size=MTCODEC_HEADER_SIZE;
	check(aux_media_gst_caps_check(&caps)==EINVAL,
		"exact mode caps below the frame coded size are refused");
	caps.max_coded_size=MTCODEC_HEADER_SIZE+WIDTH*HEIGHT*sizeof(int16_t);
	caps.max_coded_size=MTCODEC_HEADER_SIZE-1;
	check(aux_media_gst_caps_check(&caps)==EINVAL,
		"caps below the coded header size are refused");
	caps.max_coded_size=MTCODEC_MAX_STREAM;
	caps.width=WIDTH;
	caps.height=HEIGHT;
	bad=*plugin;bad.abi_major++;
	check(aux_media_gst_plugin_check(&bad)==ENOTSUP,
		"a newer plugin ABI is refused");
	aux_media_gst_element duplicate=*plugin->source;
	duplicate.name=plugin->sink->name;
	bad=*plugin;bad.source=&duplicate;
	check(aux_media_gst_plugin_check(&bad)==EEXIST,
		"duplicate source and sink names are refused");
	check(aux_media_gst_source_open(NULL,"/kernel/media/mtcodec-stateful0",
		"fwht",WIDTH,HEIGHT)<0&&errno==EINVAL,
		"a NULL source is refused");
	check(aux_media_gst_source_open(&source,"/kernel/media/mtcodec-stateful0",
		"",WIDTH,HEIGHT)<0&&errno==EINVAL,
		"an empty source codec is refused");
	check(aux_media_gst_sink_open(NULL,"/kernel/media/mtcodec-stateful0",
		"fwht",WIDTH,HEIGHT)<0&&errno==EINVAL,
		"a NULL sink is refused");
	check(aux_media_gst_sink_open(&sink,"/kernel/media/mtcodec-stateful0",
		"fwht",31,HEIGHT)<0&&errno==EINVAL,
		"unaligned sink dimensions are refused");
	check(aux_media_gst_source_configure(&source,1)<0&&errno==EINVAL,
		"an unopened source cannot configure");
	check(aux_media_gst_sink_configure(&sink,1)<0&&errno==EINVAL,
		"an unopened sink cannot configure");
	check(aux_media_gst_source_submit(&source,0,64,1,0,0,0)<0&&errno==EINVAL,
		"an unconfigured source cannot submit a frame");
	check(aux_media_gst_sink_submit(&sink,64,0,0,0)<0&&errno==EINVAL,
		"an unconfigured sink cannot submit a frame");
	check(aux_media_gst_source_pull(&source,NULL,0)<0&&errno==EINVAL,
		"a source cannot pull without a completion");
	check(aux_media_gst_sink_pull(&sink,NULL,0)<0&&errno==EINVAL,
		"a sink cannot pull without a completion");
	check(dimension_limit_test(),
		"dimensions at the stream limit are accepted and larger ones refused");
	check(run_roundtrip(),"native source and sink complete a FWHT round trip");
	check(two_frames_before_pull_test(),
		"a source frame slot is not overwritten before its completion is pulled");
	check(sink_reuse_test(),
		"a sink frame and bitstream slot cannot be reused before completion");
	check(split_input_test(),"split source bitstream submits one frame slot");
	check(bad_frame_recovery_test(),
		"a decode error releases the armed frame for a valid retry");
	check(duplicate_unregister_test(),
		"duplicate unregister of an in-flight frame is refused");
	check(partial_submit_test(),
		"a partial source submit reports an armed frame for retry");
	check(ring_backpressure_test(),
		"a rejected full-CQ doorbell can be retried without replaying its SQE");
	check(ring_geometry_test(),
		"malformed ring geometry is rejected before queue memory is accessed");
	check(wait_error_test(),
		"ring poll errors report session loss instead of spinning");
	check(ring_fd_size_test(),
		"short ring descriptors are rejected before mapping");
	check(staging_cycle_test(),
		"unregister and reopen preserve native adapter lifetime");
	check(source_staging_release_test(),
		"source waits for both staging slots before re-registration");
	check(sink_staging_release_test(),
		"sink waits for its staging slot before re-registration");
	printf("auxmedia-gst selftest: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
