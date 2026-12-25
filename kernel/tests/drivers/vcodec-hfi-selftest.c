// SPDX-License-Identifier: GPL-2.0-only
#define TAG "vcodec-hfi-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/media/qcom/vcodec/hfi-queue.h"
#include"../../drivers/media/qcom/vcodec/hfi-gen1.h"
#include"../../drivers/media/qcom/vcodec/hfi-gen2.h"
#include"../../drivers/media/qcom/vcodec/vcodec-internal.h"

#define CHECK(cond,what) do{if(cond)passed++;else{failed++;log_error("FAIL: %s",what);}}while(0)

static unsigned passed,failed;

/* A 16-dword ring so wrapping and filling are cheap to reach. */
static const vcodec_queue_layout tiny_gen1={.table_header=24,.queue_bytes=64,.doorbell_on_rx_req=true};
static const vcodec_queue_layout tiny_gen2={.table_header=288,.queue_bytes=64,.doorbell_on_rx_req=false};

static void packet(uint32_t*p,unsigned dwords,uint32_t seed){
	p[0]=dwords*4;
	for(unsigned i=1;i<dwords;i++)p[i]=seed+i;
}

static char trace[64];
static unsigned ntrace;
static void record(char step){if(ntrace<sizeof(trace)-1)trace[ntrace++]=step,trace[ntrace]=0;}

/*
 * The shared-queue protocol in its order, as the production path runs it
 * (A1): the writer reads the indices, then rmb; payload, wmb, write index,
 * mb; the reader rmb, copy, rmb, read index, wmb, then its request.
 */
static void order_tests(void){
	size_t size=vcodec_queue_mem_size(&tiny_gen1),got;
	void*mem=malloc(size);
	vcodec_queue q[VCODEC_QUEUES];
	uint32_t a[5],buf[16];
	bool bell;
	if(!mem||vcodec_queue_init(&tiny_gen1,mem,size,0x1000,q)){CHECK(false,"lay out queues for the order");free(mem);return;}
	packet(a,5,700);
	ntrace=0;trace[0]=0;
	vcodec_queue_trace_hook=record;
	CHECK(!vcodec_queue_write(&q[0],&tiny_gen1,a,sizeof(a),&bell)&&!strcmp(trace,"rpwim"),
		"write: indices, rmb, payload, wmb, write index, mb before the doorbell");
	ntrace=0;trace[0]=0;
	CHECK(!vcodec_queue_read(&q[0],buf,sizeof(buf),&got)&&!strcmp(trace,"rcrxwrm"),
		"read: indices, rmb, copy, rmb, read index, wmb; gen1: indices again, rmb, its request, mb");
	q[0].hdr->tx_req=1;
	ntrace=0;trace[0]=0;
	CHECK(!vcodec_queue_write(&q[0],&tiny_gen1,a,sizeof(a),&bell)&&!strcmp(trace,"rwpwim"),
		"gen1: a withdrawn tx_req is written out before the payload");
	vcodec_queue_trace_hook=NULL;
	free(mem);
}

