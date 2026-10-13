#include "spinand-private.h"
#include<errno.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/time/timer.h>
#include<platform.h>

bool spinand_has_property(spinand_data*d,const char*name){
	fdt tree=d&&d->spi?of_node_get_fdt(&d->spi->of_node):NULL;
	return tree&&name&&fdt_getprop(tree,d->spi->of_node.node,name,NULL);
}

static bool spinand_uses_mem_ops(spi_device*spi){
	return spi&&spi->controller&&spi->controller->ops&&spi->controller->ops->exec_mem_op;
}

int spinand_exec(
	spinand_data*d,uint8_t opcode,uint8_t address_width,uint64_t address,uint8_t dummy_bytes,
	spi_mem_data_dir direction,void*buffer,size_t length
){
	uint8_t header[17];
	spi_transfer transfers[2];
	unsigned i;
	size_t header_len=1;
	if(unlikely(!d||!d->spi||address_width>8||dummy_bytes>8||(direction!=SPI_MEM_NO_DATA&&(!buffer||!length))))RET(EINVAL);
	if(spinand_uses_mem_ops(d->spi)){
		size_t done=0;
		bool cache_data=opcode==SPINAND_CMD_READ_CACHE||opcode==SPINAND_CMD_PROGRAM_LOAD;
		do{
			spi_mem_op op={
				.cmd={
					.opcode=done&&opcode==SPINAND_CMD_PROGRAM_LOAD?SPINAND_CMD_PROGRAM_UPDATE:opcode,
					.buswidth=SPI_NBITS_SINGLE,
				},
				.addr={
					.val=address+done,
					.nbytes=address_width,
					.buswidth=address_width?SPI_NBITS_SINGLE:0,
				},
				.dummy={
					.nbytes=dummy_bytes,
					.buswidth=dummy_bytes?SPI_NBITS_SINGLE:0,
				},
				.data={
					.nbytes=length-done,
					.buswidth=direction==SPI_MEM_NO_DATA?0:SPI_NBITS_SINGLE,
					.dir=direction,
				},
				.max_freq=d->spi->max_speed_hz,
			};
			if(direction==SPI_MEM_DATA_IN)op.data.buf.in=(uint8_t*)buffer+done;
			else if(direction==SPI_MEM_DATA_OUT)op.data.buf.out=(const uint8_t*)buffer+done;
			if(cache_data&&direction!=SPI_MEM_NO_DATA){
				int r=spi_mem_adjust_op_size(d->spi,&op);
				if(r)return r;
			}
			{
				int r=spi_mem_exec_op(d->spi,&op);
				if(r)return r;
			}
			if(direction==SPI_MEM_NO_DATA)return 0;
			done+=op.data.nbytes;
			if(!cache_data&&done<length)RET(EIO);
		}while(done<length);
		return 0;
	}
	header[0]=opcode;
	for(i=0;i<address_width;i++)header[header_len++]=(uint8_t)(address>>(8*(address_width-1-i)));
	while(dummy_bytes--)header[header_len++]=0;
	if(direction==SPI_MEM_NO_DATA)return spi_write(d->spi,header,header_len);
	memzero(transfers,sizeof(transfers));
	transfers[0].tx_buf=header;
	transfers[0].len=header_len;
	transfers[1].len=length;
	if(direction==SPI_MEM_DATA_IN)transfers[1].rx_buf=buffer;
	else transfers[1].tx_buf=buffer;
	return spi_sync_transfer(d->spi,transfers,ARRAY_SIZE(transfers));
}

int spinand_get_feature(spinand_data*d,uint8_t reg,uint8_t*value){
	return spinand_exec(d,SPINAND_CMD_GET_FEATURE,1,reg,0,SPI_MEM_DATA_IN,value,1);
}

int spinand_set_feature(spinand_data*d,uint8_t reg,uint8_t value){
	return spinand_exec(d,SPINAND_CMD_SET_FEATURE,1,reg,0,SPI_MEM_DATA_OUT,&value,1);
}

int spinand_wait_ready(spinand_data*d,uint32_t timeout_ms,uint8_t*result){
	uint64_t deadline=0;
	unsigned spins=SPINAND_POLL_SPINS;
	uint8_t status;
	int r;
	if(timer_is_initialized())deadline=timer_read_milliseconds()+timeout_ms;
	for(;;){
		if((r=spinand_get_feature(d,SPINAND_REG_STATUS,&status)))return r;
		if(!(status&SPINAND_STATUS_BUSY)){
			if(result)*result=status;
			return 0;
		}
		if(timer_is_initialized()){
			if(timer_read_milliseconds()>=deadline)RET(ETIMEDOUT);
		}else if(!--spins)RET(ETIMEDOUT);
		cpu_relax();
	}
}

int spinand_write_enable(spinand_data*d){
	uint8_t status;
	CHKRET(spinand_exec(d,SPINAND_CMD_WRITE_ENABLE,0,0,0,SPI_MEM_NO_DATA,NULL,0));
	CHKRET(spinand_get_feature(d,SPINAND_REG_STATUS,&status));
	return status&SPINAND_STATUS_WEL?0:EIO;
}

int spinand_write_disable(spinand_data*d){
	return spinand_exec(d,SPINAND_CMD_WRITE_DISABLE,0,0,0,SPI_MEM_NO_DATA,NULL,0);
}

int spinand_select_target(spinand_data*d,unsigned target){
	uint8_t value=(uint8_t)target;
	int r;
	if(unlikely(!d||!d->chip||target>=d->chip->targets))RET(EINVAL);
	if(d->selected_target==target)return 0;
	switch(d->chip->target_method){
		case SPINAND_TARGET_NONE:
			if(d->chip->targets>1)RET(ENOTSUP);
			r=0;
			break;
		case SPINAND_TARGET_MICRON:
			r=spinand_set_feature(d,SPINAND_REG_DIE_SELECT,(uint8_t)(target<<6));
			break;
		case SPINAND_TARGET_WINBOND:
			r=spinand_exec(d,SPINAND_CMD_SELECT_TARGET,0,0,0,SPI_MEM_DATA_OUT,&value,1);
			break;
		default:RET(EINVAL);
	}
	if(!r)d->selected_target=(uint8_t)target;
	return r;
}

int spinand_read_id(spinand_data*d,uint8_t method,uint8_t*id){
	switch(method){
		case SPINAND_ID_OPCODE:
			return spinand_exec(d,SPINAND_CMD_READ_ID,0,0,0,SPI_MEM_DATA_IN,id,6);
		case SPINAND_ID_OPCODE_ADDR:
			return spinand_exec(d,SPINAND_CMD_READ_ID,1,0,0,SPI_MEM_DATA_IN,id,6);
		case SPINAND_ID_OPCODE_DUMMY:
			return spinand_exec(d,SPINAND_CMD_READ_ID,0,0,1,SPI_MEM_DATA_IN,id,6);
		default:RET(EINVAL);
	}
}

int spinand_reset(spinand_data*d){
	CHKRET(spinand_exec(d,SPINAND_CMD_RESET,0,0,0,SPI_MEM_NO_DATA,NULL,0));
	return spinand_wait_ready(d,SPINAND_RESET_TIMEOUT_MS,NULL);
}
