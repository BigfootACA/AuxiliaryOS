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
	uint32_t operational_mask;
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
	bool fail_run_state;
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
		case 0x028:s->operational_mask=value;break;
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
	if(state==QUP_RUN_STATE&&d->io_data&&
		((qup_spi_sim*)d->io_data)->fail_run_state)return EIO;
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

static const spi_controller_ops sim_controller_ops={
	.setup=qup_spi_setup,
	.prepare_message=qup_spi_prepare_message,
	.set_cs=qup_spi_set_cs,
	.transfer_one=qup_spi_transfer_one,
};

typedef struct qup_spi_dma_sim{
	dma_async_tx_descriptor rx_desc;
	dma_async_tx_descriptor tx_desc;
	dma_slave_config rx_config;
	dma_slave_config tx_config;
	unsigned maps;
	unsigned unmaps;
	unsigned configs;
	unsigned submits;
	unsigned issues;
	unsigned freed;
	unsigned terminations;
	unsigned tx_len;
	unsigned rx_len;
	unsigned rx_offset;
	unsigned submit_order[4];
	unsigned issue_order[4];
	unsigned callback_order[4];
	unsigned callbacks;
	uint8_t tx_bytes[1024];
	device*mapped_dev;
	bool tx_prepared;
	bool rx_prepared;
	bool tx_issued;
	bool rx_issued;
	bool defer_callbacks;
	bool fail_tx_prep;
	bool fail_rx_prep;
	bool fail_tx_submit;
	bool fail_rx_submit;
	bool fail_map;
	bool fail_free_desc;
}qup_spi_dma_sim;

static dma_addr_t fake_map(
	qup_spi*d,void*cpu,size_t len,dma_direction dir
){
	qup_spi_dma_sim*f=d->dma_data;
	(void)len;
	(void)dir;
	f->maps++;
	if(f->fail_map)return UINT64_MAX;
	f->mapped_dev=d->dev;
	return (dma_addr_t)(uintptr_t)cpu;
}

static void fake_unmap(
	qup_spi*d,dma_addr_t addr,size_t len,dma_direction dir
){
	qup_spi_dma_sim*f=d->dma_data;
	(void)addr;
	(void)len;
	(void)dir;
	f->unmaps++;
}

static dma_async_tx_descriptor*fake_prep(
	qup_spi*d,dma_chan*chan,const dma_sg*sg,unsigned count,
	dma_transfer_direction direction,unsigned flags
){
	qup_spi_dma_sim*f=d->dma_data;
	(void)chan;
	(void)flags;
	if(direction==DMA_DEV_TO_MEM){
		if(f->fail_rx_prep)return NULL;
		f->rx_prepared=true;
		for(unsigned i=0;i<count;i++){
			uint8_t*buf=(uint8_t*)(uintptr_t)sg[i].addr;
			for(size_t j=0;j<sg[i].len;j++)
				buf[j]=(uint8_t)(0x20+f->rx_offset++);
			f->rx_len+=sg[i].len;
		}
		return &f->rx_desc;
	}
	if(f->fail_tx_prep)return NULL;
	f->tx_prepared=true;
	for(unsigned i=0;i<count;i++){
		const uint8_t*buf=(const uint8_t*)(uintptr_t)sg[i].addr;
		for(size_t j=0;j<sg[i].len;j++)
			if(f->tx_len<sizeof(f->tx_bytes))
				f->tx_bytes[f->tx_len++]=buf[j];
	}
	return &f->tx_desc;
}

static dma_cookie_t fake_submit(
	qup_spi*d,dma_async_tx_descriptor*desc
){
	qup_spi_dma_sim*f=d->dma_data;
	bool rx=desc==&f->rx_desc;
	f->submit_order[f->submits++]=rx?1:2;
	if(rx?f->fail_rx_submit:f->fail_tx_submit)return DMA_COOKIE_INVALID;
	return f->submits;
}

