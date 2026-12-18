/* SPDX-License-Identifier: GPL-2.0-only */

#include"../../drivers/bus/mhi/host/internal.h"
#include<kernel/fs/filesystem.h>
#include<kernel/net/qrtr.h>
#include<kernel/net/qrtr-mhi.h>
#include<kernel/soc/qcom/qmi.h>
#include<kernel/tests/selftest.h>

typedef struct mhi_test{
	device dev;
	mhi_controller cntrl;
	uint32_t regs[2048];
	unsigned completed,cancelled,qmi_received;
	/* Doorbells the host rang for the event rings and for device wake. */
	unsigned erdb_writes,wake_writes;
	unsigned dma_stops;
	bool deny_reset,bad_result;
}mhi_test;

static const qmi_elem_info mhi_test_response_ei[]={
	{QMI_STRUCT,1,sizeof(qmi_response_type_v01),NO_ARRAY,2,0,qmi_response_type_v01_ei},
	{.data_type=QMI_EOTI},
};

static void mhi_test_qmi_receive(void*priv,const qrtr_address*source,const void*data,size_t len){
	mhi_test*t=priv;
	qmi_response_type_v01 response={0};
	if(source->node!=7||source->port!=42||
		qmi_decode_message(data,len,mhi_test_response_ei,&response)||response.result||response.error)
		t->bad_result=true;
	else t->qmi_received++;
}

static int mhi_test_read(mhi_controller*c,uint32_t off,uint32_t*value){
	mhi_test*t=c->priv;
	if(off>=sizeof(t->regs))return ERANGE;
	*value=t->regs[off/4];
	return 0;
}

static int mhi_test_write(mhi_controller*c,uint32_t off,uint32_t value){
	mhi_test*t=c->priv;
	if(off>=sizeof(t->regs))return ERANGE;
	t->regs[off/4]=value;
	if(off>=0x800&&off<0x800+8*8)t->erdb_writes++;
	if(off==0x400+MHI_DEV_WAKE_DB*8)t->wake_writes++;
	if(off==0x100+BHI_IMGTXDB){
		t->regs[(0x100+BHI_STATUS)/4]=2U<<30;
		t->regs[(0x100+BHI_EXECENV)/4]=MHI_EE_SBL;
		t->regs[MHISTATUS/4]=(MHI_STATE_READY<<8)|1;
	}else if(off==MHICTRL){
		t->regs[MHISTATUS/4]=value&0xff00;
	}else if(off==0x200+BHIE_TXVECDB){
		t->regs[(0x200+BHIE_TXVECSTATUS)/4]=(2U<<30)|value;
		t->regs[(0x100+BHI_EXECENV)/4]=MHI_EE_AMSS;
	}
	return 0;
}

static int mhi_test_reset(mhi_controller*c){
	mhi_test*t=c->priv;
	if(t->deny_reset)return EBUSY;
	memset(t->regs,0,sizeof(t->regs));
	t->regs[BHIOFF/4]=0x100;
	t->regs[BHIEOFF/4]=0x200;
	t->regs[(0x100+BHI_INTVEC)/4]=UINT32_MAX;
	t->regs[CHDBOFF/4]=0x400;
	t->regs[ERDBOFF/4]=0x800;
	return 0;
}

static int mhi_test_stop_dma(mhi_controller*c){
	mhi_test*t=c->priv;
	t->dma_stops++;
	return 0;
}

static void mhi_test_complete(mhi_controller*c,unsigned channel,const mhi_result*result){
	mhi_test*t=c->priv;
	if(channel>1||!result->buf_addr||result->cookie!=t)t->bad_result=true;
	if(result->transaction_status==ENOTCONN)t->cancelled++;
	else if(result->transaction_status||!result->bytes_xferd)t->bad_result=true;
	else t->completed++;
}

static int mhi_test_post(mhi_test*t,unsigned number,uint64_t ptr,unsigned type,unsigned channel,unsigned code,unsigned len){
	mhi_ring*ring=&t->cntrl.host->events[number].ring;
	mhi_context*ctx=t->cntrl.host->event_ctxt.buf;
	unsigned producer;
	int r=mhi_ring_index(ring,le64toh(ctx[number].rp),&producer);
	if(r)return r;
	ring->base[producer]=(mhi_ring_element){
		.ptr=htole64(ptr),.dword={htole32((code<<24)|len),htole32((channel<<24)|(type<<16))},
	};
	ctx[number].rp=htole64(mhi_ring_ptr(ring,mhi_next(ring,producer)));
	return mhi_process_events(&t->cntrl);
}

