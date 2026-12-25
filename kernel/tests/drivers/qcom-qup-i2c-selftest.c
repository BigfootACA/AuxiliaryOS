/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "../../drivers/connections/i2c/qcom-qup/qup-i2c.h"
#include<kernel/tests/selftest.h>

typedef struct qup_i2c_sim{
	uint32_t state;
	uint32_t operational;
	uint32_t bus_status;
	uint32_t qup_error;
	uint32_t io_mode;
	uint8_t tx_bytes[1024];
	unsigned tx_len;
	uint8_t rx_bytes[1024];
	unsigned rx_len;
	unsigned rx_pos;
	uint8_t out_data[1024];
	unsigned out_len;
	uint8_t in_data[1024];
	unsigned in_len;
	unsigned read_offset;
	unsigned read_seed;
	uint8_t smbus_data[32];
	unsigned smbus_len;
	unsigned tag_len;
	unsigned expected_tx;
	unsigned data_len;
	uint8_t tag;
	uint16_t address;
	uint16_t last_address;
	bool parsed;
	bool captured;
	bool rx_generated;
	bool is_write;
	bool bus_active;
	bool inject_busy;
	bool fail_timeout;
	bool short_read;
	bool smbus_mode;
	bool saw_write_data;
	bool saw_write_stop;
	bool saw_read_nack;
	bool saw_read_stop;
}qup_i2c_sim;

static void sim_reset_data(qup_i2c_sim*s){
	s->operational=0;
	s->tx_len=0;
	s->rx_len=s->rx_pos=0;
	s->out_len=s->in_len=0;
	s->read_offset=0;
	s->last_address=0;
	s->parsed=s->captured=s->rx_generated=false;
	s->saw_write_data=s->saw_write_stop=false;
	s->saw_read_nack=s->saw_read_stop=false;
	s->bus_active=false;
}

static void sim_begin_block(qup_i2c_sim*s){
	s->operational=0;
	s->tx_len=0;
	s->rx_len=s->rx_pos=0;
	s->parsed=s->captured=s->rx_generated=false;
}

static int sim_parse(qup_i2c_sim*s){
	unsigned i,len;
	uint8_t low,high=0;
	bool ten=false;
	if(s->tx_len<2)return 0;
	if(s->tx_bytes[0]!=QUP_I2C_TAG_V2_START){
		s->tag=s->tx_bytes[0];
		len=s->tx_bytes[1];
		s->tag_len=2;
		s->address=s->last_address;
	}else{
		low=s->tx_bytes[1],i=2;
		if(i<s->tx_len&&s->tx_bytes[i]!=QUP_I2C_TAG_V2_DATAWR&&
			s->tx_bytes[i]!=QUP_I2C_TAG_V2_DATAWR_STOP&&
			s->tx_bytes[i]!=QUP_I2C_TAG_V2_DATARD&&
			s->tx_bytes[i]!=QUP_I2C_TAG_V2_DATARD_NACK&&
			s->tx_bytes[i]!=QUP_I2C_TAG_V2_DATARD_STOP
		)high=s->tx_bytes[i++],ten=true;
		if(i+2>s->tx_len)return 0;
		s->tag=s->tx_bytes[i++];
		len=s->tx_bytes[i++];
		s->tag_len=i;
		s->address=ten?(uint16_t)(((high<<8)|low)>>1):(uint16_t)(low>>1);
		s->last_address=s->address;
	}
	s->is_write=s->tag==QUP_I2C_TAG_V2_DATAWR||s->tag==QUP_I2C_TAG_V2_DATAWR_STOP;
	s->data_len=s->is_write?(len?len:256U):len;
	s->expected_tx=s->tag_len+(s->is_write?s->data_len:0U);
	if(s->is_write){
		if(s->tag==QUP_I2C_TAG_V2_DATAWR)s->saw_write_data=true;
		else s->saw_write_stop=true;
	}else if(s->tag==QUP_I2C_TAG_V2_DATARD_NACK)s->saw_read_nack=true;
	else if(s->tag==QUP_I2C_TAG_V2_DATARD_STOP)s->saw_read_stop=true;
	return 1;
}

static void sim_generate_rx(qup_i2c_sim*s){
	unsigned bytes=s->data_len;
	if(s->short_read&&bytes)bytes--;
	s->rx_bytes[0]=s->tag;
	s->rx_bytes[1]=(uint8_t)s->data_len;
	for(unsigned i=0;i<bytes;i++){
		if(s->smbus_mode){
			if(s->tag==QUP_I2C_TAG_V2_DATARD)s->rx_bytes[2+i]=(uint8_t)s->smbus_len;
			else s->rx_bytes[2+i]=s->smbus_data[i%s->smbus_len];
		}else s->rx_bytes[2+i]=(uint8_t)(s->read_seed+s->read_offset+i);
	}
	s->rx_len=2+bytes;
	s->rx_pos=0;
	s->read_offset+=bytes;
	s->rx_generated=true;
}

