/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<endian.h>
#include<string.h>
#include<stdlib.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/remoteproc/rpmsg.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<kernel/mm/memory.h>
#include"../../drivers/net/wireless/ath/ath10k/snoc.h"
#include"../../drivers/net/wireless/ath/ath11k/qmi.h"
#include"../../drivers/net/wireless/ath/ath12k/qmi.h"
#include"../../drivers/net/wireless/ath/common/htc.h"

struct ath_peer{
	qrtr_endpoint ep;
	rpmsg_device rpdev;
	rpmsg_endpoint channel;
	uint32_t port;
	uint32_t instance;
	uint16_t id,txn;
	uint8_t request[128];
	uint8_t tail[8];
	size_t length,wire_length;
	bool mode_reply,mode_error;
	bool by_rpmsg;
};

static int peer_message(struct ath_peer*p,unsigned type,unsigned id,const void*data,size_t len);

static int peer_receive(struct ath_peer*p,const void*packet,size_t size){
	if(!p->by_rpmsg)return qrtr_endpoint_post(&p->ep,packet,size);
	if(!p->channel.callback)return ENODEV;
	return -p->channel.callback(&p->rpdev,packet,size,p->channel.private,RPMSG_ADDR_ANY);
}

static int peer_control(struct ath_peer*p,unsigned type){
	uint32_t packet[]={1,type,27,QRTR_PORT_CTRL,0,20,QRTR_LOCAL_NODE,QRTR_PORT_CTRL,type,0x45,1,27,42};
	packet[10]|=p->instance<<8;
	for(unsigned i=0;i<ARRAY_SIZE(packet);i++)packet[i]=htole32(packet[i]);
	return peer_receive(p,packet,sizeof(packet));
}

static int peer_request(struct ath_peer*p,const void*data,size_t size){
	uint32_t header[8];
	bool ack=false;
	if(size<sizeof(header))return EINVAL;
	memcpy(header,data,sizeof(header));
	if(le32toh(header[1])==QRTR_TYPE_DATA&&size>=39){
		const uint8_t*m=(const uint8_t*)data+32;
		p->port=le32toh(header[3]);
		p->txn=m[1]|m[2]<<8,p->id=m[3]|m[4]<<8;
		p->wire_length=MIN(le32toh(header[5]),size-32);
		p->length=MIN(p->wire_length,sizeof(p->request));
		memcpy(p->request,m,p->length);
		if(p->wire_length>=8)memcpy(p->tail,m+p->wire_length-8,8);
		ack=le32toh(header[4])!=0;
	}
	if(ack){
		uint32_t resume[]={1,QRTR_TYPE_RESUME_TX,27,QRTR_PORT_CTRL,0,20,
			QRTR_LOCAL_NODE,QRTR_PORT_CTRL,QRTR_TYPE_RESUME_TX,27,42,0,0};
		for(unsigned i=0;i<ARRAY_SIZE(resume);i++)resume[i]=htole32(resume[i]);
		int r=peer_receive(p,resume,sizeof(resume));
		if(r)return r;
	}
	if(le32toh(header[1])==QRTR_TYPE_DATA&&p->id==0x22&&p->mode_reply){
		uint8_t response[]={2,4,0,p->mode_error,0,p->mode_error?0x42:0,0};
		return peer_message(p,QMI_RESPONSE,p->id,response,sizeof(response));
	}
	return 0;
}

static int peer_xmit(qrtr_endpoint*ep,struct sk_buff*skb){
	int r=peer_request(ep->priv,skb->data,skb->len);
	kfree_skb(skb);
	return r;
}

static int peer_trysend(rpmsg_endpoint*channel,const void*data,size_t size){
	return peer_request(channel->rpdev->transport_private,data,size);
}

static void peer_destroy(rpmsg_endpoint*channel){
	channel->callback=NULL;
}

static const rpmsg_endpoint_ops peer_endpoint_ops={.trysend=peer_trysend,.destroy_ept=peer_destroy};

static rpmsg_endpoint*peer_create(
	rpmsg_device*rpdev,rpmsg_rx_callback callback,void*private,const rpmsg_channel_info*channel
){
	struct ath_peer*p=rpdev->transport_private;
	(void)channel;
	p->channel=(rpmsg_endpoint){.rpdev=rpdev,.callback=callback,.private=private,
		.address=RPMSG_ADDR_ANY,.ops=&peer_endpoint_ops};
	return &p->channel;
}

static const rpmsg_device_ops peer_device_ops={.create_ept=peer_create};

static int peer_register(struct ath_peer*p,device*parent){
	if(p->by_rpmsg){
		p->rpdev=(rpmsg_device){.parent=parent,.id={.name="IPCRTR"},
			.src=RPMSG_ADDR_ANY,.dst=RPMSG_ADDR_ANY,.ops=&peer_device_ops,.transport_private=p};
		return rpmsg_device_register(&p->rpdev);
	}
	p->ep=(qrtr_endpoint){.xmit=peer_xmit,.priv=p};
	return qrtr_endpoint_register(&p->ep,27);
}

static int peer_unregister(struct ath_peer*p){
	if(p->by_rpmsg)return p->rpdev.registered?rpmsg_device_unregister(&p->rpdev):0;
	if(p->ep.priv)qrtr_endpoint_unregister(&p->ep);
	return 0;
}

