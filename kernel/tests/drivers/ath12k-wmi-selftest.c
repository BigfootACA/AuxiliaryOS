/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#define TAG "ath12k-wmi-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<endian.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/net/wireless/ath/ath12k/wmi.h"
#include"../../drivers/net/wireless/ath/ath12k/wmi-control.h"
#include"../../drivers/net/wireless/ath/ath12k/dp.h"

static uint32_t word(const void*buffer,size_t offset){
	uint32_t value;
	memcpy(&value,buffer+offset,4);
	return le32toh(value);
}

static size_t tlv(uint32_t*buffer,size_t offset,unsigned tag,const void*data,size_t length){
	uint32_t word;
	buffer[offset++]=htole32((tag<<16)|length);
	for(size_t i=0;i<length;i+=4){
		memcpy(&word,data+i,4);
		buffer[offset++]=htole32(word);
	}
	return offset;
}

static size_t array(uint32_t*buffer,size_t offset,const void*data,size_t length){
	buffer[offset++]=htole32((ATH12K_WMI_ARRAY_STRUCT<<16)|length);
	memcpy(buffer+offset,data,length);
	return offset+length/4;
}

static int wmi_selftest(void){
	struct ath12k_wmi_caps*caps=zalloc(sizeof(*caps));
	struct ath12k_wmi_service service={.version=0x12345678,.rf_chains=2};
	struct ath12k_wmi_ext extended={0};
	struct ath12k_wmi_ext2 extended2={.reg_db=0x1234,.target_flags=1};
	struct ath12k_wmi_mode mode={.id=1,.phys=1,.config=1};
	struct ath12k_wmi_mac_phy mac={.mode=1,.pdev=0,.phy=0,.bands=3,.tx2g=3,.rx2g=3,
		.tx5g=3,.rx5g=3,.low2g=2412,.high2g=2484,.low5g=5180,.high5g=7115};
	struct ath12k_wmi_reg_phy reg={.phy=0,.low2g=2412,.high2g=2484,.low5g=5180,.high5g=7115};
	static uint32_t packet[512],nested[256];
	uint32_t bitmap[32]={0},available[]={128,0,0,BIT(28),0},soc[]={2,0},ready[15]={0};
	uint8_t command[512];
	size_t end,n,length;
	unsigned checks=0,selected;
	int r=ENOMEM;
	if(!caps)return r;
	#define check(_expr) do{checks++;if(!(_expr)){log_error("line %u: %s",__LINE__,#_expr);r=EIO;goto out;}}while(0)
	check(!ath12k_wmi_capabilities_ready(caps));
	packet[0]=htole32(ATH12K_WMI_SERVICE_READY);
	check(ath12k_wmi_event(caps,packet,3)==EBADMSG);
	check(ath12k_wmi_event(caps,packet,4)==EBADMSG);
	packet[0]=htole32(ATH12K_WMI_SERVICE_AVAILABLE);
	end=tlv(packet,1,ATH12K_WMI_TAG_SERVICE_AVAILABLE,available,sizeof(available));
	check(ath12k_wmi_event(caps,packet,end*4-1)==EBADMSG);
	check(!ath12k_wmi_event(caps,packet,end*4));
	check(ath12k_wmi_service_supported(caps,220)&&!ath12k_wmi_service_supported(caps,512));
	available[0]=511;
	end=tlv(packet,1,ATH12K_WMI_TAG_SERVICE_AVAILABLE,available,sizeof(available));
	check(ath12k_wmi_event(caps,packet,end*4)==ENOTSUP);
	packet[0]=htole32(ATH12K_WMI_SERVICE_READY);
	bitmap[4]=BIT(1);
	end=tlv(packet,1,ATH12K_WMI_TAG_SERVICE,&service,sizeof(service));
	end=tlv(packet,end,ATH12K_WMI_ARRAY_U32,bitmap,sizeof(bitmap));
	check(!ath12k_wmi_event(caps,packet,end*4)&&caps->service_seen);
	check(caps->service.version==service.version&&caps->service.rf_chains==2);
	check(!caps->service.max_macs&&!caps->service.max_scan);
	check(ath12k_wmi_service_supported(caps,17)&&!ath12k_wmi_service_supported(caps,16));
	check(ath12k_wmi_service_supported(caps,220));
	check(!ath12k_wmi_capabilities_ready(caps));
	check(ath12k_wmi_event(caps,packet,end*4)==EPROTO);
	packet[0]=htole32(ATH12K_WMI_SERVICE_EXT2);
	end=tlv(packet,1,ATH12K_WMI_TAG_SERVICE_EXT2,&extended2,sizeof(extended2));
	check(ath12k_wmi_event(caps,packet,end*4)==EPROTO);
	packet[0]=htole32(ATH12K_WMI_SERVICE_EXT);
	end=tlv(packet,1,ATH12K_WMI_TAG_SERVICE_EXT,&extended,sizeof(extended));
	end=tlv(packet,end,ATH12K_WMI_TAG_SOC_MODES,soc,sizeof(soc));
	n=tlv(nested,0,ATH12K_WMI_TAG_MODE,&mode,sizeof(mode));
	mode.id=0x1234;
	n=tlv(nested,n,ATH12K_WMI_TAG_MODE,&mode,sizeof(mode));
	end=array(packet,end,nested,n*4);
	n=tlv(nested,0,ATH12K_WMI_TAG_MAC_PHY,&mac,sizeof(mac));
	mac.mode=0x1234;
	n=tlv(nested,n,ATH12K_WMI_TAG_MAC_PHY,&mac,sizeof(mac));
	end=array(packet,end,nested,n*4);
	soc[0]=1;
	end=tlv(packet,end,ATH12K_WMI_TAG_SOC_PHYS,soc,4);
	n=tlv(nested,0,ATH12K_WMI_TAG_REG_PHY,&reg,sizeof(reg));
	end=array(packet,end,nested,n*4);
	check(!ath12k_wmi_event(caps,packet,end*4)&&caps->extended);
	check(caps->num_modes==2&&caps->num_mac==2&&caps->num_reg==1&&caps->num_phys==1);
	check(caps->modes[1].id==0x1234&&caps->mac[1].mode==0x1234);
	check(caps->mac[0].high5g==7115&&caps->reg[0].low5g==5180);
	check(!caps->mac[0].pdev);
	check(!ath12k_wmi_capabilities_ready(caps));
	check(ath12k_wmi_event(caps,packet,end*4)==EPROTO);
	packet[0]=htole32(ATH12K_WMI_SERVICE_EXT2);
	end=tlv(packet,1,ATH12K_WMI_TAG_SERVICE_EXT2,&extended2,sizeof(extended2));
	check(!ath12k_wmi_event(caps,packet,end*4)&&caps->extended2);
	check(caps->reg_db==0x1234&&caps->target_flags==1);
	check(ath12k_wmi_capabilities_ready(caps));
	check(!ath12k_wmi_init_command(&ath12k_dp_wcn7850,caps,command,sizeof(command),&length)&&length==332);
	check(word(command,0)==1&&word(command,4)==((74U<<16)|28));
	check(!word(command,8)&&!word(command,32));
	check(word(command,36)==((75U<<16)|288)&&word(command,328)==(ATH12K_WMI_ARRAY_STRUCT<<16));
	check(word(command,40)==4&&word(command,44)==16&&word(command,60)==32);
	check(word(command,68)==3&&word(command,72)==3&&word(command,92)==1);
	check(word(command,212)==(BIT(5)|BIT(18))&&word(command,264)==1);
	check(word(command,308)==(BIT(9)|BIT(18)|BIT(4))&&!word(command,312));
	memset(command,0xa5,sizeof(command));
	check(ath12k_wmi_init_command(&ath12k_dp_wcn7850,caps,command,331,&length)==EMSGSIZE&&
		!length&&command[0]==0xa5);
	packet[0]=htole32(ATH12K_WMI_SERVICE_AVAILABLE);
	available[0]=256,available[1]=BIT(25),available[2]=available[3]=0,available[4]=BIT(13);
	end=tlv(packet,1,ATH12K_WMI_TAG_SERVICE_AVAILABLE,available,sizeof(available));
	check(!ath12k_wmi_event(caps,packet,end*4));
	caps->target_flags=2;
	check(!ath12k_wmi_init_command(&ath12k_dp_wcn7860,caps,command,sizeof(command),&length));
	check(word(command,308)==(BIT(9)|BIT(18)|BIT(4))&&word(command,312)==BIT(4));
	caps->service.rf_chains=0;
	check(ath12k_wmi_init_command(&ath12k_dp_wcn7850,caps,command,sizeof(command),&length)==EINVAL);
	caps->service.rf_chains=2;
	packet[0]=htole32(ATH12K_WMI_READY);
	ready[6]=0x33221102,ready[7]=0x5544,ready[8]=1;
	end=tlv(packet,1,ATH12K_WMI_TAG_READY,ready,sizeof(ready));
	check(ath12k_wmi_event(caps,packet,end*4)==EREMOTEIO&&!caps->ready);
	ready[8]=0,ready[6]|=1;
	end=tlv(packet,1,ATH12K_WMI_TAG_READY,ready,sizeof(ready));
	check(ath12k_wmi_event(caps,packet,end*4)==EBADMSG&&!caps->ready);
	ready[6]&=~1U;
	end=tlv(packet,1,ATH12K_WMI_TAG_READY,ready,sizeof(ready));
	check(!ath12k_wmi_event(caps,packet,end*4)&&caps->ready);
	check(!memcmp(caps->address,(uint8_t[]){2,0x11,0x22,0x33,0x44,0x55},6));
	check(!ath12k_wmi_dbs_command(caps,command,sizeof(command),&length)&&length==20);
	check(word(command,0)==0x401e&&word(command,4)==((515U<<16)|12));
	check(!word(command,8)&&word(command,12)==1&&!word(command,16));
	check(ath12k_wmi_dbs_command(caps,command,19,&length)==EMSGSIZE&&!length);
	caps->modes[0].phys=3;
	check(ath12k_wmi_dbs_command(caps,command,sizeof(command),&length)==EBADMSG);
	caps->modes[0].phys=0;
	check(ath12k_wmi_dbs_command(caps,command,sizeof(command),&length)==ENOTSUP);
	caps->modes[0].phys=1;
	caps->modes[0].id=caps->mac[0].mode=5;
	check(!ath12k_wmi_select_mode(caps,&selected)&&selected==5);
	check(!ath12k_wmi_dbs_command(caps,command,sizeof(command),&length)&&word(command,12)==1);
	caps->modes[1].id=caps->mac[1].mode=1;
	check(!ath12k_wmi_select_mode(caps,&selected)&&selected==1);
	caps->modes[1].id=caps->mac[1].mode=4;
	check(!ath12k_wmi_select_mode(caps,&selected)&&selected==4);
	caps->modes[1].id=caps->mac[1].mode=0x1234;
	caps->ready=false;
	check(ath12k_wmi_dbs_command(caps,command,sizeof(command),&length)==ENOTCONN);
	caps->ready=true;
	check(ath12k_wmi_event(caps,packet,end*4)==EPROTO);
	memset(caps,0,sizeof(*caps));
	packet[0]=htole32(ATH12K_WMI_SERVICE_READY);
	service.mem_requests=1;
	end=tlv(packet,1,ATH12K_WMI_TAG_SERVICE,&service,sizeof(service));
	check(ath12k_wmi_event(caps,packet,end*4)==ENOTSUP&&!caps->service_seen);
	static struct ath12k_wmi_command control;
	static const uint8_t address[]={2,1,2,3,4,5};
	struct ath12k_wmi_channel channel={.frequency=5180,.power=20};
	struct ath12k_wmi_mgmt_rx frame;
	uint32_t freqs[]={2412,5180},header[17]={36,42,6000,0,28};
	uint32_t body[7]={0x80,0,0,0,0,0,0};
	const void*value;
	check(!ath12k_wmi_vdev_create(&control,3,1,2,address)&&control.length==88);
	check(word(control.data,0)==0x5001&&word(control.data,4)==((86U<<16)|44));
	check(word(control.data,8)==3&&word(control.data,12)==2);
	check(!memcmp(control.data+20,address,6)&&!word(control.data,28+16));
	check(word(control.data,28)==2&&word(control.data,32)==1&&word(control.data,48)==255);
	check(word(control.data,52)==((18U<<16)|32)&&word(control.data,56)==((411U<<16)|12));
	check(!word(control.data,60)&&word(control.data,64)==2&&word(control.data,76)==1);
	check(ath12k_wmi_vdev_create(&control,3,1,0,address)==EINVAL);
	check(ath12k_wmi_vdev_create(&control,3,1,2,(uint8_t[6]){1})==EINVAL);
	check(!ath12k_wmi_vdev_start(&control,3,&channel,2,false)&&control.length==152);
	check(word(control.data,0)==0x5003&&word(control.data,4)==((88U<<16)|112));
	check(word(control.data,16)==100&&word(control.data,20)==1);
	check(word(control.data,80)==2&&word(control.data,84)==2&&word(control.data,104)==1);
	check(word(control.data,120)==((80U<<16)|24)&&word(control.data,124)==5180);
	check(word(control.data,128)==5180&&!word(control.data,136));
	check(word(control.data,140)==0x141400&&word(control.data,144)==0x1400);
	check(word(control.data,148)==(18U<<16));
	check(!ath12k_wmi_vdev_start(&control,3,&channel,2,true)&&word(control.data,0)==0x5004);
	channel.frequency=1234;
	check(ath12k_wmi_vdev_start(&control,3,&channel,2,false)==EINVAL);
	channel.frequency=5180,channel.passive=true;
	check(!ath12k_wmi_scan_channels(&control,1,&channel,1)&&control.length==52);
	check(word(control.data,4)==((79U<<16)|12)&&word(control.data,16)==1);
	check(word(control.data,20)==((18U<<16)|28)&&word(control.data,40)==BIT(7));
	check(!ath12k_wmi_scan_start(&control,3,0xa002,freqs,2,NULL,0,true)&&control.length==196);
	check(word(control.data,4)==((77U<<16)|156)&&word(control.data,8)==0xa002);
	check(word(control.data,12)==0xa001&&word(control.data,72)==2);
	check(word(control.data,164)==((16U<<16)|8)&&word(control.data,172)==5180);
	check(word(control.data,176)==(19U<<16)&&word(control.data,180)==((19U<<16)|8));
	check(!memcmp(control.data+184,(uint8_t[6]){255,255,255,255,255,255},6));
	check(!ath12k_wmi_scan_start(&control,3,0xa002,freqs,2,"example",7,false)&&control.length==232);
	check(word(control.data,64)&1);
	check(word(control.data,176)==((19U<<16)|36)&&word(control.data,180)==7);
	check(!memcmp(control.data+184,"example",7));
	check(ath12k_wmi_scan_start(&control,3,0xa002,freqs,65,NULL,0,true)==EINVAL);
	check(ath12k_wmi_scan_start(&control,3,0xa002,freqs,2,"",33,true)==EINVAL);
	check(!ath12k_wmi_mgmt_send(&control,3,0xabcde,5180,0x1234567800ULL,packet,100));
	check(control.length==108&&word(control.data,0)==0x7008);
	check(word(control.data,4)==((422U<<16)|32)&&word(control.data,12)==0xabcde);
	check(word(control.data,20)==0x34567800&&word(control.data,24)==0x12);
	check(word(control.data,28)==100&&word(control.data,32)==64);
	check(word(control.data,40)==((17U<<16)|64)&&!memcmp(control.data+44,packet,64));
	check(ath12k_wmi_mgmt_send(&control,3,1,5180,1ULL<<40,packet,100)==EINVAL);
	packet[0]=htole32(0x7001);
	end=tlv(packet,1,ATH12K_WMI_TAG_MGMT_RX,header,sizeof(header));
	end=tlv(packet,end,ATH12K_WMI_ARRAY_BYTES,body,sizeof(body));
	check(!ath12k_wmi_mgmt_decode(packet,end*4,&frame));
	check(frame.length==28&&frame.frequency==5180&&frame.signal==-53&&!frame.pdev);
	check(!memcmp(frame.data,body,sizeof(body)));
	check(ath12k_wmi_mgmt_decode(packet,end*4-1,&frame)==EBADMSG&&!frame.data);
	packet[6]=htole32(29);
	check(ath12k_wmi_mgmt_decode(packet,end*4,&frame)==EBADMSG);
	packet[6]=htole32(28),packet[7]=htole32(1);
	check(ath12k_wmi_mgmt_decode(packet,end*4,&frame)==EBADMSG);
	packet[7]=0;
	end=tlv(packet,end,ATH12K_WMI_TAG_MGMT_RX,header,sizeof(header));
	check(ath12k_wmi_find(packet,end*4,ATH12K_WMI_TAG_MGMT_RX,&value,&length)==EBADMSG&&!value);
	check(ath12k_wmi_command(&control,1,32,header,1000)==EMSGSIZE&&!control.length);
	log_info("ath12k WMI self-test: %u checks passed",checks);
	r=0;
out:
	free(caps);
	#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(ath12k_wmi,"ath12k-wmi","ath12k WMI capabilities and event bounds",wmi_selftest,SELFTEST_DEFAULT);