static void sim_update(qup_i2c*d,qup_i2c_sim*s){
	if((s->state&QUP_STATE_MASK)!=QUP_RUN_STATE||s->fail_timeout)return;
	if(!s->parsed){
		int parsed;
		if(!s->tx_len){
			s->operational|=QUP_I2C_OUT_SVC|QUP_I2C_OUT_BLOCK_WRITE_REQ;
			return;
		}
		parsed=sim_parse(s);
		if(parsed<=0)return;
		if(s->tx_len<s->expected_tx){
			s->operational|=QUP_I2C_OUT_SVC|QUP_I2C_OUT_BLOCK_WRITE_REQ;
			return;
		}
		s->parsed=true;
		if(s->is_write){
			for(unsigned i=0;i<s->data_len&&s->out_len<sizeof(s->out_data);i++)
				s->out_data[s->out_len++]=s->tx_bytes[s->tag_len+i];
			s->captured=true;
		}else sim_generate_rx(s);
	}
	if(s->is_write){
		if(s->tx_len<s->expected_tx)
			s->operational|=QUP_I2C_OUT_SVC|QUP_I2C_OUT_BLOCK_WRITE_REQ;
		else s->operational|=QUP_I2C_MX_OUTPUT_DONE;
		return;
	}
	if(s->rx_pos<s->rx_len){
		s->operational|=QUP_I2C_IN_SVC;
		if(d->blk.is_rx_blk_mode)
			s->operational|=QUP_I2C_IN_BLOCK_READ_REQ;
	}else{
		s->operational&=~(QUP_I2C_IN_SVC|QUP_I2C_IN_BLOCK_READ_REQ);
		s->operational|=QUP_I2C_MX_INPUT_DONE;
	}
}

static uint32_t sim_read(qup_i2c*d,unsigned reg){
	qup_i2c_sim*s=d->io_data;
	switch(reg){
		case QUP_I2C_STATE:return s->state;
		case QUP_I2C_OPERATIONAL:sim_update(d,s);return s->operational;
		case QUP_I2C_STATUS:
			return s->bus_status|((s->bus_active||s->inject_busy)?
				QUP_I2C_STATUS_BUS_ACTIVE:0U);
		case QUP_I2C_ERROR_FLAGS:return s->qup_error;
		case QUP_I2C_IO_MODE:return s->io_mode;
		case QUP_I2C_IN_FIFO:{
			uint32_t value=0;
			for(unsigned i=0;i<4;i++){
				if(s->rx_pos<s->rx_len)
					value|=(uint32_t)s->rx_bytes[s->rx_pos++]<<(i*8U);
			}
			return value;
		}
		default:return 0;
	}
}

static void sim_write(qup_i2c*d,unsigned reg,uint32_t value){
	qup_i2c_sim*s=d->io_data;
	switch(reg){
		case QUP_I2C_STATE:
			s->state=value|QUP_STATE_VALID;
			break;
		case QUP_I2C_SW_RESET:
			if(value){
				s->state=QUP_STATE_VALID|QUP_RESET_STATE;
				sim_reset_data(s);
			}
			break;
		case QUP_I2C_OUT_FIFO:
			for(unsigned i=0;i<4&&s->tx_len<sizeof(s->tx_bytes);i++)
				s->tx_bytes[s->tx_len++]=(uint8_t)(value>>(i*8U));
			break;
		case QUP_I2C_OPERATIONAL:s->operational&=~value;break;
		case QUP_I2C_STATUS:s->bus_status&=~value;break;
		case QUP_I2C_ERROR_FLAGS:s->qup_error&=~value;break;
		case QUP_I2C_MX_OUTPUT_CNT:
		case QUP_I2C_MX_WRITE_CNT:sim_begin_block(s);break;
		case QUP_I2C_IO_MODE:s->io_mode=value;break;
		default:break;
	}
}

static int sim_set_state(qup_i2c*d,uint32_t state,uint64_t deadline){
	(void)deadline;
	sim_write(d,QUP_I2C_STATE,state);
	return 0;
}

static int sim_reset(qup_i2c*d,uint64_t deadline){
	(void)deadline;
	sim_write(d,QUP_I2C_SW_RESET,1);
	return 0;
}

static const qup_i2c_io sim_io={
	.read=sim_read,
	.write=sim_write,
	.set_state=sim_set_state,
	.reset=sim_reset,
};

