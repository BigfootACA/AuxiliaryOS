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
	CHECK(!vcodec_queue_read(&q[0],buf,sizeof(buf),&got)&&!strcmp(trace,"rcrxw"),
		"read: indices, rmb, copy, rmb, read index, wmb");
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
		q[1].hdr->rx_req==1&&q[0].hdr->rx_req==0&&q[2].hdr->rx_req==0&&
		q[1].hdr->start_addr==q[0].hdr->start_addr+64,"table, header sizes and the host's message request");
	CHECK(vcodec_queue_read(&q[0],buf,sizeof(buf),&got)==ENOENT,"an empty queue reads ENOENT");
	packet(a,5,100);
	CHECK(!vcodec_queue_write(&q[0],&tiny_gen1,a,sizeof(a),&bell)&&!bell,"gen1 write without a reader request rings nothing");
	CHECK(!vcodec_queue_read(&q[0],buf,sizeof(buf),&got)&&got==sizeof(a)&&!memcmp(buf,a,sizeof(a)),"read back what was written");
	q[0].hdr->rx_req=1;
	packet(b,8,200);
	/* write_idx is now 5: the second 8-dword packet wraps past dword 16 on the third write. */
	CHECK(!vcodec_queue_write(&q[0],&tiny_gen1,b,sizeof(b),&bell)&&bell,"gen1 rings when the reader asked");
	CHECK(!vcodec_queue_read(&q[0],buf,sizeof(buf),&got)&&!memcmp(buf,b,sizeof(b)),"read the second packet");
	CHECK(!vcodec_queue_write(&q[0],&tiny_gen1,b,sizeof(b),&bell),"write a packet across the end of the ring");
	CHECK(!vcodec_queue_read(&q[0],buf,sizeof(buf),&got)&&got==sizeof(b)&&!memcmp(buf,b,sizeof(b)),"a wrapped packet reads back whole");
	CHECK(!vcodec_queue_write(&q[0],&tiny_gen1,b,sizeof(b),&bell),"fill: first packet");
	CHECK(vcodec_queue_write(&q[0],&tiny_gen1,b,sizeof(b),&bell)==ENOSPC,"one dword stays free, so a second 8-dword packet does not fit");
	CHECK(!vcodec_queue_read(&q[0],buf,sizeof(buf),&got),"drain the full ring");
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
	uint32_t msg[4]={16,HFI1_CMD_SYS_INIT+HFI1_MSG_OFFSET,0,0};
	CHECK(!hfi1_check_msg(msg,sizeof(msg)),"a gen1 system message checks");
	CHECK(hfi1_check_msg(msg,12)==EPROTO,"a gen1 size that disagrees is EPROTO");
	msg[0]=8;msg[1]=HFI1_MSG_EVENT_NOTIFY;
	CHECK(hfi1_check_msg(msg,8)==EPROTO,"a gen1 session message without its id is EPROTO");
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
}

static int vcodec_hfi_selftest(void){
	passed=failed=0;
	queue_tests();
	order_tests();
	gen1_tests();
	gen2_tests();
	log_info("vcodec HFI: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_vcodec_hfi,"qcom-vcodec-hfi","Qualcomm video codec HFI queues and packets",
	vcodec_hfi_selftest,SELFTEST_DEFAULT);
