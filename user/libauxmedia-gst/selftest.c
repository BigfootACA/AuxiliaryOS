/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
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

static bool wait_frame_source(aux_media_gst_source*source){
	for(unsigned count=0;count<4;count++){
		aux_media_gst_completion completion;
		if(aux_media_gst_source_pull(source,&completion,2000))return false;
		if(completion.result)return false;
		if(completion.flags&AUX_CQE_FRAME)
			return completion.slot==source->frame_slot&&completion.aux32!=0;
	}
	return false;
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
			source.frame_slot,BITSTREAM,456,200)||
		!wait_frame_source(&source))goto out;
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

int main(void){
	const aux_media_gst_plugin*plugin=aux_media_gst_plugin_entry_v1();
	aux_media_gst_plugin bad;
	aux_media_gst_source source={0};
	aux_media_gst_sink sink={0};
	aux_media_gst_caps caps={
		.struct_size=sizeof(caps),.media_type="video/x-raw",
		.codec="fwht",.format="FWHT",.width=WIDTH,.height=HEIGHT,
		.framerate_den=1,
	};
	check(aux_media_gst_plugin_check(plugin)==0,
		"the native source and sink descriptor is accepted");
	check(aux_media_gst_caps_check(&caps)==0,"valid caps are accepted");
	caps.width=0;
	check(aux_media_gst_caps_check(&caps)==EINVAL,
		"zero-sized caps are refused");
	caps.width=WIDTH;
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
	check(aux_media_gst_source_submit(&source,0,64,1,0,0)<0&&errno==EINVAL,
		"an unconfigured source cannot submit a frame");
	check(aux_media_gst_sink_submit(&sink,64,0,0,0)<0&&errno==EINVAL,
		"an unconfigured sink cannot submit a frame");
	check(aux_media_gst_source_pull(&source,NULL,0)<0&&errno==EINVAL,
		"a source cannot pull without a completion");
	check(aux_media_gst_sink_pull(&sink,NULL,0)<0&&errno==EINVAL,
		"a sink cannot pull without a completion");
	check(run_roundtrip(),"native source and sink complete a FWHT round trip");
	printf("auxmedia-gst selftest: %u passed, %u failed\n",passed,failed);
	return failed?1:0;
}