static int mhi_test_boot(mhi_test*t){
	bool posted=false;
	int r;
	if((r=mhi_prepare_for_power_up(&t->cntrl))||(r=mhi_async_power_up(&t->cntrl)))return r;
	for(unsigned i=0;i<8&&!mhi_is_ready(&t->cntrl);i++){
		if((r=mhi_process_events(&t->cntrl)))return r;
		/* As on hardware, the EE register shows AMSS before its event. */
		if(!posted&&t->regs[(0x100+BHI_EXECENV)/4]==MHI_EE_AMSS){
			if(mhi_is_ready(&t->cntrl))return EIO;
			if((r=mhi_test_post(t,0,0,MHI_PKT_TYPE_EE_EVENT,0,MHI_EE_AMSS,0)))return r;
			posted=true;
		}
	}
	/* Mission mode in M0 tells the new image its event rings and wakes it. */
	if(mhi_is_ready(&t->cntrl)&&(!t->erdb_writes||!t->wake_writes))return EIO;
	return mhi_is_ready(&t->cntrl)?0:EIO;
}

static int mhi_test_qrtr_rx(mhi_test*t,const void*packet,size_t len){
	mhi_chan*ch=&t->cntrl.host->channels[1];
	if(len>ch->buffers[ch->ring.rp].len)return EINVAL;
	memcpy(ch->buffers[ch->ring.rp].bounce.buf,packet,len);
	return mhi_test_post(t,1,mhi_ring_ptr(&ch->ring,ch->ring.rp),MHI_PKT_TYPE_TX_EVENT,1,2,len);
}

static int mhi_test_qrtr(mhi_test*t){
	uint32_t server[]={1,4,7,QRTR_PORT_CTRL,0,20,QRTR_LOCAL_NODE,QRTR_PORT_CTRL,4,0x45,0x102,7,42};
	uint32_t response[]={1,1,7,42,1,14,QRTR_LOCAL_NODE,0,0x24123402,0x02000700,0x00000004,0};
	qrtr_mhi*qdev=NULL;
	qrtr_client*client=NULL;
	qrtr_service service;
	void*request=NULL;
	size_t count=1,length=0;
	int r,close_r;
	if((r=mhi_test_boot(t)))return r;
	if((r=qrtr_mhi_probe(&qdev,&t->cntrl,0,1)))goto out;
	if(qrtr_mhi_start(qdev)!=EAGAIN){r=EIO;goto out;}
	for(unsigned i=0;i<2;i++){
		mhi_ring*cmd=&t->cntrl.host->command;
		if((r=mhi_test_post(t,0,mhi_ring_ptr(cmd,cmd->rp),MHI_PKT_TYPE_CMD_COMPLETION_EVENT,0,1,0)))goto out;
	}
	if((r=qrtr_mhi_start(qdev)))goto out;
	for(unsigned i=0;i<ARRAY_SIZE(server);i++)server[i]=htole32(server[i]);
	if((r=mhi_test_qrtr_rx(t,server,sizeof(server))))goto out;
	if((r=qrtr_lookup(0x45,2,1,&service,&count)))goto out;
	if(count!=1||service.address.node!=7||service.address.port!=42){r=EIO;goto out;}
	if((r=qrtr_client_open(&client,mhi_test_qmi_receive,t)))goto out;
	if((r=qmi_encode_message(&request,QMI_REQUEST,0x24,&length,0x1234,NULL,NULL)))goto out;
	if((r=qrtr_send(client,&service.address,request,length)))goto out;
	response[7]=qrtr_client_address(client).port;
	for(unsigned i=0;i<ARRAY_SIZE(response);i++)response[i]=htole32(response[i]);
	if((r=mhi_test_qrtr_rx(t,response,sizeof(response))))goto out;
	if(t->qmi_received!=1||t->bad_result){r=EIO;goto out;}
	if(qrtr_mhi_remove(qdev)!=EBUSY){r=EIO;goto out;}
	r=0;
out:
	free(request);
	qrtr_client_close(client);
	close_r=mhi_power_down(&t->cntrl);
	if(!r)r=close_r;
	if(qdev&&!close_r){close_r=qrtr_mhi_remove(qdev);if(!r)r=close_r;}
	return r;
}

