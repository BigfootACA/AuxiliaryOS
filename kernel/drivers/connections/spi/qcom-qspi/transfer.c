/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qcom-qspi.h"

static int qspi_transfer_buffer(
	qcom_qspi*qspi,const void*tx,void*rx,size_t length,unsigned width,uint32_t speed,bool last
){
	const uint8_t*tx_bytes=tx;
	uint8_t*rx_bytes=rx;
	size_t offset=0;
	int r;
	while(offset<length){
		size_t chunk=MIN(length-offset,(size_t)QSPI_MAX_REQUEST);
		bool chunk_last=last&&offset+chunk==length;
		r=qspi_transfer_chunk(qspi,tx_bytes?tx_bytes+offset:NULL,rx_bytes?rx_bytes+offset:NULL,chunk,width,speed,chunk_last);
		if(r)return r;
		offset+=chunk;
	}
	return 0;
}

static int qspi_setup(spi_device*spi){
	if(!spi||!spi->controller||spi->chip_select>=QSPI_NUM_CS)return EINVAL;
	if(spi->bits_per_word!=8U)return ENOTSUP;
	if(spi->mode&~(SPI_CPOL|SPI_CPHA|SPI_TX_DUAL|SPI_RX_DUAL|SPI_TX_QUAD|SPI_RX_QUAD))return ENOTSUP;
	return 0;
}

static int qspi_prepare_message(spi_controller*controller,spi_message*message){
	qcom_qspi*qspi=controller?controller->data:NULL;
	if(qspi&&message)return qspi_config_message(qspi,message->spi);
	return EINVAL;
}

static bool qspi_last_data_transfer(const spi_transfer*transfer){
	for(transfer=transfer?transfer->next:NULL;transfer;transfer=transfer->next)
		if(transfer->len)return false;
	return true;
}

static int qspi_transfer_one(spi_controller*controller,spi_device*spi,spi_transfer*transfer){
	qcom_qspi*qspi=controller?controller->data:NULL;
	uint32_t speed;
	unsigned width;
	if(!qspi||!spi||!transfer)return EINVAL;
	if(!transfer->len)return 0;
	if((!transfer->tx_buf&&!transfer->rx_buf)||(transfer->tx_buf&&transfer->rx_buf))return ENOTSUP;
	width=transfer->tx_buf?(transfer->tx_nbits?:SPI_NBITS_SINGLE):
		(transfer->rx_nbits?:SPI_NBITS_SINGLE);
	if(!qspi_buswidth_mode(width))return ENOTSUP;
	speed=transfer->speed_hz?:spi->max_speed_hz;
	return qspi_transfer_buffer(qspi,transfer->tx_buf,transfer->rx_buf,transfer->len,width,speed,qspi_last_data_transfer(transfer));
}

static bool qspi_supports_mem_op(spi_controller*controller,spi_device*spi,const spi_mem_op*op){
	(void)controller,(void)spi;
	if(!op||!qspi_buswidth_mode(op->cmd.buswidth))return false;
	if(op->addr.nbytes&&!qspi_buswidth_mode(op->addr.buswidth))return false;
	if(op->dummy.nbytes&&!qspi_buswidth_mode(op->dummy.buswidth))return false;
	if(op->data.dir!=SPI_MEM_NO_DATA&&!qspi_buswidth_mode(op->data.buswidth))return false;
	return op->data.dir==SPI_MEM_NO_DATA||op->data.dir==SPI_MEM_DATA_IN||
		op->data.dir==SPI_MEM_DATA_OUT;
}

static int qspi_exec_mem_op(spi_controller*controller,spi_device*spi,const spi_mem_op*op){
	qcom_qspi*qspi=controller?controller->data:NULL;
	uint8_t address[sizeof(op->addr.val)],dummy[UINT8_MAX]={0};
	uint8_t command;
	uint32_t speed;
	bool after_command,after_address,after_dummy;
	int r;
	if(!qspi||!spi||!op||!qspi_supports_mem_op(controller,spi,op))return EINVAL;
	if((r=qspi_config_message(qspi,spi))!=0)return r;
	speed=op->max_freq?:spi->max_speed_hz;
	command=op->cmd.opcode;
	after_dummy=op->data.dir!=SPI_MEM_NO_DATA;
	after_address=op->dummy.nbytes||after_dummy;
	after_command=op->addr.nbytes||after_address;
	if((r=qspi_transfer_buffer(qspi,&command,NULL,1,op->cmd.buswidth,speed,!after_command))!=0)return r;
	if(op->addr.nbytes){
		for(unsigned i=0;i<op->addr.nbytes;i++)address[i]=(uint8_t)(op->addr.val>>(8U*(op->addr.nbytes-1U-i)));
		if((r=qspi_transfer_buffer(qspi,address,NULL,op->addr.nbytes,op->addr.buswidth,speed,!after_address))!=0)return r;
	}
	if(op->dummy.nbytes&&(r=qspi_transfer_buffer(qspi,dummy,NULL,op->dummy.nbytes,op->dummy.buswidth,speed,!after_dummy))!=0)return r;
	if(op->data.dir==SPI_MEM_DATA_IN)
		return qspi_transfer_buffer(qspi,NULL,op->data.buf.in,op->data.nbytes,op->data.buswidth,speed,true);
	if(op->data.dir==SPI_MEM_DATA_OUT)
		return qspi_transfer_buffer(qspi,op->data.buf.out,NULL,op->data.nbytes,op->data.buswidth,speed,true);
	return 0;
}

const spi_controller_ops qspi_ops={
	.setup=qspi_setup,
	.prepare_message=qspi_prepare_message,
	.transfer_one=qspi_transfer_one,
	.supports_mem_op=qspi_supports_mem_op,
	.exec_mem_op=qspi_exec_mem_op,
};