static void queue_tests(void){
	size_t size=vcodec_queue_mem_size(&tiny_gen1),got;
	void*mem=malloc(size);
	vcodec_queue q[VCODEC_QUEUES];
	uint32_t a[5],b[8],buf[16],odd;
	bool bell=true;
	if(!mem){CHECK(false,"allocate queue memory");return;}
	CHECK(vcodec_queue_init(&tiny_gen1,mem,size,0x100000000ULL-size+4,q)==ERANGE,"queue memory beyond 32-bit iova is refused");
	CHECK(!vcodec_queue_init(&tiny_gen1,mem,size,0x100000000ULL-size,q),"queue memory ending at 4 GiB is accepted");
	CHECK(!vcodec_queue_init(&tiny_gen1,mem,size,0x1000,q),"lay out a gen1 queue table");
	CHECK(((uint32_t*)mem)[2]==24&&((uint32_t*)mem)[4]==3&&q[0].hdr->q_size==16&&
		q[1].hdr->start_addr==q[0].hdr->start_addr+64,"table and header sizes");
	/* Venus defaults: the command and message readers ask for interrupts, the debug one does not. */
	CHECK(q[0].hdr->rx_req==1&&q[1].hdr->rx_req==1&&q[2].hdr->rx_req==0&&!q[0].hdr->tx_req&&
		q[0].hdr->rx_wm==1&&q[0].hdr->tx_wm==1,"command and message queues start with rx_req set, debug without");
	packet(a,5,100);
	CHECK(!vcodec_queue_write(&q[0],&tiny_gen1,a,sizeof(a),&bell)&&bell,"so the first gen1 command rings the doorbell");
	CHECK(!vcodec_queue_read(&q[0],buf,sizeof(buf),&got)&&got==sizeof(a)&&!memcmp(buf,a,sizeof(a)),"read back what was written");
	CHECK(vcodec_queue_read(&q[0],buf,sizeof(buf),&got)==ENOENT&&q[0].hdr->rx_req==1,
		"an empty queue reads ENOENT, its reader asking for the next interrupt");
	q[0].hdr->rx_req=0;
	CHECK(!vcodec_queue_write(&q[0],&tiny_gen1,a,sizeof(a),&bell)&&!bell,"gen1 write without a reader request rings nothing");
	CHECK(!vcodec_queue_write(&q[0],&tiny_gen1,a,sizeof(a),&bell)&&!vcodec_queue_read(&q[0],buf,sizeof(buf),&got)&&
		!q[0].hdr->rx_req,"a gen1 reader leaving packets behind asks for no interrupt");
	CHECK(!vcodec_queue_read(&q[0],buf,sizeof(buf),&got)&&q[0].hdr->rx_req==1,"and asks again once it emptied the queue");
	CHECK(vcodec_queue_read(&q[2],buf,sizeof(buf),&got)==ENOENT&&!q[2].hdr->rx_req,"the debug reader never asks");
	packet(b,8,200);
	CHECK(!vcodec_queue_write(&q[0],&tiny_gen1,b,sizeof(b),&bell)&&bell,"gen1 rings when the reader asked");
	CHECK(!vcodec_queue_read(&q[0],buf,sizeof(buf),&got)&&!memcmp(buf,b,sizeof(b)),"read the second packet");
	CHECK(!vcodec_queue_write(&q[0],&tiny_gen1,b,sizeof(b),&bell),"write a packet across the end of the ring");
	CHECK(!vcodec_queue_read(&q[0],buf,sizeof(buf),&got)&&got==sizeof(b)&&!memcmp(buf,b,sizeof(b)),"a wrapped packet reads back whole");
	CHECK(!vcodec_queue_write(&q[0],&tiny_gen1,b,sizeof(b),&bell),"fill: first packet");
	CHECK(vcodec_queue_write(&q[0],&tiny_gen1,b,sizeof(b),&bell)==ENOSPC&&q[0].hdr->tx_req==1,
		"one dword stays free, so a second 8-dword packet does not fit, and the writer asks to hear of room");
	CHECK(!vcodec_queue_read(&q[0],buf,sizeof(buf),&got)&&vcodec_queue_tx_req(&q[0]),"drain the full ring; the request stands");
	CHECK(!vcodec_queue_write(&q[0],&tiny_gen1,b,sizeof(b),&bell)&&!q[0].hdr->tx_req&&!vcodec_queue_read(&q[0],buf,sizeof(buf),&got),
		"a write that fits withdraws it");
	a[0]=16;
	CHECK(vcodec_queue_write(&q[0],&tiny_gen1,a,sizeof(a),&bell)==EINVAL,"a size word that disagrees is refused");
	CHECK(vcodec_queue_write(&q[0],&tiny_gen1,a,6,&bell)==EINVAL,"a packet that is not whole dwords is refused");
	packet(a,5,500);
	packet(b,3,600);
	odd=q[0].hdr->write_idx;
	CHECK(!vcodec_queue_write(&q[0],&tiny_gen1,a,sizeof(a),&bell)&&
		!vcodec_queue_write(&q[0],&tiny_gen1,b,12,&bell),"queue a packet to shorten and one after it");
	q[0].ring[odd]=18;
	CHECK(!vcodec_queue_read(&q[0],buf,sizeof(buf),&got)&&got==18&&buf[0]==18&&!memcmp(buf+1,a+1,14),
		"a size off a dword boundary is read");
	CHECK(!vcodec_queue_read(&q[0],buf,sizeof(buf),&got)&&got==12&&!memcmp(buf,b,12),
		"it takes whole dwords, so the next packet reads intact");
	packet(a,5,300);
	CHECK(!vcodec_queue_write(&q[0],&tiny_gen1,a,sizeof(a),&bell),"queue one more packet");
	CHECK(vcodec_queue_read(&q[0],buf,8,&got)==EMSGSIZE&&!got,"a packet larger than the buffer is left in place");
	CHECK(!vcodec_queue_read(&q[0],buf,sizeof(buf),&got)&&got==sizeof(a),"and is read whole with room for it");
	CHECK(!vcodec_queue_write(&q[0],&tiny_gen1,a,sizeof(a),&bell),"queue a packet to corrupt");
	uint32_t at=(q[0].hdr->write_idx+16-5)%16;
	q[0].ring[at]=0;
	CHECK(vcodec_queue_read(&q[0],buf,sizeof(buf),&got)==EPROTO,"a zero size word is EPROTO");
	q[0].ring[at]=4096;
	CHECK(vcodec_queue_read(&q[0],buf,sizeof(buf),&got)==EPROTO,"a size beyond the written data is EPROTO");
	q[0].hdr->read_idx=16;
	CHECK(vcodec_queue_read(&q[0],buf,sizeof(buf),&got)==EPROTO&&
		vcodec_queue_write(&q[0],&tiny_gen1,a,sizeof(a),&bell)==EPROTO,"an index outside the ring is EPROTO both ways");
	free(mem);
	size=vcodec_queue_mem_size(&tiny_gen2);
	if(!(mem=malloc(size))){CHECK(false,"allocate gen2 queue memory");return;}
	CHECK(!vcodec_queue_init(&tiny_gen2,mem,size,0x2000,q)&&((uint32_t*)mem)[2]==288,"gen2 table header holds the name and address");
	packet(a,5,400);
	CHECK(!vcodec_queue_write(&q[0],&tiny_gen2,a,sizeof(a),&bell)&&bell,"gen2 rings on every write");
	free(mem);
	CHECK(vcodec_queue_mem_size(&vcodec_queue_layout_gen1)%4096==0&&
		vcodec_queue_mem_size(&vcodec_queue_layout_gen2)>3U*1024*1024,"full-size layouts are page aligned and hold three rings");
}

static void gen1_tests(void){
	uint32_t msg[4]={16,HFI1_MSG_SYS_INIT,0,0};
	CHECK(!hfi1_check_msg(msg,sizeof(msg)),"a gen1 system message checks");
	CHECK(hfi1_check_msg(msg,12)==EPROTO,"a gen1 size that disagrees is EPROTO");
	msg[0]=8;msg[1]=HFI1_MSG_EVENT_NOTIFY;
	CHECK(hfi1_check_msg(msg,8)==EPROTO,"a gen1 session message without its id is EPROTO");
	CHECK(hfi1_check_msg((uint32_t[]){12,HFI1_MSG_SYS_INIT,0},12)==EPROTO,
		"a system init answer without its property count is EPROTO");
	CHECK(hfi1_check_msg((uint32_t[]){12,HFI1_MSG_SESSION_START,0x55},12)==EPROTO,
		"a session answer without its error is EPROTO");
	CHECK(hfi1_check_msg((uint32_t[]){20,HFI1_MSG_EVENT_NOTIFY,0x55,1,0},20)==EPROTO,
		"an event without all its words is EPROTO");
	CHECK(hfi1_check_msg((uint32_t[]){16,HFI1_MSG_SESSION_FILL_BUFFER,0x55,0},16)==EPROTO&&
		hfi1_check_msg((uint32_t[]){12,0x7f0000,0},12)==EPROTO,
		"a frame answer is checked by its fixed part; an unknown type is EPROTO");
	CHECK(!hfi1_check_msg((uint32_t[]){16,HFI1_MSG_SESSION_START,0x55,HFI1_ERR_SESSION_FATAL},16)&&
		hfi1_msg_error((uint32_t[]){16,HFI1_MSG_SESSION_START,0x55,HFI1_ERR_SESSION_FATAL},16)==HFI1_ERR_SESSION_FATAL&&
		hfi1_msg_error((uint32_t[]){20,HFI1_MSG_SYS_INIT,7,0,0},20)==7&&
		!hfi1_msg_error((uint32_t[]){24,HFI1_MSG_EVENT_NOTIFY,0x55,2,9,0},24),
		"answers carry their error where their type puts it");
	CHECK(hfi1_msg_has_session(HFI1_MSG_SYS_SESSION_INIT)&&hfi1_msg_has_session(HFI1_MSG_EVENT_NOTIFY)&&
		!hfi1_msg_has_session(HFI1_MSG_SYS_INIT)&&!hfi1_msg_has_session(HFI1_MSG_SYS_PROPERTY_INFO),
		"session messages are told from system ones");
	CHECK(hfi1_answer(HFI1_CMD_SYS_SESSION_INIT)==HFI1_MSG_SYS_SESSION_INIT&&
		hfi1_answer(HFI1_CMD_SESSION_EMPTY_BUFFER)==HFI1_MSG_SESSION_EMPTY_BUFFER&&
		hfi1_answer(HFI1_CMD_SESSION_RELEASE_RESOURCES)==HFI1_MSG_SESSION_RELEASE_RESOURCES&&
		hfi1_answer(HFI1_CMD_SESSION_FLUSH)==HFI1_MSG_SESSION_FLUSH&&
		!hfi1_answer(HFI1_CMD_SESSION_SET_PROPERTY)&&!hfi1_answer(HFI1_CMD_SESSION_CONTINUE),
		"each command maps to the message that answers it, which is no fixed offset away");
}