static int mhi_test_sfr(void){
	static const char reason[]="cmnos_assert_patched.c:604:Asserted in:core.c, line#1671";
	uint8_t image[160]={0};
	uint32_t header[]={htole32(1),htole32(72)};
	uint64_t length=htole64(sizeof(reason));
	char text[128],small[12];
	mhi_buf segments[5]={0};
	mhi_host host={.rddm=segments,.rddm_entries=5};
	memcpy(image,header,sizeof(header));
	memcpy(image+24,&length,sizeof(length));
	memcpy(image+32,"Q6-SFR",7);
	memcpy(image+72,reason,sizeof(reason));
	for(unsigned i=0;i<4;i++)segments[i]=(mhi_buf){.buf=image+i*40,.len=40};
	if(mhi_rddm_sfr(&host,text,sizeof(text))||strcmp(text,reason))return EIO;
	if(mhi_rddm_sfr(&host,small,sizeof(small))||small[sizeof(small)-1]||
		memcmp(small,reason,sizeof(small)-1))return EIO;
	image[4]=73;
	if(mhi_rddm_sfr(&host,text,sizeof(text))!=EBADMSG)return EIO;
	image[4]=72,image[32]='X';
	if(mhi_rddm_sfr(&host,text,sizeof(text))!=ENOENT)return EIO;
	image[32]='Q';memset(image+24,255,8);
	if(mhi_rddm_sfr(&host,text,sizeof(text))!=EBADMSG)return EIO;
	return 0;
}

static int mhi_test_rddm(mhi_test*t){
	static const char path[]="/tmp/mhi-rddm-selftest.bin";
	uint8_t image[20],readback[20];
	mhi_host*h;
	file*fo=NULL;
	size_t got=0;
	int r;
	if((r=mhi_test_sfr())||(r=mhi_test_boot(t)))return r;
	h=t->cntrl.host;
	if(h->rddm_entries!=5||h->rddm[0].len!=5||h->rddm[3].len!=5||
		h->rddm[4].len!=4*sizeof(bhi_vec_entry)||!h->rddm_ready)return EIO;
	for(unsigned i=0;i<4;i++){
		bhi_vec_entry*v=h->rddm[4].buf;
		if(le64toh(v[i].dma_addr)!=h->rddm[i].dma||le64toh(v[i].size)!=5)return EIO;
		memset(h->rddm[i].buf,i+1,5);
	}
	for(unsigned i=0;i<20;i++)image[i]=i/5+1;
	if(mhi_test_post(t,0,0,MHI_PKT_TYPE_EE_EVENT,0,MHI_EE_RDDM,0))return EIO;
	if(h->ee!=MHI_EE_RDDM||h->rddm_done)return EIO;
	t->regs[(0x100+BHI_EXECENV)/4]=MHI_EE_RDDM;
	t->regs[MHISTATUS/4]=(MHI_STATE_SYS_ERR<<8)|5;
	if(mhi_test_post(t,0,0,MHI_PKT_TYPE_STATE_CHANGE_EVENT,0,MHI_STATE_SYS_ERR,0))return EIO;
	if(h->phase!=MHI_BOOT_RDDM||h->rddm_done||mhi_is_ready(&t->cntrl))return EIO;
	if(mhi_process_events(&t->cntrl)||h->rddm_done)return EIO;
	t->regs[(0x200+BHIE_RXVECSTATUS)/4]=(2U<<30)|h->rddm_sequence;
	if(mhi_process_events(&t->cntrl)!=EIO||!h->rddm_done)return EIO;
	if((r=file_open(NULL,&fo,path,FILE_READ)))return r;
	if((r=file_read(fo,readback,sizeof(readback),&got)))goto out;
	if(got!=sizeof(readback)||memcmp(readback,image,sizeof(image)))r=EIO;
out:
	if(fo){file_remove(fo);file_unref(fo);}
	if(r)return r;
	/* RDDM does not answer MHI reset; Linux skips it there, and so does the forced path. */
	t->deny_reset=true;
	if(mhi_power_down_forced(&t->cntrl)!=EOPNOTSUPP||!h->started||!h->prepared){r=EIO;goto reset;}
	t->cntrl.stop_dma=mhi_test_stop_dma;
	if((r=mhi_power_down_forced(&t->cntrl)))goto reset;
	if(t->dma_stops!=1||h->started||h->prepared||h->rddm||h->chan_ctxt.buf||
		dma_device_has_mappings(&t->dev))r=EIO;
reset:
	t->deny_reset=false;
	t->cntrl.stop_dma=NULL;
	/* What the controller's SoC reset leaves for the next boot. */
	return r?:mhi_test_reset(&t->cntrl);
}

