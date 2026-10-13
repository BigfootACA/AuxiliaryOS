#include"spi-nor.h"

static uint8_t snor_convert_erase_4b(uint8_t opcode){
	switch(opcode){
		case SNOR_OP_BE_4K:return SNOR_OP_BE_4K_4B;
		case SNOR_OP_BE_32K:return SNOR_OP_BE_32K_4B;
		case SNOR_OP_SE:return SNOR_OP_SE_4B;
		default:return 0;
	}
}

void snor_sort_erase_types(w25q_data*data){
	for(unsigned i=0;i<data->erase_count;i++)for(unsigned j=i+1;j<data->erase_count;j++)if(data->erase_types[j].size<data->erase_types[i].size){
		snor_erase_type swap=data->erase_types[i];
		data->erase_types[i]=data->erase_types[j];
		data->erase_types[j]=swap;
	}
}

void snor_apply_fixups(w25q_data*data,const uint32_t*bfpt,size_t count){
	uint32_t id=((uint32_t)data->id[0]<<16)|((uint32_t)data->id[1]<<8)|data->id[2];
	/* Zetta clone of W25Q128 advertises 2 MiB in its JESD216 1.0 BFPT. */
	if(id==0xef4018&&data->sfdp_major==1&&data->sfdp_minor==0&&data->size==SZ_M(2))data->size=SZ_M(16);
	/* FV/JV and E/F revisions reuse IDs; use the same discriminants as Linux. */
	if(id==0xef4019&&data->sfdp_major==1)
		data->addr_mode=data->sfdp_minor>=5?SNOR_ADDR_4B_OPCODES:SNOR_ADDR_4B_MODE;
	if(id==0xc22019&&count>=5&&(bfpt[4]&BIT(4)))data->addr_mode=SNOR_ADDR_4B_OPCODES;
	if(id==0x9d6019)data->addr_mode=SNOR_ADDR_4B_OPCODES;
	if(id==0xc84019&&data->sfdp_major==1&&data->sfdp_minor==0)data->qer=SNOR_QER_SR1_BIT6;
	if(data->part_flags&SNOR_PART_PMC_ERASE)for(unsigned i=0;i<data->erase_count;i++)if(data->erase_types[i].size==4096)
		data->erase_types[i].opcode=SNOR_OP_BE_4K_PMC;
	if(data->size>SNOR_16M&&data->addr_mode==SNOR_ADDR_3B){
		if(data->id[0]==0x01)data->addr_mode=SNOR_ADDR_4B_OPCODES;
		else if(data->id[0]==0xef||data->id[0]==0xc2||data->id[0]==0x20)data->addr_mode=SNOR_ADDR_4B_MODE;
	}
}

void snor_filter_erase_types(w25q_data*data){
	unsigned output=0;
	for(unsigned i=0;i<data->erase_count;i++){
		snor_erase_type type=data->erase_types[i];
		if(data->addr_mode==SNOR_ADDR_4B_OPCODES&&!type.opcode_4b&&!snor_convert_erase_4b(type.opcode))continue;
		data->erase_types[output++]=type;
	}
	data->erase_count=(uint8_t)output;
}

int snor_set_4byte_mode(w25q_data*data,bool enable){
	uint8_t value=enable?0x80:0;
	uint8_t zero=0;
	int r;
	if(data->addr_mode==SNOR_ADDR_4B_OPCODES||data->addr_mode==SNOR_ADDR_4B_ALWAYS)return 0;
	if(data->addr_mode==SNOR_ADDR_4B_BRWR){
		CHKRET(snor_write_enable(data));
		r=snor_reg_write(data,SNOR_OP_BRWR,&value,1);
		(void)snor_write_disable(data);
		return r;
	}
	if(data->addr_mode!=SNOR_ADDR_4B_MODE&&data->addr_mode!=SNOR_ADDR_4B_WREN_MODE)RET(ENOTSUP);
	if(data->addr_mode==SNOR_ADDR_4B_WREN_MODE)CHKRET(snor_write_enable(data));
	r=snor_reg_write(data,enable?SNOR_OP_EN4B:SNOR_OP_EX4B,NULL,0);
	if(data->addr_mode==SNOR_ADDR_4B_WREN_MODE)(void)snor_write_disable(data);
	if(!r&&!enable&&data->id[0]==0xef){
		if((r=snor_write_enable(data))==0)r=snor_reg_write(data,SNOR_OP_WREAR,&zero,1);
		(void)snor_write_disable(data);
	}
	return r;
}

static int snor_write_status(w25q_data*data,uint8_t opcode,const uint8_t*bytes,size_t len){
	int r;
	CHKRET(snor_wait_ready(data,SNOR_PROGRAM_TIMEOUT_MS));
	CHKRET(snor_write_enable(data));
	r=snor_reg_write(data,opcode,bytes,len);
	if(!r)r=snor_wait_ready(data,SNOR_PROGRAM_TIMEOUT_MS);
	(void)snor_write_disable(data);
	return r;
}