static int peer_message(struct ath_peer*p,unsigned type,unsigned id,const void*data,size_t len){
	uint8_t packet[256]={0};
	size_t size=(32+7+len+3)&~(size_t)3;
	uint32_t header[]={1,1,27,42,0,7+len,QRTR_LOCAL_NODE,p->port};
	if(size>sizeof(packet))return E2BIG;
	for(unsigned i=0;i<ARRAY_SIZE(header);i++)header[i]=htole32(header[i]);
	memcpy(packet,header,sizeof(header));
	uint8_t*m=packet+32;
	m[0]=type,m[1]=type==QMI_RESPONSE?p->txn:0,m[2]=type==QMI_RESPONSE?p->txn>>8:0;
	m[3]=id,m[4]=id>>8,m[5]=len,m[6]=len>>8;
	if(len)memcpy(m+7,data,len);
	return peer_receive(p,packet,size);
}

static int reply(struct ath_peer*p){
	static const uint8_t ok[]={2,4,0,0,0,0,0};
	return peer_message(p,QMI_RESPONSE,p->id,ok,sizeof(ok));
}

#define CHECK(_expr) do{if(!(_expr)){log_error("ath-wlfw line %u: %s",__LINE__,#_expr);r=EIO;goto out;}}while(0)

static int board_test(void){
	static const uint8_t image[]={
		'Q','C','A','-','A','T','H','1','0','K','-','B','O','A','R','D',0,0,0,0,
		0,0,0,0,24,0,0,0,
		0,0,0,0,4,0,0,0,'t','e','s','t',
		1,0,0,0,3,0,0,0,1,2,3,0,
	};
	uint8_t bad[sizeof(image)+4];
	const uint8_t*data=NULL;
	size_t len=0;
	int r=0;
	CHECK(!ath_board_parse(image,sizeof(image),"QCA-ATH10K-BOARD","test",0,&data,&len));
	CHECK(len==3&&data[0]==1&&data[2]==3);
	CHECK(ath_board_parse(image,sizeof(image),"QCA-ATH11K-BOARD","test",0,&data,&len)==EBADMSG);
	CHECK(!data&&!len);
	CHECK(ath_board_parse(image,sizeof(image),"QCA-ATH10K-BOARD","absent",0,&data,&len)==ENOENT);
	for(size_t i=0;i<sizeof(image);i++){
		r=ath_board_parse(image,i,"QCA-ATH10K-BOARD","test",0,&data,&len);
		CHECK(r&&data==NULL&&len==0);
	}
	memcpy(bad,image,sizeof(image));
	memset(bad+sizeof(image),0,4);
	CHECK(ath_board_parse(bad,sizeof(bad),"QCA-ATH10K-BOARD","test",0,&data,&len)==EBADMSG);
	CHECK(!data&&!len);
	bad[44]=0xff,bad[45]=0xff,bad[46]=0xff,bad[47]=0xff;
	CHECK(ath_board_parse(bad,sizeof(image),"QCA-ATH10K-BOARD","test",0,&data,&len)!=0);
	struct ath10k_msa_response msa={.count=2,.region={{.address=0x1000,.size=0x1000},
		{.address=0x2000,.size=0x1000,.secure=1}}};
	CHECK(!ath10k_msa_validate(&msa,0x1000,0x2000));
	msa.region[1].address=0x1fff;
	CHECK(ath10k_msa_validate(&msa,0x1000,0x2000)==EINVAL);
	msa.region[1].address=UINT64_MAX-15;
	CHECK(ath10k_msa_validate(&msa,0x1000,0x2000)==ERANGE);
	CHECK(ath10k_msa_validate(&msa,UINT64_MAX-15,0x2000)==EINVAL);
	msa.count=3;
	CHECK(ath10k_msa_validate(&msa,0x1000,0x2000)==EINVAL);
	ath10k_snoc snoc={.permissions={1,0}};
	CHECK(ath10k_snoc_deinit(&snoc)==EBUSY&&snoc.permissions[0]==1);
	r=0;
out:
	return r;
}

static size_t capability(uint8_t*data,unsigned absent,unsigned bad,bool rejected){
	static const uint8_t result[]={2,4,0,0,0,0,0};
	static const uint8_t chip[]={0x10,8,0,1,0,0,0,2,0,0,0};
	static const uint8_t board[]={0x11,4,0,3,0,0,0},soc[]={0x12,4,0,4,0,0,0};
	const uint8_t*fields[]={chip,board,soc};
	size_t sizes[]={sizeof(chip),sizeof(board),sizeof(soc)},used=sizeof(result);
	memcpy(data,result,used);
	if(rejected)data[3]=1,data[5]=0x42;
	for(unsigned i=0;i<3;i++)if(!(absent&BIT(i))){
		size_t n=sizes[i]-!!(bad&BIT(i));
		memcpy(data+used,fields[i],n);
		if(bad&BIT(i))data[used+1]--;
		used+=n;
	}
	return used;
}

enum snoc_case{
	SNOC_NORMAL,SNOC_NO_SERVICE,SNOC_SERVICE_LOST,SNOC_CAP_REJECTED,SNOC_HOST_UNSUPPORTED,
	SNOC_NO_BOARD,SNOC_NO_MSA_READY,SNOC_CAL_REJECTED,
};

