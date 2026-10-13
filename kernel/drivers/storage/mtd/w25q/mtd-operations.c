#include"spi-nor.h"

static uint8_t snor_convert_erase_4b(uint8_t opcode){
	switch(opcode){
		case SNOR_OP_BE_4K:return SNOR_OP_BE_4K_4B;
		case SNOR_OP_BE_32K:return SNOR_OP_BE_32K_4B;
		case SNOR_OP_SE:return SNOR_OP_SE_4B;
		default:return 0;
	}
}

static uint8_t snor_erase_opcode(const w25q_data*data,const snor_erase_type*type){
	if(data->addr_mode!=SNOR_ADDR_4B_OPCODES)return type->opcode;
	if(type->opcode_4b)return type->opcode_4b;
	return snor_convert_erase_4b(type->opcode);
}

static int snor_check_bounds(w25q_data*data,uint64_t offset,size_t len){
	if(offset>data->size||len>data->size-offset)RET(EINVAL);
	return 0;
}

int snor_mtd_read(mtd_info*mtd,uint64_t from,size_t len,size_t*retlen,void*buf){
	w25q_data*data=mtd?mtd->priv:NULL;
	uint8_t command[16];
	uint8_t*output=buf;
	size_t command_len;
	size_t chunk;
	int r;
	if(unlikely(!retlen||(!buf&&len)))RET(EINVAL);
	*retlen=0;
	if(!len)return 0;
	if(unlikely(!data||data->removed||!data->spi))RET(ENODEV);
	CHKRET(snor_check_bounds(data,from,len));
	CHKRET(mutex_lock(&data->lock));
	r=snor_wait_ready(data,SNOR_PROGRAM_TIMEOUT_MS);
	while(!r&&len){
		chunk=len;
		if(snor_uses_mem_ops(data->spi))r=snor_mem_exec(
			data,data->read_opcode,data->address_width,from,data->read_dummy_cycles,data->read_dummy_cycles?data->read_width:0,
			SPI_MEM_DATA_IN,output,&chunk,data->read_width,true
		);
		else{
			command_len=snor_command(data->read_opcode,data->address_width,from,data->read_dummy_cycles,command);
			r=spi_write_then_read(data->spi,command,command_len,output,chunk);
		}
		if(r)break;
		from+=chunk;
		output+=chunk;
		len-=chunk;
		*retlen+=chunk;
	}
	mutex_unlock(&data->lock);
	return r;
}

int snor_mtd_write(mtd_info*mtd,uint64_t to,size_t len,size_t*retlen,const void*buf){
	w25q_data*data=mtd?mtd->priv:NULL;
	const uint8_t*input=buf;
	uint8_t*packet=NULL;
	size_t command_len;
	size_t chunk;
	int r=0;
	if(unlikely(!retlen||(!buf&&len)))RET(EINVAL);
	*retlen=0;
	if(!len)return 0;
	if(unlikely(!data||data->removed||!data->spi))RET(ENODEV);
	if(data->read_only)RET(EROFS);
	CHKRET(snor_check_bounds(data,to,len));
	if(!snor_uses_mem_ops(data->spi)){
		packet=malloc((size_t)data->page_size+5);
		if(!packet)RET(ENOMEM);
	}
	if((r=mutex_lock(&data->lock))!=0){
		free(packet);
		return r;
	}
	while(len){
		chunk=MIN(len,(size_t)(data->page_size-to%data->page_size));
		if(data->part_flags&SNOR_PART_SST_BYTE)chunk=1;
		if(unlikely((r=snor_wait_ready(data,SNOR_PROGRAM_TIMEOUT_MS))!=0||(r=snor_write_enable(data))!=0))break;
		if(snor_uses_mem_ops(data->spi))r=snor_mem_exec(
			data,data->program_opcode,data->address_width,to,0,0,SPI_MEM_DATA_OUT,(void*)input,&chunk,data->program_width,true
		);
		else{
			command_len=snor_command(data->program_opcode,data->address_width,to,0,packet);
			memcpy(packet+command_len,input,chunk);
			r=spi_write(data->spi,packet,command_len+chunk);
		}
		if(unlikely(r||(r=snor_wait_ready(data,SNOR_PROGRAM_TIMEOUT_MS))!=0))break;
		to+=chunk;
		input+=chunk;
		len-=chunk;
		*retlen+=chunk;
	}
	(void)snor_write_disable(data);
	mutex_unlock(&data->lock);
	free(packet);
	return r;
}

static const snor_erase_type*snor_pick_erase(const w25q_data*data,uint64_t address,uint64_t remaining){
	for(unsigned i=data->erase_count;i>0;i--){
		const snor_erase_type*type=&data->erase_types[i-1];
		if(type->size<=remaining&&!(address%type->size)&&snor_erase_opcode(data,type))return type;
	}
	return NULL;
}

int snor_mtd_erase(mtd_info*mtd,mtd_erase_info*erase){
	w25q_data*data=mtd?mtd->priv:NULL;
	uint8_t command[8];
	uint8_t opcode;
	uint64_t address;
	uint64_t end;
	size_t command_len;
	int r=0;
	if(unlikely(!erase||erase->addr>UINT64_MAX-erase->len))RET(EINVAL);
	if(unlikely(!data||data->removed||!data->spi))RET(ENODEV);
	if(data->read_only)RET(EROFS);
	if(data->no_erase)return 0;
	CHKRET(snor_check_bounds(data,erase->addr,(size_t)erase->len));
	if(!erase->len||erase->addr%data->mtd.erasesize||erase->len%data->mtd.erasesize)RET(EINVAL);
	CHKRET(mutex_lock(&data->lock));
	end=erase->addr+erase->len;
	address=erase->addr;
	while(address<end){
		const snor_erase_type*type=snor_pick_erase(data,address,end-address);
		if(!type){
			r=EINVAL;
			break;
		}
		opcode=snor_erase_opcode(data,type);
		if(unlikely((r=snor_wait_ready(data,SNOR_ERASE_TIMEOUT_MS))!=0||(r=snor_write_enable(data))!=0))break;
		if(snor_uses_mem_ops(data->spi))r=snor_mem_exec(
			data,opcode,data->address_width,address,0,0,SPI_MEM_NO_DATA,NULL,NULL,0,false
		);
		else{
			command_len=snor_command(opcode,data->address_width,address,0,command);
			r=spi_write(data->spi,command,command_len);
		}
		if(unlikely(r||(r=snor_wait_ready(data,SNOR_ERASE_TIMEOUT_MS))!=0))break;
		address+=type->size;
	}
	(void)snor_write_disable(data);
	mutex_unlock(&data->lock);
	return r;
}

mtd_info*w25q_get_mtd(spi_device*spi){
	w25q_data*data;
	if(unlikely(!spi||spi->driver!=&w25q_driver||!(data=spi->data)||data->removed))return NULL;
	return &data->mtd;
}
