/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#define TAG "ath12k-wmi-test"
#include"../../drivers/net/wireless/ath/ath12k/wmi-stats.h"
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
#include"../../drivers/net/wireless/ath/ath12k/radio.h"
#include<kernel/net/cfg80211.h>
#include"../../network/mac80211/ieee80211_i.h"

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
	/* flags2: peer metadata 1 (target flags), next-DTIM count, AST indication off. */
	check(word(command,308)==(BIT(18)|BIT(9)|(1U<<4))&&!word(command,312));
	memset(command,0xa5,sizeof(command));
	check(ath12k_wmi_init_command(&ath12k_dp_wcn7850,caps,command,331,&length)==EMSGSIZE&&
		!length&&command[0]==0xa5);
	packet[0]=htole32(ATH12K_WMI_SERVICE_AVAILABLE);
	available[0]=128,available[1]=available[2]=available[3]=available[4]=0;
	end=tlv(packet,1,ATH12K_WMI_TAG_SERVICE_AVAILABLE,available,sizeof(available));
	uint32_t extension[9]={BIT(25),0,0,BIT(13)};
	n=end;
	end=tlv(packet,end,ATH12K_WMI_ARRAY_U32,extension,16);
	check(end*4==48&&!ath12k_wmi_event(caps,packet,end*4));
	check(ath12k_wmi_service_supported(caps,281)&&ath12k_wmi_service_supported(caps,365));
	length=tlv(packet,end,ATH12K_WMI_ARRAY_U32,extension,16);
	check(ath12k_wmi_event(caps,packet,length*4)==EBADMSG);
	length=tlv(packet,n,ATH12K_WMI_ARRAY_U32,extension,12);
	check(ath12k_wmi_event(caps,packet,length*4)==EBADMSG);
	length=tlv(packet,n,ATH12K_WMI_ARRAY_U32,extension,sizeof(extension));
	check(ath12k_wmi_event(caps,packet,length*4)==E2BIG);
	length=tlv(packet,n,ATH12K_WMI_ARRAY_U32,extension,16);
	packet[n]=htole32((ATH12K_WMI_ARRAY_U32<<16)|15);
	check(ath12k_wmi_event(caps,packet,length*4)==EBADMSG);
	caps->target_flags=2;
	check(!ath12k_wmi_init_command(&ath12k_dp_wcn7860,caps,command,sizeof(command),&length));
	/* Service 365 (V1A/V1B support) selects peer metadata V1A whatever the target flags. */
	check(word(command,308)==(BIT(18)|BIT(9)|(2U<<4))&&word(command,312)==BIT(4));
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
	struct ath12k_wmi_radio_caps radio;
	caps->modes[0].phys=3,caps->num_reg=2;
	caps->mac[0].pdev=1,caps->mac[0].lmac=0,caps->mac[0].low5g=5500;
	caps->mac[1]=(struct ath12k_wmi_mac_phy){.mode=5,.pdev=2,.phy=1,.lmac=1,
		.bands=2,.low5g=5170,.high5g=7125};
	caps->reg[0].low5g=4900,caps->reg[0].high5g=7125;
	caps->reg[1]=(struct ath12k_wmi_reg_phy){.phy=1,.low5g=5170,.high5g=7125};
	check(!ath12k_wmi_select_radio(caps,true,&radio));
	check(!radio.pdev&&!radio.phy&&!radio.lmac&&radio.bands==3);
	check(!radio.phy2g&&radio.phy5g==1&&radio.low5g==5170&&radio.high5g==7125);
	check(radio.low2g==2412&&radio.high2g==2484);
	check(!ath12k_wmi_select_radio(caps,false,&radio)&&radio.pdev==1&&
		!radio.phy5g&&radio.low5g==4900);
	caps->num_reg=1;
	check(ath12k_wmi_select_radio(caps,true,&radio)==EBADMSG);
	caps->num_reg=2,caps->reg[1].phy=0;
	check(ath12k_wmi_select_radio(caps,true,&radio)==EBADMSG);
	caps->reg[1].phy=1,caps->reg[1].high5g=5000;
	check(ath12k_wmi_select_radio(caps,true,&radio)==EBADMSG);
	caps->reg[1].high5g=0;
	check(ath12k_wmi_select_radio(caps,true,&radio)==EBADMSG);
	caps->reg[1].low5g=0;
	check(!ath12k_wmi_select_radio(caps,true,&radio)&&!radio.low5g&&!radio.high5g);
	caps->reg[1].low5g=5170,caps->reg[1].high5g=7125;
	caps->mac[0].bands=1,caps->mac[1].bands=2;
	check(!ath12k_wmi_select_radio(caps,true,&radio)&&radio.bands==3&&radio.low5g==5170);
	caps->mac[1].mode=0x1234;
	check(ath12k_wmi_select_radio(caps,true,&radio)==EBADMSG);
	caps->mac[1].mode=5;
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
	check(!ath12k_wmi_set_country(&control,0,(const uint8_t*)"US")&&control.length==16);
	check(word(control.data,0)==0x3a001&&word(control.data,4)==((607U<<16)|8));
	check(!word(control.data,8)&&word(control.data,12)==0x5355);
	check(!ath12k_wmi_set_country(&control,0,(const uint8_t*)"00")&&word(control.data,12)==0x3030);
	check(ath12k_wmi_set_country(&control,4,(const uint8_t*)"US")==EINVAL&&!control.length);
	check(ath12k_wmi_set_country(&control,0,(const uint8_t*)"na")==EINVAL&&!control.length);
	check(ath12k_wmi_set_country(&control,0,NULL)==EINVAL&&!control.length);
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
	check(!ath12k_wmi_vdev_encap(&control,3,false,ATH12K_TX_NATIVE)&&control.length==20);
	check(word(control.data,12)==48&&word(control.data,16)==1);
	check(!ath12k_wmi_vdev_encap(&control,3,true,ATH12K_TX_NATIVE));
	check(word(control.data,12)==91&&word(control.data,16)==1);
	check(ath12k_wmi_vdev_encap(&control,3,false,3)==EINVAL);
	uint8_t test_key[16]={1,2,3,4};
	check(!ath12k_wmi_install_key(&control,3,address,0,true,4,test_key,16,0x060504030201ULL));
	check(control.length==128&&word(control.data,0)==0x5009&&word(control.data,4)==((96U<<16)|100));
	check(word(control.data,8)==3&&!memcmp(control.data+12,address,6)&&!word(control.data,20));
	check(!word(control.data,24)&&word(control.data,28)==4&&word(control.data,32)==0x04030201&&word(control.data,36)==0x605);
	check(word(control.data,88)==16&&word(control.data,108)==((ATH12K_WMI_ARRAY_BYTES<<16)|16));
	check(!memcmp(control.data+112,test_key,16)&&!word(control.data,104));
	check(!ath12k_wmi_install_key(&control,3,address,2,false,4,test_key,16,9));
	check(word(control.data,20)==2&&word(control.data,24)==1&&word(control.data,32)==9);
	check(!word(control.data,92)&&!word(control.data,96));
	uint8_t tkip_key[32]={5,6,7,8};
	check(!ath12k_wmi_install_key(&control,3,address,1,false,2,tkip_key,32,7)&&control.length==144);
	check(word(control.data,28)==2&&word(control.data,88)==32&&word(control.data,92)==8&&word(control.data,96)==8);
	check(word(control.data,108)==((ATH12K_WMI_ARRAY_BYTES<<16)|32)&&!memcmp(control.data+112,tkip_key,32));
	check(ath12k_wmi_install_key(&control,3,address,0,true,2,tkip_key,32,0)==EINVAL);
	check(ath12k_wmi_install_key(&control,3,address,1,false,2,tkip_key,16,0)==EINVAL);
	check(ath12k_wmi_install_key(&control,3,address,1,false,4,tkip_key,32,0)==EINVAL);
	check(!ath12k_wmi_install_key(&control,3,address,0,true,0,NULL,0,0)&&control.length==112);
	check(!word(control.data,28)&&!word(control.data,88)&&word(control.data,108)==(ATH12K_WMI_ARRAY_BYTES<<16));
	check(ath12k_wmi_install_key(&control,3,address,1,true,4,test_key,16,0)==EINVAL&&!control.length);
	check(ath12k_wmi_install_key(&control,3,address,0,true,4,test_key,15,0)==EINVAL);
	check(ath12k_wmi_install_key(&control,3,address,0,true,4,test_key,16,1ULL<<48)==EINVAL);
	check(!ath12k_wmi_peer_authorize(&control,3,address,true)&&control.length==28);
	check(word(control.data,0)==0x6004&&word(control.data,4)==((100U<<16)|20));
	check(word(control.data,8)==3&&!memcmp(control.data+12,address,6));
	check(word(control.data,20)==3&&word(control.data,24)==1);
	check(!ath12k_wmi_peer_authorize(&control,3,address,false)&&!word(control.data,24));
	check(ath12k_wmi_peer_authorize(&control,256,address,true)==EINVAL&&!control.length);
	check(ath12k_wmi_peer_authorize(&control,0,(uint8_t[6]){1},true)==EINVAL&&!control.length);
	check(!ath12k_wmi_peer_routing(&control,3,address)&&control.length==28);
	check(word(control.data,20)==19&&word(control.data,24)==3);
	for(unsigned tid=0;tid<17;tid++){
		check(!ath12k_wmi_peer_reorder(&control,3,address,tid,0x1234567800ULL)&&control.length==44);
		check(word(control.data,0)==0x6013&&word(control.data,4)==((549U<<16)|36));
		check(word(control.data,8)==3&&!memcmp(control.data+12,address,6));
		check(word(control.data,20)==tid&&word(control.data,24)==0x34567800&&word(control.data,28)==0x12);
		check(word(control.data,32)==tid&&word(control.data,36)==1&&word(control.data,40)==1);
	}
	check(ath12k_wmi_peer_reorder(&control,0,address,17,0x1000)==EINVAL&&!control.length);
	check(ath12k_wmi_peer_reorder(&control,0,address,0,0x1001)==EINVAL&&!control.length);
	check(ath12k_wmi_peer_reorder(&control,0,address,0,1ULL<<40)==EINVAL&&!control.length);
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
	check(word(control.data,20)==((18U<<16)|24)&&word(control.data,40)==(BIT(7)|BIT(17)));
	check(word(control.data,44)==0x282800&&word(control.data,48)==0x2800&&control.length==52);
	channel.frequency=5260,channel.passive=false,channel.radar=true;
	check(!ath12k_wmi_scan_channels(&control,1,&channel,1)&&
		word(control.data,40)==(BIT(7)|BIT(10)|BIT(17)));
	channel.frequency=2437,channel.power=30,channel.radar=false;
	check(!ath12k_wmi_scan_channels(&control,1,&channel,1)&&
		word(control.data,40)==(1|BIT(17))&&word(control.data,44)==0x3c3c00&&
		word(control.data,48)==0x3c00);
	check(!ath12k_wmi_vdev_start(&control,3,&channel,2,false)&&
		word(control.data,140)==0x1e1e00&&word(control.data,144)==0x1e00);
	check(!ath12k_wmi_scan_start(&control,3,0xa002,freqs,2,NULL,0,true)&&control.length==232);
	check(word(control.data,4)==((77U<<16)|156)&&word(control.data,8)==0xa002);
	check(word(control.data,12)==0xa001&&word(control.data,72)==2);
	check(word(control.data,164)==((16U<<16)|8)&&word(control.data,172)==5180);
	check(word(control.data,24)==0x1f&&word(control.data,28)==50&&word(control.data,32)==150);
	check(!word(control.data,44)&&!word(control.data,48)&&!word(control.data,52));
	check(word(control.data,64)==BIT(4)&&word(control.data,80)==1&&!word(control.data,88));
	check(!word(control.data,148)&&word(control.data,152)==70&&word(control.data,156)==70);
	check(word(control.data,176)==((19U<<16)|36)&&!word(control.data,180));
	check(word(control.data,216)==((19U<<16)|8));
	check(!memcmp(control.data+220,(uint8_t[6]){255,255,255,255,255,255},6));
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
	static struct ath12k_wmi_reg_domain domain;
	static uint32_t regulatory[78]={0,0,0x5355};
	uint32_t rule[]={2402|(2482U<<16),40|(20U<<16),0,0};
	regulatory[12]=regulatory[13]=1;
	packet[0]=htole32(0x3a003);
	end=tlv(packet,1,0x3aa,regulatory,sizeof(regulatory));
	n=tlv(nested,0,0x3a9,rule,sizeof(rule));
	rule[0]=5170|(5250U<<16),rule[1]=80|(23U<<16),rule[2]=BIT(1);
	n=tlv(nested,n,0x3a9,rule,sizeof(rule));
	end=array(packet,end,nested,n*4);
	check(!ath12k_wmi_reg_decode(packet,end*4,&domain)&&domain.valid&&domain.count==2);
	check(!domain.phy&&!memcmp(domain.country,"US",2));
	check(domain.rules[0].low==2402&&domain.rules[0].high==2482&&domain.rules[0].power==20);
	check(domain.rules[1].bandwidth==80&&domain.rules[1].power==23&&domain.rules[1].flags==BIT(1));
	packet[2]=htole32(3);
	check(!ath12k_wmi_reg_decode(packet,end*4,&domain)&&!domain.valid&&domain.status==3&&!domain.count);
	packet[2]=htole32(6);
	check(ath12k_wmi_reg_decode(packet,end*4,&domain)==EBADMSG&&!domain.valid);
	packet[2]=0;
	static uint32_t holes[64];
	uint32_t hole_rule[]={2402|(2482U<<16),40|(20U<<16),0,0};
	unsigned h=tlv(holes,0,0x3a9,hole_rule,sizeof(hole_rule));
	hole_rule[0]=5170|(5250U<<16),hole_rule[1]=80|(23U<<16);
	h=tlv(holes,h,0x3a9,hole_rule,sizeof(hole_rule));
	hole_rule[0]=5925|(6425U<<16),hole_rule[1]=320|(30U<<16);
	h=tlv(holes,h,0x3a9,hole_rule,sizeof(hole_rule));
	memset(hole_rule,0,sizeof(hole_rule));
	h=tlv(holes,h,0x3a9,hole_rule,sizeof(hole_rule));
	regulatory[63]=2;
	end=tlv(packet,1,0x3aa,regulatory,sizeof(regulatory));
	end=array(packet,end,holes,h*4);
	check(!ath12k_wmi_reg_decode(packet,end*4,&domain)&&domain.valid&&domain.count==2);
	check(domain.rules[1].low==5170&&domain.rules[1].high==5250);
	/* Only a whole zero rule is an empty slot: power, flags or PSD alone make it a rule, and a bad one. */
	static const uint32_t partly_zero[][2]={{1,30U<<16},{2,BIT(1)},{3,0x50001}};
	for(unsigned i=0;i<ARRAY_SIZE(partly_zero);i++){
		holes[16+partly_zero[i][0]]=htole32(partly_zero[i][1]);
		end=tlv(packet,1,0x3aa,regulatory,sizeof(regulatory));
		end=array(packet,end,holes,h*4);
		check(ath12k_wmi_reg_decode(packet,end*4,&domain)==EBADMSG&&!domain.valid);
		holes[16+partly_zero[i][0]]=0;
	}
	h=tlv(holes,0,0x3a9,hole_rule,sizeof(hole_rule));
	hole_rule[0]=5170|(5250U<<16),hole_rule[1]=80|(23U<<16);
	h=tlv(holes,h,0x3a9,hole_rule,sizeof(hole_rule));
	regulatory[63]=0;
	end=tlv(packet,1,0x3aa,regulatory,sizeof(regulatory));
	end=array(packet,end,holes,h*4);
	check(ath12k_wmi_reg_decode(packet,end*4,&domain)==EBADMSG&&!domain.valid);
	static const uint32_t captured_reg[]={
		0x3a003,0x3aa0138,0,0,0x616e,2,0,0x7006c,
		0,0,0,0x28,2,0xa0,2,4,
		0,0,0,0x1c,0,0,0x1b,0x1c,
		0,0,0x1a,0x1a,0,0,0,0,
		0,0,7,0,0,2,0x140,0,
		0,2,2,0,0,0x140,0x140,0,
		0,2,2,0,0,0x140,0x140,0,
		0,0,0,0,0,0,
		0,0,0,0,1,0,2,2,0,0,1,1,0,0,0,0,0,0,0x120104,
		0x2600010,0x9a80962,0x140028,0,0,
		0x2600010,0x9b20999,0x140014,2,0,
		0x2600010,0x14d21432,0x1400a0,2,0,
		0x2600010,0x16621572,0x1400a0,2,0,
		0x2600010,0x17071667,0x1400a0,2,0,
		0x2600010,0x1bd51739,0x140140,2,0,
		0x2600010,0x1bd51739,0x1e0140,2,0x50001,
		0x2600010,0x1bd51739,0x180140,2,0xff0001,
		0x2600010,0x1bd51739,0x1e0140,2,0x50001,
		0x2600010,0x19191739,0x1e0140,2,0x110001,
		0x2600010,0x1adb197d,0x1e0140,2,0x110001,
		0x2600010,0x19191739,0x1e0140,2,0x110001,
		0x2600010,0x1adb197d,0x1e0140,2,0x110001,
		0x120008,0x4260004,0,0x120000,
	};
	static_assert(sizeof(captured_reg)==600);
	for(unsigned i=0;i<ARRAY_SIZE(captured_reg);i++)packet[i]=htole32(captured_reg[i]);
	check(!ath12k_wmi_reg_decode(packet,sizeof(captured_reg),&domain)&&domain.valid&&domain.count==6);
	check(!domain.phy&&!memcmp(domain.country,"na",2));
	check(domain.rules[0].low==2402&&domain.rules[0].high==2472&&domain.rules[0].bandwidth==40);
	check(domain.rules[4].low==5735&&domain.rules[4].high==5895&&domain.rules[4].bandwidth==160);
	static struct ieee80211_channel reg_channels[64];
	struct ath12k_wmi_radio_caps merged={.bands=3,.low2g=2312,.high2g=2732,.low5g=5170,.high5g=7125};
	unsigned reg_count;
	check(!ath12k_reg_channels(&merged,&domain,reg_channels,&reg_count,false)&&reg_count==41);
	check(reg_channels[13].center_freq==5180&&reg_channels[13].flags==IEEE80211_CHAN_NO_IR&&
		reg_channels[13].max_power==20);
	domain.rules[2].flags=BIT(9),domain.rules[2].power=7;
	check(!ath12k_reg_channels(&merged,&domain,reg_channels,&reg_count,false)&&
		reg_channels[13].flags==IEEE80211_CHAN_NO_IR&&reg_channels[13].max_power==7);
	check(!ath12k_reg_channels(&merged,&domain,reg_channels,&reg_count,true)&&
		!reg_channels[13].flags&&reg_channels[13].max_power==7&&reg_count==41);
	domain.rules[2].flags=BIT(9)|BIT(1);
	check(!ath12k_reg_channels(&merged,&domain,reg_channels,&reg_count,true)&&
		reg_channels[13].flags==IEEE80211_CHAN_NO_IR);
	domain.rules[2].flags=BIT(9)|BIT(3);
	check(!ath12k_reg_channels(&merged,&domain,reg_channels,&reg_count,true)&&
		reg_channels[13].flags==(IEEE80211_CHAN_NO_IR|IEEE80211_CHAN_RADAR));
	domain.rules[2].flags=BIT(3);
	check(!ath12k_reg_channels(&merged,&domain,reg_channels,&reg_count,true)&&
		reg_channels[13].flags==(IEEE80211_CHAN_NO_IR|IEEE80211_CHAN_RADAR));
	domain.rules[2].flags=BIT(11);
	check(!ath12k_reg_channels(&merged,&domain,reg_channels,&reg_count,true)&&reg_count==33);
	merged.low5g=5500;
	domain.rules[2].flags=0;
	check(!ath12k_reg_channels(&merged,&domain,reg_channels,&reg_count,false)&&reg_channels[13].center_freq==5500);
	merged.low5g=5170;
	domain.rules[2].high=5189,domain.rules[2].bandwidth=10;
	check(!ath12k_reg_channels(&merged,&domain,reg_channels,&reg_count,false)&&reg_count==33);
	domain.rules[2].high=domain.rules[2].low;
	check(ath12k_reg_channels(&merged,&domain,reg_channels,&reg_count,false)==EBADMSG&&!reg_count);
	packet[3]=htole32(1);
	check(!ath12k_wmi_reg_decode(packet,sizeof(captured_reg),&domain)&&domain.phy==1);
	check(ath12k_wmi_reg_decode(packet,sizeof(captured_reg)-1,&domain)==EBADMSG&&!domain.valid);
	packet[0]=htole32(0x3a003);
	end=tlv(packet,1,0x3aa,regulatory,sizeof(regulatory));
	end=array(packet,end,nested,n*4);
	check(ath12k_wmi_reg_decode(packet,end*4-1,&domain)==EBADMSG&&!domain.valid);
	packet[14]=htole32(2);
	check(ath12k_wmi_reg_decode(packet,end*4,&domain)==EBADMSG&&!domain.valid&&!domain.count);
	packet[14]=htole32(1),packet[3]=htole32(3);
	check(ath12k_wmi_reg_decode(packet,end*4,&domain)==EBADMSG&&!domain.valid);
	packet[3]=0,packet[14]=htole32(33);
	check(ath12k_wmi_reg_decode(packet,end*4,&domain)==E2BIG);
	packet[14]=htole32(1),nested[1]=htole32(2482|(2402U<<16));
	end=tlv(packet,1,0x3aa,regulatory,sizeof(regulatory));
	end=array(packet,end,nested,n*4);
	check(ath12k_wmi_reg_decode(packet,end*4,&domain)==EBADMSG&&!domain.valid&&!domain.count);
	packet[0]=htole32(0x3a001);
	end=tlv(packet,1,609,regulatory,56);
	rule[0]=2402|(2482U<<16),rule[1]=40|(20U<<16),rule[2]=0;
	n=tlv(nested,0,608,rule,12);
	rule[0]=5170|(5250U<<16),rule[1]=80|(23U<<16),rule[2]=BIT(1);
	n=tlv(nested,n,608,rule,12);
	end=array(packet,end,nested,n*4);
	check(!ath12k_wmi_reg_decode(packet,end*4,&domain)&&domain.valid&&domain.count==2);
	check(domain.rules[1].low==5170&&domain.rules[1].flags==BIT(1));
	check(ath12k_wmi_reg_decode(packet,end*4-1,&domain)==EBADMSG&&!domain.valid);
	packet[1]=htole32((609U<<16)|52);
	check(ath12k_wmi_reg_decode(packet,end*4,&domain)==EBADMSG&&!domain.valid);
	uint32_t echo_cookie=0x210400;
	uint8_t peer_addr[]={2,1,2,3,4,5};
	uint8_t peer_ies[]={1,8,0x8c,18,0x98,36,0xb0,72,96,108};
	check(!ath12k_wmi_peer_create(&control,3,peer_addr)&&control.length==36);
	check(word(control.data,0)==0x6001&&word(control.data,4)==((97U<<16)|16));
	check(word(control.data,8)==3&&!memcmp(control.data+12,peer_addr,6));
	check(word(control.data,24)==((18U<<16)|8)&&word(control.data,28)==((0x3d5U<<16)|4));
	check(!ath12k_wmi_peer_assoc(&control,3,peer_addr,42,0x11,5180,peer_ies,sizeof(peer_ies),false,false));
	check(word(control.data,4)==((101U<<16)|244)&&word(control.data,16)==3);
	check(word(control.data,24)==42&&word(control.data,28)==1&&word(control.data,56)==1);
	check(word(control.data,76)==8&&word(control.data,252)==((17U<<16)|8));
	check(!memcmp(control.data+256,(uint8_t[]){12,18,24,36,48,72,96,108},8));
	check(control.length==304&&word(control.data,268)==((102U<<16)|16));
	uint8_t secure_ies[]={1,1,0x8c,48,2,1,0};
	check(!ath12k_wmi_peer_assoc(&control,3,peer_addr,42,0x11,5180,secure_ies,sizeof(secure_ies),false,false));
	check(word(control.data,28)==4&&word(control.data,32)==0x11);
	check(!ath12k_wmi_peer_assoc(&control,3,peer_addr,42,0x1431,5180,secure_ies,sizeof(secure_ies),false,false));
	check(word(control.data,32)==0x1431&&word(control.data,28)==4);
	check(!ath12k_wmi_peer_assoc(&control,3,peer_addr,42,0x11,5180,secure_ies,sizeof(secure_ies),true,false));
	check(word(control.data,28)==(4|BIT(27))&&!word(control.data,80));
	uint8_t wpa_ies[]={1,1,0x8c,221,4,0,0x50,0xf2,1};
	check(!ath12k_wmi_peer_assoc(&control,3,peer_addr,42,0x11,5180,wpa_ies,sizeof(wpa_ies),false,false));
	check(word(control.data,28)==20);
	check(ath12k_wmi_peer_assoc(&control,3,peer_addr,0,0,5180,peer_ies,sizeof(peer_ies),false,false)==EINVAL);
	peer_ies[2]=0x82;
	check(ath12k_wmi_peer_assoc(&control,3,peer_addr,42,0,5180,peer_ies,sizeof(peer_ies),false,false)==ENOTSUP);
	check(ath12k_wmi_peer_assoc(&control,3,peer_addr,42,0,2412,peer_ies,3,false,false)==EBADMSG);
	uint8_t mixed_ies[]={1,8,0x82,0x84,0x8b,0x96,12,18,24,36,50,4,48,72,96,108};
	check(!ath12k_wmi_peer_assoc(&control,3,peer_addr,42,0x11,2412,mixed_ies,sizeof(mixed_ies),false,false));
	check(word(control.data,64)==1&&word(control.data,76)==8);
	check(!memcmp(control.data+256,(uint8_t[]){2,4,11,22,12,24,48,108},8));
	check(!ath12k_wmi_peer_assoc(&control,3,peer_addr,42,0x1431,2412,secure_ies,sizeof(secure_ies),true,true));
	check(word(control.data,28)==(6|BIT(27))&&word(control.data,32)==0x1431);
	struct ieee80211_tx_queue_params edca[IEEE80211_NUM_ACS]={
		[IEEE80211_AC_BE]={.cw_min=15,.cw_max=1023,.aifs=3},
		[IEEE80211_AC_BK]={.cw_min=15,.cw_max=1023,.aifs=7},
		[IEEE80211_AC_VI]={.cw_min=7,.cw_max=15,.aifs=2,.txop=94},
		[IEEE80211_AC_VO]={.cw_min=3,.cw_max=7,.aifs=2,.txop=47,.acm=true}};
	check(!ath12k_wmi_wmm(&control,3,edca)&&control.length==128);
	check(word(control.data,0)==0x500d&&word(control.data,4)==((199U<<16)|120));
	check(word(control.data,8)==3&&word(control.data,12)==((199U<<16)|24));
	check(word(control.data,16)==15&&word(control.data,20)==1023&&word(control.data,24)==3);
	check(word(control.data,52)==7&&word(control.data,80)==2&&word(control.data,84)==94);
	check(word(control.data,100)==3&&word(control.data,104)==7&&word(control.data,112)==47);
	check(word(control.data,116)==1&&!word(control.data,120)&&!word(control.data,124));
	edca[IEEE80211_AC_BE].cw_max=7;
	check(ath12k_wmi_wmm(&control,3,edca)==EINVAL);
	check(!ath12k_wmi_sta_ps_param(&control,3,ATH12K_WMI_STA_PS_RX_WAKE_POLICY,
		ATH12K_WMI_STA_PS_RX_WAKE)&&control.length==20);
	check(word(control.data,0)==0x9002&&word(control.data,4)==((109U<<16)|12));
	check(word(control.data,8)==3&&!word(control.data,12)&&!word(control.data,16));
	check(!ath12k_wmi_sta_ps_param(&control,3,ATH12K_WMI_STA_PS_TX_WAKE_THRESHOLD,
		ATH12K_WMI_STA_PS_TX_WAKE_ALWAYS)&&word(control.data,8)==3&&
		word(control.data,12)==1&&word(control.data,16)==1);
	check(ath12k_wmi_sta_ps_param(&control,256,0,0)==EINVAL);
	check(ath12k_wmi_sta_ps_param(&control,3,3,0)==EINVAL);
	check(!ath12k_wmi_sta_ps_mode(&control,3,ATH12K_WMI_STA_PS_DISABLED)&&control.length==16);
	check(word(control.data,0)==0x9001&&word(control.data,4)==((108U<<16)|8));
	check(word(control.data,8)==3&&!word(control.data,12));
	check(ath12k_wmi_sta_ps_mode(&control,256,ATH12K_WMI_STA_PS_DISABLED)==EINVAL);
	uint8_t wmm_ies[]={221,24,0,0x50,0xf2,2,1,1,0,0,
		3,0xa4,0,0,0x27,0xa4,0,0,0x42,0x43,94,0,0x62,0x32,47,0};
	check(ieee80211_wmm_params(wmm_ies,sizeof(wmm_ies),edca));
	check(edca[IEEE80211_AC_BE].cw_min==15&&edca[IEEE80211_AC_BK].aifs==7);
	check(edca[IEEE80211_AC_VI].txop==94&&edca[IEEE80211_AC_VO].cw_max==7);
	check(!ath12k_wmi_peer_assoc(&control,3,peer_addr,42,0x11,5180,secure_ies,sizeof(secure_ies),false,
		ieee80211_wmm_params(wmm_ies,sizeof(wmm_ies),edca)));
	check(word(control.data,28)==6);
	uint8_t wmm_combined[35]={221,7,0,0x50,0xf2,2,0,1,0};
	memcpy(wmm_combined+9,wmm_ies,sizeof(wmm_ies));
	check(ieee80211_wmm_params(wmm_combined,sizeof(wmm_combined),edca));
	check(!ieee80211_wmm_params(wmm_ies,sizeof(wmm_ies)-1,edca));
	wmm_ies[7]=2;
	check(!ieee80211_wmm_params(wmm_ies,sizeof(wmm_ies),edca));
	wmm_ies[7]=1,wmm_ies[14]=3;
	check(!ieee80211_wmm_params(wmm_ies,sizeof(wmm_ies),edca));
	wmm_ies[14]=0x27,wmm_ies[11]=0x34;
	check(!ieee80211_wmm_params(wmm_ies,sizeof(wmm_ies),edca));
	check(!ath12k_wmi_command(&control,ATH12K_WMI_ECHO,ATH12K_WMI_TAG_ECHO,&echo_cookie,1)&&control.length==12);
	check(word(control.data,0)==0x1d001&&word(control.data,4)==0x00950004&&word(control.data,8)==0x210400);
	{
		static struct ath12k_wmi_stats stats,saved;
		uint32_t reply[100]={0};
		check(!ath12k_wmi_stats_request(&control,1)&&control.length==28);
		check(word(control.data,0)==0x16001&&word(control.data,4)==((143U<<16)|20));
		check(word(control.data,8)==12&&word(control.data,24)==1);
		check(ath12k_wmi_stats_request(&control,4)==EINVAL);
		reply[0]=htole32(0x1d004),reply[1]=htole32((70U<<16)|44),reply[2]=htole32(12);
		reply[3]=htole32(1),reply[4]=htole32(1),reply[9]=htole32(1);
		reply[13]=htole32((17U<<16)|340),reply[21]=htole32(100),reply[32]=htole32(3),reply[33]=htole32(4);
		reply[91]=htole32(99),reply[93]=htole32(7);
		memset(&saved,0xa5,sizeof(saved));
		for(unsigned n=0;n<396;n++){
			stats=saved;
			check(ath12k_wmi_stats_event(reply,n,&stats)!=0&&!memcmp(&stats,&saved,sizeof(stats)));
		}
		check(!ath12k_wmi_stats_event(reply,396,&stats)&&stats.pdev==1&&stats.num_vdev==1&&stats.num_pdev==1);
		check(stats.vdev_words[0][7]==100&&stats.vdev_words[0][18]==3&&stats.vdev_words[0][19]==4);
		check(stats.pdev_words[0][36]==99&&stats.pdev_words[0][38]==7);
		reply[13]=htole32((17U<<16)|344),reply[99]=htole32(0x12345678);
		check(!ath12k_wmi_stats_event(reply,400,&stats)&&stats.trailing_bytes==4&&stats.pdev_words[0][36]==99);
		stats=saved;
		check(ath12k_wmi_stats_event(reply,396,&stats)==EBADMSG&&!memcmp(&stats,&saved,sizeof(stats)));
		reply[13]=htole32((17U<<16)|340);
		stats=saved,reply[99]=htole32((70U<<16)|44);
		check(ath12k_wmi_stats_event(reply,400,&stats)==EBADMSG&&!memcmp(&stats,&saved,sizeof(stats)));
		reply[4]=htole32(5);
		check(ath12k_wmi_stats_event(reply,396,&stats)==E2BIG&&!memcmp(&stats,&saved,sizeof(stats)));
	}
	{
		struct ath12k_wmi_peer_stats stats={0},saved=stats;
		uint32_t reply[33]={0};
		check(!ath12k_wmi_peer_stats_request(&control,3,peer_addr)&&control.length==28);
		check(word(control.data,0)==0x1600c&&word(control.data,4)==((602U<<16)|20));
		check(word(control.data,8)==1&&word(control.data,12)==3&&!memcmp(control.data+16,peer_addr,6));
		check(!word(control.data,24)&&ath12k_wmi_peer_stats_request(&control,256,peer_addr)==EINVAL);
		reply[0]=htole32(0x1600b),reply[1]=htole32((604U<<16)|12),reply[2]=htole32(3),reply[3]=htole32(1);
		reply[5]=htole32((18U<<16)|108),reply[6]=htole32((603U<<16)|104);
		for(unsigned j=0;j<26;j++)reply[7+j]=htole32(100+j);
		for(unsigned n=0;n<sizeof(reply);n++)
			check(ath12k_wmi_peer_stats_event(reply,n,&stats)!=0&&!memcmp(&stats,&saved,sizeof(stats)));
		check(!ath12k_wmi_peer_stats_event(reply,sizeof(reply),&stats)&&stats.vdev==3&&!stats.more);
		check(stats.words[4]==104&&stats.words[10]==110&&stats.words[11]==111&&stats.words[17]==117&&stats.words[25]==125);
		saved=stats,reply[3]=htole32(2);
		check(ath12k_wmi_peer_stats_event(reply,sizeof(reply),&stats)==EBADMSG&&!memcmp(&stats,&saved,sizeof(stats)));
		reply[3]=htole32(1),reply[6]=htole32((18U<<16)|104);
		check(ath12k_wmi_peer_stats_event(reply,sizeof(reply),&stats)==EBADMSG&&!memcmp(&stats,&saved,sizeof(stats)));
	}
	log_info("ath12k WMI self-test: %u checks passed",checks);
	r=0;
out:
	free(caps);
	#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(ath12k_wmi,"ath12k-wmi","ath12k WMI capabilities and event bounds",wmi_selftest,SELFTEST_DEFAULT);
