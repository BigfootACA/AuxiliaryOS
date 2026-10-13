#include"spi-nor.h"

static uint32_t get_le32(const uint8_t*p){
	return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}

static int snor_read_sfdp(w25q_data*data,uint32_t address,void*buffer,size_t length){
	uint8_t command[5];
	if(snor_uses_mem_ops(data->spi))
		return snor_mem_exec(data,SNOR_OP_RDSFDP,3,address,8,SPI_NBITS_SINGLE,SPI_MEM_DATA_IN,buffer,&length,SPI_NBITS_SINGLE,false);
	snor_command(SNOR_OP_RDSFDP,3,address,8,command);
	return spi_write_then_read(data->spi,command,sizeof(command),buffer,length);
}

static int snor_parse_bfpt(w25q_data*data,const uint8_t*header,uint32_t*saved_bfpt,size_t*saved_count){
	uint8_t raw[20*4];
	uint32_t bfpt[20]={0};
	uint32_t density;
	uint32_t value;
	uint32_t pointer=(uint32_t)header[4]|((uint32_t)header[5]<<8)|((uint32_t)header[6]<<16);
	size_t count=MIN((size_t)header[3],ARRAY_SIZE(bfpt));
	unsigned erase_count=0;
	if(header[2]!=1||header[3]<9)RET(EINVAL);
	CHKRET(snor_read_sfdp(data,pointer,raw,count*4));
	for(size_t i=0;i<count;i++)bfpt[i]=get_le32(raw+i*4);
	density=bfpt[1];
	if(density&BIT(31)){
		value=density&~BIT(31);
		if(value>63)RET(EOVERFLOW);
		data->size=(UINT64_C(1)<<value)/8U;
	}else{
		if((density&7U)!=7U)RET(EINVAL);
		data->size=((uint64_t)density+1U)/8U;
	}
	if(!data->size)RET(EINVAL);
	value=(bfpt[0]>>17)&3U;
	if(value==2){
		data->address_width=4;
		data->addr_mode=SNOR_ADDR_4B_ALWAYS;
	}else if(value<=1)data->address_width=3;
	else RET(EINVAL);
	for(unsigned i=0;i<SNOR_MAX_ERASE_TYPES;i++){
		uint16_t half=(uint16_t)(bfpt[7+i/2]>>((i&1U)*16));
		uint8_t exponent=(uint8_t)half;
		uint8_t opcode=(uint8_t)(half>>8);
		if(!exponent||exponent>=32||!opcode||opcode==0xff||(UINT64_C(1)<<exponent)>data->size)continue;
		data->erase_types[erase_count++]=(snor_erase_type){
			.size=UINT32_C(1)<<exponent,
			.opcode=opcode,
			.index=(uint8_t)i,
		};
	}
	if(!erase_count&&!data->no_erase)RET(EINVAL);
	data->erase_count=(uint8_t)erase_count;
	if(count>=11){
		value=(bfpt[10]>>4)&0xfU;
		if(value>=8&&value<=12)data->page_size=(uint16_t)(1U<<value);
	}
	if(!data->page_size)data->page_size=SNOR_DEFAULT_PAGE_SIZE;
	if(count>=15){
		switch((bfpt[14]>>20)&7U){
			case 0:data->qer=SNOR_QER_NONE;break;
			case 1:data->qer=SNOR_QER_SR2_BIT1;break;
			case 2:data->qer=SNOR_QER_SR1_BIT6;break;
			case 3:data->qer=SNOR_QER_SR2_BIT7;break;
			case 4:data->qer=SNOR_QER_SR2_BIT1_NO_READ;break;
			case 5:data->qer=SNOR_QER_SR2_BIT1;break;
			default:break;
		}
		if(bfpt[0]&BIT(22))data->part_flags|=SNOR_PART_QUAD;
	}
	if(count>=16&&data->size>SNOR_16M){
		value=bfpt[15];
		if(value&BIT(29))data->addr_mode=SNOR_ADDR_4B_OPCODES;
		else if((value&BIT(27))&&(value&BIT(17)))data->addr_mode=SNOR_ADDR_4B_BRWR;
		else if((value&BIT(25))&&(value&BIT(15)))data->addr_mode=SNOR_ADDR_4B_WREN_MODE;
		else if((value&BIT(24))&&(value&BIT(14)))data->addr_mode=SNOR_ADDR_4B_MODE;
	}
	data->sfdp_major=header[2];
	data->sfdp_minor=header[1];
	memcpy(saved_bfpt,bfpt,count*sizeof(*bfpt));
	*saved_count=count;
	return 0;
}

static int snor_parse_4bait(w25q_data*data,const uint8_t*header){
	uint8_t raw[8];
	uint32_t dword1;
	uint32_t dword2;
	uint32_t pointer;
	bool have_erase=false;
	if(header[2]!=1||header[3]<2)RET(EINVAL);
	pointer=(uint32_t)header[4]|((uint32_t)header[5]<<8)|((uint32_t)header[6]<<16);
	CHKRET(snor_read_sfdp(data,pointer,raw,sizeof(raw)));
	dword1=get_le32(raw);
	dword2=get_le32(raw+4);
	if(!(dword1&BIT(0))||!(dword1&BIT(6)))RET(ENOTSUP);
	for(unsigned i=0;i<data->erase_count;i++){
		unsigned index=data->erase_types[i].index;
		if(dword1&BIT(9+index)){
			data->erase_types[i].opcode_4b=(uint8_t)(dword2>>(index*8));
			if(data->erase_types[i].opcode_4b)have_erase=true;
		}
	}
	if(!have_erase&&!data->no_erase)RET(ENOTSUP);
	data->addr_mode=SNOR_ADDR_4B_OPCODES;
	data->dedicated_quad_program=!!(dword1&BIT(7));
	if(dword1&BIT(4))data->part_flags|=SNOR_PART_QUAD;
	return 0;
}

int snor_parse_sfdp(w25q_data*data,uint32_t*bfpt,size_t*bfpt_count){
	uint8_t header[8];
	uint8_t param[8];
	uint8_t best_bfpt[8]={0};
	uint8_t best_4bait[8]={0};
	unsigned headers;
	bool found_bfpt=false;
	bool found_4bait=false;
	CHKRET(snor_read_sfdp(data,0,header,sizeof(header)));
	if(memcmp(header,"SFDP",4)||header[5]!=1)RET(ENODEV);
	headers=(unsigned)header[6]+1U;
	if(headers>SNOR_MAX_PARAM_HEADERS)RET(EOVERFLOW);
	for(unsigned i=0;i<headers;i++){
		CHKRET(snor_read_sfdp(data,8U+i*8U,param,sizeof(param)));
		if(
			param[0]==0x00&&param[7]==0xff&&
			(!found_bfpt||param[2]>best_bfpt[2]||(param[2]==best_bfpt[2]&&param[1]>best_bfpt[1]))
		){
			memcpy(best_bfpt,param,8);
			found_bfpt=true;
		}
		if(
			param[0]==0x84&&param[7]==0xff&&
			(!found_4bait||param[2]>best_4bait[2]||(param[2]==best_4bait[2]&&param[1]>best_4bait[1]))
		){
			memcpy(best_4bait,param,8);
			found_4bait=true;
		}
	}
	if(!found_bfpt)RET(ENODEV);
	CHKRET(snor_parse_bfpt(data,best_bfpt,bfpt,bfpt_count));
	data->sfdp_valid=true;
	if(found_4bait&&data->size>SNOR_16M)(void)snor_parse_4bait(data,best_4bait);
	return 0;
}
