/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<poll.h>
#include<string.h>
#include<unistd.h>
#include<sys/mman.h>
#include<auxmedia-gst.h>
#include<kernel/media/mtcodec.h>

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
	bool good=false,first=false,second=false;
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
	memset((uint8_t*)encoded+MTCODEC_HEADER_SIZE,1,PIXELS*sizeof(int16_t));
	header.checksum=mtcodec_checksum((uint8_t*)encoded+MTCODEC_HEADER_SIZE,
		PIXELS*sizeof(int16_t));
	memcpy(encoded,&header,sizeof(header));
	if(aux_media_gst_source_submit(&source,source.bitstream_slot,
		source.frame_slot,BITSTREAM,0x1002,601,0))goto out;
	for(unsigned count=0;count<8&&(!first||!second);count++){
		aux_media_gst_completion completion;
		if(aux_media_gst_source_pull(&source,&completion,2000)||
			completion.result)goto out;
		if(!(completion.flags&AUX_CQE_FRAME))continue;
		if(completion.user_data==600&&completion.pts==0x1001)first=true;
		if(completion.user_data==601&&completion.pts==0x1002)second=true;
	}
	good=first&&second;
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

static bool split_input_test(void){
	aux_media_gst_source source={0};
	void*encoded=NULL,*frame=NULL;
	int encoded_fd=-1,frame_fd=-1;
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
		aux_media_gst_source_submit(&source,source.bitstream_slot,
			source.frame_slot,16,1234,500,0))goto out;
	{
		aux_media_gst_completion completion;
		if(aux_media_gst_source_pull(&source,&completion,2000)||
			completion.result||completion.flags&AUX_CQE_FRAME)goto out;
	}
	memmove(encoded,(uint8_t*)encoded+16,BITSTREAM-16);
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
	check(aux_media_gst_caps_check(&caps)==0,
		"per-axis caps allow rectangular coded sizes");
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
		"two complete source frames survive before either completion is pulled");
	check(split_input_test(),"split source bitstream submits one frame slot");
	check(duplicate_unregister_test(),
		"duplicate unregister of an in-flight frame is refused");
	check(partial_submit_test(),
		"a partial source submit reports an armed frame for retry");
	check(ring_backpressure_test(),
		"a rejected full-CQ doorbell can be retried without replaying its SQE");
	printf("auxmedia-gst selftest: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