static bool same1(const void*buf,const uint32_t*want,size_t bytes){
	return ((const hfi1_pkt_hdr*)buf)->size==bytes&&!memcmp(buf,want,bytes)&&!hfi1_check_cmd(buf,bytes);
}

/* Golden commands, written out from venus hfi_cmds.c for HFI 4xx. */
static void gen1_encode_tests(void){
	static const uint32_t init[]={12,HFI1_CMD_SYS_INIT,HFI1_ARCH_OX};
	static const uint32_t debug[]={24,HFI1_CMD_SYS_SET_PROPERTY,1,HFI1_PROPERTY_SYS_DEBUG_CONFIG,0x18,1};
	static const uint32_t open[]={20,HFI1_CMD_SYS_SESSION_INIT,0x51,HFI1_DOMAIN_DECODER,HFI1_CODEC_HEVC};
	static const uint32_t start[]={12,HFI1_CMD_SESSION_START,0x51};
	static const uint32_t size[]={32,HFI1_CMD_SESSION_SET_PROPERTY,0x51,1,HFI1_PROPERTY_PARAM_FRAME_SIZE,
		HFI1_BUFFER_INPUT,1920,1088};
	static const uint32_t etb[]={60,HFI1_CMD_SESSION_EMPTY_BUFFER,0x51,0,42,HFI1_BUFFERFLAG_EOS,0,0,
		0x10,0x1000,0x100,3,0x80000000,0,0};
	static const uint32_t etb_enc[]={64,HFI1_CMD_SESSION_EMPTY_BUFFER,0x51,0,0,42,HFI1_BUFFERFLAG_EOS,0,0,
		0x1000,0x100,0x10,3,0x80000000,0,0};
	static const uint32_t ftb[]={44,HFI1_CMD_SESSION_FILL_BUFFER,0x51,1,0x10,0x1000,0x100,3,0x80000000,0,0};
	static const uint32_t scratch[]={36,HFI1_CMD_SESSION_SET_BUFFERS,0x51,HFI1_BUFFER_INTERNAL_SCRATCH,0x1000,0,0x1000,1,
		0x80000000};
	static const uint32_t release[]={36,HFI1_CMD_SESSION_RELEASE_BUFFERS,0x51,HFI1_BUFFER_INTERNAL_SCRATCH,0x1000,0,1,1,
		0x80000000};
	static const uint32_t flush[]={16,HFI1_CMD_SESSION_FLUSH,0x51,HFI1_FLUSH_ALL};
	const uint32_t dbg[]={0x18,1},fsize[]={HFI1_BUFFER_INPUT,1920,1088};
	hfi1_frame f={.buffer_type=HFI1_BUFFER_INPUT,.addr=0x80000000,.alloc_len=0x1000,.filled_len=0x100,.offset=0x10,
		.flags=HFI1_BUFFERFLAG_EOS,.tag=3,.timestamp=42};
	uint32_t buf[32],guard[32];
	CHECK(!hfi1_cmd_sys_init(buf,sizeof(buf))&&same1(buf,init,sizeof(init)),"SYS_INIT asks for the OX architecture");
	memset(buf,0xa5,sizeof(buf));
	memcpy(guard,buf,sizeof(buf));
	CHECK(hfi1_cmd_sys_init(buf,sizeof(init)-1)==ENOSPC&&!memcmp(buf,guard,sizeof(buf)),"a command that does not fit writes nothing");
	CHECK(!hfi1_cmd_property(buf,sizeof(buf),0,HFI1_PROPERTY_SYS_DEBUG_CONFIG,dbg,2)&&same1(buf,debug,sizeof(debug)),
		"a system property");
	CHECK(!hfi1_cmd_session_init(buf,sizeof(buf),0x51,HFI1_DOMAIN_DECODER,HFI1_CODEC_HEVC)&&same1(buf,open,sizeof(open)),
		"SESSION_INIT names the session, its domain and codec");
	CHECK(hfi1_cmd_session_init(buf,sizeof(buf),0x51,3,HFI1_CODEC_HEVC)==EINVAL&&
		hfi1_cmd_session_init(buf,sizeof(buf),0,HFI1_DOMAIN_DECODER,HFI1_CODEC_HEVC)==EINVAL,
		"a session needs an id and a known domain");
	CHECK(!hfi1_cmd_session(buf,sizeof(buf),0x51,HFI1_CMD_SESSION_START)&&same1(buf,start,sizeof(start))&&
		hfi1_cmd_session(buf,sizeof(buf),0x51,HFI1_CMD_SYS_INIT)==EINVAL,"a bare session command");
	CHECK(!hfi1_cmd_property(buf,sizeof(buf),0x51,HFI1_PROPERTY_PARAM_FRAME_SIZE,fsize,3)&&same1(buf,size,sizeof(size)),
		"a session property");
	CHECK(!hfi1_cmd_empty_buffer(buf,sizeof(buf),0x51,false,&f)&&same1(buf,etb,sizeof(etb)),
		"a decoder's input is a compressed EMPTY_BUFFER");
	CHECK(!hfi1_cmd_empty_buffer(buf,sizeof(buf),0x51,true,&f)&&same1(buf,etb_enc,sizeof(etb_enc)),
		"an encoder's input is plane 0, sizes before the offset");
	f.buffer_type=HFI1_BUFFER_OUTPUT2;
	f.flags=0;
	CHECK(!hfi1_cmd_fill_buffer(buf,sizeof(buf),0x51,&f)&&same1(buf,ftb,sizeof(ftb)),"FILL_BUFFER names its stream");
	f.buffer_type=HFI1_BUFFER_INPUT;
	CHECK(hfi1_cmd_fill_buffer(buf,sizeof(buf),0x51,&f)==EINVAL,"only outputs are filled");
	f.buffer_type=HFI1_BUFFER_INTERNAL_SCRATCH;
	CHECK(!hfi1_cmd_buffers(buf,sizeof(buf),0x51,false,&f)&&same1(buf,scratch,sizeof(scratch)),"SET_BUFFERS");
	CHECK(!hfi1_cmd_buffers(buf,sizeof(buf),0x51,true,&f)&&same1(buf,release,sizeof(release)),
		"RELEASE_BUFFERS asks for its answer");
	f.addr=0;
	CHECK(hfi1_cmd_buffers(buf,sizeof(buf),0x51,false,&f)==EINVAL&&hfi1_cmd_empty_buffer(buf,sizeof(buf),0x51,false,&f)==EINVAL,
		"a buffer without an address is refused");
	CHECK(!hfi1_cmd_flush(buf,sizeof(buf),0x51,HFI1_FLUSH_ALL)&&same1(buf,flush,sizeof(flush)),"FLUSH");
	CHECK(hfi1_check_cmd((uint32_t[]){12,HFI1_CMD_SESSION_SET_PROPERTY,0x51},12)==EPROTO&&
		hfi1_check_cmd((uint32_t[]){8,0x7f0000},8)==EPROTO,"the firmware side refuses short and unknown commands");
}