static void fake_issue(qup_spi*d,dma_chan*chan){
	qup_spi_dma_sim*f=d->dma_data;
	bool rx=chan==d->rx_channel;
	f->issue_order[f->issues++]=rx?1:2;
	if(rx)f->rx_issued=true;
	else f->tx_issued=true;
	if(f->defer_callbacks)return;
	if(f->rx_prepared&&!f->rx_issued)return;
	if(f->tx_prepared&&!f->tx_issued)return;
	if(f->rx_prepared&&f->rx_desc.callback){
		f->callback_order[f->callbacks++]=1;
		f->rx_desc.callback(f->rx_desc.callback_param);
	}
	if(f->tx_prepared&&f->tx_desc.callback){
		f->callback_order[f->callbacks++]=2;
		f->tx_desc.callback(f->tx_desc.callback_param);
	}
}

static int fake_terminate(qup_spi*d,dma_chan*chan){
	qup_spi_dma_sim*f=d->dma_data;
	(void)d;
	(void)chan;
	f->terminations++;
	return 0;
}

static int fake_config(
	qup_spi*d,dma_chan*chan,const dma_slave_config*config
){
	qup_spi_dma_sim*f=d->dma_data;
	f->configs++;
	if(chan==d->rx_channel)f->rx_config=*config;
	else f->tx_config=*config;
	return 0;
}

static int fake_free_desc(qup_spi*d,dma_async_tx_descriptor*desc){
	qup_spi_dma_sim*f=d->dma_data;
	(void)d;
	(void)desc;
	f->freed++;
	if(f->fail_free_desc)return ENOTSUP;
	return 0;
}

static const qup_spi_dma_ops fake_dma_ops={
	.map=fake_map,
	.unmap=fake_unmap,
	.prep=fake_prep,
	.submit=fake_submit,
	.issue=fake_issue,
	.terminate=fake_terminate,
	.config=fake_config,
	.free_desc=fake_free_desc,
};

