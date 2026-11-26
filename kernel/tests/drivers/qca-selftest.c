/* SPDX-License-Identifier: GPL-2.0-only */
#include"../fs/fat-selftest/fat-selftest-private.h"
#undef TAG
#define TAG "qca-test"
#include<kernel/storage/block-registry.h>
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/bluetooth/hci_qca.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/bluetooth/smp.h>
#include<kernel/fs/filesystem.h>
#include<kernel/task/task-api.h>

static unsigned passed,failed;

static bool check(bool good,const char*message){
	if(good)passed++;
	else failed++,log_error("FAIL: %s",message);
	return good;
}

static void test_names(void){
	struct qca_btsoc_version version={.product_id=0x21,.rom_ver=0x0200,.soc_id=0x40210200};
	char name[128];
	struct{
		enum qca_btsoc_type type;
		uint32_t soc;
		uint16_t rom;
		const char*patch;
		const char*nvm;
	} matrix[]={
		{QCA_WCN3950,0x40074130,0x0100,"qca/cmbtfw10.tlv","qca/cmnv10t.bin"},
		{QCA_WCN3988,0x40000000,0x0100,"qca/apbtfw08.tlv","qca/apnv08.bin"},
		{QCA_WCN3990,0x40000000,0x0100,"qca/crbtfw10.tlv","qca/crnv10.bin"},
		{QCA_WCN3991,0x40014320,0x0100,"qca/crbtfw10.tlv","qca/crnv10u.bin"},
		{QCA_WCN3998,0x40000000,0x1000,"qca/crbtfw20.tlv","qca/crnv20.bin"},
		{QCA_WCN6750,0x40000000,0x0100,"qca/msbtfw10.mbn","qca/msnv10.bin"},
		{QCA_WCN6855,0x40000000,0x0100,"qca/wcnhpbtfw10.tlv","qca/wcnhpnv10.bin"},
	};
	for(unsigned i=0;i<ARRAY_SIZE(matrix);i++){
		version.product_id=0;version.soc_id=matrix[i].soc;version.rom_ver=matrix[i].rom;
		check(!qca_get_firmware_name(name,sizeof(name),matrix[i].type,version,NULL,0,false)&&
			!strcmp(name,matrix[i].patch),"SoC match selects its patch format and ROM name");
		check(!qca_get_firmware_name(name,sizeof(name),matrix[i].type,version,NULL,0,true)&&
			!strcmp(name,matrix[i].nvm),"SoC match selects its NVM variant");
		const struct qca_btsoc_data*data=qca_btsoc_get_data(matrix[i].type);
		check(data&&data->supply_count>0&&data->patch_stem&&data->nvm_stem,
			"SoC match carries power and firmware resource data");
	}
	version=(struct qca_btsoc_version){.rom_ver=0x0100,.soc_id=0x00001200};
	check(!qca_get_firmware_name(name,sizeof(name),QCA_WCN6855,version,NULL,0,true)&&
		!strcmp(name,"qca/wcnhpnv10g.bin"),
		"WCN6855 GlobalFoundries NVM variant is selected");
	version=(struct qca_btsoc_version){.product_id=0x21,.rom_ver=0x0200,.soc_id=0x40210200};
	check(!qca_get_firmware_name(name,sizeof(name),QCA_WCN7860,version,NULL,0,false)&&
		!strcmp(name,"qca/brhbtfw20.mbn"),"reported Brahma tuple selects its ELF patch");
	check(!qca_get_firmware_name(name,sizeof(name),QCA_WCN7860,version,NULL,0,true)&&
		!strcmp(name,"qca/brhbtnv20.bin"),"reported Brahma tuple selects its default NVM");
	check(!qca_get_firmware_name(name,sizeof(name),QCA_WCN7860,version,NULL,0x34,true)&&
		!strcmp(name,"qca/brhbtnv20.b34"),"Brahma preserves board-id NVM selection");
	check(!qca_get_firmware_name(name,sizeof(name),QCA_WCN7860,version,"qca/override.mbn",0,false)&&
		!strcmp(name,"qca/override.mbn"),"explicit firmware override takes precedence");
	version.product_id=0x1e;
	check(!qca_get_firmware_name(name,sizeof(name),QCA_WCN7860,version,NULL,0,false)&&
		!strcmp(name,"qca/gngbtfw20.mbn"),"Ganges retains its patch despite sharing SoC and ROM values");
	version.product_id=0x21;
	version.product_id++;
	check(!qca_get_firmware_name(name,sizeof(name),QCA_WCN7860,version,NULL,0,false)&&
		!strcmp(name,"qca/gngbtfw20.mbn"),"another product retains the existing selector");
	version.product_id--,version.soc_id++;
	check(!qca_get_firmware_name(name,sizeof(name),QCA_WCN7860,version,NULL,0,false)&&
		!strcmp(name,"qca/gngbtfw20.mbn"),"another SoC retains the existing selector");
	version.soc_id--,version.rom_ver++;
	check(!qca_get_firmware_name(name,sizeof(name),QCA_WCN7860,version,NULL,0,false)&&
		!strcmp(name,"qca/gngbtfw21.mbn"),"unverified ROM revisions retain the existing selector");
	version.rom_ver--;
	check(!qca_get_firmware_name(name,sizeof(name),QCA_WCN7850,version,NULL,0,false)&&
		!strcmp(name,"qca/hmtbtfw20.tlv"),"the TLV controller family retains its patch format");
	check(qca_get_firmware_name(name,4,QCA_WCN7860,version,NULL,0,false)==ENAMETOOLONG,
		"firmware names cannot overflow the caller buffer");
	check(qca_get_firmware_name(name,sizeof(name),(enum qca_btsoc_type)99,version,NULL,0,false)==EINVAL,
		"unknown SoC match data is rejected");
	check(qca_type_from_compatible("qcom,unknown-bt")==ENODEV,
		"unknown compatible fails instead of selecting WCN7860");
}

static void test_urls(void){
	char url[256];
	check(!qca_get_firmware_url(url,sizeof(url),"qca/msnv10.bin")&&
		!strcmp(url,"vfat://[block:partlabel:bluetooth]/image/msnv10.bin"),
		"relative firmware names resolve below the Bluetooth partition");
	check(!qca_get_firmware_url(url,sizeof(url),"/tmp/qca.bin")&&
		!strcmp(url,"/tmp/qca.bin"),"absolute firmware overrides remain explicit");
	check(!qca_get_firmware_url(url,sizeof(url),"vfat://[block:partlabel:other]/image/qca.bin")&&
		!strcmp(url,"vfat://[block:partlabel:other]/image/qca.bin"),
		"firmware URLs remain explicit");
	check(qca_get_firmware_url(url,sizeof(url),"../qca.bin")==EINVAL,
		"firmware traversal is rejected");
	check(qca_get_firmware_url(url,8,"qca/msnv10.bin")==ENAMETOOLONG,
		"firmware URL construction is bounded");
}