static void gen1_caps_tests(void){
	static const uint32_t caps[]={
		HFI1_PROPERTY_PARAM_CODEC_SUPPORTED,HFI1_CODEC_H264|HFI1_CODEC_VP9,HFI1_CODEC_HEVC,
		0x12345678,
		HFI1_PROPERTY_PARAM_CAPABILITY_SUPPORTED,2,1,96,4096,2,2,96,2160,2,
		HFI1_PROPERTY_PARAM_PROFILE_LEVEL_SUPPORTED,1,1,0x40,
		HFI1_PROPERTY_PARAM_UNCOMPRESSED_FORMAT_SUPPORTED,HFI1_BUFFER_OUTPUT,1,HFI1_COLOR_FORMAT_NV12,2,
		128,8192,32,4096,128,8192,16,4096,
		HFI1_PROPERTY_PARAM_MAX_SESSIONS_SUPPORTED,16,
	};
	uint32_t bad[ARRAY_SIZE(caps)];
	hfi1_caps c;
	CHECK(!hfi1_parse_caps(caps,sizeof(caps),&c)&&c.dec_codecs==(HFI1_CODEC_H264|HFI1_CODEC_VP9)&&
		c.enc_codecs==HFI1_CODEC_HEVC&&c.max_sessions==16&&c.capabilities==2&&c.profile_levels==1,
		"sys init properties: codecs, limits, and entries stepped over");
	memcpy(bad,caps,sizeof(caps));
	bad[5]=1000;
	CHECK(hfi1_parse_caps(bad,sizeof(bad),&c)==EPROTO,"a capability count past the packet is EPROTO");
	memcpy(bad,caps,sizeof(caps));
	bad[22]=5;
	CHECK(hfi1_parse_caps(bad,sizeof(bad),&c)==EPROTO,"more planes than a format can have is EPROTO");
	CHECK(hfi1_parse_caps(caps,sizeof(caps)-4,&c)==EPROTO&&hfi1_parse_caps(caps,6,&c)==EPROTO,
		"an entry cut short is EPROTO");
}

static void gen2_tests(void){
	struct{hfi2_header hdr;hfi2_packet p[2];uint32_t payload;}m;
	size_t at=sizeof(hfi2_header);
	memset(&m,0,sizeof(m));
	m.hdr.size=sizeof(m);m.hdr.num_packets=2;
	m.p[0].size=sizeof(hfi2_packet);m.p[0].type=HFI2_CMD_INIT;m.p[0].flags=HFI2_FW_SUCCESS;
	m.p[1].size=sizeof(hfi2_packet)+4;m.p[1].type=HFI2_PROP_IMAGE_VERSION;
	CHECK(!hfi2_check_msg(&m,sizeof(m)),"a gen2 message with two packets checks");
	CHECK(hfi2_packet_at(&m,sizeof(m),&at)==&m.p[0]&&hfi2_packet_at(&m,sizeof(m),&at)==&m.p[1]&&
		!hfi2_packet_at(&m,sizeof(m),&at),"walk the packets of a checked message");
	m.hdr.num_packets=3;
	CHECK(hfi2_check_msg(&m,sizeof(m))==EPROTO,"a packet count that disagrees is EPROTO");
	m.hdr.num_packets=2;m.p[1].size=16;
	CHECK(hfi2_check_msg(&m,sizeof(m))==EPROTO,"a packet shorter than its header is EPROTO");
	m.p[1].size=4096;
	CHECK(hfi2_check_msg(&m,sizeof(m))==EPROTO,"a packet past the message is EPROTO");
	m.p[1].size=sizeof(hfi2_packet)+4;m.hdr.size=8;
	CHECK(hfi2_check_msg(&m,sizeof(m))==EPROTO,"a header size that disagrees is EPROTO");
	CHECK(HFI2_TYPE_CLASS(HFI2_SYS_ERROR_WD_TIMEOUT)==HFI2_CLASS_SYSTEM_ERROR,"the watchdog timeout is a system error");
	CHECK(HFI2_PAYLOAD_STRUCTURE==0x5&&HFI2_PAYLOAD_U32_ARRAY==0xb,"payload type numbers are the firmware's");
	m.p[1].size=sizeof(hfi2_packet)+2;m.hdr.size=sizeof(m)-2;
	CHECK(!hfi2_check_msg(&m,sizeof(m)-2),"the last packet may end off a dword");
	m.p[0].size=sizeof(hfi2_packet)+2;m.p[1].size=sizeof(hfi2_packet);
	CHECK(hfi2_check_msg(&m,sizeof(m)-2)==EPROTO,"a packet before another must end on a dword");
}

static bool same(const void*buf,const uint32_t*want,size_t bytes){
	return ((const hfi2_header*)buf)->size==bytes&&!memcmp(buf,want,bytes);
}

