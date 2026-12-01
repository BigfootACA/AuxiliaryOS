/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include"firmware.h"

int ath12k_fw_name(enum ath12k_fw_layout layout,enum ath12k_fw_kind kind,unsigned major,
	uint32_t chip,uint32_t board,char*name,size_t size){
	static const char*const linux_names[]={"amss.bin","m3.bin","aux_ucode.bin","qdss.cfg","regdb.bin","board-2.bin"};
	const char*file=NULL;
	int n;
	if(!name||!size||(unsigned)kind>=ARRAY_SIZE(linux_names))return EINVAL;
	if(layout==ATH12K_FW_LINUX)file=linux_names[kind];
	else if(layout==ATH12K_FW_CNSS){
		switch(kind){
			case ATH12K_FW_AMSS:file=major==2?"amss20.bin":"amss.bin";break;
			case ATH12K_FW_M3:file=major==2?"phy_ucode20.elf":"phy_ucode.elf";break;
			case ATH12K_FW_AUX:file=major==2?"aux_ucode20.elf":"aux_ucode.elf";break;
			case ATH12K_FW_QDSS:file=major==2?"qdss_trace_config_v2.cfg":"qdss_trace_config_v1.cfg";break;
			case ATH12K_FW_REGDB:file="regdb.bin";break;
			case ATH12K_FW_BDF:
				if(board>UINT16_MAX)return ERANGE;
				if(board==0xff)file=chip&0x10?"bdwlang.elf":"bdwlan.elf";
				else if(board<0xff)n=snprintf(name,size,"%s%02x",chip&0x10?"bdwlang.e":"bdwlan.e",board);
				else n=snprintf(name,size,"bdwlan%02x.e%02x",board>>8,board&255);
				if(!file)return n<0||(size_t)n>=size?ENAMETOOLONG:0;
				break;
		}
	}else return EINVAL;
	n=snprintf(name,size,"%s",file);
	return n<0||(size_t)n>=size?ENAMETOOLONG:0;
}

static int load(struct ath12k_fw*f,enum ath12k_fw_layout layout,enum ath12k_fw_kind kind,
	uint32_t chip,uint32_t board,const firmware**out){
	char name[64];
	const char*dir=layout==ATH12K_FW_CNSS?f->cnss_dir:f->hw->fw_dir;
	int r;
	if(!dir)return ENOENT;
	if((r=ath12k_fw_name(layout,kind,f->major,chip,board,name,sizeof(name))))return r;
	r=request_firmware_in(out,dir,name,f->dev);
	if(!r)dev_debug(f->dev,"ath12k firmware %s (%zu bytes)",(*out)->name,(*out)->size);
	else if(!firmware_missing(r)||kind!=ATH12K_FW_AMSS||!f->missing_reported)
		dev_debug(f->dev,"ath12k firmware %s/%s: %s",dir,name,strerror(r));
	return r;
}

int ath12k_fw_load(struct ath12k_fw*f,enum ath12k_fw_kind kind,uint32_t chip,uint32_t board,const firmware**out){
	int r;
	if(!f||!f->hw||!out)return EINVAL;
	*out=NULL;
	if(f->layout==ATH12K_FW_AUTO){
		if(kind!=ATH12K_FW_AMSS)return EINVAL;
		r=load(f,ATH12K_FW_CNSS,kind,chip,board,out);
		if(!r){f->layout=ATH12K_FW_CNSS;return 0;}
		if(!firmware_missing(r))return r;
		r=load(f,ATH12K_FW_LINUX,kind,chip,board,out);
		if(!r){f->layout=ATH12K_FW_LINUX;return 0;}
	}else r=load(f,f->layout,kind,chip,board,out);
	if(r&&(!firmware_missing(r)||kind!=ATH12K_FW_AMSS||!f->missing_reported)){
		char name[64]={0};
		if(ath12k_fw_name(f->layout==ATH12K_FW_LINUX?ATH12K_FW_LINUX:ATH12K_FW_CNSS,
			kind,f->major,chip,board,name,sizeof(name)))strlcpy(name,"invalid identifier",sizeof(name));
		if(f->layout==ATH12K_FW_AUTO)
			dev_warn(f->dev,"ath12k firmware %s/%s and %s/amss.bin: %s",
				f->cnss_dir?:"(no CNSS directory)",name,f->hw->fw_dir,strerror(r));
		else dev_warn(f->dev,"ath12k firmware %s/%s: %s",
			f->layout==ATH12K_FW_LINUX?f->hw->fw_dir:f->cnss_dir,name,strerror(r));
		if(kind==ATH12K_FW_AMSS)f->missing_reported=true;
	}
	return r;
}