/* One NVM tag 36 of eight bytes: 10 20 aa bb cc 30 40 50. */
static void override_nvm(uint8_t nvm[24]){
	static const uint8_t value[]={0x10,0x20,0xaa,0xbb,0xcc,0x30,0x40,0x50};
	memset(nvm,0,24);
	bt_put_le32(nvm,TLV_TYPE_NVM|(20U<<8));
	bt_put_le16(nvm+4,36);
	bt_put_le16(nvm+6,sizeof(value));
	memcpy(nvm+16,value,sizeof(value));
}

static void test_overrides(void){
	struct hci_dev*hdev=hci_alloc_dev();
	uint8_t nvm[24],before[24];
	if(!check(hdev!=NULL,"allocate a device for NVM overrides"))return;
	static const uint8_t records[]={
		0,36,0,2,2,0xaa,0xbb,0x11,0x22,
		0,36,0,4,1,0x00,0x99,
		0,36,0,7,2,0x50,0x00,0x01,0x02,
		0,99,0,0,1,0x00,0x01,
		0,36,0,0,1,0x10,
	};
	override_nvm(nvm);
	memcpy(before,nvm,sizeof(nvm));
	check(qca_nvm_apply_overrides(hdev,nvm,sizeof(nvm),records,sizeof(records))==1,
		"only the record whose old bytes match is applied");
	check(nvm[18]==0x11&&nvm[19]==0x22,"a matching record rewrites its bytes");
	check(nvm[20]==0xcc&&nvm[23]==0x50&&nvm[16]==0x10,
		"mismatched, out-of-bounds, absent-tag and truncated records change nothing");
	override_nvm(nvm);
	check(!qca_nvm_apply_overrides(hdev,nvm,sizeof(nvm),NULL,0)&&!memcmp(nvm,before,sizeof(nvm)),
		"no machine data leaves the NVM as shipped");
	hci_free_dev(hdev);
}

static void test_protocol(void){
	struct hci_dev h={.cmd_error=EIO};
	uint8_t good[]={0,0x28},wrong[]={0,0x27},status[]={1,0x28};
	uint8_t tlv[]={0,4},short_tlv[]={0};
	check(qca_command_result(&h,0)==EIO,
		"ordinary HCI command status is not swallowed");
	check(qca_command_result(&h,EINVAL)==EINVAL,
		"ordinary HCI transport errors are preserved");
	check(!qca_validate_vendor_response(0x28,good,sizeof(good)),
		"vendor patch-config response matches its request");
	check(qca_validate_vendor_response(0x28,wrong,sizeof(wrong))==EPROTO,
		"vendor response rejects an unrelated request type");
	check(qca_validate_vendor_response(0x28,status,sizeof(status))==ENOTSUP,
		"vendor response rejects a nonzero result");
	check(!qca_validate_vendor_response(0x1e,tlv,sizeof(tlv)),
		"vendor TLV response has the complete shape");
	check(qca_validate_vendor_response(0x1e,short_tlv,sizeof(short_tlv))==EPROTO,
		"vendor TLV response rejects a short packet");
}

static void test_formats(void){
	struct qca_fw_config config={.type=ELF_TYPE_PATCH,.user_baud_rate=17};
	uint8_t elf[52]={0x7f,'E','L','F',1,1,1};
	check(!qca_tlv_check_data(&config,elf,sizeof(elf))&&config.dnld_mode==QCA_SKIP_EVT_VSE_CC,
		"ELF patch skips intermediate acknowledgements");
	check(qca_tlv_check_data(&config,elf,51)==EINVAL,"truncated ELF header is rejected");
	elf[4]=2;
	check(qca_tlv_check_data(&config,elf,sizeof(elf))==EINVAL,"unsupported ELF class is rejected");
	config.type=TLV_TYPE_PATCH;
	uint8_t patch[28]={1,24};
	patch[14]=3;
	check(!qca_tlv_check_data(&config,patch,sizeof(patch))&&config.dnld_mode==3,
		"TLV patch carries its download mode");
	patch[14]=4;
	check(qca_tlv_check_data(&config,patch,sizeof(patch))==EINVAL,"unknown download modes are rejected");
	patch[14]=3;patch[1]=25;
	check(qca_tlv_check_data(&config,patch,sizeof(patch))==EINVAL,"TLV body cannot extend beyond the file");
	uint8_t nvm[64]={4,60,0,0,2,56};
	uint8_t*tags=nvm+8;
	bt_put_le16(tags,2);bt_put_le16(tags+2,6);
	bt_put_le16(tags+18,17);bt_put_le16(tags+20,3);
	bt_put_le16(tags+33,27);bt_put_le16(tags+35,11);
	config.type=TLV_TYPE_NVM;
	check(!qca_tlv_check_data(&config,nvm,sizeof(nvm))&&tags[30]==0x80&&tags[31]==17&&tags[45]==1,
		"nested NVM enables IBS and deep sleep at the requested baud");
	bt_put_le16(tags+20,2);
	check(qca_tlv_check_data(&config,nvm,sizeof(nvm))==EINVAL,"short transport tags are rejected");
	bt_put_le16(tags+20,3);
	config.nvm_baud_index=3;
	check(qca_tlv_check_data(&config,nvm,sizeof(nvm))==EINVAL,
		"baud index cannot write past a short HCI tag");
	config.nvm_baud_index=0;
	bt_put_le16(tags+20,3);bt_put_le16(tags+35,12);
	check(qca_tlv_check_data(&config,nvm,sizeof(nvm))==EINVAL,"tag payload cannot overrun its enclosing NVM");
	bt_put_le16(tags+35,11);nvm[5]=57;
	check(qca_tlv_check_data(&config,nvm,sizeof(nvm))==EINVAL,"inner NVM cannot overrun its outer TLV");
	nvm[5]=55;
	check(qca_tlv_check_data(&config,nvm,sizeof(nvm))==EINVAL,"incomplete final NVM tag is rejected");
}

