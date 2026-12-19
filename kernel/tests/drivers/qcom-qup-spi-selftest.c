/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "../../drivers/connections/spi/qcom-qup/qup-spi.h"
#include<kernel/tests/selftest.h>

typedef struct qup_spi_sim{
	uint32_t state;
	uint32_t operational;
	uint32_t io_mode;
	uint32_t qup_error;
	uint32_t spi_error;
	uint32_t config;
	uint32_t spi_config;
	uint32_t io_control;
	uint32_t out_count;
	uint32_t in_count;
	uint32_t write_count;
	uint32_t read_count;
	uint8_t out_bytes[4096];
	unsigned out_len;
	uint8_t in_bytes[4096];
	unsigned in_len;
	unsigned in_pos;
	unsigned w_size;
	unsigned expected_words;
	unsigned seed;
	bool fifo_mode;
	bool fail_timeout;
	bool bus_error;
}qup_spi_sim;

static void sim_clear(qup_spi_sim*s){
	s->operational=0;
	s->out_count=s->in_count=s->write_count=s->read_count=0;
	s->out_len=s->in_len=s->in_pos=0;
	s->expected_words=0;
}

static void sim_prepare_words(qup_spi_sim*s,uint32_t words,bool fifo){
	s->fifo_mode=fifo;
	s->expected_words=words;
	s->out_len=s->in_len=s->in_pos=0;
}

static void sim_update(qup_spi_sim*s){
	unsigned out_words=s->w_size?s->out_len/s->w_size:0;
	unsigned in_words=s->w_size?s->in_pos/s->w_size:0;
	if((s->state&QUP_STATE_MASK)!=QUP_RUN_STATE||s->fail_timeout)return;
	if(s->bus_error){
		s->operational=0;
		return;
	}
	if(out_words<s->expected_words){
		s->operational|=QUP_SPI_OP_OUT_SERVICE|
			QUP_SPI_OP_OUT_BLOCK_WRITE_REQ;
	}else{
		s->operational&=~(QUP_SPI_OP_OUT_SERVICE|
			QUP_SPI_OP_OUT_BLOCK_WRITE_REQ);
		s->operational|=QUP_SPI_OP_MAX_OUTPUT_DONE;
	}
	if(in_words<s->expected_words){
		s->operational|=QUP_SPI_OP_IN_SERVICE|
			QUP_SPI_OP_IN_FIFO_NOT_EMPTY|
			QUP_SPI_OP_IN_BLOCK_READ_REQ;
	}else{
		s->operational&=~(QUP_SPI_OP_IN_SERVICE|
			QUP_SPI_OP_IN_FIFO_NOT_EMPTY|
			QUP_SPI_OP_IN_BLOCK_READ_REQ);
		s->operational|=QUP_SPI_OP_MAX_INPUT_DONE;
	}
}

static uint32_t sim_read(qup_spi*d,unsigned reg){
	qup_spi_sim*s=d->io_data;
	switch(reg){
		case 0x004:return s->state;
		case 0x008:return s->io_mode;
		case 0x018:sim_update(s);return s->operational;
		case 0x01c:return s->qup_error;
		case 0x300:return s->spi_config;
		case 0x304:return s->io_control;
		case 0x308:return s->spi_error;
		case 0x218:{
			uint32_t word=0;
			unsigned size=s->w_size?s->w_size:1U;
			if(s->in_len!=s->expected_words*size){
				s->in_len=s->expected_words*size;
				s->in_pos=0;
				for(unsigned i=0;i<s->in_len;i++)
					s->in_bytes[i]=(uint8_t)(s->seed+i);
			}
			for(unsigned i=0;i<size;i++){
				if(s->in_pos<s->in_len)
					word|=(uint32_t)s->in_bytes[s->in_pos++]<<
						(8U*(size-i-1U));
			}
			return word;
		}
		default:return 0;
	}
}

