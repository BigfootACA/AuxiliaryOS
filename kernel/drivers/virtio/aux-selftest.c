/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Synthetic VirtIO I2C, SPI and GPIO tests
 */

#define TAG "virtio-aux-test"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/spinlock.h>
#include<kernel/task.h>
#include<kernel/sync.h>
#include<kernel/driver.h>
#include<kernel/filesystem.h>
#include<kernel/log.h>
#include<kernel/cache.h>
#include<kernel/memory.h>
#include<kernel/i2c.h>
#include<kernel/spi.h>
#include<kernel/gpio.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/virtio.h>
#include"virtio-internal.h"
#include"aux-internal.h"

#define TEST_VIRTIO_ID_I2C  34
#define TEST_VIRTIO_ID_GPIO 41
#define TEST_VIRTIO_ID_SPI  45

#define TEST_I2C_FAIL_NEXT BIT(0)
#define TEST_I2C_M_RD      BIT(1)
#define TEST_I2C_READ_PEC  0xb6

#define TEST_GPIO_GET_DIRECTION 0x0002
#define TEST_GPIO_SET_DIRECTION 0x0003
#define TEST_GPIO_GET_VALUE     0x0004
#define TEST_GPIO_SET_VALUE     0x0005

#define TEST_GPIO_DIR_NONE 0
#define TEST_GPIO_DIR_OUT  1
#define TEST_GPIO_DIR_IN   2

#define TEST_SPI_CPHA_0 BIT(0)
#define TEST_SPI_CPHA_1 BIT(1)
#define TEST_SPI_CPOL_0 BIT(2)
#define TEST_SPI_CPOL_1 BIT(3)
#define TEST_SPI_CS_HIGH BIT(4)
#define TEST_SPI_LSB_FIRST BIT(5)
#define TEST_SPI_LOOP BIT(6)

enum aux_test_kind{
	AUX_TEST_I2C,
	AUX_TEST_SPI,
	AUX_TEST_GPIO,
};

typedef struct test_i2c_header{
	uint16_t addr;
	uint16_t padding;
	uint32_t flags;
}cdecl_attr_packed test_i2c_header;

typedef struct test_spi_config{
	uint8_t cs_max_number;
	uint8_t cs_change_supported;
	uint8_t tx_nbits_supported;
	uint8_t rx_nbits_supported;
	uint32_t bits_per_word_mask;
	uint32_t mode_func_supported;
	uint32_t max_freq_hz;
	uint32_t max_word_delay_ns;
	uint32_t max_cs_setup_ns;
	uint32_t max_cs_hold_ns;
	uint32_t max_cs_inactive_ns;
}cdecl_attr_packed test_spi_config;

typedef struct test_spi_header{
	uint8_t chip_select_id;
	uint8_t bits_per_word;
	uint8_t cs_change;
	uint8_t tx_nbits;
	uint8_t rx_nbits;
	uint8_t reserved[3];
	uint32_t mode;
	uint32_t freq;
	uint32_t word_delay_ns;
	uint32_t cs_setup_ns;
	uint32_t cs_delay_hold_ns;
	uint32_t cs_change_delay_inactive_ns;
}cdecl_attr_packed test_spi_header;

typedef struct test_gpio_config{
	uint16_t ngpio;
	uint8_t padding[2];
	uint32_t gpio_names_size;
}cdecl_attr_packed test_gpio_config;

typedef struct test_gpio_request{
	uint16_t type;
	uint16_t gpio;
	uint32_t value;
}cdecl_attr_packed test_gpio_request;

static_assert(sizeof(test_i2c_header)==8,"test VirtIO I2C header layout mismatch");
static_assert(sizeof(test_spi_config)==32,"test VirtIO SPI config layout mismatch");
static_assert(sizeof(test_spi_header)==32,"test VirtIO SPI header layout mismatch");
static_assert(sizeof(test_gpio_config)==8,"test VirtIO GPIO config layout mismatch");
static_assert(sizeof(test_gpio_request)==8,"test VirtIO GPIO request layout mismatch");