static void test_init(qup_i2c*d,qup_i2c_sim*s){
	memzero(d,sizeof(*d));
	memzero(s,sizeof(*s));
	d->io=&sim_io;
	d->io_data=s;
	d->out_fifo=64;
	d->in_fifo=64;
	d->out_block=16;
	d->in_block=16;
	d->bus_hz=100000;
	d->adapter.algo_data=d;
	d->adapter.timeout_ms=100;
	d->adapter.retries=0;
	spinlock_init(&d->state_lock);
	completion_init(&d->complete,"qcom-qup-i2c-test");
	s->state=QUP_STATE_VALID|QUP_RESET_STATE;
	sim_reset_data(s);
}

static int test_tags(
	i2c_msg*msg,unsigned pos,unsigned count,bool last,bool smbus_second,
	const uint8_t*expected,unsigned expected_len,unsigned expected_data
){
	uint8_t tags[8]={0};
	unsigned data_len=0;
	int r=qup_i2c_build_tags(
		msg,pos,count,last,smbus_second,tags,sizeof(tags),&data_len);
	if(r!=(int)expected_len||data_len!=expected_data)return -1;
	return memcmp(tags,expected,expected_len)?-1:0;
}

static uint8_t read_byte(qup_i2c_sim*s,unsigned offset){
	return (uint8_t)(s->read_seed+offset);
}

static int run_write(qup_i2c*d,qup_i2c_sim*s,unsigned len){
	uint8_t buf[300];
	i2c_msg msg={.addr=0x50,.flags=0,.len=(uint16_t)len,.buf=buf};
	int done=-1,r;
	for(unsigned i=0;i<len;i++)buf[i]=(uint8_t)(0x30+i);
	s->bus_status=0;
	s->bus_active=false;
	s->inject_busy=false;
	s->fail_timeout=false;
	r=qup_i2c_xfer(&d->adapter,&msg,1,&done);
	if(r||done!=1||s->out_len!=len||memcmp(s->out_data,buf,len))return -1;
	return 0;
}

static int run_read(qup_i2c*d,qup_i2c_sim*s,unsigned len){
	uint8_t buf[300];
	i2c_msg msg={.addr=0x50,.flags=I2C_M_RD,.len=(uint16_t)len,.buf=buf};
	int done=-1,r;
	memset(buf,0xaa,sizeof(buf));
	s->read_seed=0x20;
	s->bus_status=0;
	s->bus_active=false;
	s->inject_busy=false;
	s->fail_timeout=false;
	r=qup_i2c_xfer(&d->adapter,&msg,1,&done);
	if(r||done!=1)return -1;
	for(unsigned i=0;i<len;i++)if(buf[i]!=read_byte(s,i))return -1;
	return 0;
}

typedef struct qup_i2c_dma_sim{
	dma_async_tx_descriptor tx_desc;
	dma_async_tx_descriptor rx_desc;
	uint8_t tx_stream[4096];
	unsigned tx_len;
	unsigned rx_offset;
	unsigned maps;
	unsigned unmaps;
	unsigned tx_terminate;
	unsigned rx_terminate;
	unsigned submit_order[2];
	unsigned issue_order[2];
	unsigned submits;
	unsigned issues;
	unsigned rx_frees,tx_frees;
	bool rx_submitted,tx_submitted,bad_free;
	dma_cookie_t cookie;
	bool rx_prepared;
	bool tx_prepared;
	bool rx_issued;
	bool tx_issued;
	bool defer_callbacks;
	bool nack;
	bool fail_rx_submit;
	bool fail_tx_submit;
	bool fail_tx_prep;
}qup_i2c_dma_sim;

static dma_addr_t fake_map(
	qup_i2c*d,void*cpu,size_t len,dma_direction dir
){
	qup_i2c_dma_sim*f=d->dma_data;
	(void)len;
	(void)dir;
	f->maps++;
	return (dma_addr_t)(uintptr_t)cpu;
}

static void fake_unmap(
	qup_i2c*d,dma_addr_t addr,size_t len,dma_direction dir
){
	qup_i2c_dma_sim*f=d->dma_data;
	(void)addr;
	(void)len;
	(void)dir;
	f->unmaps++;
}