static int snoc_case_test(unsigned absent,unsigned bad,enum snoc_case scenario,bool rpmsg){
	struct ath_peer p={.by_rpmsg=rpmsg};
	ath10k_snoc s={0};
	device dev={0};
	uint8_t tree[768];
	fdt blob=tree;
	file*fo=NULL;
	uint8_t*image=zalloc(7000);
	size_t written;
	uint64_t now=timer_read_milliseconds();
	int memory,wifi,r,cleanup;
	uint32_t node=rpmsg?QRTR_NODE_BCAST:27;
	static const uint8_t msa[]={2,4,0,0,0,0,0,3,14,0,1,
		0,0x10,0,0,0,0,0,0,0,0x10,0,0,0};
	uint8_t cap[32];
	size_t cap_size=capability(cap,absent,bad,scenario==SNOC_CAP_REJECTED);
	CHECK(image);
	memset(image,0xa5,7000);
	CHECK(!file_open(NULL,&fo,absent&2?"/tmp/bdwlan.bin":"/tmp/ath-wlfw-selftest.bin",FILE_CREATE|FILE_RW));
	CHECK(!file_truncate(fo,0));
	CHECK(!file_write(fo,image,7000,&written)&&written==7000);
	file_unref(fo);fo=NULL;
	CHECK(!file_open(NULL,&fo,absent&2?"/tmp/bdwlan.bin":"/tmp/ath-wlfw-selftest.bin",FILE_READ));
	CHECK(!fdt_create_empty_tree(tree,sizeof(tree)));
	CHECK(!fdt_setprop_u32(tree,0,"#address-cells",2));
	CHECK(!fdt_setprop_u32(tree,0,"#size-cells",2));
	CHECK((memory=fdt_add_subnode(tree,0,"msa"))>=0);
	CHECK(!fdt_setprop_u32(tree,memory,"phandle",1));
	fdt32_t reg[]={cpu_to_fdt32(0),cpu_to_fdt32(0x1000),cpu_to_fdt32(0),cpu_to_fdt32(0x2000)};
	CHECK(!fdt_setprop(tree,memory,"reg",reg,sizeof(reg)));
	CHECK((wifi=fdt_add_subnode(tree,0,"wifi"))>=0);
	CHECK(!fdt_setprop_u32(tree,wifi,"memory-region",1));
	CHECK(!fdt_setprop(tree,wifi,"qcom,msa-fixed-perm",NULL,0));
	CHECK(!fdt_setprop_string(tree,wifi,"firmware-path","/tmp"));
	if(!(absent&2))CHECK(!fdt_setprop_string(tree,wifi,"firmware-name",
		scenario==SNOC_NO_BOARD?"ath-wlfw-absent.bin":"ath-wlfw-selftest.bin"));
	dev.of=(of_node){.fdt=&blob,.node=wifi};
	CHECK(!peer_register(&p,&dev));
	if(rpmsg)CHECK(p.rpdev.driver&&p.channel.callback);
	CHECK(!ath10k_snoc_init(&s,&dev,node,0));
	CHECK(ath10k_snoc_poll(&s,now)==EAGAIN&&s.state==ATH10K_SNOC_SERVICE);
	if(scenario==SNOC_NO_SERVICE){
		CHECK(ath10k_snoc_poll(&s,s.deadline)==ETIMEDOUT);
		CHECK(s.state==ATH10K_SNOC_SERVICE&&!p.id);
		CHECK(!peer_control(&p,QRTR_TYPE_NEW_SERVER));
		CHECK(ath10k_snoc_poll(&s,s.deadline+1)==ETIMEDOUT&&!p.id);
		r=0;goto out;
	}
	CHECK(!peer_control(&p,QRTR_TYPE_NEW_SERVER));
	CHECK(ath10k_snoc_poll(&s,now)==EAGAIN&&p.id==0x20);
	if(scenario==SNOC_SERVICE_LOST){
		if(rpmsg)CHECK(!peer_unregister(&p));
		else CHECK(!peer_control(&p,QRTR_TYPE_DEL_SERVER));
		CHECK(ath10k_snoc_poll(&s,now)==ENETRESET&&s.state==ATH10K_SNOC_IND);
		r=0;goto out;
	}
	static const uint8_t ind[]={0,1,0,0x20,0,15,0,
		0x10,1,0,1,0x13,1,0,1,0x15,4,0,0x4c,0x45,0x4e,0x4b};
	CHECK(p.length==sizeof(ind)&&!memcmp(p.request+3,ind+3,sizeof(ind)-3));
	CHECK(!reply(&p));
	CHECK(ath10k_snoc_poll(&s,now)==EAGAIN&&p.id==0x34);
	if(scenario==SNOC_HOST_UNSUPPORTED){
		static const uint8_t unsupported[]={2,4,0,1,0,QMI_ERR_NOT_SUPPORTED_V01,0};
		CHECK(!peer_message(&p,QMI_RESPONSE,p.id,unsupported,sizeof(unsupported)));
	}else CHECK(!reply(&p));
	CHECK(ath10k_snoc_poll(&s,now)==EAGAIN&&p.id==0x2d);
	CHECK(!peer_message(&p,QMI_RESPONSE,p.id,msa,sizeof(msa)));
	CHECK(ath10k_snoc_poll(&s,now)==EAGAIN&&s.state==ATH10K_SNOC_MSA_PERM);
	CHECK(ath10k_snoc_poll(&s,now+19)==EAGAIN&&p.id==0x2d);
	CHECK(ath10k_snoc_poll(&s,now+20)==EAGAIN&&p.id==0x2e);
	CHECK(!reply(&p));
	CHECK(ath10k_snoc_poll(&s,now+20)==EAGAIN&&p.id==0x24);
	CHECK(!peer_message(&p,QMI_RESPONSE,p.id,cap,cap_size));
	if(bad||scenario==SNOC_CAP_REJECTED){
		CHECK(ath10k_snoc_poll(&s,now+20)==(bad?EMSGSIZE:EREMOTEIO));
		CHECK(s.state==ATH10K_SNOC_CAP&&!s.wlan_enabled);
		r=0;goto out;
	}
	CHECK(ath10k_snoc_poll(&s,now+20)==EAGAIN&&s.state==ATH10K_SNOC_WAIT_MSA);
	CHECK(s.target.chip.id==(absent&1?0xff:1)&&s.target.board==(absent&2?0xff:3)&&s.target.soc==(absent&4?0:4));
	CHECK(ath10k_snoc_poll(&s,now+20)==EAGAIN&&s.state==ATH10K_SNOC_WAIT_MSA);
	if(scenario==SNOC_NO_MSA_READY){
		CHECK(ath10k_snoc_poll(&s,s.deadline)==ETIMEDOUT);
		CHECK(s.state==ATH10K_SNOC_WAIT_MSA&&p.id==0x24);
		r=0;goto out;
	}
	CHECK(!peer_message(&p,QMI_INDICATION,0x2b,NULL,0));
	if(scenario==SNOC_NO_BOARD){
		CHECK(firmware_missing(ath10k_snoc_poll(&s,now+20)));
		CHECK(s.state==ATH10K_SNOC_BOARD&&s.error&&!s.board.fw&&p.id==0x24);
		CHECK(!ath10k_snoc_deinit(&s)&&s.state==ATH10K_SNOC_BOARD);
		r=0;goto out;
	}
	CHECK(ath10k_snoc_poll(&s,now+20)==EAGAIN&&p.id==0x25);
	if(absent&2)CHECK(s.board.fw&&strstr(s.board.fw->name,"bdwlan.bin"));
	CHECK(p.wire_length==6185&&p.request[21]==0x58&&p.request[22]==0x1b);
	CHECK(p.request[28]==0&&p.request[35]==0&&p.request[36]==0x18&&p.request[37]==0xa5);
	CHECK(!memcmp(p.tail+4,"\x14\x01\x00\x00",4));
	CHECK(!reply(&p));
	CHECK(ath10k_snoc_poll(&s,now+20)==EAGAIN&&p.id==0x25);
	CHECK(p.wire_length==897&&p.request[21]==0x58&&p.request[22]==0x1b);
	CHECK(p.request[28]==1&&p.request[35]==0x58&&p.request[36]==3);
	CHECK(!memcmp(p.tail+4,"\x14\x01\x00\x01",4));
	CHECK(!reply(&p));
	CHECK(ath10k_snoc_poll(&s,now+20)==EAGAIN&&p.id==0x26);
	CHECK(!peer_message(&p,QMI_INDICATION,0x21,NULL,0));
	CHECK(ath10k_snoc_poll(&s,now+20)==EAGAIN&&s.state==ATH10K_SNOC_CAL);
	static const uint8_t failed[]={2,4,0,1,0,0x42,0};
	if(scenario==SNOC_CAL_REJECTED){
		CHECK(!peer_message(&p,QMI_RESPONSE,p.id,failed,sizeof(failed)));
		CHECK(ath10k_snoc_poll(&s,now+20)==EREMOTEIO&&s.state==ATH10K_SNOC_CAL);
		CHECK(!s.wlan_enabled&&p.id==0x26);
		r=0;goto out;
	}
	CHECK(!reply(&p));
	CHECK(ath10k_snoc_poll(&s,now+20)==EAGAIN&&s.state==ATH10K_SNOC_WAIT_FW);
	CHECK(!ath10k_snoc_poll(&s,now+20)&&s.state==ATH10K_SNOC_FW_READY);
	CHECK(!ath10k_snoc_enable(&s)&&p.id==0x23&&p.request[7]==0x11&&p.request[10]==12);
	CHECK(!reply(&p));
	CHECK(ath10k_snoc_poll(&s,now+20)==EAGAIN&&p.id==0x22&&p.request[10]==0);
	CHECK(!reply(&p));
	CHECK(!ath10k_snoc_poll(&s,now+20)&&s.wlan_enabled);
	s.permissions[0]=1,p.mode_reply=p.mode_error=true;
	CHECK(ath10k_snoc_shutdown(&s)==EREMOTEIO&&!s.stopped);
	CHECK(ath10k_snoc_deinit(&s)==EBUSY&&s.qmi);
	p.mode_error=false;
	CHECK(!ath10k_snoc_shutdown(&s)&&s.stopped&&p.id==0x22);
	CHECK(p.request[7]==1&&p.request[10]==4);
	s.permissions[0]=0;
	CHECK(!ath10k_snoc_deinit(&s));
	CHECK(!ath10k_snoc_init(&s,&dev,node,0));
	CHECK(ath10k_snoc_poll(&s,now)==EAGAIN);
	CHECK(!reply(&p));
	CHECK(ath10k_snoc_poll(&s,now)==EAGAIN&&p.id==0x34);
	CHECK(!peer_message(&p,QMI_RESPONSE,p.id,failed,sizeof(failed)));
	CHECK(ath10k_snoc_poll(&s,now)==EREMOTEIO);
	CHECK(!ath10k_snoc_deinit(&s));
	CHECK(!ath10k_snoc_init(&s,&dev,node,0));
	CHECK(ath10k_snoc_poll(&s,now)==EAGAIN);
	CHECK(!peer_message(&p,QMI_INDICATION,0x38,NULL,0));
	CHECK(ath10k_snoc_poll(&s,now)==EAGAIN&&!s.fw_ready);
	CHECK(!peer_message(&p,QMI_INDICATION,0x21,"x",1));
	CHECK(ath10k_snoc_poll(&s,now)==EBADMSG);
	CHECK(!ath10k_snoc_deinit(&s));
	CHECK(!fdt_delprop(tree,wifi,"memory-region"));
	CHECK(!fdt_setprop_u32(tree,wifi,"qcom,wlan-msa-fixed-region",1));
	CHECK(!fdt_setprop_string(tree,wifi,"compatible","qcom,icnss"));
	CHECK(!ath10k_snoc_init(&s,&dev,node,0)&&s.skip_host_cap&&s.msa_address==0x1000);
	CHECK(!ath10k_snoc_deinit(&s));
	CHECK(!fdt_delprop(tree,wifi,"qcom,wlan-msa-fixed-region"));
	CHECK(!fdt_setprop_u32(tree,wifi,"qcom,wlan-msa-memory",4096));
	CHECK(!ath10k_snoc_init(&s,&dev,node,0)&&s.msa_cpu);
	CHECK(s.msa_address==mm_virt_to_phys((uintptr_t)s.msa_cpu));
	CHECK(!ath10k_snoc_deinit(&s));
	r=0;
out:
	/* Clear the synthetic ownership used by the shutdown assertions. */
	s.permissions[0]=0;
	cleanup=ath10k_snoc_deinit(&s);
	if(!r)r=cleanup;
	cleanup=peer_unregister(&p);
	if(fo){file_remove(fo);file_close(fo);}
	free(image);
	return r?:cleanup;
}