struct aux_test_chain{
	void*ptr[4];
	uint32_t len[4];
	uint16_t flags[4];
	unsigned count;
};

struct aux_test_transport{
	virtio_device vdev;
	device dev;
	enum aux_test_kind kind;
	uint64_t features;
	uint64_t driver_features;
	uint8_t status;
	uint8_t config[sizeof(test_spi_config)];
	size_t config_size;
	uint16_t qsize;
	uint16_t seen_avail;
	uint16_t used_idx;
	bool queue_ready;
	bool backend_error;
	struct virtio_vring_desc*desc;
	struct virtio_vring_avail*avail;
	struct virtio_vring_used*used;
	unsigned requests;
	int i2c_fail_at;
	uint16_t i2c_addr[2];
	uint32_t i2c_flags[2];
	uint8_t i2c_last_write[I2C_SMBUS_BLOCK_MAX+3];
	uint32_t i2c_last_write_len;
	bool i2c_reply_pec;
	bool i2c_bad_pec;
	test_spi_header spi_header;
	uint8_t gpio_direction[4];
	uint8_t gpio_value[4];
};

static size_t aux_passed,aux_failed;

static void aux_check(bool ok,const char*what){
	if(ok){
		aux_passed++;
		log_debug("pass: %s",what);
	}else{
		aux_failed++;
		log_error("FAIL: %s",what);
	}
}

static uint8_t aux_get_status(virtio_device*vdev){
	return ((struct aux_test_transport*)vdev)->status;
}

static void aux_set_status(virtio_device*vdev,uint8_t status){
	((struct aux_test_transport*)vdev)->status=status;
}

static uint64_t aux_get_features(virtio_device*vdev){
	return ((struct aux_test_transport*)vdev)->features;
}

static int aux_set_features(virtio_device*vdev,uint64_t features){
	((struct aux_test_transport*)vdev)->driver_features=features;
	return 0;
}

static uint16_t aux_get_queue_size(virtio_device*vdev,uint16_t index){
	return index?0:((struct aux_test_transport*)vdev)->qsize;
}

static int aux_setup_queue(virtio_device*vdev,uint16_t index,uint16_t size,
	dma_addr_t desc,dma_addr_t avail,dma_addr_t used){
	struct aux_test_transport*t=(struct aux_test_transport*)vdev;
	uintn_t desc_virt,avail_virt,used_virt;
	if(unlikely(index||!size||size>t->qsize))return EINVAL;
	desc_virt=mm_phys_to_virt((uintn_t)desc);
	avail_virt=mm_phys_to_virt((uintn_t)avail);
	used_virt=mm_phys_to_virt((uintn_t)used);
	if(unlikely(desc_virt==UINTN_MAX||avail_virt==UINTN_MAX||used_virt==UINTN_MAX))
		return EFAULT;
	t->desc=(void*)desc_virt;
	t->avail=(void*)avail_virt;
	t->used=(void*)used_virt;
	t->seen_avail=t->used_idx=0;
	t->queue_ready=true;
	return 0;
}

static void aux_del_queue(virtio_device*vdev,uint16_t index){
	struct aux_test_transport*t=(struct aux_test_transport*)vdev;
	(void)index;
	t->queue_ready=false;
	t->desc=NULL,t->avail=NULL,t->used=NULL;
}

static void aux_reset(virtio_device*vdev){
	((struct aux_test_transport*)vdev)->status=0;
}

static int aux_read_config(virtio_device*vdev,size_t off,void*buf,size_t len){
	struct aux_test_transport*t=(struct aux_test_transport*)vdev;
	if(unlikely(!buf||off>t->config_size||len>t->config_size-off))return ERANGE;
	memcpy(buf,t->config+off,len);
	return 0;
}

