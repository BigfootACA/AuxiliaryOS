/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#define TAG "ath12k-test"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<endian.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include"../../drivers/net/wireless/ath/ath12k/pci.h"

#define CHECK(_expr) do{checks++;if(!(_expr)){log_error("line %u: %s",__LINE__,#_expr);r=EIO;goto out;}}while(0)
static unsigned checks;

static int board_identity(void){
	uint64_t tree[64];
	struct ath12k_board_id id;
	pci_dev pdev={.vendor=0x17cb,.device=0x110e,.subsystem_vendor=1,.subsystem_device=2,
		.function_of_fdt=tree,.function_of_node=0,.function_of_state=PCI_FUNCTION_OF_AVAILABLE};
	char variant[sizeof(id.variant)+1];
	int r=0;
	CHECK(!fdt_create_empty_tree(tree,sizeof(tree)));
	CHECK(!fdt_setprop_string(tree,0,"qcom,ath12k-calibration-variant","test"));
	CHECK(!ath12k_board_identity(&pdev,&id)&&!strcmp(id.variant,"test")&&
		id.vendor==0x17cb&&id.device==0x110e&&id.subvendor==1&&id.subdevice==2);
	memset(variant,'v',sizeof(variant)-1),variant[sizeof(variant)-1]=0;
	CHECK(!fdt_setprop_string(tree,0,"qcom,ath12k-calibration-variant",variant));
	CHECK(ath12k_board_identity(&pdev,&id)==E2BIG);
out:
	return r;
}

struct ath12k_peer{
	qrtr_endpoint ep;
	uint32_t port;
	uint8_t request[6400];
	size_t size;
	unsigned id,txn,bdf_chunks,regdb_chunks,images,traces,retries;
	unsigned reject;
	bool pending,suppress_ready,board_missing,extended_ready;
};

static void put32(uint8_t*p,uint32_t v){v=htole32(v);memcpy(p,&v,4);}
static uint32_t get32(const uint8_t*p){uint32_t v;memcpy(&v,p,4);return le32toh(v);}

static size_t ie(uint8_t*p,uint32_t id,const void*body,size_t len){
	put32(p,id),put32(p+4,len);
	memcpy(p+8,body,len);
	memset(p+8+len,0,(-len)&3);
	return 8+((len+3)&~(size_t)3);
}

static int write_file(const char*name,const void*data,size_t size){
	file*f=NULL;
	size_t done;
	int r=file_open(NULL,&f,name,FILE_CREATE|FILE_RW);
	if(r)return r;
	r=file_truncate(f,0);
	if(!r)r=file_write(f,data,size,&done);
	if(!r&&done!=size)r=EIO;
	file_unref(f);
	return r;
}

static int fixtures(void){
	struct ath12k_board_id id={.vendor=0x17cb,.device=0x110e,.chip=1,.board=2};
	uint8_t*data=zalloc(16384),*body=zalloc(8192),*image=malloc(7000);
	char name[256];
	size_t size=20,len;
	file*dir=NULL;
	int r=ENOMEM;
	if(!data||!body||!image)goto out;
	memset(image,0x5a,7000);
	memcpy(data,"QCA-ATH12K-BOARD",17);
	if((r=ath12k_board_name(&id,name,sizeof(name),false)))goto out;
	len=ie(body,0,name,strlen(name));
	len+=ie(body+len,0,"alias",5);
	len+=ie(body+len,1,image,7000);
	size+=ie(data+size,0,body,len);
	len=ie(body,0,"bus=pci",7);
	len+=ie(body+len,1,image,8);
	size+=ie(data+size,1,body,len);
	r=file_mkdir(filesystem_get_root(),&dir,"ath12k-selftest",0700);
	if(r&&r!=EEXIST)goto out;
	if((r=write_file("/ath12k-selftest/board-2.bin",data,size))||
		(r=write_file("/ath12k-selftest/amss.bin",image,4))||
		(r=write_file("/ath12k-selftest/m3.bin",image,32))||
		(r=write_file("/ath12k-selftest/aux_ucode.bin",image,16))||
		(r=write_file("/ath12k-selftest/qdss.cfg",image,8)))goto out;
	if(dir)file_unref(dir),dir=NULL;
	r=file_mkdir(filesystem_get_root(),&dir,"ath12k-cnss-selftest",0700);
	if(r&&r!=EEXIST)goto out;
	memcpy(image,"\177ELF",4);
	if((r=write_file("/ath12k-cnss-selftest/amss20.bin",image,4))||
		(r=write_file("/ath12k-cnss-selftest/bdwlan.e02",image,7000))||
		(r=write_file("/ath12k-cnss-selftest/bdwlan.elf",image,7000))||
		(r=write_file("/ath12k-cnss-selftest/phy_ucode20.elf",image,32))||
		(r=write_file("/ath12k-cnss-selftest/aux_ucode20.elf",image,16))||
		(r=write_file("/ath12k-cnss-selftest/regdb.bin",image,8))||
		(r=write_file("/ath12k-cnss-selftest/qdss_trace_config_v2.cfg",image,8)))goto out;
out:
	if(dir)file_unref(dir);
	free(data),free(body),free(image);
	return r;
}