static void sim_write(qup_spi*d,unsigned reg,uint32_t value){
	qup_spi_sim*s=d->io_data;
	switch(reg){
		case 0x004:s->state=value|QUP_STATE_VALID;break;
		case 0x00c:
			if(value){
				s->state=QUP_STATE_VALID|QUP_RESET_STATE;
				sim_clear(s);
			}
			break;
		case 0x008:s->io_mode=value;break;
		case 0x018:s->operational&=~value;break;
		case 0x01c:s->qup_error&=~value;break;
		case 0x000:
			s->config=value;
			s->w_size=((value&QUP_SPI_CONFIG_N_MASK)+1U+7U)/8U;
			break;
		case 0x100:
			s->out_count=value;
			if(value)sim_prepare_words(s,value,false);
			break;
		case 0x150:
			s->write_count=value;
			if(value)sim_prepare_words(s,value,true);
			break;
		case 0x200:s->in_count=value;break;
		case 0x208:s->read_count=value;break;
		case 0x110:{
			unsigned size=s->w_size?s->w_size:1U;
			for(unsigned i=0;i<size&&s->out_len<sizeof(s->out_bytes);i++)
				s->out_bytes[s->out_len++]=(uint8_t)(value>>(8U*(3U-i)));
			break;
		}
		case 0x300:s->spi_config=value;break;
		case 0x304:s->io_control=value;break;
		case 0x308:s->spi_error&=~value;break;
		default:break;
	}
}

static int sim_set_state(qup_spi*d,uint32_t state,uint64_t deadline){
	(void)deadline;
	sim_write(d,0x004,state);
	return 0;
}

static int sim_reset(qup_spi*d,uint64_t deadline){
	(void)deadline;
	sim_write(d,0x00c,1);
	return 0;
}

static const qup_spi_io sim_io={
	.read=sim_read,
	.write=sim_write,
	.set_state=sim_set_state,
	.reset=sim_reset,
};

static void test_init(qup_spi*d,qup_spi_sim*s){
	memzero(d,sizeof(*d));
	memzero(s,sizeof(*s));
	d->io=&sim_io;
	d->io_data=s;
	d->qup.variant=&qup_v2;
	d->out_block=16;
	d->in_block=16;
	d->out_fifo=64;
	d->in_fifo=64;
	d->timeout_ms=100;
	d->speed_hz=1000000;
	d->controller.data=d;
	d->controller.max_speed_hz=50000000;
	d->controller.min_speed_hz=100000;
	spinlock_init(&d->state_lock);
	s->state=QUP_STATE_VALID|QUP_RESET_STATE;
	s->seed=0x20;
}

static int run_transfer(
	qup_spi*d,qup_spi_sim*s,const void*tx,void*rx,size_t len,
	unsigned bits,uint32_t speed,uint16_t mode,unsigned cs
){
	spi_device spi={
		.controller=&d->controller,
		.chip_select=cs,
		.max_speed_hz=50000000,
		.mode=mode,
		.bits_per_word=(uint8_t)bits,
	};
	spi_transfer transfer={
		.tx_buf=tx,
		.rx_buf=rx,
		.len=len,
		.speed_hz=speed,
	};
	(void)s;
	return qup_spi_transfer_one(&d->controller,&spi,&transfer);
}

static int run_checked(
	qup_spi*d,qup_spi_sim*s,const uint8_t*tx,uint8_t*rx,size_t len,
	unsigned bits,uint16_t mode
){
	int r;
	s->bus_error=false;
	s->fail_timeout=false;
	s->qup_error=0;
	s->spi_error=0;
	s->seed=0x20;
	r=run_transfer(d,s,tx,rx,len,bits,1000000,mode,0);
	if(r)return -1;
	if(tx&&memcmp(s->out_bytes,tx,len))return -1;
	if(!tx){
		for(size_t i=0;i<len;i++)if(s->out_bytes[i])return -1;
	}
	if(rx)for(size_t i=0;i<len;i++)if(rx[i]!=(uint8_t)(0x20+i))return -1;
	return 0;
}