static bool aux_load_chain(struct aux_test_transport*t,uint16_t head,
	struct aux_test_chain*chain){
	uint16_t id=head;
	memzero(chain,sizeof(*chain));
	for(;;){
		struct virtio_vring_desc*desc;
		uintn_t ptr;
		if(unlikely(id>=t->qsize||chain->count>=ARRAYLEN(chain->ptr)))return false;
		desc=&t->desc[id];
		ptr=mm_phys_to_virt((uintn_t)virtio_le64_to_cpu(desc->addr));
		if(unlikely(ptr==UINTN_MAX||!ptr))return false;
		chain->ptr[chain->count]=(void*)ptr;
		chain->len[chain->count]=virtio_le32_to_cpu(desc->len);
		chain->flags[chain->count]=virtio_le16_to_cpu(desc->flags);
		chain->count++;
		if(!(virtio_le16_to_cpu(desc->flags)&VIRTIO_DESC_F_NEXT))break;
		id=virtio_le16_to_cpu(desc->next);
	}
	return true;
}

static void aux_device_write(void*buf,size_t len){
	if(!buf||!len)return;
	cache_wb_data(buf,len);
}

static uint32_t aux_process_i2c(struct aux_test_transport*t,
	struct aux_test_chain*chain){
	test_i2c_header*header;
	uint8_t*status;
	uint32_t flags,used=1;
	if(unlikely(chain->count<2||chain->count>3||chain->len[0]!=sizeof(*header)||
		chain->len[chain->count-1]!=1))goto invalid;
	header=chain->ptr[0];
	status=chain->ptr[chain->count-1];
	flags=virtio_le32_to_cpu(header->flags);
	if(t->requests<ARRAYLEN(t->i2c_addr)){
		t->i2c_addr[t->requests]=virtio_le16_to_cpu(header->addr);
		t->i2c_flags[t->requests]=flags;
	}
	if(chain->count==3&&(flags&TEST_I2C_M_RD)){
		uint8_t*data=chain->ptr[1];
		for(uint32_t i=0;i<chain->len[1];i++)data[i]=(uint8_t)(0xa0U+i);
		if(t->i2c_reply_pec&&chain->len[1]==2)
			data[1]=TEST_I2C_READ_PEC^(t->i2c_bad_pec?1:0);
		aux_device_write(data,chain->len[1]);
		used+=chain->len[1];
	}else if(chain->count==3){
		if(unlikely(chain->len[1]>sizeof(t->i2c_last_write)))goto invalid;
		t->i2c_last_write_len=chain->len[1];
		memcpy(t->i2c_last_write,chain->ptr[1],chain->len[1]);
	}
	*status=t->i2c_fail_at==(int)t->requests?1:0;
	aux_device_write(status,1);
	t->requests++;
	return used;
invalid:
	t->backend_error=true;
	return 0;
}

static uint32_t aux_process_spi(struct aux_test_transport*t,
	struct aux_test_chain*chain){
	test_spi_header*header;
	uint8_t*result,*tx=NULL,*rx=NULL;
	uint32_t txlen=0,rxlen=0,used=1;
	if(unlikely(chain->count<2||chain->count>4||
		chain->len[0]!=sizeof(*header)||chain->len[chain->count-1]!=1))goto invalid;
	header=chain->ptr[0];
	result=chain->ptr[chain->count-1];
	for(unsigned i=1;i+1<chain->count;i++){
		if(chain->flags[i]&VIRTIO_DESC_F_WRITE)rx=chain->ptr[i],rxlen=chain->len[i];
		else tx=chain->ptr[i],txlen=chain->len[i];
	}
	if(rx){
		if(tx)memcpy(rx,tx,MIN(txlen,rxlen));
		else memset(rx,0x5a,rxlen);
		aux_device_write(rx,rxlen);
		used+=rxlen;
	}
	memcpy(&t->spi_header,header,sizeof(*header));
	*result=0;
	aux_device_write(result,1);
	t->requests++;
	return used;
invalid:
	t->backend_error=true;
	return 0;
}