static int peer_xmit(qrtr_endpoint*ep,struct sk_buff*skb){
	struct ath12k_peer*p=ep->priv;
	int r=0;
	if(skb->len>=39&&get32(skb->data+4)==QRTR_TYPE_DATA){
		const uint8_t*msg=skb->data+32;
		if(p->pending||skb->len-32>sizeof(p->request))r=EOVERFLOW;
		else{
			p->port=get32(skb->data+12);
			p->id=msg[3]|msg[4]<<8,p->txn=msg[1]|msg[2]<<8;
			p->size=skb->len-32;
			memcpy(p->request,msg,p->size);
			p->pending=true;
		}
	}
	kfree_skb(skb);
	return r;
}

static int peer_message(struct ath12k_peer*p,unsigned type,unsigned id,const uint8_t*data,size_t size){
	uint8_t packet[256]={0};
	size_t len=39+size;
	uint32_t header[]={1,1,0xffed,42,0,7+size,QRTR_LOCAL_NODE,p->port};
	for(unsigned i=0;i<8;i++)put32(packet+i*4,header[i]);
	packet[32]=type;
	if(type==QMI_RESPONSE)packet[33]=p->txn,packet[34]=p->txn>>8;
	packet[35]=id,packet[36]=id>>8,packet[37]=size,packet[38]=size>>8;
	if(size)memcpy(packet+39,data,size);
	return qrtr_endpoint_post(&p->ep,packet,(len+3)&~(size_t)3);
}

static int peer_resume(struct ath12k_peer*p){
	uint32_t packet[]={1,QRTR_TYPE_RESUME_TX,0xffed,42,0,20,QRTR_LOCAL_NODE,p->port,
		QRTR_TYPE_RESUME_TX,0xffed,42,0,0};
	for(unsigned i=0;i<ARRAY_SIZE(packet);i++)packet[i]=htole32(packet[i]);
	p->retries++;
	return qrtr_endpoint_post(&p->ep,packet,sizeof(packet));
}

static const uint8_t*tlv(struct ath12k_peer*p,unsigned type,size_t*len){
	for(size_t at=7;p->size-at>=3;){
		size_t n=p->request[at+1]|p->request[at+2]<<8;
		if(n>p->size-at-3)return NULL;
		if(p->request[at]==type){*len=n;return p->request+at+3;}
		at+=n+3;
	}
	return NULL;
}

static size_t add_tlv(uint8_t*p,unsigned type,const void*data,size_t size){
	p[0]=type,p[1]=size,p[2]=size>>8;
	memcpy(p+3,data,size);
	return size+3;
}