struct qca_model{
	uint64_t storage[2048];
	fdt tree;
	device host,consumer;
	struct serdev_controller*ctrl;
	struct serdev_device*serdev;
	struct pwrseq_device*provider;
	struct pwrseq_desc*power;
	struct hci_dev*hdev;
	const firmware*patch,*nvm;
	uint8_t*download;
	size_t offset;
	uint8_t wire[260];
	unsigned have,need,baud,controller_baud,segments,patch_acks,nvm_acks,wakes,acks,sleeps,peri;
	completion idle,peer_ack;
	completion wake_seen;
	file*fixture;
	uint64_t expected;
	unsigned submitted;
	bool watch_submit,bad_submit;
	bool downloading_nvm,powered,flow,rts,block_wake,fail_close;
	uint8_t address[6];
	/* A Brahma controller with a peripheral subsystem in these states. */
	bool brahma,activated;
	uint8_t peri_state,tmel_state,activate_status;
	unsigned peri_versions;
	/* Peripheral download: patch bytes, NVM bytes after the board ID, resets. */
	size_t peri_patch_bytes,peri_nvm_bytes;
	bool peri_board_read;
	unsigned peri_resets;
};

/*
 * Peripheral modes for the synthetic download: none, already patched,
 * unpatched without firmware, unpatched with firmware, unpatched with a
 * malformed patch.
 */
enum{QCA_PERI_TEST_NONE,QCA_PERI_TEST_PATCHED,QCA_PERI_TEST_MISSING,
	QCA_PERI_TEST_DOWNLOAD,QCA_PERI_TEST_MALFORMED};
static uint8_t qca_test_peri_mode;

/* An ELF32 patch spanning two segments, and a one-tag NVM. */
static const uint8_t qca_test_peri_patch[300]={0x7f,'E','L','F',1,1,1};
static const uint8_t qca_test_peri_nvm[]={
	4,18,0,0,2,14,0,0,
	0x30,0,2,0,0,0,0,0,0,0,0,0,0x5a,0xa5,
};

static int power_fixture(struct qca_model*m,const char*compatible,
	const char*const*supply_names,unsigned count,unsigned missing){
	int node;
	m->tree=m->storage;
	if(fdt_create_empty_tree(m->tree,sizeof(m->storage)))return EINVAL;
	node=fdt_add_subnode(m->tree,0,"bluetooth");
	if(node<0||fdt_setprop_string(m->tree,node,"compatible",compatible))return EINVAL;
	for(unsigned i=0;i<count;i++)if(i!=missing&&fdt_setprop_u32(m->tree,node,supply_names[i],1))return EINVAL;
	m->consumer.of=(of_node){.fdt=&m->tree,.node=node};
	if(missing==0){
		struct qca_power_resources resources={};
		int actual=qca_get_direct_resources(&m->consumer,
			!strcmp(compatible,"qcom,wcn3950-bt")?QCA_WCN3950:
			!strcmp(compatible,"qcom,wcn3988-bt")?QCA_WCN3988:
			!strcmp(compatible,"qcom,wcn7850-bt")?QCA_WCN7850:QCA_WCN7860,
			&resources);
		if(!actual)return EIO;
	}
	return qca_validate_direct_resources(&m->consumer,
		!strcmp(compatible,"qcom,wcn3950-bt")?QCA_WCN3950:
		!strcmp(compatible,"qcom,wcn3988-bt")?QCA_WCN3988:
		!strcmp(compatible,"qcom,wcn7850-bt")?QCA_WCN7850:QCA_WCN7860);
}

static void test_power_resources(void){
	static const char*const wcn39xx[]={
		"vddio-supply","vddxo-supply","vddrf-supply","vddch0-supply"};
	static const char*const wcn78xx[]={
		"vddrfacmn-supply","vddaon-supply","vddwlcx-supply",
		"vddwlmx-supply","vddrfa0p8-supply","vddrfa1p2-supply",
		"vddrfa1p8-supply"};
	struct qca_model*m=zalloc(sizeof(*m));
	if(!check(m!=NULL,"allocate direct-resource fixture"))return;
	check(power_fixture(m,"qcom,wcn3950-bt",wcn39xx,ARRAY_SIZE(wcn39xx),0)==ENODEV,
		"WCN3950 rejects a missing required supply");
	check(power_fixture(m,"qcom,wcn3950-bt",wcn39xx,ARRAY_SIZE(wcn39xx),UINT_MAX)==0,
		"WCN3950 accepts all required supplies");
	check(power_fixture(m,"qcom,wcn3988-bt",wcn39xx,ARRAY_SIZE(wcn39xx),3)==ENODEV,
		"WCN3988 rejects a missing required supply");
	check(power_fixture(m,"qcom,wcn3988-bt",wcn39xx,ARRAY_SIZE(wcn39xx),UINT_MAX)==0,
		"WCN3988 accepts all required supplies");
	check(power_fixture(m,"qcom,wcn7850-bt",wcn78xx,ARRAY_SIZE(wcn78xx),2)==ENODEV,
		"WCN7850 rejects a missing current mainline supply");
	check(power_fixture(m,"qcom,wcn7860-bt",wcn78xx,ARRAY_SIZE(wcn78xx),5)==ENODEV,
		"WCN7860 rejects a missing current mainline supply");
	free(m);
}

static int model_rx(struct qca_model*m,const uint8_t*data,size_t count){
	for(size_t i=0;i<count;i++)if(serdev_controller_receive_buf(m->ctrl,data+i,1)!=1)return EIO;
	return 0;
}

static int model_reply(struct qca_model*m,uint16_t opcode,const uint8_t*reply,unsigned len){
	uint8_t packet[260]={HCI_EVENT_PKT,HCI_EV_CMD_COMPLETE,len+3,1,opcode,opcode>>8};
	memcpy(packet+6,reply,len);
	return model_rx(m,packet,len+6);
}

/* Command bytes as the model receives them, packet type included. */
#define MODEL_PERI_PLEN (QCA_PERI_CMD_HEADER-1U)
#define MODEL_PERI_SUBCMD QCA_PERI_CMD_HEADER
#define MODEL_PERI_ARG (QCA_PERI_CMD_HEADER+1U)
/* The byte before a completion's opcode; the HAL never checks it. */
#define MODEL_PERI_CC_CREDITS 1U

/* A vendor notification: packet type, host, code, length, class, kind, body. */
static int model_peri_event(struct qca_model*m,uint8_t kind,const uint8_t*body,unsigned length){
	uint8_t packet[40]={QCA_PERI_EVENT_PKT,0,QCA_PERI_VENDOR_EVENT,(uint8_t)(2U+length),QCA_PERI_NOTIFY_CLASS,kind};
	memcpy(packet+QCA_PERI_EVT_KIND+2U,body,length);
	return model_rx(m,packet,QCA_PERI_EVT_KIND+2U+length);
}

static int model_peri_complete(struct qca_model*m,uint16_t opcode,uint8_t subcmd,uint8_t ss,
	uint8_t status,const uint8_t*data,unsigned length){
	uint8_t body[32]={MODEL_PERI_CC_CREDITS,(uint8_t)opcode,(uint8_t)(opcode>>8),status,subcmd,ss};
	memcpy(body+6,data,length);
	return model_peri_event(m,QCA_PERI_COMPLETE,body,6U+length);
}