static uint32_t aux_process_gpio(struct aux_test_transport*t,
	struct aux_test_chain*chain){
	test_gpio_request*request;
	uint8_t*response;
	uint16_t type,gpio;
	uint32_t value;
	if(unlikely(chain->count!=2||chain->len[0]!=sizeof(*request)||chain->len[1]!=2))
		goto invalid;
	request=chain->ptr[0];
	response=chain->ptr[1];
	type=virtio_le16_to_cpu(request->type);
	gpio=virtio_le16_to_cpu(request->gpio);
	value=virtio_le32_to_cpu(request->value);
	response[0]=0,response[1]=0;
	if(gpio>=ARRAYLEN(t->gpio_value))response[0]=1;
	else switch(type){
		case TEST_GPIO_GET_DIRECTION:response[1]=t->gpio_direction[gpio];break;
		case TEST_GPIO_SET_DIRECTION:t->gpio_direction[gpio]=(uint8_t)value;break;
		case TEST_GPIO_GET_VALUE:response[1]=t->gpio_value[gpio];break;
		case TEST_GPIO_SET_VALUE:t->gpio_value[gpio]=value?1:0;break;
		default:response[0]=1;break;
	}
	aux_device_write(response,2);
	t->requests++;
	return 2;
invalid:
	t->backend_error=true;
	return 0;
}

static void aux_notify_queue(virtio_device*vdev,uint16_t index){
	struct aux_test_transport*t=(struct aux_test_transport*)vdev;
	uint16_t avail;
	(void)index;
	if(unlikely(!t->queue_ready||!t->vdev.queues))return;
	avail=virtio_le16_to_cpu(t->avail->idx);
	while(t->seen_avail!=avail){
		struct aux_test_chain chain;
		uint16_t head=virtio_le16_to_cpu(t->avail->ring[t->seen_avail%t->qsize]);
		uint32_t used=0;
		if(aux_load_chain(t,head,&chain))switch(t->kind){
			case AUX_TEST_I2C:used=aux_process_i2c(t,&chain);break;
			case AUX_TEST_SPI:used=aux_process_spi(t,&chain);break;
			case AUX_TEST_GPIO:used=aux_process_gpio(t,&chain);break;
		}
		else t->backend_error=true;
		t->used->ring[t->used_idx%t->qsize].id=virtio_cpu_to_le32(head);
		t->used->ring[t->used_idx%t->qsize].len=virtio_cpu_to_le32(used);
		t->used_idx++;
		t->used->idx=virtio_cpu_to_le16(t->used_idx);
		t->seen_avail++;
	}
	aux_device_write(t->used,sizeof(*t->used)+
		t->qsize*sizeof(struct virtio_vring_used_elem));
	virtio_queue_interrupt(t->vdev.queues);
}

static const virtio_transport_ops aux_ops={
	.get_status=aux_get_status,
	.set_status=aux_set_status,
	.get_features=aux_get_features,
	.set_features=aux_set_features,
	.get_queue_size=aux_get_queue_size,
	.setup_queue=aux_setup_queue,
	.del_queue=aux_del_queue,
	.notify_queue=aux_notify_queue,
	.reset=aux_reset,
	.read_config=aux_read_config,
};

static void aux_init(struct aux_test_transport*t,enum aux_test_kind kind,
	uint32_t device_id,const char*name){
	memzero(t,sizeof(*t));
	t->i2c_fail_at=-1;
	t->kind=kind;
	t->features=BIT(VIRTIO_F_VERSION_1);
	t->qsize=16;
	strlcpy(t->dev.id,name,sizeof(t->dev.id));
	t->dev.status=DEVICE_STARTED;
	t->vdev.dev=&t->dev;
	t->vdev.ops=&aux_ops;
	t->vdev.device_id=device_id;
	t->vdev.vendor_id=0x1af4;
}