static int snoc_test(unsigned absent,unsigned bad,enum snoc_case scenario){
	return snoc_case_test(absent,bad,scenario,false);
}

static int ath_wlfw_rpmsg_selftest(void){
	int r=snoc_case_test(0,0,SNOC_NORMAL,true);
	if(!r)r=snoc_case_test(0,0,SNOC_NO_SERVICE,true);
	if(!r)r=snoc_case_test(0,0,SNOC_SERVICE_LOST,true);
	if(!r)r=snoc_case_test(0,0,SNOC_NO_BOARD,true);
	return r;
}

REGISTER_DRIVER_SELFTEST(ath_wlfw_rpmsg,"ath-wlfw-rpmsg",
	"Ath10k WLFW over RPMsg discovery, mission mode and failures",ath_wlfw_rpmsg_selftest,SELFTEST_DEFAULT);

static int memory_test(void){
	struct ath_wlfw_mem_request*req=zalloc(sizeof(*req));
	int r=0;
	if(!req)return ENOMEM;
	static const uint8_t packet[]={4,0,0,0x35,0,13,0,1,10,0,1,0,0x10,0,0,1,0,0,0,0};
	CHECK(!qmi_decode_message(packet,sizeof(packet),ath_wlfw_request_mem_ei,req));
	CHECK(req->n_seg==1&&req->seg[0].size==4096&&req->seg[0].type==1&&!req->seg[0].n_cfg);
	CHECK(!ath_wlfw_mem_validate(req,4096));
	CHECK(ath_wlfw_mem_validate(req,4095)==E2BIG);
	req->seg[0].n_cfg=1;
	req->seg[0].cfg[0]=(struct ath_wlfw_mem_cfg){.offset=4095,.size=2};
	CHECK(ath_wlfw_mem_validate(req,4096)==EBADMSG);
	req->seg[0].cfg[0]=(struct ath_wlfw_mem_cfg){.size=4096,.secure=1};
	CHECK(ath_wlfw_mem_validate(req,4096)==ENOTSUP);
	req->seg[0].n_cfg=3;
	CHECK(ath_wlfw_mem_validate(req,4096)==EBADMSG);
	req->n_seg=53;
	CHECK(ath_wlfw_mem_validate(req,4096)==EBADMSG);
	struct ath_wlfw_mem_chunk mem={.vaddr=(void*)1};
	device dev={0};
	CHECK(ath_wlfw_mem_free(&dev,&mem,1,false)==EBUSY&&mem.vaddr==(void*)1);
out:
	free(req);
	return r;
}