static int model_peri(struct qca_model*m){
	const uint8_t*p=m->wire;
	uint16_t opcode=bt_get_le16(p+2);
	uint8_t plen=p[MODEL_PERI_PLEN];
	uint8_t subcmd=p[MODEL_PERI_SUBCMD];
	if(opcode==QCA_PERI_GENERAL&&subcmd==QCA_PERI_SET_BAUD){
		if(memcmp(p,"\x31\0\xf1\xff\x02\x02\x11",7))return EPROTO;
		m->peri++;
		uint8_t status=0;
		return model_rx(m,&status,1);
	}
	if(!m->brahma)return EPROTO;
	if(opcode==QCA_PERI_EDL&&subcmd==QCA_PERI_GETVER&&plen==2){
		/* Product, patch, build and SoC version, then the security version. */
		static const uint8_t version[13]={0x21,0,0,0,0x58,0x6d,0,2,0,2,0x21,0x40,0xff};
		m->peri_versions++;
		return model_peri_complete(m,opcode,subcmd,p[MODEL_PERI_ARG],0,version,sizeof(version));
	}
	if(opcode==QCA_PERI_EDL&&subcmd==QCA_PERI_ARBITRATE&&plen==3){
		uint8_t ss=p[MODEL_PERI_ARG];
		/* Hardware sends an unrelated deactivation notice first. */
		static const uint8_t stray[]={QCA_PERI_BT_SS,0};
		int r=ss==QCA_PERI_SS?model_peri_event(m,QCA_PERI_ACTIVATED,stray,sizeof(stray)):0;
		uint8_t state=ss==QCA_TMEL_SS?m->tmel_state:m->peri_state;
		return r?:model_peri_complete(m,opcode,subcmd,ss,state,NULL,0);
	}
	if(opcode==QCA_PERI_EDL&&subcmd==QCA_PERI_BOARD_ID&&plen==1){
		static const uint8_t id[QCA_PERI_BOARD_ID_SIZE]={0,0};
		m->peri_board_read=true;
		return model_peri_complete(m,opcode,subcmd,QCA_PERI_BOARD_ID_SIZE,0,id,sizeof(id));
	}
	/* The patch acknowledges only its last segment, the NVM every segment. */
	if(opcode==QCA_PERI_EDL&&subcmd==QCA_PERI_TLV&&plen>=QCA_PERI_TLV_HEADER&&
		p[MODEL_PERI_ARG]==QCA_PERI_SS&&p[MODEL_PERI_ARG+1]==plen-QCA_PERI_TLV_HEADER){
		size_t*bytes=m->peri_board_read?&m->peri_nvm_bytes:&m->peri_patch_bytes;
		*bytes+=p[MODEL_PERI_ARG+1];
		if(!m->peri_board_read&&*bytes<sizeof(qca_test_peri_patch))return 0;
		return model_peri_complete(m,opcode,subcmd,QCA_PERI_SS,0,NULL,0);
	}
	if(opcode==QCA_PERI_GENERAL&&subcmd==QCA_PERI_RESET&&plen==1){
		static const uint8_t patched[]={0,QCA_PERI_SS};
		m->peri_resets++;
		int r=model_peri_complete(m,opcode,subcmd,0,0,NULL,0);
		if(!r)m->peri_state=QCA_PERI_PATCHED;
		return r?:model_peri_event(m,QCA_PERI_DONE,patched,sizeof(patched));
	}
	if(opcode==QCA_PERI_GENERAL&&subcmd==QCA_PERI_ACTIVATE&&plen==3&&
		p[MODEL_PERI_ARG]==QCA_PERI_BT_SS&&p[MODEL_PERI_ARG+1]==QCA_PERI_ACTION_ACTIVATE){
		const uint8_t status[]={m->activate_status,0,(uint8_t)opcode,(uint8_t)(opcode>>8)};
		static const uint8_t done[]={QCA_PERI_BT_SS,QCA_PERI_ACTION_ACTIVATE};
		int r=model_peri_event(m,QCA_PERI_STATUS,status,sizeof(status));
		if(!r&&m->activate_status!=QCA_PERI_PATCHED)r=model_peri_event(m,QCA_PERI_ACTIVATED,done,sizeof(done));
		m->activated=!r;
		return r;
	}
	return EPROTO;
}

static int model_command(struct qca_model*m){
	uint8_t*p=m->wire;
	if(m->watch_submit){
		struct hci_conn*c=hci_conn_lookup_handle(m->hdev,11);
		m->bad_submit=!c||c->serial!=m->expected;m->submitted++;m->watch_submit=false;hci_conn_put(c);
	}
	if(p[0]==HCI_ACLDATA_PKT)return 0;
	if(p[0]==QCA_PERI_CMD_PKT)return model_peri(m);
	uint16_t opcode=bt_get_le16(p+1);
	unsigned plen=p[3],len=1;
	const uint8_t*param=p+4;
	uint8_t reply[16]={0};
	switch(opcode){
		case 0xfc48:
			if(plen!=1||param[0]!=17||m->rts||m->flow)return EPROTO;
			m->controller_baud=3200000;
			return 0;
		case 0xfc00:
			if(!plen)return EPROTO;
			reply[1]=param[0];len=2;
			switch(param[0]){
				case 0x19:
					len=15;reply[3]=1;reply[10]=2;reply[11]=1;
					if(m->brahma){
						reply[3]=0x21;
						bt_put_le32(reply+11,0x40210200);
					}
					break;
				case 0x23:
					if(m->offset!=m->patch->size)return EPROTO;
					m->downloading_nvm=true;m->offset=0;
					len=5;reply[4]=0x11;
					break;
				case 0x20:len=7;reply[2]=4;memcpy(reply+3,"test",4);break;
				case 0x1e:
					{
						if(plen<2||param[1]!=plen-2||param[1]>243||!param[1])return EPROTO;
						const firmware*fw=m->downloading_nvm?m->nvm:m->patch;
						unsigned count=param[1];
						if(m->offset+count>fw->size)return EOVERFLOW;
						if(m->downloading_nvm)memcpy(m->download+m->offset,param+2,count);
						else if(memcmp(fw->data+m->offset,param+2,count))return EILSEQ;
						m->offset+=count;m->segments++;
						if(m->downloading_nvm)m->nvm_acks++;
						else if(m->offset!=fw->size)return 0;
						else m->patch_acks++;
						break;
					}
				default:return EPROTO;
			}
			break;
		case HCI_OP_READ_LOCAL_VERSION:len=9;reply[1]=12;reply[5]=0x1d;break;
		case HCI_OP_READ_LOCAL_FEATURES:len=9;reply[5]=0x40;break;
		case HCI_OP_LE_READ_LOCAL_FEATURES:len=9;break;
		case HCI_OP_READ_BUFFER_SIZE:len=8;bt_put_le16(reply+1,1021);bt_put_le16(reply+4,8);break;
		case HCI_OP_LE_READ_BUFFER_SIZE:len=4;bt_put_le16(reply+1,251);reply[3]=8;break;
		case HCI_OP_READ_BD_ADDR:len=7;memcpy(reply+1,m->address,6);break;
		case 0xfc14:
			if(plen!=6)return EPROTO;
			for(unsigned i=0;i<6;i++)m->address[i]=param[5-i];
			break;
		case 0x1408:len=4;memcpy(reply+1,param,2);reply[3]=16;break;
		default:break;
	}
	return model_reply(m,opcode,reply,len);
}