static void aux_test_i2c(void){
	struct aux_test_transport without_feature,t;
	i2c_adapter*adapter;
	union i2c_smbus_data smbus={0};
	unsigned requests;
	file*held=NULL,*missing=NULL;
	char path[32]={0};
	uint8_t command[2]={0x10,0x55},read[4]={0};
	const uint8_t block_write[]={0x33,0x03,0x11,0x22,0x33,0xc9};
	i2c_msg msgs[2]={
		{.addr=0x50,.len=sizeof(command),.buf=command},
		{.addr=0x50,.flags=I2C_M_RD,.len=sizeof(read),.buf=read},
	};
	int r,done;
	aux_init(&without_feature,AUX_TEST_I2C,TEST_VIRTIO_ID_I2C,
		"virtio-i2c-missing-feature");
	r=virtio_register_device(&without_feature.vdev);
	aux_check(r==EINVAL&&!without_feature.vdev.driver&&
		!without_feature.vdev.driver_data&&!without_feature.queue_ready,
		"reject VirtIO I2C without zero-length requests");
	aux_init(&t,AUX_TEST_I2C,TEST_VIRTIO_ID_I2C,"virtio-i2c-test");
	t.features|=BIT(0);
	r=virtio_register_device(&t.vdev);
	aux_check(r==0&&t.vdev.driver!=NULL,"bind synthetic VirtIO I2C device");
	adapter=virtio_i2c_get_adapter(&t.vdev);
	aux_check(adapter&&adapter->registered,"publish VirtIO I2C adapter");
	if(adapter){
		aux_check(i2c_get_functionality(adapter)==
			(I2C_FUNC_I2C|I2C_FUNC_SMBUS_EMUL),
			"advertise Linux VirtIO I2C functionality");
		r=i2c_transfer(adapter,msgs,ARRAYLEN(msgs),&done);
		aux_check(r==0&&done==(int)ARRAYLEN(msgs),
			"complete combined I2C write/read");
		aux_check(memcmp(read,(uint8_t[]){0xa0,0xa1,0xa2,0xa3},sizeof(read))==0,
			"receive I2C read payload");
		aux_check(t.requests==2&&!t.backend_error,"submit both I2C requests");
		aux_check(t.i2c_addr[0]==0xa0&&t.i2c_addr[1]==0xa0,
			"encode shifted I2C address");
		aux_check((t.i2c_flags[0]&TEST_I2C_FAIL_NEXT)&&
			(t.i2c_flags[1]&TEST_I2C_M_RD),"encode I2C grouping and read flags");
		t.i2c_fail_at=(int)t.requests+1;
		done=-1;
		r=i2c_transfer(adapter,msgs,ARRAYLEN(msgs),&done);
		aux_check(r==0&&done==1,
			"report consecutive VirtIO I2C completions before an error");
		t.i2c_fail_at=-1;
		smbus.block[0]=3,smbus.block[1]=0x11,smbus.block[2]=0x22;
		smbus.block[3]=0x33;
		r=i2c_smbus_xfer(adapter,0x50,I2C_CLIENT_PEC,I2C_SMBUS_WRITE,
			0x33,I2C_SMBUS_BLOCK_DATA,&smbus);
		aux_check(r==0,"emulate SMBus block write with PEC");
		aux_check(t.i2c_last_write_len==sizeof(block_write)&&
			memcmp(t.i2c_last_write,block_write,sizeof(block_write))==0,
			"encode Linux-compatible SMBus block write and PEC");
		memzero(&smbus,sizeof(smbus));
		requests=t.requests;
		r=i2c_smbus_xfer(adapter,0x50,0,I2C_SMBUS_WRITE,0x33,
			I2C_SMBUS_BLOCK_DATA,&smbus);
		aux_check(r==EINVAL&&t.requests==requests,
			"reject zero-length SMBus block write before transport");
		t.i2c_reply_pec=true;
		r=i2c_smbus_xfer(adapter,0x50,I2C_CLIENT_PEC,I2C_SMBUS_READ,
			0x44,I2C_SMBUS_BYTE_DATA,&smbus);
		aux_check(r==0&&smbus.byte==0xa0,"validate SMBus PEC read response");
		t.i2c_bad_pec=true;
		r=i2c_smbus_xfer(adapter,0x50,I2C_CLIENT_PEC,I2C_SMBUS_READ,
			0x44,I2C_SMBUS_BYTE_DATA,&smbus);
		aux_check(r==EBADMSG,"reject invalid SMBus PEC response");
		t.i2c_reply_pec=t.i2c_bad_pec=false;
		r=i2c_smbus_xfer(adapter,0x50,0,I2C_SMBUS_READ,0x44,
			I2C_SMBUS_BLOCK_DATA,&smbus);
		aux_check(r==ENOTSUP,"do not advertise unsupported SMBus block read");
		snprintf(path,sizeof(path),"/dev/i2c-%d",adapter->nr);
		r=file_open(NULL,&held,path,FILE_READ);
		aux_check(r==0&&held!=NULL,"hold an I2C character-device reference");
	}
	virtio_unregister_device(&t.vdev);
	aux_check(!t.queue_ready&&t.vdev.driver_data==NULL&&
		(!held||!adapter->registered),"remove VirtIO I2C with an open descriptor");
	if(held){
		done=-1;
		r=i2c_transfer(adapter,msgs,ARRAYLEN(msgs),&done);
		aux_check(r==ENODEV&&done==0&&
			file_open(NULL,&missing,path,FILE_READ)==ENOENT,
			"reject I2C access after transport removal");
		if(missing)file_unref(missing);
		file_unref(held);
	}
}

