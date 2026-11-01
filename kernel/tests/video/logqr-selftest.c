/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "logqr-selftest"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<compress.h>
#include<crc.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../video/logqr/logqr-private.h"

#define TEST_PAYLOAD_SIZE 8192U

typedef struct fountain_row{
	uint64_t mask;
	uint8_t data[LOGQR_BLOCK_SIZE];
}fountain_row;

static unsigned passed,failed;

static void check(bool valid,const char*what){
	if(valid)passed++;
	else{
		failed++;
		log_error("FAIL: %s",what);
	}
}

static uint16_t read_le16(const uint8_t*buffer){
	return (uint16_t)(buffer[0]|(uint16_t)buffer[1]<<8);
}

static uint32_t read_le32(const uint8_t*buffer){
	return (uint32_t)buffer[0]|(uint32_t)buffer[1]<<8|
		(uint32_t)buffer[2]<<16|(uint32_t)buffer[3]<<24;
}

static uint32_t test_random(uint32_t value){
	value^=value<<13;
	value^=value>>17;
	value^=value<<5;
	return value;
}

static void check_degree(void){
	static const struct{
		uint16_t source;
		uint8_t degree;
	}cases[]={
		{1,1},{2,1},{3,1},{4,1},{5,3},{6,3},{7,5},{8,5},{9,7},{64,7},
	};
	for(size_t i=0;i<ARRAY_SIZE(cases);i++)
		check(logqr_parity_degree(cases[i].source)==cases[i].degree,
			"parity degree follows the reader contract");
	check(logqr_parity_degree(0)==1,"empty source count stays degree one");
}

static void check_selection(void){
	uint16_t selected[LOGQR_DEGREE_MAX];
	for(uint16_t source=1;source<=64;source++){
		uint8_t degree=logqr_parity_degree(source);
		for(uint16_t parity=0;parity<32;parity++){
			memzero(selected,sizeof(selected));
			logqr_select_blocks(0x8750c0de,parity,source,degree,selected);
			for(unsigned i=0;i<degree;i++){
				bool unique=selected[i]<source;
				for(unsigned j=0;j<i;j++)if(selected[i]==selected[j])unique=false;
				check(unique,"selected source blocks are unique and in range");
			}
		}
	}
}

static void check_base64url(void){
	static const struct{
		const char*input;
		const char*output;
	}cases[]={
		{"f","Zg"},{"fo","Zm8"},{"foo","Zm9v"},{"foob","Zm9vYg"},
	};
	for(size_t i=0;i<ARRAY_SIZE(cases);i++){
		char output[16];
		size_t length=logqr_base64url_encode((const uint8_t*)cases[i].input,
			strlen(cases[i].input),output);
		check(length==strlen(cases[i].output)&&!strcmp(output,cases[i].output),
			"base64url matches the reference encoder");
	}
	{
		static const uint8_t input[]={0xfb,0xff};
		char output[8];
		check(logqr_base64url_encode(input,sizeof(input),output)==3&&
			!strcmp(output,"-_8"),"base64url uses the URL-safe alphabet");
	}
}

static int build_payload(uint8_t*payload){
	uint32_t value=0x8750c0de;
	for(size_t i=0;i<TEST_PAYLOAD_SIZE;i++){
		if(!(i%64U))value=test_random(value);
		payload[i]=(uint8_t)(value>>(i%32U));
	}
	memcpy(payload,"logqr snapshot test\n",19);
	return 0;
}

