#define TAG "spi-nor"
#include"spi-nor.h"

bool snor_has_property(w25q_data*data,const char*name){
	fdt tree=of_node_get_fdt(&data->spi->of_node);
	return tree&&fdt_getprop(tree,data->spi->of_node.node,name,NULL)!=NULL;
}

bool snor_uses_mem_ops(spi_device*spi){
	return spi&&spi->controller&&spi->controller->ops&&spi->controller->ops->exec_mem_op;
}

void snor_init_mem_op(
	w25q_data*data,spi_mem_op*op,uint8_t opcode,uint8_t address_width,uint64_t address,uint8_t dummy_cycles,
	uint8_t dummy_width,spi_mem_data_dir direction,void*buffer,size_t length,uint8_t data_width
){
	memzero(op,sizeof(*op));
	op->cmd.opcode=opcode;
	op->cmd.buswidth=SPI_NBITS_SINGLE;
	op->addr.val=address;
	op->addr.nbytes=address_width;
	op->addr.buswidth=address_width?SPI_NBITS_SINGLE:0;
	if(dummy_cycles){
		op->dummy.nbytes=(uint8_t)(((unsigned)dummy_cycles*dummy_width)/8U);
		op->dummy.buswidth=dummy_width;
	}
	op->data.nbytes=length;
	op->data.dir=direction;
	op->data.buswidth=direction==SPI_MEM_NO_DATA?0:data_width;
	if(direction==SPI_MEM_DATA_IN)op->data.buf.in=buffer;
	else if(direction==SPI_MEM_DATA_OUT)op->data.buf.out=buffer;
	op->max_freq=data->spi->max_speed_hz;
}

int snor_mem_exec(
	w25q_data*data,uint8_t opcode,uint8_t address_width,uint64_t address,uint8_t dummy_cycles,uint8_t dummy_width,
	spi_mem_data_dir direction,void*buffer,size_t*length,uint8_t data_width,bool adjust
){
	spi_mem_op op;
	size_t len=length?*length:0;
	int r;
	if(dummy_cycles&&((unsigned)dummy_cycles*dummy_width)%8U)RET(EINVAL);
	snor_init_mem_op(data,&op,opcode,address_width,address,dummy_cycles,dummy_width,direction,buffer,len,data_width);
	if(adjust&&(r=spi_mem_adjust_op_size(data->spi,&op))!=0)return r;
	if(length)*length=op.data.nbytes;
	return spi_mem_exec_op(data->spi,&op);
}

int snor_reg_read(w25q_data*data,uint8_t opcode,void*buffer,size_t len){
	if(snor_uses_mem_ops(data->spi))
		return snor_mem_exec(data,opcode,0,0,0,0,SPI_MEM_DATA_IN,buffer,&len,SPI_NBITS_SINGLE,false);
	return spi_write_then_read(data->spi,&opcode,1,buffer,len);
}

int snor_reg_write(w25q_data*data,uint8_t opcode,const void*buffer,size_t len){
	uint8_t packet[8];
	if(snor_uses_mem_ops(data->spi))
		return snor_mem_exec(data,opcode,0,0,0,0,len?SPI_MEM_DATA_OUT:SPI_MEM_NO_DATA,(void*)buffer,len?&len:NULL,SPI_NBITS_SINGLE,false);
	if(len>sizeof(packet)-1)RET(E2BIG);
	packet[0]=opcode;
	if(len)memcpy(packet+1,buffer,len);
	return spi_write(data->spi,packet,len+1);
}

int snor_read_status(w25q_data*data,uint8_t*status){
	if(unlikely(!data||!data->spi||!status))RET(EINVAL);
	return snor_reg_read(data,SNOR_OP_RDSR,status,1);
}

int snor_wait_ready(w25q_data*data,uint32_t timeout_ms){
	uint64_t deadline=0;
	unsigned spins=SNOR_POLL_SPINS;
	uint8_t status;
	int r;
	if(timer_is_initialized())deadline=timer_read_milliseconds()+timeout_ms;
	for(;;){
		if(unlikely((r=snor_read_status(data,&status))!=0))return r;
		if(!(status&SNOR_SR_BUSY))break;
		if(timer_is_initialized()){
			if(timer_read_milliseconds()>=deadline)RET(ETIMEDOUT);
		}else if(!--spins)RET(ETIMEDOUT);
		cpu_relax();
	}
	if(data->part_flags&SNOR_PART_FSR){
		if((r=snor_reg_read(data,SNOR_OP_RDFSR,&status,1))!=0)return r;
		if(!(status&SNOR_FSR_READY))RET(EIO);
		if(status&SNOR_FSR_ERROR){
			(void)snor_reg_write(data,SNOR_OP_CLFSR,NULL,0);
			RET(EIO);
		}
	}
	return 0;
}

int snor_write_enable(w25q_data*data){
	uint8_t status;
	CHKRET(snor_reg_write(data,SNOR_OP_WREN,NULL,0));
	CHKRET(snor_read_status(data,&status));
	return status&SNOR_SR_WEL?0:EIO;
}

int snor_write_disable(w25q_data*data){
	return snor_reg_write(data,SNOR_OP_WRDI,NULL,0);
}

size_t snor_command(uint8_t opcode,uint8_t address_width,uint64_t address,uint8_t dummy_cycles,uint8_t*out){
	unsigned i;
	out[0]=opcode;
	for(i=0;i<address_width;i++)out[1+i]=(uint8_t)(address>>(8*(address_width-1-i)));
	for(i=0;i<(dummy_cycles+7U)/8U;i++)out[1+address_width+i]=0;
	return 1+address_width+(dummy_cycles+7U)/8U;
}
