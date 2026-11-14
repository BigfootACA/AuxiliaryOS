#define TAG "glink-rpm-test"
#include<defines.h>
#include<kernel/core/of.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/task/task-api.h>
#include"../../drivers/remoteproc/rpmsg/qcom-glink-rpm.h"
#include"../../drivers/remoteproc/rpmsg/qcom-glink-native/protocol.h"

static int rpm_binding_test(void){
	uint64_t storage[256];
	fdt tree=storage;
	struct{qcom_glink glink;glink_channel channel;}*fixture=zalloc(sizeof(*fixture));
	if(!fixture)return ENOMEM;
	qcom_glink*glink=&fixture->glink;
	glink_channel*channel=&fixture->channel;
	channel->glink=glink;
	of_node edge={.fdt=&tree};
	int r=EIO;
	if(fdt_create_empty_tree(tree,sizeof(storage)))goto out;
	int sibling=fdt_add_subnode(tree,0,"requests");
	if(sibling<0||fdt_setprop_string(tree,sibling,"qcom,glink-edge","rpm")||
		fdt_setprop_string(tree,sibling,"rpm-channel-name","rpm_requests"))goto out;
	edge.node=fdt_add_subnode(tree,0,"edge");
	if(edge.node<0)goto out;
	glink->node=&edge;
	strlcpy(glink->label,"other",sizeof(glink->label));
	strlcpy(channel->name,"rpm_requests",sizeof(channel->name));
	glink_match_channel_node(channel);
	if(channel->channel_node_valid)goto out;
	strlcpy(glink->label,"rpm",sizeof(glink->label));
	glink_match_channel_node(channel);
	if(!channel->channel_node_valid||channel->channel_node.node!=of_path_offset(tree,"/requests"))goto out;
	int child=fdt_add_subnode(tree,edge.node,"requests");
	if(child<0||fdt_setprop_string(tree,child,"qcom,glink-channels","rpm_requests"))goto out;
	channel->channel_node_valid=false;
	glink_match_channel_node(channel);
	r=channel->channel_node_valid&&channel->channel_node.node==child?0:EIO;
out:
	free(fixture);
	return r;
}

static qcom_glink*rpm_test_glink;
static bool rpm_test_abort_notify;
static unsigned rpm_test_kicks;

static void rpm_test_kick(qcom_glink_pipe*native){
	(void)native;
	rpm_test_kicks++;
	if(rpm_test_abort_notify&&rpm_test_glink)rpm_test_glink->abort_tx=true;
}

static void rpm_test_peer_advance(glink_rpm_pipe*tx,size_t count){
	uint32_t tail=mmio_read32(tx->tail);
	mmio_write32(tx->tail,(uint32_t)((tail+count)%tx->native.length));
	mem_barrier();
}

static void rpm_test_positions(glink_rpm_pipe*tx,uint32_t head,uint32_t tail){
	mmio_write32(tx->head,head);
	mmio_write32(tx->tail,tail);
	mem_barrier();
}

static bool rpm_test_require(bool condition,const char*expression){
	if(condition)return true;
	log_error("RPM FIFO backpressure: %s",expression);
	return false;
}