static int download_lifetime_test(void){
	qmi_handle*handle=NULL;
	qmi_txn txn={0};
	qmi_response_type_v01 resp={0};
	uint8_t data[10]={1,2,3,4,5,6,7,8,9,10};
	uint8_t original[10];
	size_t sent=0;
	int r=0;

	memcpy(original,data,sizeof(data));
	CHECK(!qmi_handle_init(&handle,256,NULL,NULL));
	CHECK(ath_wlfw_download(handle,&txn,&resp,data,sizeof(data),0,1,2,
				3,false,&sent)==ENOTCONN);
	CHECK(!sent&&!memcmp(data,original,sizeof(data)));
out:
	qmi_handle_release(handle);
	return r;
}

static bool memory_response(struct ath_peer*p,struct ath_wlfw_mem_chunk*m){
	static const uint8_t prefix[]={1,18,0,1},suffix[]={0,16,0,0,1,0,0,0,0};
	uint64_t address=htole64(m->paddr);
	if(p->id!=0x36||p->wire_length!=28||memcmp(p->request+7,prefix,sizeof(prefix))||
		memcmp(p->request+11,&address,8)||memcmp(p->request+19,suffix,sizeof(suffix))||
		!m->vaddr||m->size!=4096||m->type!=1)return false;
	for(size_t i=0;i<m->size;i++)if(((uint8_t*)m->vaddr)[i])return false;
	return true;
}