static void check_source_frames(const logqr_stream*stream){
	uint8_t frame[LOGQR_HEADER_SIZE+LOGQR_BLOCK_SIZE];
	uint8_t expected[LOGQR_BLOCK_SIZE];
	for(uint16_t index=0;index<stream->source_count;index++){
		size_t offset=(size_t)index*LOGQR_BLOCK_SIZE;
		size_t available=stream->compressed_size>offset?
			MIN(LOGQR_BLOCK_SIZE,stream->compressed_size-offset):0;
		memzero(expected,sizeof(expected));
		if(available)memcpy(expected,stream->compressed+offset,available);
		check(logqr_frame_build(stream,index,frame,sizeof(frame))==0,
			"build every source frame");
		check(read_le32(frame)==0x4652514cU&&frame[4]==1&&frame[5]==32&&
			frame[6]==1&&frame[7]==stream->degree,
			"source frame header fields match the contract");
		check(read_le32(frame+8)==stream->session_id&&
			read_le16(frame+12)==index&&
			read_le16(frame+14)==stream->block_count&&
			read_le16(frame+16)==stream->source_count&&
			read_le16(frame+18)==LOGQR_BLOCK_SIZE&&
			read_le32(frame+20)==stream->compressed_size&&
			read_le32(frame+28)==stream->total_crc32,
			"source frame metadata matches the stream");
		check(read_le32(frame+24)==crc32(expected,sizeof(expected))&&
			!memcmp(frame+LOGQR_HEADER_SIZE,expected,sizeof(expected)),
			"source frame data is padded and covered by its block CRC");
	}
}

static void check_parity_frames(const logqr_stream*stream,fountain_row*rows){
	uint8_t frame[LOGQR_HEADER_SIZE+LOGQR_BLOCK_SIZE];
	uint8_t expected[LOGQR_BLOCK_SIZE];
	uint16_t selected[LOGQR_DEGREE_MAX];
	for(uint16_t index=stream->source_count;index<stream->block_count;index++){
		uint16_t parity=(uint16_t)(index-stream->source_count);
		memzero(expected,sizeof(expected));
		logqr_select_blocks(stream->session_id,parity,stream->source_count,
			stream->degree,selected);
		for(unsigned i=0;i<stream->degree;i++){
			const uint8_t*block=stream->blocks+
				(size_t)selected[i]*LOGQR_BLOCK_SIZE;
			for(size_t offset=0;offset<LOGQR_BLOCK_SIZE;offset++)
				expected[offset]^=block[offset];
		}
		check(logqr_frame_build(stream,index,frame,sizeof(frame))==0,
			"build every parity frame");
		check(read_le16(frame+12)==index&&
			read_le32(frame+24)==crc32(expected,sizeof(expected))&&
			!memcmp(frame+LOGQR_HEADER_SIZE,expected,sizeof(expected)),
			"parity frame carries the selected XOR equation");
		if(rows){
			fountain_row*row=&rows[parity];
			row->mask=0;
			memcpy(row->data,expected,sizeof(expected));
		}
	}
}

static void eliminate_rows(fountain_row*rows,size_t count,uint16_t source_count){
	size_t rank=0;
	for(uint16_t col=0;col<source_count&&rank<count;col++){
		uint64_t bit=UINT64_C(1)<<col;
		size_t pivot=rank;
		while(pivot<count&&!(rows[pivot].mask&bit))pivot++;
		if(pivot==count)continue;
		if(pivot!=rank){
			fountain_row swap=rows[rank];
			rows[rank]=rows[pivot];
			rows[pivot]=swap;
		}
		for(size_t row=0;row<count;row++){
			if(row==rank||!(rows[row].mask&bit))continue;
			rows[row].mask^=rows[rank].mask;
			for(size_t offset=0;offset<LOGQR_BLOCK_SIZE;offset++)
				rows[row].data[offset]^=rows[rank].data[offset];
		}
		rank++;
	}
}