static dma_async_tx_descriptor*fake_prep(
	qup_i2c*d,dma_chan*chan,const dma_sg*sg,unsigned count,
	dma_transfer_direction direction,unsigned flags
){
	qup_i2c_dma_sim*f=d->dma_data;
	(void)chan;
	(void)flags;
	if(direction==DMA_DEV_TO_MEM){
		bool scratch=true;
		f->rx_prepared=true;
		for(unsigned i=0;i<count;i++){
			uint8_t*buf=(uint8_t*)(uintptr_t)sg[i].addr;
			if(scratch)memzero(buf,sg[i].len);
			else for(size_t j=0;j<sg[i].len;j++)
				buf[j]=(uint8_t)(0x20+f->rx_offset++);
			scratch=!scratch;
		}
		return &f->rx_desc;
	}
	if(f->fail_tx_prep)return NULL;
	f->tx_prepared=true;
	for(unsigned i=0;i<count;i++){
		const uint8_t*buf=(const uint8_t*)(uintptr_t)sg[i].addr;
		for(size_t j=0;j<sg[i].len;j++){
			if(f->tx_len<sizeof(f->tx_stream))
				f->tx_stream[f->tx_len++]=buf[j];
		}
	}
	return &f->tx_desc;
}

static dma_cookie_t fake_submit(
	qup_i2c*d,dma_async_tx_descriptor*desc
){
	qup_i2c_dma_sim*f=d->dma_data;
	bool rx=desc==&f->rx_desc;
	f->submit_order[f->submits++]=rx?1:2;
	if(rx?f->fail_rx_submit:f->fail_tx_submit)return DMA_COOKIE_INVALID;
	if(rx)f->rx_submitted=true;
	else f->tx_submitted=true;
	f->cookie++;
	return f->cookie;
}

static void fake_issue(qup_i2c*d,dma_chan*chan){
	qup_i2c_dma_sim*f=d->dma_data;
	bool rx=chan==d->rx_channel;
	(void)chan;
	f->issue_order[f->issues++]=rx?1:2;
	if(rx)f->rx_issued=true;
	else f->tx_issued=true;
	if(f->defer_callbacks)return;
	if(f->rx_prepared&&!f->rx_issued)return;
	if(!f->tx_issued)return;
	if(f->nack)d->bus_err=QUP_I2C_STATUS_NACK;
	if(f->rx_desc.callback)f->rx_desc.callback(f->rx_desc.callback_param);
	else if(f->tx_desc.callback)
		f->tx_desc.callback(f->tx_desc.callback_param);
}

static int fake_terminate(qup_i2c*d,dma_chan*chan){
	qup_i2c_dma_sim*f=d->dma_data;
	if(chan==d->rx_channel)f->rx_terminate++;
	else f->tx_terminate++;
	return 0;
}

static int fake_free_desc(qup_i2c*controller,dma_async_tx_descriptor*desc){
	qup_i2c_dma_sim*fake=controller->dma_data;
	if(desc==&fake->rx_desc){
		if(fake->rx_submitted||fake->rx_frees)fake->bad_free=true;
		fake->rx_frees++;
	}else{
		if(desc!=&fake->tx_desc||fake->tx_submitted||fake->tx_frees)
			fake->bad_free=true;
		fake->tx_frees++;
	}
	return 0;
}

static const qup_i2c_dma_ops fake_dma_ops={
	.map=fake_map,
	.unmap=fake_unmap,
	.prep=fake_prep,
	.submit=fake_submit,
	.issue=fake_issue,
	.terminate=fake_terminate,
	.free_desc=fake_free_desc,
};

static void fake_init(qup_i2c*d,qup_i2c_dma_sim*f){
	static dma_chan tx, rx;
	memzero(f,sizeof(*f));
	d->dma_ops=&fake_dma_ops;
	d->dma_data=f;
	d->tx_channel=&tx;
	d->rx_channel=&rx;
	d->dma_enabled=true;
}

static int extract_write(const qup_i2c_dma_sim*f,uint8_t*out,unsigned capacity){
	unsigned i=0,len=0;
	while(i<f->tx_len){
		uint8_t tag=f->tx_stream[i];
		if(tag==QUP_I2C_TAG_V2_START){
			i+=2;
			if(i<f->tx_len&&f->tx_stream[i]!=QUP_I2C_TAG_V2_DATAWR&&
				f->tx_stream[i]!=QUP_I2C_TAG_V2_DATAWR_STOP&&
				f->tx_stream[i]!=QUP_I2C_TAG_V2_DATARD&&
				f->tx_stream[i]!=QUP_I2C_TAG_V2_DATARD_NACK&&
				f->tx_stream[i]!=QUP_I2C_TAG_V2_DATARD_STOP)i++;
			continue;
		}
		if(
			tag==QUP_I2C_TAG_V2_DATAWR||
			tag==QUP_I2C_TAG_V2_DATAWR_STOP||
			tag==QUP_I2C_TAG_V2_DATARD||
			tag==QUP_I2C_TAG_V2_DATARD_NACK||
			tag==QUP_I2C_TAG_V2_DATARD_STOP
		){
			unsigned count;
			if(i+1>=f->tx_len)return -1;
			count=f->tx_stream[i+1];
			if(tag==QUP_I2C_TAG_V2_DATAWR||
				tag==QUP_I2C_TAG_V2_DATAWR_STOP){
				if(!count)count=256;
				if(i+2+count>f->tx_len||len+count>capacity)return -1;
				memcpy(out+len,f->tx_stream+i+2,count);
				len+=count;
				i+=2+count;
			}else i+=2;
			continue;
		}
		if(tag==QUP_I2C_BAM_INPUT_EOT||tag==QUP_I2C_BAM_FLUSH_STOP){
			i++;
			continue;
		}
		return -1;
	}
	return (int)len;
}