static ssize_t model_write(struct serdev_controller*ctrl,const uint8_t*data,size_t count){
	struct qca_model*m=serdev_controller_get_drvdata(ctrl);
	count=MIN(count,7U);
	for(size_t i=0;i<count;i++){
		uint8_t byte=data[i];
		if(!m->have&&byte>=QCA_IBS_WAKE_ACK){
			int r=0;
			if(byte==QCA_IBS_WAKE_IND){
				m->wakes++;
				complete(&m->wake_seen);
				uint8_t ack=QCA_IBS_WAKE_ACK;
				if(!m->block_wake)r=model_rx(m,&ack,1);
			}else if(byte==QCA_IBS_WAKE_ACK){m->acks++;complete(&m->peer_ack);}
			else{m->sleeps++;complete(&m->idle);}
			if(r)return -r;
			continue;
		}
		if(!m->have){
			if(byte!=HCI_COMMAND_PKT&&byte!=HCI_ACLDATA_PKT&&byte!=0x31)return -EPROTO;
			m->need=byte==0x31?5:byte==HCI_ACLDATA_PKT?5:4;
		}
		m->wire[m->have++]=byte;
		if(m->have==5&&m->wire[0]==QCA_PERI_CMD_PKT)m->need=5U+m->wire[4];
		if(m->have==4&&m->wire[0]==HCI_COMMAND_PKT)m->need=4U+m->wire[3];
		if(m->have==5&&m->wire[0]==HCI_ACLDATA_PKT){m->need=5U+bt_get_le16(m->wire+3);if(m->need>sizeof(m->wire))return -EMSGSIZE;}
		if(m->have==m->need){
			int r=model_command(m);
			m->have=0;
			if(r)return -r;
		}
	}
	return count;
}

static int model_close(struct serdev_controller*c){
	struct qca_model*m=serdev_controller_get_drvdata(c);
	return m->fail_close?EIO:0;
}

static unsigned model_baud(struct serdev_controller*c,unsigned baud){
	struct qca_model*m=serdev_controller_get_drvdata(c);
	if(baud!=115200&&baud!=3200000)return 0;
	if(baud==3200000&&m->controller_baud!=baud)return 0;
	m->baud=baud;
	return baud;
}

static int model_flow(struct serdev_controller*c,bool enabled){
	struct qca_model*m=serdev_controller_get_drvdata(c);
	m->flow=enabled;
	return 0;
}

static int model_rts(struct serdev_controller*c,bool enabled){
	struct qca_model*m=serdev_controller_get_drvdata(c);
	m->rts=enabled;
	return 0;
}

static int model_drain(struct serdev_controller*c,uint64_t timeout){
	(void)c;(void)timeout;
	return 0;
}

static const struct serdev_controller_ops model_ops={
	.write_buf=model_write,.close=model_close,.set_baudrate=model_baud,
	.set_flow_control=model_flow,.set_rts=model_rts,.wait_until_sent=model_drain,
};

static int model_match(struct pwrseq_device*p,device*dev){
	struct qca_model*m=pwrseq_device_get_drvdata(p);
	return dev==&m->consumer;
}

static int model_on(struct pwrseq_device*p){
	struct qca_model*m=pwrseq_device_get_drvdata(p);
	m->powered=true;
	return 0;
}

static int model_off(struct pwrseq_device*p){
	struct qca_model*m=pwrseq_device_get_drvdata(p);
	m->powered=false;
	return 0;
}

static const struct pwrseq_unit_data model_unit={.name="bluetooth",.enable=model_on,.disable=model_off};
static const struct pwrseq_target_data model_target={.name="bluetooth",.unit=&model_unit};
static const struct pwrseq_target_data*const model_targets[]={&model_target,NULL};

static void test_bindings(bool legacy){
	struct qca_model*m=zalloc(sizeof(*m));
	fdt tree=m?m->storage:NULL;
	const driver*drv=driver_find_by_id("hci-qca");
	bool bound=false;
	if(!check(m&&drv,"allocate a QCA device-tree binding fixture")){free(m);return;}
	m->tree=tree;
	if(!check(!fdt_create_empty_tree(tree,sizeof(m->storage)),"create a QCA binding tree"))goto done;
	int uart=fdt_add_subnode(tree,0,"uart");
	int r=uart<0?uart:fdt_setprop_string(tree,uart,"compatible","qcom,msm-geni-serial-hs");
	if(!r)r=fdt_setprop_u32(tree,uart,"qcom,wakeup-byte",QCA_IBS_WAKE_IND);
	int bt=r?-1:fdt_add_subnode(tree,legacy?0:uart,"bluetooth");
	if(!r)r=bt<0?bt:fdt_setprop_string(tree,bt,"compatible",legacy?"qcom,peach-bt":"qcom,wcn7860-bt");
	if(!r&&!legacy)r=fdt_setprop_u32(tree,bt,"max-speed",3200000);
	int aliases=r?-1:fdt_add_subnode(tree,0,"aliases");
	if(!r)r=aliases<0?aliases:fdt_setprop_string(tree,aliases,"hsuart0","/uart");
	if(!check(!r,"describe child or split Bluetooth and UART nodes"))goto done;
	m->host.of=(of_node){.fdt=&m->tree,.node=fdt_path_offset(tree,"/uart")};
	m->consumer.of=(of_node){.fdt=&m->tree,.node=fdt_path_offset(tree,legacy?"/bluetooth":"/uart/bluetooth")};
	m->host.status=DEVICE_STARTED;
	m->consumer.data=zalloc(drv->data_size);
	if(!check(m->consumer.data!=NULL,"allocate QCA driver state"))goto done;
	check(qca_serdev_has_controller(&m->host)==legacy,"only the split layout reserves the wake-capable UART alias");
	m->ctrl=serdev_controller_alloc(&m->host,&m->host,0);
	if(!check(m->ctrl!=NULL,"allocate the binding's UART controller"))goto done;
	m->ctrl->ops=&model_ops;
	serdev_controller_set_drvdata(m->ctrl,m);
	if(!check(!serdev_controller_add(m->ctrl),"publish the binding's UART controller"))goto done;
	struct pwrseq_config config={.parent=&m->host,.drvdata=m,.match=model_match,.targets=model_targets};
	m->provider=pwrseq_device_register(&config);
	if(!check(m->provider!=NULL,"publish the binding's power provider"))goto done;
	r=drv->probe(&m->consumer);
	bound=!r;
	check(bound&&m->ctrl->serdev&&!m->ctrl->serdev->opened&&!m->powered,
		"probe binds both DT layouts without opening the UART or asserting power");
	if(legacy){
		int second=fdt_add_subnode(tree,0,"other-bluetooth");
		if(second>=0)r=fdt_setprop_string(tree,second,"compatible","qcom,peach-bt");
		m->host.of.node=fdt_path_offset(tree,"/uart");
		check(second>=0&&!r&&!qca_serdev_has_controller(&m->host),
			"ambiguous split bindings cannot claim a UART by alias");
	}
done:
	if(bound&&!check(!drv->remove(&m->consumer),"remove the QCA binding and release dependencies"))return;
	if(m->ctrl){
		if(m->ctrl->registered&&!check(!serdev_controller_remove(m->ctrl),"remove the binding's UART controller"))return;
		serdev_controller_put(m->ctrl);
	}
	if(m->provider&&!check(!pwrseq_device_unregister(m->provider),"remove the binding's power provider"))return;
	free(m->consumer.data);free(m);
}