static int qcom_qup_spi_selftest(void){
	static qup_spi_sim sim;
	static qup_spi d;
	static uint8_t tx[600],rx[600];
	unsigned passed=0,failed=0;
	spi_device spi={0};
	int r;
	#define check(test,message) do{ \
		if(test)passed++; \
		else{failed++;log_error("QUP SPI self test: %s",message);} \
	}while(0)
	test_init(&d,&sim);
	for(unsigned i=0;i<sizeof(tx);i++)tx[i]=(uint8_t)(0x40+i);

	check(qup_spi_word_size(4)==1&&qup_spi_word_size(8)==1&&
		qup_spi_word_size(9)==2&&qup_spi_word_size(16)==2&&
		qup_spi_word_size(17)==3&&qup_spi_word_size(32)==4,
		"derive the word size from the bit count");
	check(!qup_spi_word_size(3)&&!qup_spi_word_size(33),
		"reject unsupported bit counts");
	check(qup_spi_word_count(12,8)==12&&qup_spi_word_count(12,16)==6&&
		qup_spi_word_count(12,4)==12&&!qup_spi_word_count(5,16),
		"count whole words and reject partial words");
	check(!qup_spi_select_mode(&d,16,8)&&d.fifo_mode&&
		d.mode==QUP_SPI_MODE_FIFO,
		"keep a 16-word transfer in FIFO mode");
	check(!qup_spi_select_mode(&d,17,8)&&!d.fifo_mode&&
		d.mode==QUP_SPI_MODE_BLOCK,
		"switch a 17-word transfer to block mode");
	check(qup_spi_select_mode(&d,0,8)==EINVAL,
		"reject an empty transfer mode request");

	memset(rx,0xaa,sizeof(rx));
	check(!run_checked(&d,&sim,tx,rx,16,8,SPI_MODE_0),
		"transfer 16 bytes in FIFO mode");
	check(!run_checked(&d,&sim,tx,rx,17,8,SPI_MODE_1),
		"transfer 17 bytes in block mode");
	check(!run_checked(&d,&sim,NULL,rx,34,16,SPI_MODE_2),
		"receive with dummy TX words in block mode");
	memset(rx,0x55,sizeof(rx));
	check(!run_checked(&d,&sim,tx,NULL,16,32,SPI_MODE_3),
		"transmit 32-bit words and discard the received words");
	check(!run_checked(&d,&sim,tx,rx,8,4,SPI_MODE_0),
		"transfer 4-bit words");
	check(!run_checked(&d,&sim,tx,rx,6,12,SPI_MODE_0),
		"transfer 12-bit words in two-byte units");
	check(!run_checked(&d,&sim,tx,rx,6,24,SPI_MODE_0),
		"transfer 24-bit words");
	check(run_transfer(&d,&sim,tx,rx,9,16,1000000,SPI_MODE_0,0)==EINVAL,
		"reject a partial final word");

	for(unsigned mode=0;mode<4;mode++){
		memset(rx,0xaa,sizeof(rx));
		check(!run_checked(&d,&sim,tx,rx,17,8,(uint16_t)mode),
			"transfer in every SPI mode");
		check(!!(sim.spi_config&QUP_SPI_CONFIG_INPUT_FIRST)==!(mode&SPI_CPHA),
			"program CPHA as input-first polarity");
		check(!!(sim.io_control&QUP_SPI_IO_CLK_IDLE_HIGH)==!!(mode&SPI_CPOL),
			"program CPOL as clock idle level");
	}

	{
		uint8_t out[17]={0},in[17]={0};
		check(!run_transfer(&d,&sim,out,in,17,8,1000000,
			SPI_LOOP,2)&&
			(sim.io_control&QUP_SPI_IO_CS_SELECT_MASK)==
			QUP_SPI_IO_CS_SELECT(2)&&
			(sim.spi_config&QUP_SPI_CONFIG_LOOPBACK)&&
			!(sim.spi_config&QUP_SPI_CONFIG_HS_MODE),
			"program CS select and loopback");
		check(!run_transfer(&d,&sim,out,in,17,8,1000000,
			SPI_CS_HIGH,0)&&
			(sim.io_control&QUP_SPI_IO_CS_N_POLARITY_0),
			"program active-high CS0 polarity");
		check(run_transfer(&d,&sim,out,in,65,8,1000000,
			SPI_LOOP,0)==EIO,
			"reject a loopback transfer larger than the FIFO");
		check(!run_transfer(&d,&sim,tx,rx,17,8,26000000,
			SPI_MODE_0,0)&&
			(sim.spi_config&QUP_SPI_CONFIG_HS_MODE),
			"enable high-speed mode at the rated clock");
		check(!run_transfer(&d,&sim,tx,rx,17,8,25000000,
			SPI_MODE_0,0)&&
			!(sim.spi_config&QUP_SPI_CONFIG_HS_MODE),
			"keep high-speed mode off below the rate");
		check((sim.config&QUP_SPI_CONFIG_N_MASK)==7&&
			(sim.config&QUP_SPI_CONFIG_SPI_MODE),
			"program the word length and SPI mode");
	}

	spi=(spi_device){
		.controller=&d.controller,
		.mode=SPI_MODE_0,
		.max_speed_hz=50000000,
		.bits_per_word=8,
	};
	d.controller.data=&d;
	qup_spi_set_cs(&spi,true);
	check(!(sim.io_control&QUP_SPI_IO_FORCE_CS),
		"assert an active-low chip select");
	check(!run_checked(&d,&sim,tx,rx,16,8,SPI_MODE_0),
		"transfer while the chip select stays asserted");
	check(!(sim.io_control&QUP_SPI_IO_FORCE_CS),
		"keep the chip select asserted across the transfer");
	qup_spi_set_cs(&spi,false);
	check(sim.io_control&QUP_SPI_IO_FORCE_CS,
		"deassert an active-low chip select");
	spi.mode=SPI_CS_HIGH;
	qup_spi_set_cs(&spi,true);
	check(sim.io_control&QUP_SPI_IO_FORCE_CS,
		"assert an active-high chip select");
	qup_spi_set_cs(&spi,false);
	check(!(sim.io_control&QUP_SPI_IO_FORCE_CS),
		"deassert an active-high chip select");
	check(qup_spi_setup(&spi)==0,"accept the supported SPI setup");
	spi.bits_per_word=3;
	check(qup_spi_setup(&spi)==ENOTSUP,"reject an unsupported word length");

	d.timeout_ms=10;
	sim.qup_error=QUP_SPI_ERROR_INPUT_OVER_RUN;
	r=run_transfer(&d,&sim,tx,rx,17,8,1000000,SPI_MODE_0,0);
	check(r==EIO,"report a QUP FIFO error as EIO");
	check(!run_checked(&d,&sim,tx,rx,17,8,SPI_MODE_0),
		"recover after a QUP FIFO error");
	sim.spi_error=QUP_SPI_ERROR_CLK_OVER_RUN;
	r=run_transfer(&d,&sim,tx,rx,17,8,1000000,SPI_MODE_0,0);
	check(r==EIO,"report an SPI clock error as EIO");
	check(!run_checked(&d,&sim,tx,rx,17,8,SPI_MODE_0),
		"recover after an SPI clock error");
	sim.fail_timeout=true;
	r=run_transfer(&d,&sim,tx,rx,17,8,1000000,SPI_MODE_0,0);
	check(r==ETIMEDOUT,"time out when the controller never completes");
	check(!run_checked(&d,&sim,tx,rx,17,8,SPI_MODE_0),
		"recover after a controller timeout");

	log_info("=== Qualcomm QUP SPI self test: %u passed, %u failed ===",
		passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_qup_spi,"qcom-qup-spi",
	"Qualcomm QUP SPI self test",qcom_qup_spi_selftest,SELFTEST_DEFAULT);