/* Golden messages, written out from the gen2 wire format (iris_hfi_gen2_packet.c). */
static void gen2_encode_tests(void){
	static const uint32_t init[]={68,0,7,0,0,0,0,1,36,HFI2_CMD_INIT,0x7,HFI2_PAYLOAD_U32,0,13,0,0,HFI2_VIDEO_ARCH_LX};
	static const uint32_t open[]={68,0,7,0,0,0,0,1,36,HFI2_CMD_OPEN,0x3,HFI2_PAYLOAD_U32,0,13,0,0,0x51};
	static const uint32_t stop[]={64,0x51,7,0,0,0,0,1,32,HFI2_CMD_STOP,0x7,HFI2_PAYLOAD_NONE,2,13,0,0};
	static const uint32_t resume[]={68,0x51,7,0,0,0,0,1,36,HFI2_CMD_RESUME,0x3,HFI2_PAYLOAD_U32,2,13,0,0,
		HFI2_CMD_SETTINGS_CHANGE};
	static const uint32_t buffer[]={128,0x51,7,0,0,0,0,1,96,HFI2_CMD_BUFFER,0x1,HFI2_PAYLOAD_STRUCTURE,1,13,0,0,
		HFI2_BUFFER_BITSTREAM,3,0x12345000,0,0,0x10000,0,0x100,42,0,HFI2_BUF_HOST_CB_NON_SECURE,0,0,0,0,0};
	static const uint32_t subscribe[]={76,0x51,7,0,0,0,0,1,44,HFI2_CMD_SUBSCRIBE_MODE,0x3,HFI2_PAYLOAD_U32_ARRAY,1,13,0,0,
		HFI2_MODE_PORT_SETTINGS_CHANGE,HFI2_PROP_BITSTREAM_RESOLUTION,HFI2_PROP_CROP_OFFSETS};
	static const uint32_t resolution[]={68,0x51,7,0,0,0,0,1,36,HFI2_PROP_BITSTREAM_RESOLUTION,0,HFI2_PAYLOAD_U32,1,13,0,0,
		1920U<<16|1088};
	static const uint32_t crop[]={72,0x51,7,0,0,0,0,1,40,HFI2_PROP_CROP_OFFSETS,0,HFI2_PAYLOAD_64_PACKED,2,13,0,0,0,8};
	const uint32_t psc[]={HFI2_PROP_BITSTREAM_RESOLUTION,HFI2_PROP_CROP_OFFSETS},res=1920U<<16|1088,offsets[2]={0,8};
	const hfi2_ids ids={.session_id=0x51,.header_id=7,.packet_id=13},nobody={.header_id=7,.packet_id=13};
	hfi2_buffer b={.type=HFI2_BUFFER_BITSTREAM,.index=3,.base_address=0x12345000,.buffer_size=0x10000,
		.data_size=0x100,.timestamp=42,.flags=HFI2_BUF_HOST_CB_NON_SECURE};
	uint32_t buf[64],guard[64];
	CHECK(!hfi2_cmd_sys_init(buf,sizeof(buf),7,13)&&same(buf,init,sizeof(init)),"CMD_INIT asks for the LX architecture");
	memset(buf,0xa5,sizeof(buf));
	memcpy(guard,buf,sizeof(buf));
	CHECK(hfi2_cmd_sys_init(buf,sizeof(init)-1,7,13)==ENOSPC&&!memcmp(buf,guard,sizeof(buf)),
		"a command that does not fit writes nothing");
	CHECK(!hfi2_cmd_session(buf,sizeof(buf),&ids,HFI2_CMD_OPEN,HFI2_PORT_NONE,0)&&same(buf,open,sizeof(open)),
		"CMD_OPEN names the new session in its payload on the system header");
	CHECK(!hfi2_cmd_session(buf,sizeof(buf),&ids,HFI2_CMD_STOP,HFI2_PORT_RAW,0)&&same(buf,stop,sizeof(stop)),
		"CMD_STOP may not be discarded");
	CHECK(!hfi2_cmd_session(buf,sizeof(buf),&ids,HFI2_CMD_RESUME,HFI2_PORT_RAW,HFI2_CMD_SETTINGS_CHANGE)&&
		same(buf,resume,sizeof(resume)),"CMD_RESUME says what it resumes from");
	CHECK(hfi2_cmd_session(buf,sizeof(buf),&ids,HFI2_CMD_RESUME,HFI2_PORT_RAW,HFI2_CMD_START)==EINVAL&&
		hfi2_cmd_session(buf,sizeof(buf),&ids,HFI2_CMD_INIT,HFI2_PORT_NONE,0)==EINVAL&&
		hfi2_cmd_session(buf,sizeof(buf),&nobody,HFI2_CMD_START,HFI2_PORT_RAW,0)==EINVAL&&
		hfi2_cmd_session(buf,sizeof(buf),&ids,HFI2_CMD_START,3,0)==EINVAL,
		"session commands need a session, a known command and port, and RESUME a known cause");
	CHECK(!hfi2_cmd_buffer(buf,sizeof(buf),&ids,HFI2_PORT_BITSTREAM,&b)&&same(buf,buffer,sizeof(buffer)),
		"CMD_BUFFER carries the buffer and asks for no answer");
	b.flags|=HFI2_BUF_HOST_RELEASE;
	CHECK(!hfi2_cmd_buffer(buf,sizeof(buf),&ids,HFI2_PORT_BITSTREAM,&b)&&
		((hfi2_packet*)(buf+8))->flags==(HFI2_HOST_INTR_REQUIRED|HFI2_HOST_RESPONSE_REQUIRED),
		"a release is answered");
	CHECK(!hfi2_cmd_subscribe(buf,sizeof(buf),&ids,HFI2_PORT_BITSTREAM,HFI2_MODE_PORT_SETTINGS_CHANGE,psc,2)&&
		same(buf,subscribe,sizeof(subscribe)),"CMD_SUBSCRIBE_MODE lists the mode and the properties");
	CHECK(hfi2_cmd_subscribe(buf,sizeof(buf),&ids,HFI2_PORT_BITSTREAM,3,psc,2)==EINVAL,"an unknown mode is refused");
	CHECK(!hfi2_cmd_property(buf,sizeof(buf),&ids,HFI2_PROP_BITSTREAM_RESOLUTION,HFI2_PORT_BITSTREAM,&res,1)&&
		same(buf,resolution,sizeof(resolution)),"a 32-bit property");
	CHECK(!hfi2_cmd_property(buf,sizeof(buf),&ids,HFI2_PROP_CROP_OFFSETS,HFI2_PORT_RAW,offsets,2)&&
		same(buf,crop,sizeof(crop)),"a packed 64-bit property");
	CHECK(hfi2_cmd_property(buf,sizeof(buf),&ids,HFI2_PROP_CROP_OFFSETS,HFI2_PORT_RAW,offsets,1)==EINVAL&&
		hfi2_cmd_property(buf,sizeof(buf),&ids,0x03000fffU,HFI2_PORT_RAW,offsets,1)==EINVAL,
		"a property is set with its own width, and unknown ones not at all");
	CHECK(hfi2_prop_payload(HFI2_PROP_COLOR_FORMAT)==HFI2_PAYLOAD_U32_ENUM&&
		hfi2_prop_payload(HFI2_PROP_SIGNAL_COLOR_INFO)==HFI2_PAYLOAD_32_PACKED,"payload types follow the property");
	CHECK(!hfi2_begin(buf,sizeof(buf),0,1)&&hfi2_append(buf,sizeof(buf),&(hfi2_packet){.type=HFI2_CMD_INIT},NULL,
		sizeof(buf))==EINVAL&&hfi2_append(buf,sizeof(buf),&(hfi2_packet){.type=HFI2_CMD_INIT},buf,
		sizeof(buf)-sizeof(hfi2_header))==ENOSPC&&((hfi2_header*)buf)->size==sizeof(hfi2_header),
		"a packet past the buffer is not appended");
}