static bool nvm_valid(struct qca_model*m){
	uint8_t*p=m->download;
	size_t length=m->nvm->size,base=4,offset=0;
	unsigned found=0;
	if(length<4)return false;
	if(p[0]==4)base+=4;
	if(length<base||p[base-4]!=2)return false;
	length=bt_get_le32(p+base-4)>>8;
	if(length>m->nvm->size-base)return false;
	while(offset<length){
		if(length-offset<12)return false;
		uint16_t tag=bt_get_le16(p+base+offset),size=bt_get_le16(p+base+offset+2);
		if(size>length-offset-12)return false;
		uint8_t*value=p+base+offset+12;
		if(tag==17){if(size<3||!(value[0]&0x80)||value[1]!=17)return false;found|=1;}
		if(tag==27){if(!size||!(value[0]&1))return false;found|=2;}
		offset+=12U+size;
	}
	return found==3;
}

#define QCA_TEST_PATCH "/lib/qca-selftest.mbn"
#define QCA_TEST_NVM "/lib/qca-selftest.bin"

static int fixture_file(const char*name,const uint8_t*data,size_t size){
	file*fo=NULL;size_t written=0;
	int r=file_open(NULL,&fo,name,FILE_RW|FILE_CREATE|FILE_EXCL);
	if(!r)r=file_write(fo,data,size,&written);
	if(!r&&written!=size)r=EIO;
	if(fo)file_unref(fo);
	return r;
}

static int synthetic_firmware(struct qca_model*m){
	file*dir=NULL;int r=file_open(NULL,&dir,"/lib",FILE_READ);
	if(r)return r;
	r=filesystem_mount(dir,"tmpfs","qca-selftest",NULL,NULL);
	if(r){file_unref(dir);return r;}
	m->fixture=dir;
	uint8_t patch[52]={0x7f,'E','L','F',1,1,1},nvm[64]={4,60,0,0,2,56};uint8_t*tags=nvm+8;
	bt_put_le16(tags,2);bt_put_le16(tags+2,6);
	memcpy(tags+12,"\x66\x55\x44\x33\x22\x11",6);
	bt_put_le16(tags+18,17);bt_put_le16(tags+20,3);
	bt_put_le16(tags+33,27);bt_put_le16(tags+35,11);
	r=fixture_file(QCA_TEST_PATCH,patch,sizeof(patch));
	return r?:fixture_file(QCA_TEST_NVM,nvm,sizeof(nvm));
}

/* A FAT volume labelled like the Bluetooth firmware partition. */
struct qca_peri_partition{
	fat_test_disk disk;
	gendisk partition;
	bool disk_added,partition_added;
};

static int peri_partition_file(file*folder,const char*name,const uint8_t*data,size_t size){
	file*fo=NULL;
	size_t done=0;
	int r=fat_test_create(folder,name,&fo);
	if(!r)r=file_write(fo,data,size,&done);
	if(!r&&done!=size)r=EIO;
	if(fo)file_unref(fo);
	return r;
}

static int peri_partition_add(struct qca_peri_partition*p,bool malformed){
	uint8_t patch[sizeof(qca_test_peri_patch)];
	fat_test_mount mount={0};
	file*image=NULL;
	int r,close_r;
	memcpy(patch,qca_test_peri_patch,sizeof(patch));
	if(malformed)patch[0]=0;
	if((r=fat_test_disk_init(&p->disk,FAT_KIND_12)))return r;
	if((r=fat_test_mount_open(&p->disk,&mount)))return r;
	/* The loader keeps only the base name of qca/... below the image folder. */
	r=file_mkdir(mount.root,&image,"image",0700);
	if(!r)r=peri_partition_file(image,"brhperifw20.mbn",patch,sizeof(patch));
	if(!r)r=peri_partition_file(image,"brhperinv20.bin",qca_test_peri_nvm,sizeof(qca_test_peri_nvm));
	if(image)file_unref(image);
	close_r=fat_test_mount_close(&mount);
	if(r||(r=close_r))return r;
	p->disk.disk.registered=false;
	snprintf(p->disk.disk.name,sizeof(p->disk.disk.name),"qca-peri-disk%u",malformed);
	if((r=add_disk(&p->disk.disk)))return r;
	p->disk_added=true;
	snprintf(p->partition.name,sizeof(p->partition.name),"qca-peri-firmware%u",malformed);
	strlcpy(p->partition.part_label,"bluetooth",sizeof(p->partition.part_label));
	p->partition.capacity=p->disk.disk.capacity;
	p->partition.logical_block_size=p->disk.disk.logical_block_size;
	p->partition.queue=&p->disk.queue;
	p->partition.ops=p->disk.disk.ops;
	p->partition.private=&p->disk;
	p->partition.parent=&p->disk.disk;
	if((r=add_disk(&p->partition)))return r;
	p->partition_added=true;
	return 0;
}