int snor_set_quad_enable(w25q_data*data,bool enable,bool save){
	uint8_t bytes[2];
	uint8_t sr1;
	uint8_t sr2=0;
	uint8_t mask;
	uint8_t opcode=SNOR_OP_WRSR;
	int r;
	if(data->qer==SNOR_QER_NONE)return 0;
	if(data->qer==SNOR_QER_SR2_BIT1_NO_READ)RET(ENOTSUP);
	CHKRET(snor_read_status(data,&sr1));
	if(data->qer==SNOR_QER_SR1_BIT6){
		mask=BIT(6);
		bytes[0]=enable?sr1|mask:sr1&~mask;
		if(save)data->saved_sr1=sr1;
		if(bytes[0]==sr1)return 0;
		r=snor_write_status(data,SNOR_OP_WRSR,bytes,1);
	}else{
		uint8_t read_opcode=data->qer==SNOR_QER_SR2_BIT7?SNOR_OP_RDSR2_BIT7:SNOR_OP_RDSR2;
		CHKRET(snor_reg_read(data,read_opcode,&sr2,1));
		mask=data->qer==SNOR_QER_SR2_BIT7?BIT(7):BIT(1);
		if(save){
			data->saved_sr1=sr1;
			data->saved_sr2=sr2;
		}
		if((enable&&sr2&mask)||(!enable&&!(sr2&mask)))return 0;
		sr2=enable?sr2|mask:sr2&~mask;
		if(data->qer==SNOR_QER_SR2_BIT7){
			opcode=SNOR_OP_WRSR2_BIT7;
			bytes[0]=sr2;
			r=snor_write_status(data,opcode,bytes,1);
		}else{
			bytes[0]=sr1;
			bytes[1]=sr2;
			r=snor_write_status(data,opcode,bytes,2);
		}
	}
	if(!r&&save)data->qe_changed=true;
	return r;
}

int snor_restore_quad_enable(w25q_data*data){
	uint8_t bytes[2];
	if(!data->qe_changed)return 0;
	if(data->qer==SNOR_QER_SR1_BIT6)return snor_write_status(data,SNOR_OP_WRSR,&data->saved_sr1,1);
	if(data->qer==SNOR_QER_SR2_BIT7)return snor_write_status(data,SNOR_OP_WRSR2_BIT7,&data->saved_sr2,1);
	bytes[0]=data->saved_sr1;
	bytes[1]=data->saved_sr2;
	return snor_write_status(data,SNOR_OP_WRSR,bytes,2);
}

static bool snor_op_supported(w25q_data*data,uint8_t opcode,uint8_t dummy,uint8_t data_width,spi_mem_data_dir direction){
	uint8_t scratch=0;
	spi_mem_op op;
	if(!snor_uses_mem_ops(data->spi))return data_width==SPI_NBITS_SINGLE;
	if(dummy&&((unsigned)dummy*data_width)%8U)return false;
	snor_init_mem_op(
		data,&op,opcode,data->address_width,0,dummy,dummy?data_width:0,direction,&scratch,direction==SPI_MEM_NO_DATA?0:1,data_width
	);
	return spi_mem_supports_op(data->spi,&op)==0;
}

void snor_select_protocols(w25q_data*data,const uint32_t*bfpt,size_t count){
	bool want_fast=snor_has_property(data,"m25p,fast-read");
	data->read_opcode=data->addr_mode==SNOR_ADDR_4B_OPCODES?SNOR_OP_READ_4B:SNOR_OP_READ;
	data->read_width=SPI_NBITS_SINGLE;
	data->read_dummy_cycles=0;
	data->program_opcode=data->addr_mode==SNOR_ADDR_4B_OPCODES?SNOR_OP_PP_4B:SNOR_OP_PP;
	data->program_width=SPI_NBITS_SINGLE;
	if(count>=4&&(data->part_flags&SNOR_PART_QUAD)&&(data->spi->mode&SPI_RX_QUAD)){
		uint16_t half=(uint16_t)(bfpt[2]>>16);
		uint8_t opcode=(uint8_t)(half>>8);
		uint8_t dummy=(uint8_t)((half&0x1f)+((half>>5)&7));
		uint8_t read_opcode=data->addr_mode==SNOR_ADDR_4B_OPCODES?SNOR_OP_READ_1_1_4_4B:opcode;
		if((bfpt[0]&BIT(22))&&opcode&&snor_op_supported(data,read_opcode,dummy,SPI_NBITS_QUAD,SPI_MEM_DATA_IN)){
			data->read_opcode=read_opcode;
			data->read_width=SPI_NBITS_QUAD;
			data->read_dummy_cycles=dummy;
		}
	}
	if(data->read_width==SPI_NBITS_SINGLE&&count>=4&&(data->spi->mode&SPI_RX_DUAL)){
		uint16_t half=(uint16_t)bfpt[3];
		uint8_t opcode=(uint8_t)(half>>8);
		uint8_t dummy=(uint8_t)((half&0x1f)+((half>>5)&7));
		uint8_t read_opcode=data->addr_mode==SNOR_ADDR_4B_OPCODES?SNOR_OP_READ_1_1_2_4B:opcode;
		if((bfpt[0]&BIT(16))&&opcode&&snor_op_supported(data,read_opcode,dummy,SPI_NBITS_DUAL,SPI_MEM_DATA_IN)){
			data->read_opcode=read_opcode;
			data->read_width=SPI_NBITS_DUAL;
			data->read_dummy_cycles=dummy;
		}
	}
	if(data->read_width==SPI_NBITS_SINGLE&&want_fast){
		uint8_t read_opcode=data->addr_mode==SNOR_ADDR_4B_OPCODES?SNOR_OP_FAST_READ_4B:SNOR_OP_FAST_READ;
		if(snor_op_supported(data,read_opcode,8,SPI_NBITS_SINGLE,SPI_MEM_DATA_IN)){
			data->read_opcode=read_opcode;
			data->read_dummy_cycles=8;
		}
	}
	if(
		data->read_width==SPI_NBITS_QUAD&&data->dedicated_quad_program&&
		(data->spi->mode&SPI_TX_QUAD)&&snor_op_supported(data,SNOR_OP_PP_1_1_4_4B,0,SPI_NBITS_QUAD,SPI_MEM_DATA_OUT)
	){
		data->program_opcode=SNOR_OP_PP_1_1_4_4B;
		data->program_width=SPI_NBITS_QUAD;
	}
}