static int peer_reply(struct ath12k_peer*p){
	uint8_t body[160]={2,4,0,0,0,0,0};
	size_t size=7,n;
	const uint8_t*v;
	unsigned id=p->id;
	int r;
	p->pending=false;
	if(id==p->reject)body[3]=1,body[5]=id==0x57?QMI_ERR_NOT_SUPPORTED_V01:1;
	if(id==0x57){uint8_t phys=1;size+=add_tlv(body+size,0x10,&phys,1);}
	if(id==0x34&&(!(v=tlv(p,0x13,&n))||n!=1||v[0]!=0x0e))return EBADMSG;
	if(id==0x24){
		uint32_t chip[]={htole32(1),htole32(1)},board=htole32(2),soc=htole32(3);
		uint64_t memory[]={htole64(0x1000000),htole64(0x100000),0,0,0,0,0,0};
		size+=add_tlv(body+size,0x10,chip,8);
		if(!p->board_missing)size+=add_tlv(body+size,0x11,&board,4);
		size+=add_tlv(body+size,0x12,&soc,4);
		size+=add_tlv(body+size,0x1c,memory,sizeof(memory));
	}
	if(id==0x25||id==0x44){
		unsigned data_type=id==0x25?0x13:0x12;
		v=tlv(p,data_type,&n);
		if(!v||n<2||(size_t)(v[0]|v[1]<<8)!=n-2)return EBADMSG;
		if(id==0x25){
			v=tlv(p,0x10,&n);
			if(!v||n!=4||get32(v)!=(p->board_missing?0xffU:2U))return EBADMSG;
			const uint8_t*type=tlv(p,0x15,&n);
			if(!type||n!=1)return EBADMSG;
			if(*type==4)p->regdb_chunks++;
			else{
				unsigned segment=p->bdf_chunks++;
				v=tlv(p,0x12,&n);
				if(!v||n!=4||get32(v)!=segment)return EBADMSG;
				v=tlv(p,0x11,&n);
				if(!v||n!=4||get32(v)!=(segment?856U:7000U))return EBADMSG;
			}
		}else p->traces++;
	}
	if(id==0x3c||id==0x5a){
		v=tlv(p,1,&n);
		if(!v||n!=8)return EBADMSG;
		uint64_t addr;memcpy(&addr,v,8);
		if(!le64toh(addr))return EBADMSG;
		v=tlv(p,2,&n);
		if(!v||n!=4||get32(v)!=(id==0x3c?32U:16U))return EBADMSG;
		p->images++;
	}
	if((r=peer_message(p,QMI_RESPONSE,id,body,size)))return r;
	if(id==p->reject)return 0;
	if(id==0x34){
		uint8_t mem[10]={1};
		put32(mem+1,4096),put32(mem+5,1);
		size=add_tlv(body,1,mem,sizeof(mem));
		return peer_message(p,QMI_INDICATION,0x35,body,size);
	}
	if(id==0x36)return peer_message(p,QMI_INDICATION,0x37,NULL,0);
	if(id==0x44&&!p->suppress_ready){
		uint32_t offset=htole32(0x1800);
		uint16_t length=htole16(32);
		uint64_t features=htole64(BIT(3));
		size=0;
		if(p->extended_ready){
			size+=add_tlv(body+size,0x10,&offset,sizeof(offset));
			size+=add_tlv(body+size,0x11,&length,sizeof(length));
			size+=add_tlv(body+size,0x12,&features,sizeof(features));
		}
		return peer_message(p,QMI_INDICATION,0x38,body,size);
	}
	return 0;
}

/* Encoded host-cap TLV 0x13 (nm_modem): its byte, -1 when omitted, -2 on error. */
static int host_cap_nm_modem(const struct ath12k_hw_params*hw){
	struct ath12k_qmi_host_cap req;
	struct ath12k_peer*p=zalloc(sizeof(*p));
	void*msg=NULL;
	size_t len=128,n;
	int value=-2;
	if(!p)return value;
	ath12k_qmi_host_cap_init(&req,hw);
	if(!qmi_encode_message(&msg,QMI_REQUEST,0x34,&len,1,ath12k_qmi_host_cap_ei,&req)&&len<=sizeof(p->request)){
		memcpy(p->request,msg,p->size=len);
		const uint8_t*v=tlv(p,0x13,&n);
		value=!v?-1:n==1?v[0]:-2;
	}
	free(msg),free(p);
	return value;
}