static void fake_init(qup_spi*d,qup_spi_dma_sim*f){
	static dma_chan tx,rx;
	memzero(f,sizeof(*f));
	d->dma_ops=&fake_dma_ops;
	d->dma_data=f;
	d->tx_channel=&tx;
	d->rx_channel=&rx;
	d->dma_enabled=true;
}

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

	{
		static qup_spi_dma_sim fake;
		static device fake_dev;
		static device_mem fake_mem;
		spi_transfer transfer;
		spi_message message;
		qup_spi_dma_wait*active;
		uint8_t*unaligned=tx+1;
		int failed_transfer;

		memzero(&fake_dev,sizeof(fake_dev));
		memzero(&fake_mem,sizeof(fake_mem));
		fake_mem.real=0x12345000ULL;
		fake_mem.base=0xffff000012345000ULL;
		fake_mem.length=0x1000;
		fake_dev.res=&fake_mem;
		d.dev=&fake_dev;
		d.qup.dev=&fake_dev;
		fake_init(&d,&fake);
		check(!qup_spi_bam_configure(&d)&&fake.configs==2&&
			fake.rx_config.direction==DMA_DEV_TO_MEM&&
			fake.rx_config.src_addr==fake_mem.real+QUP_SPI_INPUT_FIFO&&
			fake.rx_config.src_maxburst==d.in_block&&
			fake.tx_config.direction==DMA_MEM_TO_DEV&&
			fake.tx_config.dst_addr==fake_mem.real+QUP_SPI_OUTPUT_FIFO&&
			fake.tx_config.dst_maxburst==d.out_block,
			"configure BAM with physical FIFO addresses");

		fake_init(&d,&fake);
		check(!run_transfer(&d,&sim,tx,NULL,16,8,1000000,
			SPI_MODE_0,0)&&!fake.submits&&fake.maps==0,
			"keep short transfers out of DMA");
		fake_init(&d,&fake);
		check(!run_transfer(&d,&sim,unaligned,NULL,300,8,1000000,
			SPI_MODE_0,0)&&!fake.submits&&fake.maps==0&&
			sim.out_len==300&&!memcmp(sim.out_bytes,unaligned,300),
			"fall back to PIO for an unaligned DMA buffer");
		fake_init(&d,&fake);
		fake.fail_map=true;
		check(!run_transfer(&d,&sim,tx,NULL,300,8,1000000,
			SPI_MODE_0,0)&&!fake.submits&&fake.maps==1&&
			!d.use_dma&&sim.out_len==300,
			"fall back to PIO when DMA mapping fails");

		fake_init(&d,&fake);
		r=run_transfer(&d,&sim,tx,NULL,300,8,1000000,SPI_MODE_0,0);
		check(!r&&fake.maps==1&&fake.unmaps==1&&
			fake.submits==1&&fake.submit_order[0]==2&&
			fake.callbacks==1&&fake.callback_order[0]==2&&
			fake.tx_len==300&&!memcmp(fake.tx_bytes,tx,300)&&
			fake.mapped_dev==&fake_dev,
			"run a TX-only BAM transfer on the mapping device");
		check(((sim.io_mode>>QUP_SPI_MODE_SHIFT_INPUT)&3U)==
			QUP_SPI_MODE_BAM&&
			((sim.io_mode>>QUP_SPI_MODE_SHIFT_OUTPUT)&3U)==
			QUP_SPI_MODE_BAM&&
			(sim.io_mode&(QUP_SPI_PACK_EN|QUP_SPI_UNPACK_EN))==
			(QUP_SPI_PACK_EN|QUP_SPI_UNPACK_EN)&&
			(sim.config&QUP_SPI_CONFIG_NO_INPUT)&&
			!(sim.config&QUP_SPI_CONFIG_NO_OUTPUT)&&
			sim.operational_mask==QUP_SPI_BAM_IRQ_MASK&&
			!sim.in_count&&!sim.out_count,
			"program BAM mode, packing and the TX-only direction");

		memset(rx,0xaa,sizeof(rx));
		fake_init(&d,&fake);
		check(!run_transfer(&d,&sim,NULL,rx,300,8,1000000,
			SPI_MODE_0,0)&&fake.maps==1&&fake.unmaps==1&&
			fake.rx_len==300&&fake.submits==1&&
			fake.submit_order[0]==1&&fake.callbacks==1&&
			fake.callback_order[0]==1,
			"run an RX-only BAM transfer");
		for(unsigned i=0;i<300;i++)if(rx[i]!=(uint8_t)(0x20+i))r=-1;
		check(!r&&(sim.config&QUP_SPI_CONFIG_NO_OUTPUT)&&
			!(sim.config&QUP_SPI_CONFIG_NO_INPUT)&&
			sim.in_count==300&&!sim.out_count,
			"complete the RX payload and program its direction");

		fake_init(&d,&fake);
		memset(rx,0x55,sizeof(rx));
		check(!run_transfer(&d,&sim,tx,rx,300,8,1000000,
			SPI_MODE_0,0)&&fake.maps==2&&fake.unmaps==2&&
			fake.submit_order[0]==1&&fake.submit_order[1]==2&&
			fake.issue_order[0]==1&&fake.issue_order[1]==2&&
			fake.callbacks==2&&fake.callback_order[0]==1&&
			fake.callback_order[1]==2&&fake.tx_len==300&&
			!memcmp(fake.tx_bytes,tx,300)&&
			!(sim.config&(QUP_SPI_CONFIG_NO_INPUT|
			QUP_SPI_CONFIG_NO_OUTPUT))&&
			!sim.in_count&&!sim.out_count,
			"run a full-duplex BAM transfer with ordered callbacks");
		for(unsigned i=0;i<300;i++)if(rx[i]!=(uint8_t)(0x20+i))r=-1;
		check(!r,"complete the full-duplex RX payload");

		fake_init(&d,&fake);
		fake.fail_tx_submit=true;
		sim_clear(&sim);
		r=run_transfer(&d,&sim,tx,rx,300,8,1000000,SPI_MODE_0,0);
		check(r==EIO&&fake.terminations==2&&fake.maps==fake.unmaps&&
			!sim.out_len,
			"stop both DMA channels after a TX submit failure");
		fake_init(&d,&fake);
		fake.fail_rx_submit=true;
		sim_clear(&sim);
		r=run_transfer(&d,&sim,tx,rx,300,8,1000000,SPI_MODE_0,0);
		check(r==EIO&&fake.terminations==2&&fake.maps==fake.unmaps&&
			!sim.out_len,
			"stop both DMA channels after an RX submit failure");

		fake_init(&d,&fake);
		fake.fail_tx_prep=true;
		sim_clear(&sim);
		r=run_transfer(&d,&sim,tx,rx,300,8,1000000,SPI_MODE_0,0);
		check(r==EIO&&fake.freed==1&&fake.maps==fake.unmaps&&
			!d.dma_stale,"free the unsubmitted RX descriptor after TX preparation fails");
		fake_init(&d,&fake);
		sim.fail_run_state=true;
		r=run_transfer(&d,&sim,tx,rx,300,8,1000000,SPI_MODE_0,0);
		check(r==EIO&&fake.freed==2&&fake.maps==fake.unmaps&&
			!d.dma_stale,"free both unsubmitted descriptors after run-state failure");
		sim.fail_run_state=false;
		fake_init(&d,&fake);
		fake.fail_tx_prep=true;
		fake.fail_free_desc=true;
		r=run_transfer(&d,&sim,tx,rx,300,8,1000000,SPI_MODE_0,0);
		check(r==ENOTSUP&&fake.freed==1,"report an unsubmitted descriptor cleanup failure");

		fake_init(&d,&fake);
		fake.defer_callbacks=true;
		d.timeout_ms=10;
		sim_clear(&sim);
		r=run_transfer(&d,&sim,tx,rx,300,8,1000000,SPI_MODE_0,0);
		check(r==ETIMEDOUT&&fake.terminations==2&&
			fake.maps==fake.unmaps&&!d.dma_wait&&!sim.out_len,
			"time out, stop both DMA channels and avoid PIO replay");
		check(!d.dma_stale,"reclaim a timed-out transfer wait after termination");
		fake_init(&d,&fake);
		d.timeout_ms=100;
		check(!run_transfer(&d,&sim,tx,rx,300,8,1000000,
			SPI_MODE_0,0)&&fake.callbacks==2,
			"reuse the controller after a DMA timeout");

		fake_init(&d,&fake);
		fake.fail_tx_prep=true;
		for(unsigned i=0;i<16;i++){
			r=run_transfer(&d,&sim,tx,rx,300,8,1000000,SPI_MODE_0,0);
			if(r!=EIO)break;
		}
		check(!d.dma_stale&&!d.dma_wait,
			"bound heap retention across repeated DMA preparation failures");

		{
			spi_device bus={
				.controller=&d.controller,
				.chip_select=0,
				.max_speed_hz=50000000,
				.mode=SPI_MODE_0,
				.bits_per_word=8,
				.registered=true,
			};
			d.controller.num_chipselect=1;
			d.controller.mode_bits=SPI_CPOL|SPI_CPHA|SPI_CS_HIGH|
				SPI_LOOP;
			d.controller.bits_per_word_mask=UINT32_MAX;
			d.controller.ops=&sim_controller_ops;
			d.controller.registered=true;
			mutex_init(&d.controller.bus_lock,"qcom-qup-spi-test");
			fake_init(&d,&fake);
			transfer=(spi_transfer){
				.tx_buf=tx,.rx_buf=rx,.len=300,.speed_hz=1000000,
			};
			spi_message_init(&message);
			spi_message_add_tail(&transfer,&message);
			r=spi_sync(&bus,&message);
			check(!r&&message.actual_length==300&&fake.callbacks==2,
				"account a completed DMA transfer in actual_length");
			fake_init(&d,&fake);
			fake.fail_tx_submit=true;
			spi_message_init(&message);
			spi_message_add_tail(&transfer,&message);
			failed_transfer=spi_sync(&bus,&message);
			check(failed_transfer==EIO&&!message.actual_length,
				"leave actual_length empty after a DMA failure");
			d.controller.registered=false;
		}

		fake_init(&d,&fake);
		active=zalloc(sizeof(*active));
		check(active!=NULL,"allocate an active DMA wait context");
		if(active){
			active->d=&d;
			active->active=true;
			d.dma_wait=active;
		}
		qup_spi_bam_release(&d);
		check(fake.terminations==2&&!d.dma_wait&&!d.dma_stale&&
			!d.tx_channel&&!d.rx_channel&&!d.dma_enabled,
			"stop active DMA and drop wait contexts on removal");
	}

	log_info("=== Qualcomm QUP SPI self test: %u passed, %u failed ===",
		passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_qup_spi,"qcom-qup-spi",
	"Qualcomm QUP SPI self test",qcom_qup_spi_selftest,SELFTEST_DEFAULT);