static int mhi_test_combined_image(mhi_test*t){
	static const uint8_t image[]={1,2,3,4,0x7f,'E','L','F',5,6,7,8};
	mhi_host*h=t->cntrl.host;
	int r,close_r;
	t->cntrl.fw_data=image,t->cntrl.fw_size=sizeof(image);
	if((r=mhi_test_boot(t)))goto out;
	if(h->sbl.len!=4||memcmp(h->sbl.buf,image,4)||h->num_segments!=2||
		h->segments[0].len!=5||memcmp(h->segments[0].buf,image+4,5)||
		h->segments[1].len!=3||memcmp(h->segments[1].buf,image+9,3)){r=EIO;goto out;}
	if((r=mhi_power_down(&t->cntrl)))goto out;
	t->cntrl.fw_size=7;
	if((r=mhi_test_boot(t)))goto out;
	if(h->num_segments!=2||h->segments[0].len!=5||memcmp(h->segments[0].buf,image,5)||
		h->segments[1].len!=2||memcmp(h->segments[1].buf,image+5,2))r=EIO;
out:
	close_r=mhi_power_down(&t->cntrl);
	t->cntrl.fw_data=NULL,t->cntrl.fw_size=0;
	return r?:close_r;
}

static int mhi_selftest(void){
	static const mhi_channel_config channels[]={
		{.num=0,.name="IPCR",.num_elements=8,.event_ring=1,.dir=DMA_TO_DEVICE,.ee_mask=BIT(MHI_EE_AMSS)},
		{.num=1,.name="IPCR",.num_elements=8,.event_ring=1,.dir=DMA_FROM_DEVICE,.ee_mask=BIT(MHI_EE_AMSS)},
	};
	static const mhi_event_config events[]={{.num_elements=8},{.num_elements=8,.irq=1}};
	static const mhi_controller_config config={
		.max_channels=2,.num_channels=2,.ch_cfg=channels,.num_events=2,.event_cfg=events,
	};
	static const char path[]="/tmp/mhi-selftest.bin";
	static const uint8_t image[]={1,2,3,4,5,6,7,8,9,10,11,12};
	mhi_test*t=zalloc(sizeof(*t));
	file*fo=NULL;
	mhi_host*h;
	size_t written;
	uint8_t payload[16]={1,2,3,4},receive[16]={0};
	int r=ENOMEM,close_r;
	if(!t)return r;
	t->cntrl=(mhi_controller){
		.cntrl_dev=&t->dev,.reg_len=sizeof(t->regs),.iova_stop=UINT64_MAX,
		.sbl_size=4,.seg_len=5,.rddm_size=20,.rddm_path="/tmp/mhi-rddm-selftest.bin",
		.fw_image=path,.priv=t,
		.read_reg=mhi_test_read,.write_reg=mhi_test_write,.reset=mhi_test_reset,
	};
	if((r=file_open(NULL,&fo,path,FILE_CREATE|FILE_RW)))goto out;
	if((r=file_truncate(fo,0))||(r=file_write(fo,image,sizeof(image),&written)))goto out;
	if(written!=sizeof(image)){r=EIO;goto out;}
	file_unref(fo);fo=NULL;
	if((r=file_open(NULL,&fo,path,FILE_READ)))goto out;
	if((r=mhi_test_reset(&t->cntrl))||(r=mhi_register_controller(&t->cntrl,&config)))goto out;
	if((r=mhi_test_boot(t)))goto out;
	h=t->cntrl.host;
	{
		/* The mission mode event in M0 rings the doorbells again. */
		unsigned wakes=t->wake_writes;
		if((r=mhi_test_post(t,0,0,MHI_PKT_TYPE_EE_EVENT,0,MHI_EE_AMSS,0)))goto out;
		if(t->wake_writes==wakes){r=EIO;goto out;}
	}
	if(t->regs[(0x100+BHI_INTVEC)/4]||h->num_segments!=3||h->sbl.len!=4||memcmp(h->sbl.buf,image,4)||
		h->segments[2].len!=2||memcmp(h->segments[2].buf,image+10,2)){r=EIO;goto out;}
	for(unsigned i=0;i<3;i++){
		bhi_vec_entry*v=h->vectors.buf;
		if(le64toh(v[i].dma_addr)!=h->segments[i].dma||le64toh(v[i].size)!=h->segments[i].len){r=EIO;goto out;}
	}
	for(unsigned i=0;i<2;i++){
		if((r=mhi_prepare_for_transfer(&t->cntrl,i,mhi_test_complete)))goto out;
		if(mhi_queue_buf(&t->cntrl,i,payload,sizeof(payload),t)!=EAGAIN){r=EIO;goto out;}
		if((r=mhi_test_post(t,0,mhi_ring_ptr(&h->command,h->command.rp),MHI_PKT_TYPE_CMD_COMPLETION_EVENT,0,1,0)))goto out;
	}
	for(unsigned round=0;round<3;round++){
		mhi_ring*ring=&h->channels[0].ring;
		unsigned last=0;
		if(mhi_get_free_desc_count(&t->cntrl,0)!=7){r=EIO;goto out;}
		for(unsigned i=0;i<7;i++){
			last=ring->wp;
			if((r=mhi_queue_buf(&t->cntrl,0,payload,sizeof(payload),t)))goto out;
			mhi_buf_info*info=&h->channels[0].buffers[last];
			if(memcmp(info->bounce.buf,payload,sizeof(payload))){r=EIO;goto out;}
		}
		if(mhi_queue_buf(&t->cntrl,0,payload,sizeof(payload),t)!=EAGAIN){r=EIO;goto out;}
		if((r=mhi_test_post(t,1,mhi_ring_ptr(ring,last),MHI_PKT_TYPE_TX_EVENT,0,2,sizeof(payload))))goto out;
	}
	if((r=mhi_queue_buf(&t->cntrl,1,receive,sizeof(receive),t)))goto out;
	mhi_ring*rx=&h->channels[1].ring;
	memcpy(h->channels[1].buffers[rx->rp].bounce.buf,payload,4);
	if((r=mhi_test_post(t,1,mhi_ring_ptr(rx,rx->rp),MHI_PKT_TYPE_TX_EVENT,1,2,4)))goto out;
	if(memcmp(receive,payload,4)||t->completed!=22||t->bad_result){r=EIO;goto out;}
	if((r=mhi_queue_buf(&t->cntrl,1,receive,sizeof(receive),t)))goto out;
	if(mhi_test_post(t,1,rx->dma+1,MHI_PKT_TYPE_TX_EVENT,1,2,4)!=EBADMSG){r=EIO;goto out;}
	t->deny_reset=true;
	if(mhi_power_down(&t->cntrl)!=EBUSY||!h->chan_ctxt.buf||t->cancelled){r=EIO;goto out;}
	t->deny_reset=false;
	if((r=mhi_power_down(&t->cntrl)))goto out;
	if(t->cancelled!=1||dma_device_has_mappings(&t->dev)){r=EIO;goto out;}
	t->cntrl.fw_data=image,t->cntrl.fw_size=sizeof(image);
	if((r=mhi_prepare_for_power_up(&t->cntrl))||(r=mhi_async_power_up(&t->cntrl)))goto out;
	if(h->num_segments!=3||memcmp(h->segments[2].buf,image+10,2)){r=EIO;goto out;}
	t->cntrl.fw_data=NULL,t->cntrl.fw_size=0;
	h->deadline=0;
	if(mhi_process_events(&t->cntrl)!=ETIMEDOUT){r=EIO;goto out;}
	if((r=mhi_power_down(&t->cntrl)))goto out;
	if((r=mhi_test_qrtr(t)))goto out;
	if((r=mhi_test_rddm(t)))goto out;
	if((r=mhi_test_combined_image(t)))goto out;
	t->regs[BHIOFF/4]=sizeof(t->regs)-4;
	if((r=mhi_prepare_for_power_up(&t->cntrl)))goto out;
	if(mhi_async_power_up(&t->cntrl)!=ERANGE){r=EIO;goto out;}
	r=0;
out:
	if(t->cntrl.host){
		t->deny_reset=false;
		close_r=mhi_unregister_controller(&t->cntrl);
		if(!r)r=close_r;
	}
	if(fo){(void)file_remove(fo);file_unref(fo);}
	if(!t->cntrl.host)free(t);
	return r;
}

REGISTER_DRIVER_SELFTEST(mhi,"mhi","MHI host self test",mhi_selftest,SELFTEST_DEFAULT);
