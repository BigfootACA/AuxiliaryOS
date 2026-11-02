#define TAG "glink-rpm-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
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
	if(!channel->channel_node_valid||channel->channel_node.node!=fdt_path_offset(tree,"/requests"))goto out;
	int child=fdt_add_subnode(tree,edge.node,"requests");
	if(child<0||fdt_setprop_string(tree,child,"qcom,glink-channels","rpm_requests"))goto out;
	channel->channel_node_valid=false;
	glink_match_channel_node(channel);
	r=channel->channel_node_valid&&channel->channel_node.node==child?0:EIO;
out:
	free(fixture);
	return r;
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
	check(tx.native.avail(&tx.native)==24U);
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
	log_info("GLINK RPM message RAM: %u failures",failed);
	return failed?EIO:0;
	#undef check
}
