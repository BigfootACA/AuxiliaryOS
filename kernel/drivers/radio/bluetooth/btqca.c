/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/bluetooth/qca.h>
#include<kernel/bluetooth/hci_core.h>
#include<kernel/time/timer.h>
#include<stdio.h>

#define EDL_PATCH_CMD_OPCODE 0xfc00U
#define EDL_PATCH_VER_REQ_CMD 0x19U
#define EDL_PATCH_TLV_REQ_CMD 0x1eU
#define EDL_GET_BUILD_INFO_CMD 0x20U
#define EDL_GET_BID_REQ_CMD 0x23U
#define EDL_WRITE_BD_ADDR_OPCODE 0xfc14U
#define MAX_SIZE_PER_TLV_SEGMENT 243U

int qca_read_soc_version(struct hci_dev*hdev,struct qca_btsoc_version*version){
	uint8_t command=EDL_PATCH_VER_REQ_CMD;
	struct sk_buff*skb=NULL;
	int r=hci_cmd_sync(hdev,EDL_PATCH_CMD_OPCODE,1,&command,HCI_INIT_TIMEOUT,&skb);
	if(r)return r;
	if(skb->len!=15||skb->data[0]||skb->data[1]!=EDL_PATCH_VER_REQ_CMD){r=EPROTO;goto done;}
	const uint8_t*p=skb->data+3;
	version->product_id=bt_get_le32(p);
	version->patch_ver=bt_get_le16(p+4);
	version->rom_ver=bt_get_le16(p+6);
	version->soc_id=bt_get_le32(p+8);
	if(!version->soc_id||!version->rom_ver)r=EPROTO;
done:
	kfree_skb(skb);
	return r;
}

int qca_tlv_check_data(struct qca_fw_config*config,uint8_t*data,size_t size){
	if(!config||!data)return EINVAL;
	config->dnld_mode=QCA_SKIP_EVT_NONE;
	if(config->type==ELF_TYPE_PATCH){
		if(size<52||memcmp(data,"\177ELF",4)||data[4]!=1||data[5]!=1||data[6]!=1)return EINVAL;
		config->dnld_mode=QCA_SKIP_EVT_VSE_CC;
		return 0;
	}
	if(size<4)return EINVAL;
	uint32_t header=bt_get_le32(data);
	unsigned type=header&0xff;
	size_t length=header>>8;
	if(length>size-4)return EINVAL;
	if(config->type==TLV_TYPE_PATCH){
		if(type!=1||length<24||data[14]>QCA_SKIP_EVT_VSE_CC)return EINVAL;
		config->dnld_mode=data[14];
		return 0;
	}
	if(config->type!=TLV_TYPE_NVM)return EINVAL;
	uint8_t*p=data+4;
	if(type==4){
		if(length<4)return EINVAL;
		header=bt_get_le32(p);
		type=header&0xff;
		size_t inner=header>>8;
		if(inner>length-4)return EINVAL;
		length=inner;
		p+=4;
	}
	if(type!=2)return EINVAL;
	size_t offset=0;
	while(offset<length){
		if(length-offset<12)return EINVAL;
		uint16_t tag=bt_get_le16(p+offset),len=bt_get_le16(p+offset+2);
		if(len>length-offset-12)return EINVAL;
		uint8_t*value=p+offset+12;
		switch(tag){
			case 2:if(len!=6)return EINVAL;memcpy(config->bdaddr,value,6);break;
			case 17:
				if(len<3)return EINVAL;
				value[0]|=0x80;
				value[1]=config->user_baud_rate;
				break;
			case 27:
				if(!len)return EINVAL;
				value[0]|=1;
				break;
			default:break;
		}
		offset+=12U+len;
	}
	return 0;
}

static int qca_tlv_send_segment(struct hci_dev*hdev,const uint8_t*data,unsigned size,bool ack){
	uint8_t command[MAX_SIZE_PER_TLV_SEGMENT+2];
	struct sk_buff*skb=NULL;
	command[0]=EDL_PATCH_TLV_REQ_CMD;
	command[1]=size;
	memcpy(command+2,data,size);
	if(!ack)return hci_cmd_send(hdev,EDL_PATCH_CMD_OPCODE,size+2,command);
	int r=hci_cmd_sync(hdev,EDL_PATCH_CMD_OPCODE,size+2,command,HCI_INIT_TIMEOUT,&skb);
	if(!r&&(skb->len!=2||skb->data[0]||skb->data[1]!=EDL_PATCH_TLV_REQ_CMD))r=EPROTO;
	kfree_skb(skb);
	return r;
}