static void aux_test_spi(void){
	struct aux_test_transport t;
	test_spi_config*config;
	spi_controller*controller;
	spi_device*spi=NULL;
	spi_board_info info={0};
	uint8_t tx[4]={0x9f,0x01,0x02,0x03},rx[4]={0};
	spi_transfer transfer={
		.tx_buf=tx,.rx_buf=rx,.len=sizeof(tx),.speed_hz=1000000,
		.bits_per_word=8,.tx_nbits=SPI_NBITS_SINGLE,.rx_nbits=SPI_NBITS_SINGLE,
		.cs_change=true,
	};
	int r;
	aux_init(&t,AUX_TEST_SPI,TEST_VIRTIO_ID_SPI,"virtio-spi-test");
	config=(test_spi_config*)t.config;
	config->cs_max_number=2;
	config->cs_change_supported=1;
	config->bits_per_word_mask=virtio_cpu_to_le32(SPI_BPW_MASK(8));
	config->mode_func_supported=virtio_cpu_to_le32(TEST_SPI_CPHA_0|
		TEST_SPI_CPHA_1|TEST_SPI_CPOL_0|TEST_SPI_CPOL_1|
		TEST_SPI_CS_HIGH|TEST_SPI_LSB_FIRST|TEST_SPI_LOOP);
	config->max_freq_hz=virtio_cpu_to_le32(12000000);
	t.config_size=sizeof(*config);
	r=virtio_register_device(&t.vdev);
	aux_check(r==0&&t.vdev.driver!=NULL,"bind synthetic VirtIO SPI device");
	controller=virtio_spi_get_controller(&t.vdev);
	aux_check(controller&&controller->registered,"publish VirtIO SPI controller");
	if(controller){
		strlcpy(info.modalias,"virtio-spi-loop",sizeof(info.modalias));
		info.max_speed_hz=4000000;
		info.chip_select=1;
		info.mode=SPI_MODE_3|SPI_CS_HIGH;
		info.bits_per_word=8;
		spi=spi_new_device(controller,&info);
		aux_check(spi!=NULL,"register SPI device on synthetic controller");
	}
	if(spi){
		r=spi_sync_transfer(spi,&transfer,1);
		aux_check(r==0&&!t.backend_error,"complete VirtIO SPI transfer");
		aux_check(memcmp(tx,rx,sizeof(tx))==0,"complete SPI full-duplex payload");
		aux_check(t.requests==1&&t.spi_header.chip_select_id==1&&
			t.spi_header.bits_per_word==8&&t.spi_header.cs_change==1,
			"encode SPI transfer attributes");
		aux_check(virtio_le32_to_cpu(t.spi_header.freq)==1000000&&
			(virtio_le32_to_cpu(t.spi_header.mode)&(SPI_CPHA|SPI_CPOL|SPI_CS_HIGH))==
			(SPI_CPHA|SPI_CPOL|SPI_CS_HIGH),"encode SPI speed and mode");
		spi_unregister_device(spi);
	}
	virtio_unregister_device(&t.vdev);
	aux_check(!t.queue_ready,"remove VirtIO SPI queue");
}