static int host_cap(void){
	/* Linux v7.3 ath12k_qmi_host_cap_send(): HOST_CSTATE|SLEEP_CLOCK|PCIE_GLOBAL_RESET. */
	const int linux_nm_modem=0x0e;
	struct ath12k_hw_params qcn9274;
	int r=0;
	CHECK(host_cap_nm_modem(ath12k_hw_params_find(0x17cb,0x1107,2))==linux_nm_modem);
	CHECK(host_cap_nm_modem(ath12k_hw_params_find(0x17cb,0x110e,2))==linux_nm_modem);
	/* QCN9274-style parameters (internal_sleep_clock=false) omit the TLV. */
	qcn9274=*ath12k_hw_params_find(0x17cb,0x1107,2);
	qcn9274.internal_sleep_clock=false;
	CHECK(host_cap_nm_modem(&qcn9274)==-1);
out:
	return r;
}

static int negotiation(unsigned reject,bool timeout,bool cnss,bool board_missing){
	struct ath12k_peer*p=zalloc(sizeof(*p));
	struct ath12k_qmi*q=zalloc(sizeof(*q));
	struct ath12k_hw_params hw=*ath12k_hw_params_find(0x17cb,0x110e,2);
	device dev={0};
	struct ath12k_fw files={.dev=&dev,.hw=&hw,.major=2,.cnss_dir="/ath12k-cnss-selftest"};
	uint32_t server[]={1,QRTR_TYPE_NEW_SERVER,0xffed,QRTR_PORT_CTRL,0,20,QRTR_LOCAL_NODE,QRTR_PORT_CTRL,
		QRTR_TYPE_NEW_SERVER,0x45,0x101,0xffed,42};
	int r=ENOMEM;
	bool registered=false;
	if(!p||!q)goto out;
	p->ep=(qrtr_endpoint){.xmit=peer_xmit,.priv=p};
	p->reject=reject,p->suppress_ready=timeout;
	p->board_missing=board_missing;
	p->extended_ready=cnss;
	hw.fw_dir="/ath12k-selftest";
	CHECK(!qrtr_endpoint_register(&p->ep,0xffed));
	registered=true;
	for(unsigned i=0;i<ARRAY_SIZE(server);i++)server[i]=htole32(server[i]);
	CHECK(!qrtr_endpoint_post(&p->ep,server,sizeof(server)));
	CHECK(!ath12k_qmi_init(q,&dev,&hw,0xffed));
	if(cnss){
		const firmware*amss=NULL;
		CHECK(!ath12k_fw_load(&files,ATH12K_FW_AMSS,0,0,&amss));
		bool correct=files.layout==ATH12K_FW_CNSS&&!memcmp(amss->data,"\177ELF",4);
		release_firmware(amss);
		CHECK(correct);
		q->firmware=&files;
	}
	q->identity=(struct ath12k_board_id){.vendor=0x17cb,.device=0x110e};
	for(unsigned i=0;i<80;i++){
		if(p->pending)CHECK(!peer_reply(p));
		if(q->txn.request){
			CHECK(!q->txn.sent&&!q->txn.complete);
			CHECK(!peer_resume(p));
		}
		r=ath12k_qmi_poll(q,timer_read_milliseconds());
		if(r&&r!=EAGAIN)break;
		if(q->state==ATH12K_QMI_FW_READY)break;
		if(timeout&&q->state==ATH12K_QMI_WAIT_READY){r=ath12k_qmi_poll(q,q->deadline);break;}
	}
	if(!reject&&!timeout&&q->state!=ATH12K_QMI_FW_READY)
		log_error("WLFW state %u error %d, last request 0x%x, chunks %u/%u images %u traces %u",
			q->state,r,p->id,p->regdb_chunks,p->bdf_chunks,p->images,p->traces);
	if(reject&&reject!=0x57)CHECK(r==EREMOTEIO&&q->state==ATH12K_QMI_FAILED&&!p->images);
	else if(timeout)CHECK(r==ETIMEDOUT&&q->state==ATH12K_QMI_FAILED);
	else CHECK(!r&&q->state==ATH12K_QMI_FW_READY&&p->bdf_chunks==2&&p->regdb_chunks==1&&p->images==2&&p->traces==1&&p->retries);
	CHECK(q->target.board==(board_missing?0xffU:2U));
	CHECK(q->target.dev_mem_valid&&q->target.dev_mem[0].start==0x1000000&&
		q->target.dev_mem[0].size==0x100000&&!q->target.dev_mem[3].size);
	if(cnss&&board_missing){
		uint8_t malformed[]={0x12,8,0,1};
		CHECK(!peer_message(p,QMI_INDICATION,0x38,malformed,sizeof(malformed)));
		CHECK(ath12k_qmi_poll(q,timer_read_milliseconds())==EMSGSIZE&&q->state==ATH12K_QMI_FAILED);
	}
	CHECK(q->mem[0].vaddr&&ath12k_qmi_deinit(q,false)==EBUSY&&q->handle);
	CHECK(!ath12k_qmi_deinit(q,true)&&!q->mem[0].vaddr&&!q->m3.vaddr&&!q->aux.vaddr);
	r=0;
out:
	if(q){int cleanup=ath12k_qmi_deinit(q,true);if(cleanup)return cleanup;}
	if(registered)qrtr_endpoint_unregister(&p->ep);
	free(q),free(p);
	return r;
}

