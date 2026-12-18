/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<endian.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/firmware/table.h>
#include<kernel/firmware/smbios.h>
#include"board.h"

int ath12k_board_name(const struct ath12k_board_id*id,char*name,size_t size,bool variant){
	int n=snprintf(name,size,"bus=pci,vendor=%04x,device=%04x,subsystem-vendor=%04x,subsystem-device=%04x,qmi-chip-id=%u,qmi-board-id=%u%s%s",
		id->vendor,id->device,id->subvendor,id->subdevice,id->chip,id->board,
		variant&&id->variant[0]?",variant=":"",variant?id->variant:"");
	return n<0||(size_t)n>=size?ENAMETOOLONG:0;
}

static int next_ie(const uint8_t**data,size_t*size,uint32_t*id,const uint8_t**body,size_t*len){
	uint32_t header[2];
	size_t padded;
	if(*size<sizeof(header))return EBADMSG;
	memcpy(header,*data,sizeof(header));
	*id=le32toh(header[0]);
	*len=le32toh(header[1]);
	*data+=sizeof(header),*size-=sizeof(header);
	if(*len>*size||*len>SIZE_MAX-3)return EBADMSG;
	padded=(*len+3)&~(size_t)3;
	if(padded>*size)return EBADMSG;
	*body=*data;
	*data+=padded,*size-=padded;
	return 0;
}

int ath12k_board_parse(const void*data,size_t size,const char*name,unsigned type,const uint8_t**out,size_t*length){
	static const char magic[]="QCA-ATH12K-BOARD";
	const uint8_t*p=data,*body,*part;
	size_t len,n;
	uint32_t id,sub;
	int r;
	if(!data||!name||!out||!length||type>1)return EINVAL;
	*out=NULL,*length=0;
	size_t start=(sizeof(magic)+3)&~(size_t)3;
	if(size<start||memcmp(p,magic,sizeof(magic)))return EBADMSG;
	p+=start,size-=start;
	while(size){
		if((r=next_ie(&p,&size,&id,&body,&len)))return r;
		if(id!=type)continue;
		bool match=false;
		while(len){
			if((r=next_ie(&body,&len,&sub,&part,&n)))return r;
			if(sub==0)match|=n==strlen(name)&&!memcmp(part,name,n);
			else if(sub==1&&match){
				if(!n||n>256U*1024)return EBADMSG;
				*out=part,*length=n;
				return 0;
			}
		}
	}
	return ENOENT;
}

int ath12k_board_smbios(const void*data,size_t size,char*variant,size_t capacity){
	const uint8_t*p=data;
	if(!data||!variant||!capacity)return EINVAL;
	for(size_t at=0;size-at>=4;){
		const uint8_t*rec=p+at;
		size_t end=at+rec[1];
		if(rec[1]<4||end>size)return EBADMSG;
		while(size-end>=2&&(p[end]||p[end+1]))end++;
		if(size-end<2)return EBADMSG;
		if(rec[0]==0xf8&&rec[1]==9&&rec[8]){
			const char*s=(const char*)rec+9;
			size_t n=strnlen(s,end-at-9);
			if(n<4||memcmp(s,"BDF_",4)||n-4>=capacity)return EBADMSG;
			for(size_t i=4;i<n;i++)if((unsigned char)s[i]<32||(unsigned char)s[i]>126)return EBADMSG;
			memcpy(variant,s+4,n-4),variant[n-4]=0;
			return 0;
		}
		if(rec[0]==127)break;
		at=end+2;
	}
	return ENOENT;
}

/*
 * Linux ath11k core.c ath11k_core_check_dt (ath12k binding qcom,ath12k-wsi.yaml):
 * qcom,calibration-variant, else the deprecated per-driver name.
 */
int ath12k_board_variant_dt(of_node*node,char*variant,size_t capacity){
	static const char*const names[]={"qcom,calibration-variant","qcom,ath12k-calibration-variant"};
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		int len,r=0;
		if(!of_get_property(node,names[i],&len))continue;
		/* Present wins, even empty: Linux then has bdf_ext[0] == 0, no variant. */
		char*value=of_read_string(node,names[i],NULL);
		if(value&&strlen(value)>=capacity)r=E2BIG;
		else strlcpy(variant,value?:"",capacity);
		free(value);
		return r;
	}
	return ENOENT;
}