#define QCA_TLV_HEADER_SIZE 4U
#define QCA_TLV_TYPE_NESTED 4U
#define QCA_NVM_TAG_HEADER_SIZE 12U
/* An override record starts with tag (be16), offset (be16) and length. */
#define QCA_NVM_OVERRIDE_HEADER_SIZE 5U

static uint16_t qca_get_be16(const uint8_t*p){
	return (uint16_t)(p[0]<<8|p[1]);
}

/* The data of a tag in a plain or nested NVM TLV, or NULL. */
static uint8_t*qca_nvm_tag(uint8_t*data,size_t size,uint16_t id,size_t*length){
	if(size<QCA_TLV_HEADER_SIZE)return NULL;
	uint32_t header=bt_get_le32(data);
	unsigned type=header&0xff;
	size_t total=header>>8;
	if(total>size-QCA_TLV_HEADER_SIZE)return NULL;
	uint8_t*p=data+QCA_TLV_HEADER_SIZE;
	if(type==QCA_TLV_TYPE_NESTED){
		if(total<QCA_TLV_HEADER_SIZE)return NULL;
		header=bt_get_le32(p);
		type=header&0xff;
		size_t inner=header>>8;
		if(inner>total-QCA_TLV_HEADER_SIZE)return NULL;
		total=inner;
		p+=QCA_TLV_HEADER_SIZE;
	}
	if(type!=TLV_TYPE_NVM)return NULL;
	size_t offset=0;
	while(total-offset>=QCA_NVM_TAG_HEADER_SIZE){
		uint16_t tag=bt_get_le16(p+offset);
		uint16_t len=bt_get_le16(p+offset+2);
		if(len>total-offset-QCA_NVM_TAG_HEADER_SIZE)return NULL;
		if(tag==id){
			*length=len;
			return p+offset+QCA_NVM_TAG_HEADER_SIZE;
		}
		offset+=QCA_NVM_TAG_HEADER_SIZE+len;
	}
	return NULL;
}

static bool qca_override_warned;

/* A different NVM release must not be patched blindly. */
static void qca_override_skipped(struct hci_dev*hdev,uint16_t tag,uint16_t offset){
	if(!__atomic_exchange_n(&qca_override_warned,true,__ATOMIC_ACQ_REL))
		dev_warn(&hdev->dev,"NVM tag %u offset %u does not hold the expected bytes, override skipped",tag,offset);
	else dev_debug(&hdev->dev,"NVM tag %u offset %u override skipped",tag,offset);
}

unsigned qca_nvm_apply_overrides(struct hci_dev*hdev,uint8_t*nvm,size_t size,
	const uint8_t*records,size_t count){
	unsigned applied=0;
	unsigned total=0;
	size_t at=0;
	if(!nvm||!records)return 0;
	while(count-at>=QCA_NVM_OVERRIDE_HEADER_SIZE){
		uint16_t tag=qca_get_be16(records+at);
		uint16_t offset=qca_get_be16(records+at+2);
		uint8_t length=records[at+4];
		at+=QCA_NVM_OVERRIDE_HEADER_SIZE;
		if(!length||count-at<2U*length)break;
		const uint8_t*old=records+at;
		const uint8_t*replacement=old+length;
		at+=2U*length;
		total++;
		size_t tag_length=0;
		uint8_t*value=qca_nvm_tag(nvm,size,tag,&tag_length);
		if(!value||offset>tag_length||length>tag_length-offset||memcmp(value+offset,old,length)){
			qca_override_skipped(hdev,tag,offset);
			continue;
		}
		memcpy(value+offset,replacement,length);
		applied++;
		dev_debug(&hdev->dev,"NVM tag %u offset %u: %u bytes rewritten",tag,offset,length);
	}
	if(at!=count)dev_warn(&hdev->dev,"NVM overrides end in a truncated record");
	if(total)dev_info(&hdev->dev,"applied %u of %u machine NVM overrides",applied,total);
	return applied;
}