/* The firmware loader's cached volume may still hold the disk for a moment. */
static int peri_partition_del(gendisk*disk){
	int r=EBUSY;
	selftest_wait_loop_state("Bluetooth firmware disk removal leaves EBUSY","result=%d",r){
		if((r=del_disk(disk))!=EBUSY)return r;
		task_yield();
	}
}

static void peri_partition_remove(struct qca_peri_partition*p){
	if(p->partition_added)check(!peri_partition_del(&p->partition),"remove the Bluetooth firmware partition fixture");
	if(p->disk_added)check(!peri_partition_del(&p->disk.disk),"remove the Bluetooth firmware disk fixture");
	fat_test_disk_destroy(&p->disk);
}

struct qca_race{
	struct qca_model*model;struct hci_conn*conn;
	completion started,done;bool acl;int result;
};
static int race_send(void*data){
	struct qca_race*r=data;uint8_t param[]={11,0};
	if(r->acl){r->result=l2cap_send(r->conn,0x40,param,1);flush_work(&r->model->hdev->acl_work);}
	else r->result=hci_conn_cmd_sync(r->conn,0x1408,sizeof(param),param,2000,NULL);
	return 0;
}
static int race_replace(void*data){
	struct qca_race*r=data;struct qca_model*m=r->model;
	uint8_t disconnected[]={HCI_EVENT_PKT,HCI_EV_DISCONN_COMPLETE,4,0,11,0,0x13};
	uint8_t connected[14]={HCI_EVENT_PKT,HCI_EV_CONN_COMPLETE,11,0,11,0};
	memset(connected+6,0x88,6);connected[12]=1;
	model_rx(m,disconnected,sizeof(disconnected));model_rx(m,connected,sizeof(connected));
	complete(&r->started);flush_work(&m->hdev->rx_work);complete(&r->done);return 0;
}

static void test_ibs_generation(struct qca_model*m,bool acl){
	struct hci_conn*a=NULL,*b=NULL;task*sender=NULL,*replacement=NULL;
	struct qca_race r={.model=m,.acl=acl,.result=EIO};bdaddr_t peer={{1,2,3,4,5,6}};
	completion_init(&r.started,"qca-replacement-started");completion_init(&r.done,"qca-replacement-done");
	if(!check(!selftest_wait_completion(&m->idle),"IBS transport sleeps before the generation race"))return;
	if(!check(!hci_conn_complete(m->hdev,11,&peer,false),"create a QCA connection before IBS wake"))return;
	a=hci_conn_lookup_handle(m->hdev,11);r.conn=a;hci_mgmt_flush(m->hdev);
	completion_reinit(&m->wake_seen);m->block_wake=true;m->watch_submit=true;m->expected=a->serial;
	unsigned submitted=m->submitted;
	sender=task_create_kernel_ex("qca-send-race",race_send,&r,TASK_PRIORITY_DEFAULT,false);
	if(sender&&task_start(sender)){task_free(sender);sender=NULL;}
	if(!check(sender&&!selftest_wait_completion(&m->wake_seen),"real QCA send waits after its IBS wake request"))goto done;
	replacement=task_create_kernel_ex("qca-replace-race",race_replace,&r,TASK_PRIORITY_DEFAULT,false);
	if(replacement&&task_start(replacement)){task_free(replacement);replacement=NULL;}
	if(!check(replacement&&!selftest_wait_completion(&r.started),"UART receives lifecycle events during the IBS wait"))goto done;
	check(wait_for_completion_timeout(&r.done,20)==ETIMEDOUT&&!a->closed,"QCA wake admission excludes disconnect and handle replacement");
	m->block_wake=false;uint8_t ack=QCA_IBS_WAKE_ACK;model_rx(m,&ack,1);
	while(task_join(sender,NULL)==EINTR){}
	sender=NULL;
	while(task_join(replacement,NULL)==EINTR){}
	replacement=NULL;
	hci_mgmt_flush(m->hdev);b=hci_conn_lookup_handle(m->hdev,11);
	check(b&&b!=a&&a->closed&&m->submitted==submitted+1&&!m->bad_submit&&!m->hdev->faulted,
		"QCA command and ACL H4 frames reach A before replacement despite deferred wake");
	check(r.result==(acl?0:ENOTCONN),"QCA command completion cannot confer A's result on B");
	if(b){
		uint8_t param[]={11,0};check(!hci_conn_cmd_sync(b,0x1408,sizeof(param),param,1000,NULL),"replacement QCA connection remains usable");
	}
done:
	m->block_wake=false;uint8_t release=QCA_IBS_WAKE_ACK;model_rx(m,&release,1);
	if(sender)while(task_join(sender,NULL)==EINTR);
	if(replacement)while(task_join(replacement,NULL)==EINTR);
	m->watch_submit=false;hci_conn_del(m->hdev,11);hci_mgmt_flush(m->hdev);hci_conn_put(a);hci_conn_put(b);
}