int ath12k_board_identity(pci_dev*pdev,struct ath12k_board_id*id){
	firmware_table*table;
	void*copy;
	size_t size,offset;
	int r=0;
	*id=(struct ath12k_board_id){.vendor=pdev->vendor,.device=pdev->device,
		.subvendor=pdev->subsystem_vendor,.subdevice=pdev->subsystem_device};
	if(pdev->function_of_state==PCI_FUNCTION_OF_AVAILABLE){
		of_node node={.fdt=&pdev->function_of_fdt,.node=pdev->function_of_node};
		r=ath12k_board_variant_dt(&node,id->variant,sizeof(id->variant));
		if(r!=ENOENT)return r;
		r=0;
	}
	/* Linux core.c ath12k_core_check_smbios: type 0xf8, "BDF_<variant>". */
	table=firmware_table_get(FIRMWARE_TABLE_SMBIOS3);
	if(!table)table=firmware_table_get(FIRMWARE_TABLE_SMBIOS2);
	if(!table)return 0;
	size=firmware_table_size(table);
	copy=malloc(size);
	if(!copy){firmware_table_unref(table);return ENOMEM;}
	r=firmware_table_materialize(table,copy,size,0);
	if(!r){
		offset=firmware_table_kind(table)==FIRMWARE_TABLE_SMBIOS3?
			((smbios3_entry*)copy)->address:((smbios2_entry*)copy)->address;
		r=offset>size?EBADMSG:ath12k_board_smbios((uint8_t*)copy+offset,size-offset,id->variant,sizeof(id->variant));
	}
	free(copy);
	firmware_table_unref(table);
	return r==ENOENT?0:r;
}

int ath12k_firmware_request(const firmware**fw,device*dev,const struct ath12k_hw_params*hw,const char*name){
	int r=request_firmware_in(fw,hw->fw_dir,name,dev);
	if(r)dev_warn(dev,"ath12k firmware %s/%s: %s",hw->fw_dir,name,strerror(r));
	return r;
}

/* Linux core.c ath12k_core_fetch_board_data_api_n for one board name. */
static int fetch_api_n(struct ath12k_board_data*bd,device*dev,const struct ath12k_hw_params*hw,
	const char*name,bool regdb){
	const firmware*fw=NULL;
	int r=request_firmware_in(&fw,hw->fw_dir,"board-2.bin",dev);
	if(r){
		dev_debug(dev,"ath12k %s/board-2.bin: %s",hw->fw_dir,strerror(r));
		return r;
	}
	r=ath12k_board_parse(fw->data,fw->size,name,regdb,&bd->data,&bd->size);
	dev_debug(dev,"ath12k board-2.bin %s entry '%s': %s",regdb?"regdb":"board",name,r?strerror(r):"found");
	if(r){
		release_firmware(fw);
		bd->data=NULL,bd->size=0;
		return r;
	}
	bd->fw=fw;
	snprintf(bd->source,sizeof(bd->source),"board-2.bin %s",name);
	return 0;
}

/* Linux core.c ath12k_core_fetch_board_data_api_1. */
static int fetch_api_1(struct ath12k_board_data*bd,device*dev,const struct ath12k_hw_params*hw,
	const char*file){
	int r=request_firmware_in(&bd->fw,hw->fw_dir,file,dev);
	dev_debug(dev,"ath12k %s/%s: %s",hw->fw_dir,file,r?strerror(r):"found");
	if(r)return r;
	bd->data=bd->fw->data,bd->size=bd->fw->size;
	strlcpy(bd->source,file,sizeof(bd->source));
	return 0;
}

/*
 * Linux core.c ath12k_core_fetch_bdf: board-2.bin by the full board name
 * (ath12k_core_create_board_name), then by the name without the variant
 * (ath12k_core_create_fallback_board_name), then board.bin. regdb follows
 * ath12k_core_fetch_regdb: the full name, "bus=pci"
 * (ath12k_core_create_bus_type_board_name), then regdb.bin. Any failure of
 * one step, a malformed board-2.bin included, moves on to the next.
 */
int ath12k_board_fetch_chain(struct ath12k_board_data*bd,device*dev,const struct ath12k_hw_params*hw,
	const struct ath12k_board_id*id,bool regdb,enum ath12k_board_chain chain){
	char name[ATH12K_BOARD_NAME_SIZE],fallback[ATH12K_BOARD_NAME_SIZE];
	int r;
	*bd=(struct ath12k_board_data){0};
	if(!id||!hw||!hw->fw_dir)return EINVAL;
	if(chain==ATH12K_BOARD_VARIANT&&!id->variant[0])return ENOENT;
	if((r=ath12k_board_name(id,name,sizeof(name),true)))return r;
	if(!(r=fetch_api_n(bd,dev,hw,name,regdb)))return 0;
	if(chain==ATH12K_BOARD_VARIANT)return r;
	if(regdb)strlcpy(fallback,"bus=pci",sizeof(fallback));
	else if((r=ath12k_board_name(id,fallback,sizeof(fallback),false)))return r;
	if(strcmp(fallback,name)&&!(r=fetch_api_n(bd,dev,hw,fallback,regdb)))return 0;
	if(!(r=fetch_api_1(bd,dev,hw,regdb?"regdb.bin":"board.bin")))return 0;
	dev_warn(dev,"ath12k %s data for '%s' not in %s/board-2.bin or %s: %s",regdb?"regdb":"board",
		name,hw->fw_dir,regdb?"regdb.bin":"board.bin",strerror(r));
	return r;
}

int ath12k_board_fetch(struct ath12k_board_data*bd,device*dev,const struct ath12k_hw_params*hw,
	const struct ath12k_board_id*id,bool regdb){
	return ath12k_board_fetch_chain(bd,dev,hw,id,regdb,ATH12K_BOARD_LINUX);
}