static void check_fountain_recovery(const logqr_stream*stream,const uint8_t*payload){
	uint8_t frame[LOGQR_HEADER_SIZE+LOGQR_BLOCK_SIZE];
	uint8_t*blocks=NULL;
	uint8_t*output=NULL;
	fountain_row*rows=NULL;
	compressor*codec=NULL;
	compressor_options options;
	compressor_io io;
	bool known[64];
	uint16_t missing=0;
	size_t equation=0;
	int r=0;
	if(stream->source_count>ARRAY_SIZE(known))return;
	if(!(blocks=calloc(stream->source_count,LOGQR_BLOCK_SIZE)))r=ENOMEM;
	if(!r&&!(rows=calloc(stream->parity_count,sizeof(*rows))))r=ENOMEM;
	if(!r&&!(output=malloc(TEST_PAYLOAD_SIZE)))r=ENOMEM;
	if(r)goto out;
	for(uint16_t index=0;index<stream->source_count;index++){
		known[index]=index%3U!=0;
		if(known[index]){
			if((r=logqr_frame_build(stream,index,frame,sizeof(frame))))goto out;
			memcpy(blocks+(size_t)index*LOGQR_BLOCK_SIZE,
				frame+LOGQR_HEADER_SIZE,LOGQR_BLOCK_SIZE);
		}else missing++;
	}
	check(missing>0,"drop source blocks before fountain recovery");
	for(uint16_t index=stream->source_count;index<stream->block_count;index++){
		uint16_t selected[LOGQR_DEGREE_MAX];
		fountain_row*row=&rows[equation++];
		if((r=logqr_frame_build(stream,index,frame,sizeof(frame))))goto out;
		memcpy(row->data,frame+LOGQR_HEADER_SIZE,sizeof(row->data));
		logqr_select_blocks(stream->session_id,
			(uint16_t)(index-stream->source_count),stream->source_count,
			stream->degree,selected);
		for(unsigned i=0;i<stream->degree;i++){
			uint16_t block=selected[i];
			if(known[block]){
				for(size_t offset=0;offset<LOGQR_BLOCK_SIZE;offset++)
					row->data[offset]^=
						blocks[(size_t)block*LOGQR_BLOCK_SIZE+offset];
			}else row->mask|=UINT64_C(1)<<block;
		}
	}
	eliminate_rows(rows,equation,stream->source_count);
	for(uint16_t index=0;index<stream->source_count;index++){
		if(known[index])continue;
		for(size_t row=0;row<equation;row++)
			if(rows[row].mask==UINT64_C(1)<<index){
				memcpy(blocks+(size_t)index*LOGQR_BLOCK_SIZE,
					rows[row].data,LOGQR_BLOCK_SIZE);
				known[index]=true;
				break;
			}
		check(known[index],"fountain parity recovers every missing block");
	}
	if(!(codec=compressor_get_by_name("zlib"))){r=ENOTSUP;goto out;}
	if((r=compressor_options_init(codec,&options)))goto out;
	options.output_limit=TEST_PAYLOAD_SIZE;
	io=(compressor_io){
		.input=blocks,
		.input_size=stream->compressed_size,
		.output=output,
		.output_size=TEST_PAYLOAD_SIZE,
	};
	r=compressor_decompress(codec,&options,&io);
	check(!r&&io.output_used==TEST_PAYLOAD_SIZE&&
		crc32(output,io.output_used)==stream->total_crc32&&
		!memcmp(output,payload,TEST_PAYLOAD_SIZE),
		"fountain output reproduces the original snapshot");
out:
	if(r)log_error("logqr fountain test: %s",strerror(r));
	free(blocks);
	free(rows);
	free(output);
}

static void check_power_events(void){
	logqr_power_state state={0};
	bool consume=false,toggle=false;
	check(!logqr_power_event(&state,0,true,false,&consume,&toggle)&&
		!consume&&!toggle,"first idle power press reaches userspace");
	check(!logqr_power_event(&state,20,false,false,&consume,&toggle)&&!consume,
		"first idle power release reaches userspace");
	check(!logqr_power_event(&state,100,true,false,&consume,&toggle)&&!consume,
		"second idle power press reaches userspace");
	check(!logqr_power_event(&state,120,false,false,&consume,&toggle)&&!consume,
		"second idle power release reaches userspace");
	check(logqr_power_event(&state,200,true,false,&consume,&toggle)&&
		consume&&toggle,"third press is swallowed and enters transfer mode");
	check(logqr_power_event(&state,220,false,false,&consume,&toggle)&&consume,
		"the matching release of the swallowed press is swallowed too");
	consume=toggle=false;
	check(logqr_power_event(&state,400,true,true,&consume,&toggle)&&consume&&!toggle,
		"active power press is swallowed");
	check(logqr_power_event(&state,420,false,true,&consume,&toggle)&&consume,
		"active power release is swallowed");
	logqr_power_event(&state,500,true,true,&consume,&toggle);
	logqr_power_event(&state,520,false,true,&consume,&toggle);
	check(logqr_power_event(&state,600,true,true,&consume,&toggle)&&
		consume&&toggle,"third active press exits transfer mode");
	check(logqr_power_event(&state,620,false,false,&consume,&toggle)&&consume,
		"the exit release is swallowed after the mode is left");
	memzero(&state,sizeof(state));
	check(!logqr_power_event(&state,0,true,false,&consume,&toggle),
		"a new idle sequence starts after the window");
	check(!logqr_power_event(&state,2000,true,false,&consume,&toggle),
		"a press outside the window restarts the sequence");
	check(!logqr_power_event(&state,2100,true,false,&consume,&toggle),
		"a press inside the restarted window is counted");
	check(logqr_power_event(&state,2200,true,false,&consume,&toggle)&&toggle,
			"three presses inside the restarted window enter");
}