int qca_download_firmware(struct hci_dev*hdev,struct qca_fw_config*config){
	const firmware*fw=NULL;
	uint8_t*data;
	int r=qca_request_firmware(&fw,config->fwname,&hdev->dev);
	if(r&&firmware_missing(r)&&config->type==TLV_TYPE_NVM){
		char*dot=strrchr(config->fwname,'.');
		if(dot&&dot[1]=='b'&&strcmp(dot,".bin")){
			strlcpy(dot,".bin",sizeof(config->fwname)-(dot-config->fwname));
			r=qca_request_firmware(&fw,config->fwname,&hdev->dev);
		}
	}
	if(r)return r;
	if(!fw->size||fw->size>4U*1024U*1024U){release_firmware(fw);return EFBIG;}
	dev_info(&hdev->dev,"loaded firmware %s (%zu bytes)",fw->name,fw->size);
	size_t size=fw->size;
	data=memdup(fw->data,size);
	release_firmware(fw);
	if(!data)return ENOMEM;
	if((r=qca_tlv_check_data(config,data,size)))goto done;
	if(config->type==TLV_TYPE_NVM&&config->overrides)
		qca_nvm_apply_overrides(hdev,data,size,config->overrides,config->overrides_size);
	for(size_t offset=0;offset<size;){
		unsigned segment=MIN(size-offset,MAX_SIZE_PER_TLV_SEGMENT);
		bool ack=offset+segment==size||config->dnld_mode==QCA_SKIP_EVT_NONE||config->dnld_mode==QCA_SKIP_EVT_CC;
		if((r=qca_tlv_send_segment(hdev,data+offset,segment,ack)))break;
		offset+=segment;
	}
done:
	free(data);
	return r;
}

static int qca_read_fw_id(struct hci_dev*hdev,uint16_t*id){
	uint8_t command=EDL_GET_BID_REQ_CMD;
	struct sk_buff*skb=NULL;
	int r=hci_cmd_sync(hdev,EDL_PATCH_CMD_OPCODE,1,&command,HCI_INIT_TIMEOUT,&skb);
	if(!r){
		if(skb->len<5||skb->data[0]||skb->data[1]!=command)r=EPROTO;
		else *id=((uint16_t)skb->data[3]<<8)|skb->data[4];
	}
	kfree_skb(skb);
	return r;
}

static int qca_read_fw_build_info(struct hci_dev*hdev){
	uint8_t command=EDL_GET_BUILD_INFO_CMD;
	struct sk_buff*skb=NULL;
	int r=hci_cmd_sync(hdev,EDL_PATCH_CMD_OPCODE,1,&command,HCI_INIT_TIMEOUT,&skb);
	if(!r&&(skb->len<3||skb->data[0]||skb->data[1]!=command||skb->data[2]>skb->len-3))r=EPROTO;
	kfree_skb(skb);
	return r;
}

static int firmware_name(char*out,size_t size,const char*name,const char*stem,unsigned rom,uint16_t id,bool nvm){
	int n;
	if(name&&*name){
		const char*dot=strrchr(name,'.');
		if(!nvm||dot)return strlcpy(out,name,size)>=size?ENAMETOOLONG:0;
		stem=name;
		rom=0;
	}
	char version[4]="";
	if(rom)snprintf(version,sizeof(version),"%02x",rom);
	if(nvm&&id&&id!=0xffff)n=snprintf(out,size,"qca/%s%s.b%02x",stem,version,id);
	else n=snprintf(out,size,"qca/%s%s.%s",stem,version,nvm?"bin":"mbn");
	return n<0||(size_t)n>=size?ENAMETOOLONG:0;
}

int qca_get_firmware_name(char*out,size_t size,enum qca_btsoc_type type,
	struct qca_btsoc_version version,const char*name,uint16_t id,bool nvm){
	if(!out||!size||(type!=QCA_WCN7860&&type!=QCA_WCN7850))return EINVAL;
	unsigned rom=((version.rom_ver&0x0f00)>>4)|(version.rom_ver&0x0f);
	const char*stem=type==QCA_WCN7860?(nvm?"gngbtnv":"gngbtfw"):(nvm?"hmtnv":"hmtbtfw");
	if(type==QCA_WCN7860&&version.product_id==0x21&&version.soc_id==0x40210200&&version.rom_ver==0x0200)
		stem=nvm?"brhbtnv":"brhbtfw";
	int r=firmware_name(out,size,name,stem,rom,id,nvm);
	if(!r&&(!name||!*name)&&!nvm&&type==QCA_WCN7850){
		char*dot=strrchr(out,'.');
		memcpy(dot,".tlv",sizeof(".tlv"));
	}
	return r;
}