static int ath11k_test(bool fixed,unsigned absent,unsigned bad,bool rejected,bool timeout){
	struct ath_peer p={.instance=fixed?3:1};
	struct ath11k_qmi*q=zalloc(sizeof(*q));
	device dev={0};
	file*files[3]={0};
	static const char*names[]={"/tmp/board.bin","/tmp/regdb.bin","/tmp/m3.bin"};
	static const uint8_t image[]={0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99};
	uint8_t tree[512],cap[32];
	fdt blob=tree;
	uint64_t now=timer_read_milliseconds();
	const ath11k_hw_params*hw=fixed?ath11k_hw_of_lookup("qcom,wcn6750-wifi"):ath11k_hw_lookup(0x17cb,0x1103);
	int r=0;
	if(!q)return ENOMEM;
	CHECK(hw&&hw->qmi_instance==p.instance&&hw->m3==!fixed&&hw->fixed_memory==fixed);
	CHECK(!ath11k_hw_lookup(0x1234,0x1103));
	CHECK(!fdt_create_empty_tree(tree,sizeof(tree))&&!fdt_setprop_string(tree,0,"firmware-path","/tmp"));
	dev.of=(of_node){.fdt=&blob,.node=0};
	for(unsigned i=0;i<ARRAY_SIZE(files);i++){
		size_t written;
		CHECK(!file_open(NULL,&files[i],names[i],FILE_CREATE|FILE_RW));
		CHECK(!file_truncate(files[i],0)&&!file_write(files[i],image,sizeof(image),&written)&&written==sizeof(image));
		file_unref(files[i]);files[i]=NULL;
		CHECK(!file_open(NULL,&files[i],names[i],FILE_READ));
	}
	p.ep=(qrtr_endpoint){.xmit=peer_xmit,.priv=&p};
	CHECK(!qrtr_endpoint_register(&p.ep,27));
	CHECK(!peer_control(&p,QRTR_TYPE_NEW_SERVER));
	CHECK(!ath11k_qmi_init(q,&dev,hw,27));
	CHECK(ath11k_qmi_poll(q,now)==EAGAIN&&p.id==0x20);
	CHECK(!reply(&p));
	CHECK(ath11k_qmi_poll(q,now)==EAGAIN&&p.id==0x34);
	CHECK(!reply(&p));
	CHECK(ath11k_qmi_poll(q,now)==EAGAIN);
	if(!fixed){
		CHECK(q->state==ATH11K_QMI_REQUEST_MEM);
		if(timeout){CHECK(ath11k_qmi_poll(q,q->deadline)==ETIMEDOUT);r=0;goto out;}
		static const uint8_t request[]={1,10,0,1,0,16,0,0,1,0,0,0,0};
		CHECK(!peer_message(&p,QMI_INDICATION,0x35,request,sizeof(request)));
		CHECK(ath11k_qmi_poll(q,now)==EAGAIN&&q->state==ATH11K_QMI_RESPOND_MEM);
		CHECK(memory_response(&p,&q->mem[0]));
		CHECK(ath11k_qmi_deinit(q,false)==EBUSY&&q->handle);
		CHECK(!reply(&p)&&!peer_message(&p,QMI_INDICATION,0x37,NULL,0));
		CHECK(ath11k_qmi_poll(q,now)==EAGAIN&&q->state==ATH11K_QMI_MEM_READY);
	}
	CHECK(ath11k_qmi_poll(q,now)==EAGAIN&&p.id==0x24);
	size_t cap_size=capability(cap,absent,bad,rejected);
	CHECK(!peer_message(&p,QMI_RESPONSE,p.id,cap,cap_size));
	if(bad||rejected){CHECK(ath11k_qmi_poll(q,now)==(bad?EMSGSIZE:EREMOTEIO));r=0;goto out;}
	CHECK(ath11k_qmi_poll(q,now)==EAGAIN&&q->state==ATH11K_QMI_FETCH);
	CHECK(q->target.chip.id==(absent&1?0:1)&&q->target.board==(absent&2?0xff:3)&&q->target.soc==(absent&4?0:4));
	CHECK(ath11k_qmi_poll(q,now)==EAGAIN&&p.id==0x25&&q->state==ATH11K_QMI_REGDB);
	CHECK(p.wire_length==54&&!memcmp(p.request+37,image,sizeof(image)));
	CHECK(!memcmp(p.tail,"\x14\x01\x00\x01\x15\x01\x00\x04",8));
	CHECK(!reply(&p));
	CHECK(ath11k_qmi_poll(q,now)==EAGAIN&&p.id==0x25&&q->state==ATH11K_QMI_BOARD);
	CHECK(p.wire_length==54&&!memcmp(p.request+37,image,sizeof(image))&&p.tail[7]==0);
	CHECK(!reply(&p));
	CHECK(ath11k_qmi_poll(q,now)==EAGAIN);
	if(!fixed){
		CHECK(p.id==0x3c&&q->state==ATH11K_QMI_M3&&q->m3.size==sizeof(image));
		uint64_t address=htole64(q->m3.paddr);
		CHECK(p.wire_length==25&&p.request[7]==1&&p.request[8]==8&&!memcmp(p.request+10,&address,8));
		CHECK(p.request[18]==2&&p.request[19]==4&&p.request[21]==sizeof(image));
		CHECK(!memcmp(q->m3.vaddr,image,sizeof(image)));
		CHECK(!reply(&p)&&ath11k_qmi_poll(q,now)==EAGAIN);
	}
	CHECK(q->state==ATH11K_QMI_WAIT_READY);
	CHECK(!peer_message(&p,QMI_INDICATION,fixed?0x38:0x21,NULL,0));
	CHECK(!ath11k_qmi_poll(q,now)&&q->state==ATH11K_QMI_FW_READY);
	CHECK(!peer_control(&p,QRTR_TYPE_DEL_SERVER));
	CHECK(ath11k_qmi_poll(q,now)==ENETRESET);
	r=0;
out:
	ath11k_qmi_deinit(q,true);
	if(p.ep.priv)qrtr_endpoint_unregister(&p.ep);
	for(unsigned i=0;i<ARRAY_SIZE(files);i++)if(files[i]){file_remove(files[i]);file_close(files[i]);}
	if(dma_device_has_mappings(&dev)&&!r)r=EBUSY;
	free(q);
	return r;
}