/* One packet with up to two payload words, as a received message would hold it. */
/* One packet with up to sixteen payload words, as a received message would hold it. */
static int packet_ex(uint32_t type,uint32_t payload,size_t bytes,uint32_t flags,uint32_t port){
	struct{hfi2_packet p;uint32_t v[16];}m={.p={.size=(uint32_t)(sizeof(hfi2_packet)+bytes),.type=type,
		.payload_info=payload,.flags=flags,.port=port}};
	return hfi2_check_packet(&m.p);
}

static int packet_with(uint32_t type,uint32_t payload,size_t bytes){
	return packet_ex(type,payload,bytes,0,0);
}

static void gen2_check_tests(void){
	size_t n;
	struct{hfi2_packet p;uint32_t v;}m={.p={.size=sizeof(m),.type=HFI2_PROP_LEVEL,.payload_info=HFI2_PAYLOAD_U32_ENUM},.v=5};
	CHECK(!packet_with(HFI2_PROP_LEVEL,HFI2_PAYLOAD_U32_ENUM,4),"a property with its own payload type checks");
	CHECK(packet_with(HFI2_PROP_LEVEL,HFI2_PAYLOAD_U32_ENUM,0)==EPROTO,"a payload type without its payload is EPROTO");
	CHECK(packet_with(HFI2_PROP_LEVEL,HFI2_PAYLOAD_U32_ENUM,8)==EPROTO,"a 32-bit payload of two words is EPROTO");
	CHECK(packet_with(HFI2_PROP_CROP_OFFSETS,HFI2_PAYLOAD_U32,8)==EPROTO,"a payload narrower than its property is EPROTO");
	CHECK(packet_with(HFI2_PROP_LEVEL,HFI2_PAYLOAD_U64,8)==EPROTO,"a payload wider than its property is EPROTO");
	CHECK(packet_with(HFI2_PROP_LEVEL,HFI2_PAYLOAD_32_PACKED,4)==EPROTO&&
		packet_with(HFI2_PROP_BITSTREAM_RESOLUTION,HFI2_PAYLOAD_32_PACKED,4)==EPROTO,
		"another 32-bit payload type than the property's is EPROTO");
	CHECK(packet_with(0x03000fffU,HFI2_PAYLOAD_BLOB,4)==EPROTO&&packet_with(0x01000fffU,HFI2_PAYLOAD_NONE,0)==EPROTO&&
		packet_with(0x04000fffU,HFI2_PAYLOAD_NONE,0)==EPROTO&&packet_with(0x06000fffU,HFI2_PAYLOAD_NONE,0)==EPROTO&&
		packet_with(0x07000001U,HFI2_PAYLOAD_NONE,0)==EPROTO&&packet_with(0x050000ffU,HFI2_PAYLOAD_NONE,0)==EPROTO,
		"an unknown property, command, error, system error, info or class is EPROTO");
	CHECK(packet_ex(HFI2_PROP_LEVEL,HFI2_PAYLOAD_NONE,0,HFI2_FW_SUCCESS,0)==EPROTO&&
		!packet_ex(HFI2_PROP_LEVEL,HFI2_PAYLOAD_NONE,0,HFI2_FW_SESSION_ERROR,0)&&
		!packet_with(HFI2_PROP_LEVEL,HFI2_PAYLOAD_NONE,0)&&
		!packet_ex(HFI2_PROP_IMAGE_VERSION,HFI2_PAYLOAD_NONE,0,HFI2_HOST_GET_PROPERTY,0)&&
		!packet_with(HFI2_PROP_IMAGE_VERSION,HFI2_PAYLOAD_STRING,16),
		"a property comes without its value only as a get or an answer without success");
	CHECK(!packet_with(HFI2_CMD_BUFFER,HFI2_PAYLOAD_STRUCTURE,sizeof(hfi2_buffer))&&
		packet_with(HFI2_CMD_BUFFER,HFI2_PAYLOAD_STRUCTURE,sizeof(hfi2_buffer)-4)==EPROTO&&
		packet_with(HFI2_CMD_BUFFER,HFI2_PAYLOAD_NONE,0)==EPROTO&&
		packet_with(HFI2_CMD_BUFFER,HFI2_PAYLOAD_U32,4)==EPROTO,"CMD_BUFFER carries a whole buffer structure, always");
	CHECK(!packet_with(HFI2_CMD_START,HFI2_PAYLOAD_NONE,0)&&packet_with(HFI2_CMD_START,HFI2_PAYLOAD_NONE,4)==EPROTO&&
		!packet_with(HFI2_CMD_OPEN,HFI2_PAYLOAD_U32,4)&&!packet_with(HFI2_CMD_OPEN,HFI2_PAYLOAD_NONE,0)&&
		packet_with(HFI2_CMD_OPEN,HFI2_PAYLOAD_U32_ENUM,4)==EPROTO,"a command carries its own payload, or none in the answer");
	CHECK(packet_with(HFI2_CMD_SUBSCRIBE_MODE,HFI2_PAYLOAD_U32_ARRAY,6)==EPROTO,"an array of part of a word is EPROTO");
	CHECK(packet_ex(HFI2_CMD_START,HFI2_PAYLOAD_NONE,0,0,3)==EPROTO&&packet_ex(HFI2_CMD_START,HFI2_PAYLOAD_NONE,0,0x10,0)==EPROTO,
		"a port or a flag outside the protocol is EPROTO");
	m.p.reserved[1]=1;
	CHECK(hfi2_check_packet(&m.p)==EPROTO,"reserved words must be zero");
	m.p.reserved[1]=0;
	CHECK(!packet_with(HFI2_ERROR_FATAL,HFI2_PAYLOAD_NONE,0)&&!packet_with(HFI2_INFO_DRAIN_LAST,HFI2_PAYLOAD_NONE,0)&&
		!packet_with(HFI2_SYS_ERROR_WD_TIMEOUT,HFI2_PAYLOAD_NONE,0),"known errors and infos check");
	CHECK(hfi2_payload(&m.p,&n)==&m.v&&n==4&&!hfi2_payload(&(hfi2_packet){.size=32},&n)&&!n,
		"the payload of a packet, and none for a bare one");
}