static int rpm_backpressure_test(void){
	uint32_t memory[256]={0};
	uint32_t*toc=&memory[ARRAY_SIZE(memory)-64U];
	glink_rpm_pipe rx={0},tx={0};
	qcom_glink*glink=zalloc(sizeof(*glink));
	uint8_t frame[16]={1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
	uint32_t head,word;
	int r=EIO;
	#define require(expr)rpm_test_require((expr),#expr)
	if(!glink)return ENOMEM;
	toc[0]=0x67727430U,toc[1]=2U;
	toc[2]=0x61703272U,toc[3]=0U,toc[4]=64U;
	toc[5]=0x72326170U,toc[6]=128U,toc[7]=64U;
	if(!require(!qcom_glink_rpm_parse_toc(memory,sizeof(memory),&rx,&tx)))goto out;
	if(!require(tx.native.avail(&tx.native)==48U))goto out;
	glink->tx_pipe=&tx.native;
	tx.native.kick=rpm_test_kick;
	mutex_init(&glink->tx_lock,"glink-rpm-backpressure");
	rpm_test_glink=glink;
	if(!require(!mmio_read32(tx.head)&&!mmio_read32(tx.tail)))goto out;
	rpm_test_positions(&tx,56U,8U);
	if(!require(tx.native.avail(&tx.native)==0U))goto out;
	head=mmio_read32(tx.head),word=memory[16];
	tx.native.write(&tx.native,frame,8,NULL,0);
	if(!require(mmio_read32(tx.head)==head&&memory[16]==word))goto out;
	if(!require(glink_tx(glink,frame,8,NULL,0,false)==EAGAIN&&
		mmio_read32(tx.head)==head))goto out;
	rpm_test_positions(&tx,56U,0U);
	if(!require(tx.native.avail(&tx.native)==0U))goto out;
	head=mmio_read32(tx.head);
	tx.native.write(&tx.native,frame,8,NULL,0);
	if(!require(mmio_read32(tx.head)==head&&
		glink_tx(glink,frame,8,NULL,0,false)==EAGAIN&&
		mmio_read32(tx.head)==head))goto out;
	rpm_test_positions(&tx,56U,16U);
	if(!require(tx.native.avail(&tx.native)==8U))goto out;
	head=mmio_read32(tx.head);
	tx.native.write(&tx.native,frame,8,frame+8,1U);
	if(!require(mmio_read32(tx.head)==head&&
		glink_tx(glink,frame,8,frame+8,1U,false)==EAGAIN&&
		mmio_read32(tx.head)==head))goto out;
	tx.native.write(&tx.native,frame,8,NULL,0);
	if(!require(mmio_read32(tx.head)==0U))goto out;
	if(!require(!memcmp(tx.fifo+56U,frame,4U)))goto out;
	if(!require(!memcmp(tx.fifo+60U,frame+4,4U)))goto out;
	rpm_test_positions(&tx,56U,16U);
	if(!require(!glink_tx(glink,frame,8,NULL,0,false)&&
		mmio_read32(tx.head)==0U))goto out;
	if(!require(!memcmp(tx.fifo+56U,frame,4U)))goto out;
	if(!require(!memcmp(tx.fifo+60U,frame+4,4U)))goto out;
	rpm_test_positions(&tx,56U,24U);
	if(!require(tx.native.avail(&tx.native)==16U))goto out;
	tx.native.write(&tx.native,frame,8,frame+8,8U);
	if(!require(mmio_read32(tx.head)==8U&&!memcmp(tx.fifo+56U,frame,4U)&&
		!memcmp(tx.fifo+60U,frame+4,4U)&&!memcmp(tx.fifo,frame+8,4U)&&
		!memcmp(tx.fifo+4,frame+12,4U)))goto out;
	rpm_test_positions(&tx,56U,24U);
	if(!require(!glink_tx(glink,frame,8,frame+8,8U,false)&&
		mmio_read32(tx.head)==8U&&!memcmp(tx.fifo+56U,frame,4U)&&
		!memcmp(tx.fifo+60U,frame+4,4U)&&!memcmp(tx.fifo,frame+8,4U)&&
		!memcmp(tx.fifo+4,frame+12,4U)))goto out;
	rpm_test_positions(&tx,0U,0U);
	if(!require(tx.native.avail(&tx.native)==48U))goto out;
	for(unsigned frame_index=0;frame_index<6;frame_index++)
		if(!require(!glink_tx(glink,frame,8,NULL,0,false)))goto out;
	if(!require(mmio_read32(tx.head)==48U&&tx.native.avail(&tx.native)==0U))goto out;
	if(!require(glink_tx(glink,frame,8,NULL,0,false)==EAGAIN&&
		mmio_read32(tx.head)==48U))goto out;
	rpm_test_abort_notify=true;
	if(!require(glink_tx(glink,frame,sizeof(frame),NULL,0,true)==ECANCELED))goto out;
	rpm_test_abort_notify=false;
	glink->abort_tx=false;
	glink->sent_read_notify=false;
	rpm_test_positions(&tx,48U,0U);
	if(!require(tx.native.avail(&tx.native)==0U))goto out;
	head=mmio_read32(tx.head);
	tx.native.write(&tx.native,frame,8,NULL,0);
	if(!require(mmio_read32(tx.head)==head))goto out;
	rpm_test_peer_advance(&tx,16U);
	if(!require(mmio_read32(tx.tail)==16U&&tx.native.avail(&tx.native)==16U))goto out;
	if(!require(!glink_tx(glink,frame,8,frame+8,8U,false)))goto out;
	if(!require(mmio_read32(tx.head)==0U&&tx.native.avail(&tx.native)==0U))goto out;
	if(!require(!memcmp(tx.fifo+48U,frame,8U)&&!memcmp(tx.fifo+56U,frame+8,8U)))goto out;
	head=mmio_read32(tx.head);
	if(!require(glink_tx(glink,frame,8,NULL,0,false)==EAGAIN&&
		mmio_read32(tx.head)==head))goto out;
	rpm_test_peer_advance(&tx,40U);
	if(!require(mmio_read32(tx.tail)==56U&&tx.native.avail(&tx.native)==40U))goto out;
	rpm_test_peer_advance(&tx,24U);
	if(!require(mmio_read32(tx.tail)==16U&&tx.native.avail(&tx.native)==0U))goto out;
	r=0;
out:
	rpm_test_glink=NULL;
	rpm_test_abort_notify=false;
	rpm_test_kicks=0;
	free(glink);
	return r;
	#undef require
}

static int rpm_read_notify_test(void){
	uint32_t memory[256]={0};
	uint32_t*toc=&memory[ARRAY_SIZE(memory)-64U];
	glink_rpm_pipe rx={0},tx={0};
	qcom_glink*glink=zalloc(sizeof(*glink));
	uint8_t frame[8]={1,2,3,4,5,6,7,8};
	glink_message notification;
	int r=EIO;
	#define require(expr)rpm_test_require((expr),#expr)
	if(!glink)return ENOMEM;
	toc[0]=0x67727430U,toc[1]=2U;
	toc[2]=0x61703272U,toc[3]=0U,toc[4]=64U;
	toc[5]=0x72326170U,toc[6]=128U,toc[7]=64U;
	if(!require(!qcom_glink_rpm_parse_toc(memory,sizeof(memory),&rx,&tx)))goto out;
	glink->tx_pipe=&tx.native;
	tx.native.kick=rpm_test_kick;
	mutex_init(&glink->tx_lock,"glink-rpm-read-notify");
	glink->tx_wait=(wait_queue)wait_queue_initiator("glink-rpm-read-notify");
	rpm_test_glink=glink;
	rpm_test_abort_notify=true;
	rpm_test_positions(&tx,48U,0U);
	if(!require(tx.native.avail(&tx.native)==0U))goto out;
	rpm_test_kicks=0;
	if(!require(glink_tx(glink,frame,sizeof(frame),NULL,0,true)==ECANCELED))goto out;
	if(!require(rpm_test_kicks==1U))goto out;
	memcpy(&notification,tx.fifo+48U,sizeof(notification));
	if(!require(glink_le16_to_cpu(notification.command)==GLINK_CMD_READ_NOTIF))goto out;
	if(!require(mmio_read32(tx.head)==56U&&tx.native.avail(&tx.native)==0U))goto out;
	rpm_test_peer_advance(&tx,16U);
	if(!require(tx.native.avail(&tx.native)==8U))goto out;
	if(!require(!glink_tx(glink,frame,sizeof(frame),NULL,0,false)))goto out;
	r=0;
out:
	rpm_test_glink=NULL;
	rpm_test_abort_notify=false;
	rpm_test_kicks=0;
	free(glink);
	return r;
	#undef require
}

int qcom_glink_rpm_selftest(void){
	uint32_t memory[256]={0};
	uint32_t*toc=&memory[ARRAY_SIZE(memory)-64U];
	glink_rpm_pipe rx={0},tx={0};
	uint32_t header[2]={0x11223344U,0x55667788U};
	uint8_t payload[3]={0xaa,0xbb,0xcc},received[16]={0};
	unsigned failed=0;
	#define check(expr) do{if(!(expr)){failed++;log_error("failed: %s",#expr);}}while(0)
	check(driver_find_by_compatible("qcom,glink-rpm",sizeof("qcom,glink-rpm")-1,NULL));
	check(driver_find_by_compatible("qcom,glink-rpm-native-xprt",sizeof("qcom,glink-rpm-native-xprt")-1,NULL));
	check(!rpm_binding_test());
	toc[0]=0x67727430U,toc[1]=2U;
	toc[2]=0x61703272U,toc[3]=0U,toc[4]=64U;
	toc[5]=0x72326170U,toc[6]=128U,toc[7]=64U;
	check(!qcom_glink_rpm_parse_toc(memory,sizeof(memory),&rx,&tx));
	if(!tx.native.write||!rx.native.peek)return EIO;
	check(tx.fifo==(uint8_t*)&memory[2]&&rx.fifo==(uint8_t*)&memory[34]);
	memory[1]=56U;
	tx.native.write(&tx.native,header,sizeof(header),payload,sizeof(payload));
	check(memory[1]==56U);
	memory[0]=32U;
	tx.native.write(&tx.native,header,sizeof(header),payload,sizeof(payload));
	check(memory[1]==8U&&!memcmp(&memory[16],header,sizeof(header)));
	check(!memcmp(&memory[2],payload,sizeof(payload))&&memory[3]==0U);
	check(tx.native.avail(&tx.native)==8U);
	check(!rpm_backpressure_test());
	check(!rpm_read_notify_test());
	memory[32]=56U,memory[33]=8U;
	memcpy(&memory[48],header,sizeof(header));
	memcpy(&memory[34],payload,sizeof(payload));
	check(rx.native.avail(&rx.native)==16U);
	rx.native.peek(&rx.native,received,0,16U);
	check(!memcmp(received,header,sizeof(header))&&!memcmp(received+8,payload,sizeof(payload)));
	memzero(received,sizeof(received));
	rx.native.peek(&rx.native,received,9U,2U);
	check(received[0]==payload[1]&&received[1]==payload[2]);
	rx.native.advance(&rx.native,16U);
	check(memory[32]==8U&&rx.native.avail(&rx.native)==0U);
	memory[33]=65U;
	check(rx.native.avail(&rx.native)==0U);
	toc[3]=sizeof(memory)-256U-64U;
	check(qcom_glink_rpm_parse_toc(memory,sizeof(memory),&rx,&tx)==EINVAL);
	toc[3]=0U,toc[4]=UINT32_MAX;
	check(qcom_glink_rpm_parse_toc(memory,sizeof(memory),&rx,&tx)==EINVAL);
	toc[4]=64U,toc[5]=toc[2];
	check(qcom_glink_rpm_parse_toc(memory,sizeof(memory),&rx,&tx)==EINVAL);
	toc[1]=21U;
	check(qcom_glink_rpm_parse_toc(memory,sizeof(memory),&rx,&tx)==EINVAL);
	check(qcom_glink_rpm_parse_toc(memory,128U,&rx,&tx)==EINVAL);
	log_debug("GLINK RPM message RAM: %u failures",failed);
	return failed?EIO:0;
	#undef check
}