static bool qca_brahma(struct qca_btsoc_version version){
	if(version.product_id!=0x21)return false;
	if(version.soc_id!=0x40210200)return false;
	return version.rom_ver==0x0200;
}

/* Only the Brahma controller is known to carry a peripheral subsystem. */
int qca_get_peri_firmware_name(char*out,size_t size,
	struct qca_btsoc_version version,uint16_t id,bool nvm){
	if(!out||!size)return EINVAL;
	if(!qca_brahma(version))return ENOENT;
	unsigned rom=((version.rom_ver&0x0f00)>>4)|(version.rom_ver&0x0f);
	return firmware_name(out,size,NULL,nvm?"brhperinv":"brhperifw",rom,id,nvm);
}

int qca_get_tmel_firmware_name(char*out,size_t size,struct qca_btsoc_version version){
	if(!out||!size)return EINVAL;
	if(!qca_brahma(version))return ENOENT;
	unsigned rom=((version.rom_ver&0x0f00)>>4)|(version.rom_ver&0x0f);
	int n=snprintf(out,size,"tmel_peach_%02x.elf",rom);
	return n<0||(size_t)n>=size?ENAMETOOLONG:0;
}

int qca_set_bdaddr(struct hci_dev*hdev,const bdaddr_t*bdaddr){
	uint8_t swapped[6];
	for(unsigned i=0;i<6;i++)swapped[i]=bdaddr->b[5-i];
	return hci_cmd_sync(hdev,EDL_WRITE_BD_ADDR_OPCODE,6,swapped,HCI_INIT_TIMEOUT,NULL);
}

/* Like Linux, an address equal to the NVM tag means the unit has no own address. */
static int qca_check_bdaddr(struct hci_dev*hdev,const struct qca_fw_config*config){
	static const uint8_t none[6];
	struct sk_buff*skb=NULL;
	bool placeholder=false;
	int r=hci_cmd_sync(hdev,HCI_OP_READ_BD_ADDR,0,NULL,HCI_INIT_TIMEOUT,&skb);
	if(r)return r;
	if(skb->len!=7||skb->data[0])r=EPROTO;
	else if(memcmp(config->bdaddr,none,6))placeholder=!memcmp(skb->data+1,config->bdaddr,6);
	kfree_skb(skb);
	if(!r)__atomic_store_n(&hdev->bdaddr_default,placeholder,__ATOMIC_RELEASE);
	return r;
}

int qca_uart_setup(struct hci_dev*hdev,uint8_t baud,enum qca_btsoc_type type,
	struct qca_btsoc_version version,const char*nvm,const char*patch,
	const uint8_t*overrides,size_t overrides_size){
	struct qca_fw_config config={.user_baud_rate=baud};
	uint16_t id=0;
	int r;
	if(type!=QCA_WCN7860&&type!=QCA_WCN7850)return ENOTSUP;
	config.type=type==QCA_WCN7860?ELF_TYPE_PATCH:TLV_TYPE_PATCH;
	if((r=qca_get_firmware_name(config.fwname,sizeof(config.fwname),type,version,patch,0,false)))return r;
	dev_debug(&hdev->dev,"firmware selector product=%#x soc=%#x rom=%#x patch=%s",
		version.product_id,version.soc_id,version.rom_ver,config.fwname);
	if((r=qca_download_firmware(hdev,&config)))return r;
	msleep(10);
	if((r=qca_read_fw_id(hdev,&id)))return r;
	config.type=TLV_TYPE_NVM;
	if((r=qca_get_firmware_name(config.fwname,sizeof(config.fwname),type,version,nvm,id,true)))return r;
	dev_debug(&hdev->dev,"board id %#x nvm %s",id,config.fwname);
	config.overrides=overrides;
	config.overrides_size=overrides_size;
	if((r=qca_download_firmware(hdev,&config)))return r;
	uint8_t logging[]={0x14,0};
	if((r=hci_cmd_sync(hdev,0xfc17,2,logging,HCI_INIT_TIMEOUT,NULL)))return r;
	if((r=hci_cmd_sync(hdev,HCI_OP_RESET,0,NULL,HCI_INIT_TIMEOUT,NULL)))return r;
	if((r=qca_check_bdaddr(hdev,&config)))return r;
	return qca_read_fw_build_info(hdev);
}