static vcodec_event events[8];
static unsigned nevents;

static void collect(vcodec_inst*inst,const vcodec_event*ev){
	(void)inst;
	if(nevents<ARRAY_SIZE(events))events[nevents]=*ev;
	nevents++;
}

/* Session messages as the instance sees them, both generations. */
static void event_tests(void){
	uint32_t msg[64];
	vcodec_inst inst={0};
	const uint32_t res=1920U<<16|1088,min=6,depth=10U<<16|10U,pic=HFI2_PICTURE_IDR;
	hfi2_buffer b={.type=HFI2_BUFFER_RAW,.index=5,.base_address=0x80000000,.data_size=3133440,.timestamp=77,
		.flags=HFI2_BUF_FW_LAST};
	/* gen2: the frame's picture type beside its buffer */
	nevents=0;
	if(hfi2_begin(msg,sizeof(msg),0x51,1)||
	   hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=HFI2_PROP_PICTURE_TYPE,.payload_info=HFI2_PAYLOAD_U32},&pic,4)||
	   hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=HFI2_CMD_BUFFER,.payload_info=HFI2_PAYLOAD_STRUCTURE,
		.port=HFI2_PORT_RAW,.flags=HFI2_FW_SUCCESS},&b,sizeof(b)))CHECK(false,"build a frame message");
	vcodec_hfi_gen2_ops.session_events(&inst,msg,msg[0],collect);
	CHECK(nevents==1&&events[0].kind==VCODEC_EV_BUFFER&&events[0].buf==VCODEC_BUF_RAW&&events[0].index==5&&
		events[0].data_size==3133440&&events[0].timestamp==77&&
		events[0].flags==(VCODEC_EVF_KEY|VCODEC_EVF_EOS),"gen2: a key frame, the last of a drain");
	/* gen2: settings as properties before SETTINGS_CHANGE */
	nevents=0;
	if(hfi2_begin(msg,sizeof(msg),0x51,2)||
	   hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=HFI2_PROP_BITSTREAM_RESOLUTION,.payload_info=HFI2_PAYLOAD_U32},&res,4)||
	   hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=HFI2_PROP_BUFFER_FW_MIN_OUTPUT_COUNT,.payload_info=HFI2_PAYLOAD_U32},
		&min,4)||
	   hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=HFI2_PROP_LUMA_CHROMA_BIT_DEPTH,.payload_info=HFI2_PAYLOAD_U32},
		&depth,4)||
	   hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=HFI2_CMD_SETTINGS_CHANGE,.port=HFI2_PORT_BITSTREAM,
		.flags=HFI2_FW_SUCCESS},NULL,0))CHECK(false,"build a settings message");
	vcodec_hfi_gen2_ops.session_events(&inst,msg,msg[0],collect);
	CHECK(nevents==1&&events[0].kind==VCODEC_EV_SETTINGS&&events[0].width==1920&&events[0].height==1088&&
		events[0].min_buffers==6&&events[0].bit_depth==10,"gen2: a settings change with its properties");
	nevents=0;
	if(hfi2_begin(msg,sizeof(msg),0x51,3)||
	   hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=HFI2_INFO_DRAIN_LAST,.flags=HFI2_FW_INFORMATION},NULL,0)||
	   hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=HFI2_ERROR_FATAL},NULL,0))CHECK(false,"build a drain message");
	vcodec_hfi_gen2_ops.session_events(&inst,msg,msg[0],collect);
	CHECK(nevents==2&&events[0].kind==VCODEC_EV_ERROR&&events[1].kind==VCODEC_EV_DRAIN_DONE,
		"gen2: a session error, and a drain that ended without a frame");
	/* gen1: a decoded frame on OUTPUT2, and the DPB coming back on OUTPUT */
	memset(msg,0,sizeof(msg));
	msg[0]=100;msg[1]=HFI1_MSG_SESSION_FILL_BUFFER;msg[2]=0x51;msg[3]=1;msg[6]=0;msg[7]=42;msg[8]=HFI1_BUFFERFLAG_EOS;
	msg[13]=0x1000;msg[21]=9;msg[22]=HFI1_PICTURE_IDR;msg[23]=0x90000000;
	nevents=0;
	vcodec_hfi_gen1_ops.session_events(&inst,msg,100,collect);
	CHECK(nevents==1&&events[0].buf==VCODEC_BUF_RAW_SECONDARY&&events[0].index==9&&events[0].timestamp==42000&&
		events[0].data_size==0x1000&&events[0].flags==(VCODEC_EVF_EOS|VCODEC_EVF_KEY),"gen1: a frame, µs made ns");
	msg[3]=0;
	nevents=0;
	vcodec_hfi_gen1_ops.session_events(&inst,msg,100,collect);
	CHECK(nevents==1&&events[0].buf==VCODEC_BUF_DPB,"gen1: OUTPUT carries the split-mode DPB");
	nevents=0;
	{
		/* A core to take the system error a malformed message raises. */
		static vcodec_core core;
		vcodec_core_init(&core);
		mutex_init(&core.hfi.session_lock,"vcodec-test-sessions");
		spinlock_init(&core.hfi.lock);
		inst.core=&core;
		vcodec_hfi_gen1_ops.session_events(&inst,msg,72,collect);
		CHECK(!nevents&&core.hfi.session_fault==EPROTO,
			"gen1: a frame answer short of the decoder's form is a system error, no event");
		core.hfi.session_fault=0;
		{
			uint32_t m2[64];
			nevents=0;
			if(hfi2_begin(m2,sizeof(m2),0x51,9)||
			   hfi2_append(m2,sizeof(m2),&(hfi2_packet){.type=HFI2_PROP_PICTURE_TYPE},NULL,0)||
			   hfi2_append(m2,sizeof(m2),&(hfi2_packet){.type=HFI2_CMD_BUFFER,.payload_info=HFI2_PAYLOAD_STRUCTURE,
				.port=HFI2_PORT_RAW,.flags=HFI2_FW_SUCCESS},&b,sizeof(b)))CHECK(false,"build a frame without its type");
			vcodec_hfi_gen2_ops.session_events(&inst,m2,m2[0],collect);
			CHECK(!nevents&&core.hfi.session_fault==EPROTO,
				"gen2: a frame property without its value is a system error, no event");
		}
		inst.core=NULL;
	}
	/* gen1: a sequence change: frame size, bit depth, buffer requirements */
	{
		const uint32_t seq[]={0,HFI1_MSG_EVENT_NOTIFY,0x51,HFI1_EVENT_SEQUENCE_CHANGED,
			HFI1_EVENT_DATA_SEQUENCE_CHANGED_INSUFFICIENT,3,
			HFI1_PROPERTY_PARAM_FRAME_SIZE,HFI1_BUFFER_OUTPUT2,1280,720,
			HFI1_PROPERTY_PARAM_VDEC_PIXEL_BITDEPTH,HFI1_BUFFER_OUTPUT2,HFI1_BITDEPTH_10,
			HFI1_PROPERTY_PARAM_VDEC_DPB_COUNTS,4,4,4,4,7};
		memcpy(msg,seq,sizeof(seq));
		msg[0]=sizeof(seq);
		nevents=0;
		vcodec_hfi_gen1_ops.session_events(&inst,msg,sizeof(seq),collect);
		CHECK(nevents==1&&events[0].kind==VCODEC_EV_SETTINGS&&!events[0].sufficient&&events[0].width==1280&&
			events[0].height==720&&events[0].bit_depth==10&&events[0].min_buffers==7,"gen1: a sequence change");
		nevents=0;
		vcodec_hfi_gen1_ops.session_events(&inst,msg,sizeof(seq)-4*5,collect);
		CHECK(nevents==1&&events[0].min_buffers==0&&events[0].bit_depth==10,
			"gen1: a property cut short is not read past the message");
	}
	/* gen1: HFI 4xx keeps the minimum count where older firmware kept the hold count. */
	{
		const uint32_t seq[]={0,HFI1_MSG_EVENT_NOTIFY,0x51,HFI1_EVENT_SEQUENCE_CHANGED,
			HFI1_EVENT_DATA_SEQUENCE_CHANGED_INSUFFICIENT,2,
			HFI1_PROPERTY_PARAM_FRAME_SIZE,HFI1_BUFFER_OUTPUT2,1280,720,
			HFI1_PROPERTY_CONFIG_BUFFER_REQUIREMENTS,HFI1_BUFFER_OUTPUT2,0x1000,0,9,3,11,1,4096};
		memcpy(msg,seq,sizeof(seq));
		msg[0]=sizeof(seq);
		nevents=0;
		vcodec_hfi_gen1_ops.session_events(&inst,msg,sizeof(seq),collect);
		CHECK(nevents==1&&events[0].min_buffers==9,"gen1: the minimum count of a buffer requirement");
	}
	/* An encoder: the coded frame carries the picture type and the last flag; the raw frame comes back as input. */
	inst.direction=VCODEC_ENCODE;
	b=(hfi2_buffer){.type=HFI2_BUFFER_BITSTREAM,.index=3,.base_address=0x80000000,.data_size=4321,.timestamp=99,
		.flags=HFI2_BUF_FW_LAST};
	nevents=0;
	if(hfi2_begin(msg,sizeof(msg),0x51,4)||
	   hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=HFI2_PROP_PICTURE_TYPE,.payload_info=HFI2_PAYLOAD_U32},&pic,4)||
	   hfi2_append(msg,sizeof(msg),&(hfi2_packet){.type=HFI2_CMD_BUFFER,.payload_info=HFI2_PAYLOAD_STRUCTURE,
		.port=HFI2_PORT_BITSTREAM,.flags=HFI2_FW_SUCCESS},&b,sizeof(b)))CHECK(false,"build a coded frame message");
	vcodec_hfi_gen2_ops.session_events(&inst,msg,msg[0],collect);
	CHECK(nevents==1&&events[0].buf==VCODEC_BUF_BITSTREAM&&events[0].index==3&&events[0].data_size==4321&&
		events[0].timestamp==99&&events[0].flags==(VCODEC_EVF_KEY|VCODEC_EVF_EOS),"gen2: a coded key frame, the last");
	memset(msg,0,sizeof(msg));
	msg[0]=36;msg[1]=HFI1_MSG_SESSION_EMPTY_BUFFER;msg[2]=0x51;msg[6]=4;msg[7]=0x91000000;
	nevents=0;
	vcodec_hfi_gen1_ops.session_events(&inst,msg,36,collect);
	CHECK(nevents==1&&events[0].buf==VCODEC_BUF_RAW&&events[0].index==4,"gen1: an encoder's frame comes back as input");
	memset(msg,0,sizeof(msg));
	msg[0]=72;msg[1]=HFI1_MSG_SESSION_FILL_BUFFER;msg[2]=0x51;msg[4]=42;msg[6]=HFI1_BUFFERFLAG_EOS;msg[12]=4321;
	msg[14]=8;msg[15]=HFI1_PICTURE_IDR;msg[16]=0x92000000;
	nevents=0;
	vcodec_hfi_gen1_ops.session_events(&inst,msg,72,collect);
	CHECK(nevents==1&&events[0].buf==VCODEC_BUF_BITSTREAM&&events[0].index==8&&events[0].timestamp==42000&&
		events[0].data_size==4321&&events[0].iova==0x92000000&&events[0].flags==(VCODEC_EVF_EOS|VCODEC_EVF_KEY),
		"gen1: a coded frame in the compressed form");
	inst.direction=VCODEC_DECODE;
}

static int vcodec_hfi_selftest(void){
	passed=failed=0;
	queue_tests();
	order_tests();
	gen1_tests();
	gen1_encode_tests();
	gen1_caps_tests();
	event_tests();
	gen2_tests();
	gen2_encode_tests();
	gen2_check_tests();
	log_info("vcodec HFI: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_vcodec_hfi,"qcom-vcodec-hfi","Qualcomm video codec HFI queues and packets",
	vcodec_hfi_selftest,SELFTEST_DEFAULT);