static int ath12k_test(unsigned absent,unsigned bad,bool rejected,bool invalid){
	struct ath_peer p={.instance=2};
	struct ath12k_qmi*q=zalloc(sizeof(*q));
	static const struct ath12k_hw_params hw={.qmi_instance=2,.cnss_features=0x12};
	device dev={0};
	uint8_t cap[32];
	uint64_t now=timer_read_milliseconds();
	int r=0;
	if(!q)return ENOMEM;
	p.ep=(qrtr_endpoint){.xmit=peer_xmit,.priv=&p};
	CHECK(!qrtr_endpoint_register(&p.ep,27)&&!peer_control(&p,QRTR_TYPE_NEW_SERVER));
	CHECK(!ath12k_qmi_init(q,&dev,&hw,27));
	CHECK(ath12k_qmi_poll(q,now)==EAGAIN&&p.id==0x57);
	static const uint8_t phy[]={2,4,0,0,0,0,0,0x10,1,0,1};
	CHECK(!peer_message(&p,QMI_RESPONSE,p.id,phy,sizeof(phy)));
	CHECK(ath12k_qmi_poll(q,now)==EAGAIN&&p.id==0x20);
	CHECK(!reply(&p)&&ath12k_qmi_poll(q,now)==EAGAIN&&p.id==0x34);
	CHECK(!reply(&p)&&ath12k_qmi_poll(q,now)==EAGAIN&&q->state==ATH12K_QMI_REQUEST_MEM);
	uint8_t request[]={1,10,0,1,0,16,0,0,1,0,0,0,0};
	if(invalid)request[8]=5;
	CHECK(!peer_message(&p,QMI_INDICATION,0x35,request,sizeof(request)));
	if(invalid){CHECK(ath12k_qmi_poll(q,now)==ENOTSUP&&!q->mem[0].vaddr);r=0;goto out;}
	CHECK(ath12k_qmi_poll(q,now)==EAGAIN&&q->state==ATH12K_QMI_RESPOND_MEM);
	CHECK(memory_response(&p,&q->mem[0]));
	CHECK(ath12k_qmi_deinit(q,false)==EBUSY&&q->handle);
	CHECK(!reply(&p)&&ath12k_qmi_poll(q,now)==EAGAIN&&q->state==ATH12K_QMI_MEM_READY);
	CHECK(!peer_message(&p,QMI_INDICATION,0x37,NULL,0));
	CHECK(ath12k_qmi_poll(q,now)==EAGAIN&&p.id==0x24);
	size_t cap_size=capability(cap,absent,bad,rejected);
	CHECK(!peer_message(&p,QMI_RESPONSE,p.id,cap,cap_size));
	CHECK(ath12k_qmi_poll(q,now)==(bad?EMSGSIZE:absent&~2?EBADMSG:rejected?EREMOTEIO:0));
	if(!absent&&!bad&&!rejected){
		CHECK(q->state==ATH12K_QMI_CAP_READY&&q->target.chip.id==1&&q->target.board==3&&q->target.soc==4);
		CHECK(!peer_message(&p,QMI_INDICATION,0x35,request,sizeof(request)));
		CHECK(ath12k_qmi_poll(q,now)==EPROTO);
	}
	r=0;
out:
	int cleanup=ath12k_qmi_deinit(q,true);
	if(cleanup&&!r)r=cleanup;
	if(p.ep.priv)qrtr_endpoint_unregister(&p.ep);
	if(dma_device_has_mappings(&dev)&&!r)r=EBUSY;
	free(q);
	return r;
}