static void aux_test_gpio(void){
	struct aux_test_transport t;
	test_gpio_config*config;
	gpio_chip*chip;
	gpio_desc*desc=NULL;
	int r;
	aux_init(&t,AUX_TEST_GPIO,TEST_VIRTIO_ID_GPIO,"virtio-gpio-test");
	config=(test_gpio_config*)t.config;
	config->ngpio=virtio_cpu_to_le16(ARRAYLEN(t.gpio_value));
	t.config_size=sizeof(*config);
	r=virtio_register_device(&t.vdev);
	aux_check(r==0&&t.vdev.driver!=NULL,"bind synthetic VirtIO GPIO device");
	chip=gpiochip_find_by_device(&t.dev);
	aux_check(chip&&chip->registered&&chip->ngpio==ARRAYLEN(t.gpio_value),
		"publish VirtIO GPIO chip");
	if(chip){
		desc=gpio_to_desc(chip,1,GPIO_ACTIVE_HIGH);
		aux_check(desc&&gpiod_request(desc,"virtio-gpio-test")==0,
			"request VirtIO GPIO line");
	}
	if(desc){
		aux_check(gpiod_direction_output(desc,true)==0&&t.gpio_value[1]==1&&
			t.gpio_direction[1]==TEST_GPIO_DIR_OUT,"drive VirtIO GPIO output");
		aux_check(gpiod_get_value(desc)==1,"read VirtIO GPIO value");
		aux_check(gpiod_get_direction(desc)==GPIO_DIRECTION_OUTPUT,
			"read VirtIO GPIO output direction");
		aux_check(gpiod_direction_input(desc)==0&&
			t.gpio_direction[1]==TEST_GPIO_DIR_IN,"switch VirtIO GPIO to input");
		gpiod_put(desc);
		aux_check(t.gpio_direction[1]==TEST_GPIO_DIR_NONE,
			"release VirtIO GPIO line");
	}
	aux_check(t.requests>=6&&!t.backend_error,"complete VirtIO GPIO requests");
	virtio_unregister_device(&t.vdev);
	aux_check(!t.queue_ready,"remove VirtIO GPIO queue");
}

int virtio_aux_selftest(void){
	aux_passed=aux_failed=0;
	log_info("=== VirtIO auxiliary self test start ===");
	aux_test_i2c();
	aux_test_spi();
	aux_test_gpio();
	log_info("=== VirtIO auxiliary self test done: %zu passed, %zu failed ===",
		aux_passed,aux_failed);
	return aux_failed?EIO:0;
}

#ifdef VIRTIO_AUX_SELFTEST_AUTORUN
static void virtio_aux_selftest_autorun(void){
	int r=virtio_aux_selftest();
	if(r)log_error("FAIL: VirtIO auxiliary self test: %s",strerror(r));
	else log_info("VirtIO auxiliary self test passed");
}

KERNEL_CONSTRUCTOR(virtio_aux_selftest_autorun);
#endif