static void check_auto_deadline(void){
	check(logqr_auto_deadline(60000U,3800U)==8800U,
		"automatic entry follows boot completion by the fixed delay");
	check(logqr_auto_deadline(60000U,UINT64_MAX)==60000U,
		"automatic entry still fires at the cap without a completed boot");
	check(logqr_auto_deadline(60000U,57000U)==60000U,
		"the cap wins over a completion too late for the delay");
	check(logqr_auto_deadline(6000U,3800U)==6000U,
		"the cap bounds a completion that leaves no room for the delay");
	check(logqr_auto_deadline(60000U,UINT64_MAX-1U)==60000U,
		"a completion near the end of time cannot wrap the deadline");
}

static int logqr_selftest(void){
	static uint8_t payload[TEST_PAYLOAD_SIZE];
	logqr_stream stream;
	fountain_row*rows=NULL;
	compressor*codec=NULL;
	compressor_options options;
	compressor_io io;
	uint8_t*decompressed=NULL;
	int r;
	passed=failed=0;
	check_degree();
	check_selection();
	check_base64url();
	check_power_events();
	check_auto_deadline();
	build_payload(payload);
	if((r=logqr_stream_build(payload,sizeof(payload),0x8750c0de,&stream))){
		log_error("build stream: %s",strerror(r));
		return r;
	}
	check(stream.session_id==0x8750c0de&&stream.total_crc32==crc32(payload,sizeof(payload))&&
		stream.source_count==(stream.compressed_size+LOGQR_BLOCK_SIZE-1U)/LOGQR_BLOCK_SIZE&&
		stream.parity_count==MAX(32U,(unsigned)stream.source_count*2U+8U)&&
		stream.block_count==stream.source_count+stream.parity_count&&
		stream.degree==logqr_parity_degree(stream.source_count),
		"stream headers and redundancy follow the reader contract");
	check_source_frames(&stream);
	if(!(rows=calloc(stream.parity_count,sizeof(*rows))))r=ENOMEM;
	else check_parity_frames(&stream,rows);
	free(rows);
	if(!(codec=compressor_get_by_name("zlib")))r=ENOTSUP;
	else if((r=compressor_options_init(codec,&options))){}
	else if(!(decompressed=malloc(sizeof(payload))))r=ENOMEM;
	else{
		options.output_limit=sizeof(payload);
		io=(compressor_io){
			.input=stream.compressed,
			.input_size=stream.compressed_size,
			.output=decompressed,
			.output_size=sizeof(payload),
		};
		r=compressor_decompress(codec,&options,&io);
		check(!r&&io.output_used==sizeof(payload)&&
			!memcmp(decompressed,payload,sizeof(payload)),
			"zlib round trip reproduces the snapshot");
	}
	free(decompressed);
	check_fountain_recovery(&stream,payload);
	logqr_stream_free(&stream);
	log_info("logqr self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(logqr,"logqr","log QR frame and fountain self test",
	logqr_selftest,SELFTEST_DEFAULT);