/* A cache line shared with a stack is invalidated under it. */
static bool plan_maps_apart(const qup_i2c_bam_plan*plan){
	const uint8_t*from=(const uint8_t*)plan,*to=(const uint8_t*)(plan+1);
	for(unsigned i=0;i<plan->tx_count;i++)
		if((const uint8_t*)plan->tx[i].cpu>=from&&(const uint8_t*)plan->tx[i].cpu<to)return false;
	for(unsigned i=0;i<plan->rx_count;i++)
		if((const uint8_t*)plan->rx[i].cpu>=from&&(const uint8_t*)plan->rx[i].cpu<to)return false;
	return true;
}

static int qcom_qup_i2c_selftest(void){
	static qup_i2c_sim sim;
	static qup_i2c d;
	static uint8_t buf[300],tags[8];
	static qup_i2c_dma_sim fake;
	static qup_i2c_bam_plan plan;
	static uint8_t dma_tx[400],dma_rx[400],dma_out[400];
	unsigned passed=0,failed=0;
	uint32_t value=0;
	i2c_msg msg={0};
	int done=-1,r;
	#define check(test,message) do{ \
		if(test)passed++; \
		else{failed++;log_error("QUP I2C self test: %s",message);} \
	}while(0)
	test_init(&d,&sim);

	check(!qup_i2c_clock_control(19200000,100000,&value)&&value==0x35d,
		"compute the standard-mode clock divider");
	check(!qup_i2c_clock_control(19200000,400000,&value)&&value==0xe031c,
		"compute the fast-mode clock divider");
	check(qup_i2c_clock_control(0,100000,&value)==EINVAL&&
		qup_i2c_clock_control(19200000,1000001,&value)==EINVAL,
		"reject invalid clock inputs");

	check((qup_i2c_functionality(NULL)&I2C_FUNC_I2C)&&
		(qup_i2c_functionality(NULL)&I2C_FUNC_10BIT_ADDR)&&
		(qup_i2c_functionality(NULL)&I2C_FUNC_SMBUS_READ_BLOCK_DATA)&&
		!(qup_i2c_functionality(NULL)&I2C_FUNC_SMBUS_QUICK),
		"advertise implemented I2C, 10-bit and SMBus block functionality");

	msg=(i2c_msg){.addr=0x50,.flags=0,.len=0,.buf=buf};
	check(qup_i2c_validate(&msg,1)==EINVAL,"reject zero-length messages");
	msg.len=1,msg.flags=I2C_M_RECV_LEN;
	check(qup_i2c_validate(&msg,1)==EINVAL,
		"reject SMBus receive-length on a write");
	msg.flags=I2C_M_RD|I2C_M_RECV_LEN,msg.len=1;
	check(!qup_i2c_validate(&msg,1),"accept SMBus receive-length reads");
	msg.flags=I2C_M_TEN,msg.addr=0x2a5,msg.len=1;
	check(!qup_i2c_validate(&msg,1),"accept 10-bit addresses");
	msg.addr=0x50,msg.flags=I2C_M_NO_RD_ACK;
	check(qup_i2c_validate(&msg,1)==EINVAL,
		"reject protocol mangling that is not advertised");

	msg=(i2c_msg){.addr=0x50,.flags=0,.len=1,.buf=buf};
	check(!test_tags(&msg,0,1,true,false,(uint8_t[]){0x81,0xa0,0x83,1},4,1),
		"build a one-byte write tag pair");
	msg.len=255;
	check(!test_tags(&msg,0,1,true,false,(uint8_t[]){0x81,0xa0,0x83,255},4,255),
		"build a 255-byte write tag pair");
	msg.len=256;
	check(!test_tags(&msg,0,1,true,false,(uint8_t[]){0x81,0xa0,0x83,0},4,256),
		"encode a 256-byte write block as length zero");
	msg.len=257;
	check(!test_tags(&msg,0,2,false,false,(uint8_t[]){0x81,0xa0,0x82,0},4,256)&&
		!test_tags(&msg,1,2,true,false,(uint8_t[]){0x83,1},2,1),
		"split a 257-byte write into START and final STOP blocks");
	msg.flags=I2C_M_RD,msg.len=255;
	check(!test_tags(&msg,0,2,false,false,(uint8_t[]){0x81,0xa1,0x85,254},4,254)&&
		!test_tags(&msg,1,2,true,false,(uint8_t[]){0x87,1},2,1),
		"split a 255-byte read into 254-byte and final blocks");
	msg.len=256;
	check(!test_tags(&msg,0,2,false,false,(uint8_t[]){0x81,0xa1,0x85,254},4,254)&&
		!test_tags(&msg,1,2,true,false,(uint8_t[]){0x87,2},2,2),
		"split a 256-byte read into 254-byte and final blocks");
	msg=(i2c_msg){.addr=0x2a5,.flags=I2C_M_TEN,.len=1,.buf=buf};
	check(!test_tags(&msg,0,1,true,false,(uint8_t[]){0x81,0x4a,0x05,0x83,1},5,1),
		"include both bytes of a 10-bit address");
	msg=(i2c_msg){.addr=0x50,.flags=I2C_M_RD|I2C_M_RECV_LEN,.len=1,.buf=buf};
	check(qup_i2c_build_smbus_tags(&msg,tags,sizeof(tags))==4&&
		!memcmp(tags,(uint8_t[]){0x81,0xa1,0x85,1},4),
		"build the SMBus length-byte tags");
	msg.len=4;
	check(!test_tags(&msg,0,1,true,true,(uint8_t[]){0x87,4},2,4),
		"build the SMBus data-phase tags");

	msg=(i2c_msg){.addr=0x50,.flags=0,.len=60,.buf=buf};
	check(!qup_i2c_select_mode(&d,&msg,1)&&!d.blk.is_tx_blk_mode,
		"keep a 60-byte write in FIFO mode");
	msg.len=61;
	check(!qup_i2c_select_mode(&d,&msg,1)&&d.blk.is_tx_blk_mode,
		"switch a 61-byte write to block mode");
	msg.flags=I2C_M_RD,msg.len=62;
	check(!qup_i2c_select_mode(&d,&msg,1)&&!d.blk.is_rx_blk_mode,
		"keep a 62-byte read in FIFO mode");
	msg.len=63;
	check(!qup_i2c_select_mode(&d,&msg,1)&&d.blk.is_rx_blk_mode,
		"switch a 63-byte read to block mode");

	check(!run_write(&d,&sim,1),"write a one-byte payload");
	check(!run_write(&d,&sim,255),"write a 255-byte payload");
	check(!run_write(&d,&sim,256),"write a 256-byte payload");
	check(!run_write(&d,&sim,257),"write a 257-byte payload");
	check(!run_read(&d,&sim,1),"read a one-byte payload");
	check(!run_read(&d,&sim,255),"read a 255-byte payload");
	check(!run_read(&d,&sim,256),"read a 256-byte payload");
	check(!run_read(&d,&sim,257),"read a 257-byte payload");

	{
		uint8_t write_buf[2]={0x11,0x22},read_buf[3]={0};
		i2c_msg msgs[2]={
			{.addr=0x50,.flags=0,.len=2,.buf=write_buf},
			{.addr=0x50,.flags=I2C_M_RD,.len=3,.buf=read_buf},
		};
		sim.read_seed=0x40;
		r=qup_i2c_xfer(&d.adapter,msgs,2,&done);
		check(!r&&done==2,"complete a repeated-start write then read");
		check(sim.saw_write_data&&!sim.saw_write_stop,
			"keep the first write open for repeated start");
		check(sim.saw_read_stop,"stop after the final read message");
		check(!memcmp(sim.out_data,write_buf,2),
			"capture the repeated-start write payload");
		check(read_buf[0]==0x40&&read_buf[1]==0x41&&read_buf[2]==0x42,
			"read the repeated-start payload");
	}

	{
		uint8_t smbus[34]={0};
		i2c_msg smsg={.addr=0x50,.flags=I2C_M_RD|I2C_M_RECV_LEN,
			.len=1,.buf=smbus};
		sim.smbus_mode=true;
		sim.smbus_len=4;
		for(unsigned i=0;i<4;i++)sim.smbus_data[i]=(uint8_t)(0x70+i);
		r=qup_i2c_xfer(&d.adapter,&smsg,1,&done);
		check(!r&&done==1&&smsg.len==5&&smbus[0]==4&&
			smbus[1]==0x70&&smbus[2]==0x71&&smbus[3]==0x72&&smbus[4]==0x73,
			"read an SMBus length byte followed by its payload");
		sim.smbus_mode=false;
	}

	fake_init(&d,&fake);
	msg=(i2c_msg){.addr=0x50,.flags=0,.len=60,.buf=buf};
	check(!qup_i2c_bam_should_use(&d,&msg,1),
		"keep a transfer at the FIFO size out of BAM mode");
	msg.len=65;
	check(qup_i2c_bam_should_use(&d,&msg,1),
		"select BAM above the FIFO size");
	msg.flags=I2C_M_RD|I2C_M_RECV_LEN;
	check(!qup_i2c_bam_should_use(&d,&msg,1),
		"leave SMBus receive-length transfers to PIO");

	for(unsigned i=0;i<300;i++)dma_tx[i]=(uint8_t)(0x30+i);
	msg=(i2c_msg){.addr=0x50,.flags=0,.len=300,.buf=dma_tx};
	r=qup_i2c_bam_plan_build(&d,&msg,1,&plan);
	check(!r&&plan.tx_count==5&&plan.rx_count==0&&
		plan.tx[plan.tx_count-1].cpu==plan.tail&&
		plan.tail[0]==QUP_I2C_BAM_FLUSH_STOP,
		"plan two write blocks and a flush tag");
	check(plan_maps_apart(&plan),"no write descriptor maps the plan, which a transfer keeps on its stack");
	check(fake.maps==5&&fake.unmaps==0,
		"map every write descriptor");
	qup_i2c_bam_plan_free(&d,&plan,true);
	check(fake.maps==fake.unmaps,"unmap every write descriptor");

	memset(dma_rx,0,sizeof(dma_rx));
	msg=(i2c_msg){.addr=0x50,.flags=I2C_M_RD,.len=300,.buf=dma_rx};
	r=qup_i2c_bam_plan_build(&d,&msg,1,&plan);
	check(!r&&plan.tx_count==3&&plan.rx_count==5&&
		plan.tail[0]==QUP_I2C_BAM_INPUT_EOT&&
		plan.tail[1]==QUP_I2C_BAM_FLUSH_STOP&&
		plan.rx[plan.rx_count-1].len==1,
		"plan read tags, scratch buffers, EOT and flush");
	check(plan_maps_apart(&plan),"no read descriptor maps the plan either");
	qup_i2c_bam_plan_free(&d,&plan,true);

	fake_init(&d,&fake);
	msg=(i2c_msg){.addr=0x50,.flags=0,.len=300,.buf=dma_tx};
	r=qup_i2c_bam_xfer(&d,&msg,1);
	check(!r&&fake.submits==1&&fake.submit_order[0]==2&&
		fake.tx_terminate==0&&fake.rx_terminate==0,
		"execute a write-only BAM transfer");
	check(extract_write(&fake,dma_out,sizeof(dma_out))==300&&
		!memcmp(dma_out,dma_tx,300),
		"deliver the same write payload through BAM");
	check(fake.maps==fake.unmaps,"unmap a completed write transfer");
	fake_init(&d,&fake);
	done=-1;
	r=qup_i2c_xfer(&d.adapter,&msg,1,&done);
	check(!r&&done==1&&extract_write(&fake,dma_out,sizeof(dma_out))==300,
		"route a large I2C write through BAM");

	memset(dma_rx,0,sizeof(dma_rx));
	fake_init(&d,&fake);
	msg=(i2c_msg){.addr=0x50,.flags=I2C_M_RD,.len=300,.buf=dma_rx};
	r=qup_i2c_bam_xfer(&d,&msg,1);
	check(!r&&fake.submit_order[0]==1&&fake.submit_order[1]==2&&
		fake.issue_order[0]==1&&fake.issue_order[1]==2,
		"arm RX before submitting TX");
	for(unsigned i=0;i<300;i++)if(dma_rx[i]!=(uint8_t)(0x20+i))r=-1;
	check(!r,"read the same payload through BAM");
	check(fake.maps==fake.unmaps,"unmap a completed read transfer");
	check(!fake.rx_frees&&!fake.tx_frees&&!fake.bad_free,
		"completed descriptors remain owned by the DMA provider");

	{
		uint8_t wr[260],rd[300]={0};
		i2c_msg msgs[2]={
			{.addr=0x50,.flags=0,.len=260,.buf=wr},
			{.addr=0x50,.flags=I2C_M_RD,.len=300,.buf=rd},
		};
		for(unsigned i=0;i<sizeof(wr);i++)wr[i]=(uint8_t)(0x60+i);
		fake_init(&d,&fake);
		r=qup_i2c_bam_xfer(&d,msgs,2);
		check(!r&&extract_write(&fake,dma_out,sizeof(dma_out))==260&&
			!memcmp(dma_out,wr,260),
			"combine write and read BAM messages");
		for(unsigned i=0;i<sizeof(rd);i++)if(rd[i]!=(uint8_t)(0x20+i))r=-1;
		check(!r,"read the combined BAM payload");
	}

	fake_init(&d,&fake);
	fake.fail_rx_submit=true;
	msg=(i2c_msg){.addr=0x50,.flags=I2C_M_RD,.len=300,.buf=dma_rx};
	r=qup_i2c_bam_xfer(&d,&msg,1);
	check(r==EIO&&fake.tx_terminate==1&&fake.rx_terminate==1,
		"stop both channels after an RX submit failure");
	check(fake.maps==fake.unmaps,"unmap after an RX submit failure");
	check(fake.rx_frees==1&&!fake.tx_frees&&!fake.bad_free,
		"free the unsubmitted RX descriptor exactly once");

	fake_init(&d,&fake);
	fake.fail_tx_submit=true;
	r=qup_i2c_bam_xfer(&d,&msg,1);
	check(r==EIO&&fake.tx_terminate==1&&fake.rx_terminate==1,
		"stop both channels after a TX submit failure");
	check(fake.maps==fake.unmaps,"unmap after a TX submit failure");
	check(fake.tx_frees==1&&!fake.rx_frees&&!fake.bad_free,
		"free unsubmitted TX without freeing the submitted RX descriptor");

	fake_init(&d,&fake);
	fake.fail_tx_prep=true;
	r=qup_i2c_bam_xfer(&d,&msg,1);
	check(r==EIO&&fake.rx_terminate==1&&!fake.rx_frees&&!fake.tx_frees&&
		!fake.bad_free&&fake.maps==fake.unmaps,
		"TX preparation failure terminates submitted RX without freeing it twice");

	fake_init(&d,&fake);
	fake.fail_tx_submit=true;
	msg=(i2c_msg){.addr=0x50,.len=300,.buf=dma_tx};
	r=qup_i2c_bam_xfer(&d,&msg,1);
	check(r==EIO&&fake.tx_frees==1&&!fake.rx_frees&&!fake.bad_free&&
		fake.maps==fake.unmaps,
		"a TX-only submit failure frees its descriptor and mappings");
	msg=(i2c_msg){.addr=0x50,.flags=I2C_M_RD,.len=300,.buf=dma_rx};

	fake_init(&d,&fake);
	fake.nack=true;
	r=qup_i2c_bam_xfer(&d,&msg,1);
	check(r==ENXIO&&fake.tx_terminate==1&&fake.rx_terminate==1,
		"report a BAM NACK as ENXIO and stop both channels");

	fake_init(&d,&fake);
	fake.defer_callbacks=true;
	d.adapter.timeout_ms=10;
	r=qup_i2c_bam_xfer(&d,&msg,1);
	check(r==ETIMEDOUT&&fake.tx_terminate==1&&fake.rx_terminate==1,
		"time out and stop both BAM channels");
	if(fake.rx_desc.callback)
		fake.rx_desc.callback(fake.rx_desc.callback_param);
	check(fake.maps==fake.unmaps,"unmap after a BAM timeout");
	d.adapter.timeout_ms=100;

	d.adapter.timeout_ms=10;
	sim.bus_status=QUP_I2C_STATUS_NACK;
	msg=(i2c_msg){.addr=0x50,.flags=0,.len=1,.buf=buf};
	buf[0]=0x55;
	check(qup_i2c_xfer(&d.adapter,&msg,1,&done)==ENXIO&&done==0,
		"report an I2C NACK as ENXIO without completing");
	check(!run_write(&d,&sim,1),"recover after a NACK");
	sim.bus_status=BIT(2);
	check(qup_i2c_xfer(&d.adapter,&msg,1,&done)==EIO&&done==0,
		"report an arbitration loss as EIO");
	check(!run_write(&d,&sim,1),"recover after an arbitration loss");
	sim.inject_busy=true;
	check(qup_i2c_xfer(&d.adapter,&msg,1,&done)==ETIMEDOUT&&done==0,
		"time out when the bus never goes idle");
	sim.inject_busy=false;
	check(!run_write(&d,&sim,1),"recover after a busy-bus timeout");
	sim.fail_timeout=true;
	check(qup_i2c_xfer(&d.adapter,&msg,1,&done)==ETIMEDOUT&&done==0,
		"time out when the controller never completes");
	sim.fail_timeout=false;
	check(!run_write(&d,&sim,1),"recover after a controller timeout");
	sim.short_read=true;
	check(run_read(&d,&sim,8)!=0,"time out on a short read");
	sim.short_read=false;
	check(!run_read(&d,&sim,8),"recover after a short read");

	log_info("=== Qualcomm QUP I2C self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_qup_i2c,"qcom-qup-i2c",
	"Qualcomm QUP I2C self test",qcom_qup_i2c_selftest,SELFTEST_DEFAULT);