static int firmware_rules(void){
	struct ath12k_hw_params hw=*ath12k_hw_params_find(0x17cb,0x110e,2);
	struct ath12k_fw files={.hw=&hw,.major=2,.cnss_dir="/ath12k-selftest"};
	const firmware*fw=NULL;
	char name[64];
	int r=0;
	CHECK(!ath12k_fw_name(ATH12K_FW_CNSS,ATH12K_FW_BDF,2,0,0xff,name,sizeof(name))&&!strcmp(name,"bdwlan.elf"));
	CHECK(!ath12k_fw_name(ATH12K_FW_CNSS,ATH12K_FW_BDF,2,0x10,2,name,sizeof(name))&&!strcmp(name,"bdwlang.e02"));
	CHECK(!ath12k_fw_name(ATH12K_FW_CNSS,ATH12K_FW_BDF,2,0,0x1234,name,sizeof(name))&&!strcmp(name,"bdwlan12.e34"));
	CHECK(ath12k_fw_name(ATH12K_FW_CNSS,ATH12K_FW_BDF,2,0,0x10000,name,sizeof(name))==ERANGE);
	CHECK(ath12k_fw_name(ATH12K_FW_CNSS,ATH12K_FW_AMSS,2,0,0,name,4)==ENAMETOOLONG);
	CHECK(!ath12k_fw_name(ATH12K_FW_CNSS,ATH12K_FW_M3,1,0,0,name,sizeof(name))&&!strcmp(name,"phy_ucode.elf"));
	hw.fw_dir="/ath12k-selftest";
	CHECK(!ath12k_fw_load(&files,ATH12K_FW_AMSS,0,0,&fw)&&files.layout==ATH12K_FW_LINUX);
	release_firmware(fw),fw=NULL;
	files.layout=ATH12K_FW_CNSS;
	CHECK(ath12k_fw_load(&files,ATH12K_FW_M3,0,0,&fw)==ENOENT&&!fw);
	r=0;
out:
	release_firmware(fw);
	return r;
}