static int htc_test(void){
	uint8_t packet[]={2,2,12,0,8,0,0,0,0xaa,0xbb,0xcc,0xdd,1,4,0,0,2,3,0,0};
	struct ath_htc_frame frame;
	struct ath_htc_ready ready;
	struct ath_htc_service service;
	uint8_t header[8];
	int r=0;
	CHECK(!ath_htc_decode(packet,sizeof(packet),&frame));
	CHECK(frame.endpoint==2&&frame.size==4&&frame.consumed==20&&frame.credits[2]==3);
	CHECK(ath_htc_decode(packet,sizeof(packet)-1,&frame)==EBADMSG&&!frame.data);
	packet[13]=5;
	CHECK(ath_htc_decode(packet,sizeof(packet),&frame)==EBADMSG&&!frame.credits[2]);
	packet[13]=4,packet[16]=ATH_HTC_ENDPOINTS;
	CHECK(ath_htc_decode(packet,sizeof(packet),&frame)==EBADMSG);
	CHECK(!ath_htc_header(header,sizeof(header),2,12,1,0x42));
	CHECK(header[0]==2&&header[1]==1&&header[2]==12&&header[5]==0x42);
	CHECK(ath_htc_header(header,sizeof(header),ATH_HTC_ENDPOINTS,12,1,0)==EINVAL);
	static const uint8_t msg[]={1,0,8,0,0,1,9,0,1,16,0,0};
	static const uint8_t msg_wcn[]={1,0,2,0,0x88,0x08,22,0,1,0,0,0};
	CHECK(!ath_htc_ready_parse(msg,sizeof(msg),&ready)&&ready.credits==8&&ready.credit_size==256&&ready.bundle==16);
	CHECK(!ath_htc_ready_parse(msg_wcn,sizeof(msg_wcn),&ready)&&ready.credits==2&&ready.credit_size==2184&&ready.endpoints==22);
	CHECK(ath_htc_ready_parse(msg,sizeof(msg)-1,&ready)==EBADMSG);
	CHECK(!ath_htc_connect(header,sizeof(header),0x100,0x1008));
	static const uint8_t connect[]={2,0,0,1,8,16,0,0};
	CHECK(!memcmp(header,connect,sizeof(header)));
	static const uint8_t response[]={3,0,0,1,0,2,0,8};
	CHECK(!ath_htc_service_parse(response,sizeof(response),&service)&&service.endpoint==2&&service.max_size==2048);
out:
	return r;
}

static int ath_wlfw_selftest(void){
	int r=board_test();
	if(!r)r=htc_test();
	if(!r)r=memory_test();
	if(!r)r=download_lifetime_test();
	if(!r)r=snoc_test(0,0,SNOC_NORMAL);
	if(!r)r=snoc_test(0,0,SNOC_NO_SERVICE);
	if(!r)r=snoc_test(0,0,SNOC_SERVICE_LOST);
	if(!r)r=snoc_test(7,0,SNOC_NORMAL);
	if(!r)r=snoc_test(0,0,SNOC_CAP_REJECTED);
	if(!r)r=snoc_test(0,0,SNOC_HOST_UNSUPPORTED);
	if(!r)r=snoc_test(0,0,SNOC_NO_BOARD);
	if(!r)r=snoc_test(0,0,SNOC_NO_MSA_READY);
	if(!r)r=snoc_test(0,0,SNOC_CAL_REJECTED);
	if(!r)r=ath11k_test(false,0,0,false,true);
	if(!r)r=ath11k_test(false,0,0,false,false);
	if(!r)r=ath11k_test(true,7,0,false,false);
	if(!r)r=ath11k_test(true,0,0,true,false);
	if(!r)r=ath12k_test(0,0,false,false);
	if(!r)r=ath12k_test(0,0,true,false);
	if(!r)r=ath12k_test(0,0,false,true);
	for(unsigned i=1;i<=4&&!r;i<<=1){
		if(!r)r=snoc_test(i,0,SNOC_NORMAL);
		if(!r)r=snoc_test(0,i,SNOC_NORMAL);
		if(!r)r=ath11k_test(true,i,0,false,false);
		if(!r)r=ath11k_test(true,0,i,false,false);
		if(!r)r=ath12k_test(i,0,false,false);
		if(!r)r=ath12k_test(0,i,false,false);
	}
	return r;
}

REGISTER_DRIVER_SELFTEST(ath_wlfw,"ath-wlfw","Atheros WLFW protocol self test",ath_wlfw_selftest,SELFTEST_DEFAULT);