static int test_download(bool synthetic){
	struct qca_model*m=zalloc(sizeof(*m));
	int r=ENOMEM;
	if(!m)return r;
	completion_init(&m->idle,"qca-test-idle");
	completion_init(&m->peer_ack,"qca-test-peer-wake");
	completion_init(&m->wake_seen,"qca-test-wake-seen");
	memcpy(m->address,"\x66\x55\x44\x33\x22\x11",6);
	m->brahma=synthetic&&qca_test_peri_mode;
	m->peri_state=qca_test_peri_mode==QCA_PERI_TEST_PATCHED?QCA_PERI_PATCHED:QCA_PERI_UNPATCHED;
	m->tmel_state=QCA_TMEL_ABSENT;
	if(synthetic&&(r=synthetic_firmware(m)))goto done;
	if((r=qca_request_firmware(&m->patch,synthetic?QCA_TEST_PATCH:"qca/gngbtfw20.mbn",NULL)))goto done;
	if((r=qca_request_firmware(&m->nvm,synthetic?QCA_TEST_NVM:"qca/gngbtnv20.b11",NULL)))goto done;
	if(!(m->download=malloc(m->nvm->size))){r=ENOMEM;goto done;}
	m->host.status=DEVICE_STARTED;
	m->ctrl=serdev_controller_alloc(&m->host,&m->host,0);
	if(!check(m->ctrl!=NULL,"allocate scripted QCA UART"))goto done;
	m->ctrl->ops=&model_ops;
	serdev_controller_set_drvdata(m->ctrl,m);
	if(!check(!serdev_controller_add(m->ctrl),"register scripted QCA UART"))goto done;
	m->serdev=serdev_device_alloc(m->ctrl);
	if(!check(m->serdev!=NULL,"allocate QCA serial consumer"))goto done;
	struct pwrseq_config config={.parent=&m->host,.drvdata=m,.match=model_match,.targets=model_targets};
	m->provider=pwrseq_device_register(&config);
	if(!check(m->provider!=NULL,"register QCA power provider"))goto done;
	m->power=pwrseq_get(&m->consumer,"bluetooth");
	if(!check(m->power!=NULL,"acquire QCA power sequence"))goto done;
	m->hdev=qca_serdev_register(m->serdev,m->power,QCA_WCN7860,3200000,
		synthetic?QCA_TEST_NVM:NULL,synthetic?QCA_TEST_PATCH:NULL,NULL,0,NULL);
	if(!check(m->hdev!=NULL,"attach real QCA H4 and setup callbacks"))goto done;
	if(!check(!hci_set_powered(m->hdev,true),"download the selected patch and NVM over fragmented UART writes"))goto done;
	check(m->powered&&m->hdev->powered&&m->baud==3200000&&m->flow&&m->rts&&m->peri==1,
		"controller and host agree on 3.2 Mbaud with flow restored");
	check(m->patch_acks==1&&m->nvm_acks==(m->nvm->size+242)/243&&m->offset==m->nvm->size,
		"ELF uses one final ack and every NVM segment is acknowledged");
	check(nvm_valid(m),"downloaded NVM enables IBS and deep sleep without overrunning tags");
	check(m->hdev->bdaddr.b[0]==0x66&&m->hdev->bdaddr.b[5]==0x11&&m->wakes>=2,
		"controller initialization completes after IBS wake acknowledgement");
	if(m->brahma&&m->peri_state)
		check(m->peri_versions==1&&m->activated,
			"a patched peripheral skips TME-L it lacks and activates Bluetooth");
	if(m->brahma&&!m->peri_state)
		check(m->hdev->powered&&!m->activated,
			"missing peripheral firmware leaves Bluetooth on the old path");
	if(qca_test_peri_mode==QCA_PERI_TEST_DOWNLOAD)
		check(m->peri_patch_bytes==sizeof(qca_test_peri_patch)&&
			m->peri_nvm_bytes==sizeof(qca_test_peri_nvm)&&m->peri_resets==1&&m->activated,
			"an unpatched peripheral gets its patch, board NVM and reset before Bluetooth");
	if(qca_test_peri_mode==QCA_PERI_TEST_MALFORMED)
		check(!m->peri_patch_bytes&&!m->peri_resets&&m->hdev->powered&&!m->activated,
			"a malformed peripheral patch is rejected before any byte reaches the controller");
	if(synthetic){
		const bdaddr_t own={{0x55,0x44,0x33,0x22,0x11,0x02}};
		check(m->hdev->bdaddr_default,"an address equal to the NVM tag is a placeholder");
		check(!hci_set_public_addr(m->hdev,&own)&&!memcmp(&m->hdev->bdaddr,&own,sizeof(own)),
			"a public address replaces the placeholder on a powered controller");
	}
	if(synthetic){test_ibs_generation(m,false);test_ibs_generation(m,true);}
	check(!selftest_wait_completion(&m->idle)&&m->sleeps,
		"idle transport sends an IBS sleep indication");
	uint8_t wake=QCA_IBS_WAKE_IND;
	check(!model_rx(m,&wake,1)&&!selftest_wait_completion(&m->peer_ack),
		"controller wake is acknowledged outside the receive callback");
	m->block_wake=true;
	unsigned wakes=m->wakes;
	check(hci_cmd_sync(m->hdev,HCI_OP_RESET,0,NULL,1000,NULL)==ETIMEDOUT&&m->wakes==wakes+3,
		"missing IBS acknowledgement is bounded to three wake attempts");
	m->fail_close=true;
	check(hci_set_powered(m->hdev,false)==EIO&&m->powered&&!m->hdev->powered&&m->hdev->closing,
		"failed serial close preserves power and retryable transport state");
	m->fail_close=false;
	r=hci_set_powered(m->hdev,false);
	check(!r&&!m->powered&&!m->serdev->opened,
		"retry drains the serial transport before releasing shared power");
done:
	if(m->hdev&&!check(!qca_serdev_unregister(m->hdev),"unregister QCA transport and IBS work"))return EIO;
	if(m->serdev&&!check(!serdev_device_put(m->serdev),"release QCA UART consumer"))return EIO;
	if(m->ctrl){
		if(m->ctrl->registered&&!check(!serdev_controller_remove(m->ctrl),"remove QCA UART model"))return EIO;
		serdev_controller_put(m->ctrl);
	}
	if(m->power&&!check(!pwrseq_put(m->power),"release QCA power reference"))return EIO;
	if(m->provider&&!check(!pwrseq_device_unregister(m->provider),"remove QCA power model"))return EIO;
	release_firmware(m->patch);release_firmware(m->nvm);
	if(m->fixture){check(!filesystem_umount(m->fixture),"remove isolated synthetic firmware filesystem");file_unref(m->fixture);}
	free(m->download);free(m);
	return r;
}

static int qca_selftest(void){
	passed=failed=0;
	test_names();
	test_urls();
	test_protocol();
	test_formats();
	test_overrides();
	test_power_resources();
	test_bindings(false);
	test_bindings(true);
	check(!test_download(true),"synthetic firmware exercises QCA IBS without a partition fixture");
	qca_test_peri_mode=QCA_PERI_TEST_PATCHED;
	check(!test_download(true),"a Brahma controller brings up its patched peripheral");
	qca_test_peri_mode=QCA_PERI_TEST_MISSING;
	check(!test_download(true),"a Brahma controller without peripheral firmware still starts");
	static const uint8_t partition_modes[]={QCA_PERI_TEST_DOWNLOAD,QCA_PERI_TEST_MALFORMED};
	for(unsigned i=0;i<ARRAY_SIZE(partition_modes);i++){
		struct qca_peri_partition*partition=zalloc(sizeof(*partition));
		qca_test_peri_mode=partition_modes[i];
		if(check(partition&&!peri_partition_add(partition,qca_test_peri_mode==QCA_PERI_TEST_MALFORMED),
			"provide a Bluetooth firmware partition"))
			check(!test_download(true),"a Brahma controller starts with partition firmware");
		if(partition)peri_partition_remove(partition);
		free(partition);
	}
	qca_test_peri_mode=QCA_PERI_TEST_NONE;
	int r=test_download(false);
	if(r&&firmware_missing(r))log_info("partition download fixture unavailable");
	else check(!r,"QCA firmware transport model completes");
	log_info("QCA HCI self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(qca,"qca","QCA firmware formats and UART setup",qca_selftest,SELFTEST_DEFAULT);