static int ath12k_selftest(void){
	static struct ath12k_pci ar;
	ar=(struct ath12k_pci){.hw=ath12k_hw_params_find(0x17cb,0x110e,2),.bar_size=1U<<20};
	uint8_t data[80]={0},body[40]={0},smbios[]={0xf8,9,0,0,0,0,0,0,1,'B','D','F','_','t','e','s','t',0,0};
	const uint8_t*out_data;
	size_t n,len;
	char variant[33];
	uint32_t value;
	unsigned base,count;
	int r=ENOMEM;
	ar.bar=zalloc(ar.bar_size);
	if(!ar.bar)return r;
	spinlock_init(&ar.window_lock);
	CHECK(!ath12k_pci_write32(&ar,0x1b00000,0x1234));
	memcpy(&value,ar.bar+0x3278,4);
	CHECK(value==(BIT(30)|(0x1b00000>>19))&&!ath12k_pci_read32(&ar,0x1b00000,&value)&&value==0x1234);
	ar.hw=ath12k_hw_params_find(0x17cb,0x1107,2);
	CHECK(!ath12k_pci_write32(&ar,0x1b00000,0x5678));
	memcpy(&value,ar.bar+0x310c,4);
	CHECK(value==(BIT(30)|(0x1b00000>>19))&&!ath12k_pci_read32(&ar,0x1b00000,&value)&&value==0x5678);
	CHECK(ath12k_pci_read32(&ar,3,&value)==EINVAL&&ath12k_pci_read32(&ar,0x2000000,&value)==EINVAL);
	put32(ar.bar+0x48,UINT32_MAX);
	CHECK(ath12k_pci_read32(&ar,0x48,&value)==ENODEV&&ar.mmio_error==ENODEV&&
		ar.error_offset==0x48&&ar.error_value==UINT32_MAX);
	put32(ar.bar+0x28,UINT32_MAX);
	CHECK(ath12k_pci_read32(&ar,0x28,&value)==ENODEV&&ar.error_offset==0x48);
	CHECK(!ath12k_pci_msi_user(16,"CE",&base,&count)&&base==3&&count==5);
	CHECK(!ath12k_pci_msi_user(16,"DP",&base,&count)&&base==8&&count==8);
	CHECK(!ath12k_pci_msi_user(1,"MHI",&base,&count)&&!base&&count==1);
	CHECK(ath12k_pci_msi_user(3,"MHI",&base,&count)==EINVAL);
	CHECK(!ath12k_board_smbios(smbios,sizeof(smbios),variant,sizeof(variant))&&!strcmp(variant,"test"));
	CHECK(ath12k_board_smbios(smbios,sizeof(smbios)-1,variant,sizeof(variant))==EBADMSG);
	CHECK(!board_identity());
	memcpy(data,"QCA-ATH12K-BOARD",17);
	n=ie(body,0,"key",3);n+=ie(body+n,0,"alias",5);n+=ie(body+n,1,"data",4);
	len=20+ie(data+20,0,body,n);
	CHECK(!ath12k_board_parse(data,len,"key",0,&out_data,&n)&&n==4&&!memcmp(out_data,"data",4));
	CHECK(!ath12k_board_parse(data,len,"alias",0,&out_data,&n)&&n==4&&!memcmp(out_data,"data",4));
	CHECK(ath12k_board_parse(data,len,"other",0,&out_data,&n)==ENOENT);
	CHECK(ath12k_board_parse(data,len-1,"key",0,&out_data,&n)==EBADMSG);
	put32(data+24,UINT32_MAX);
	CHECK(ath12k_board_parse(data,len,"key",0,&out_data,&n)==EBADMSG);
	n=ie(body,0,"key",3);
	len=20+ie(data+20,0,body,n);
	n=ie(body,0,"other",5);n+=ie(body+n,1,"data",4);
	len+=ie(data+len,0,body,n);
	CHECK(ath12k_board_parse(data,len,"key",0,&out_data,&n)==ENOENT);
	CHECK(!fixtures());
	CHECK(!firmware_rules());
	CHECK(!host_cap());
	CHECK(!negotiation(0,false,false,false));
	CHECK(!negotiation(0x57,false,false,false));
	CHECK(!negotiation(0x25,false,false,false));
	CHECK(!negotiation(0,true,false,false));
	CHECK(!negotiation(0,false,true,false));
	CHECK(!negotiation(0,false,true,true));
	log_info("ath12k self-test: %u checks passed",checks);
	r=0;
out:
	free(ar.bar);
	return r;
}

REGISTER_DRIVER_SELFTEST(ath12k,"ath12k","ath12k PCI and WLFW startup",ath12k_selftest,SELFTEST_DEFAULT);
