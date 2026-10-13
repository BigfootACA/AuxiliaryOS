#define TAG "spi-nor"
#include"spi-nor.h"

static int snor_probe(spi_device*spi,const spi_device_id*id){
	uint32_t bfpt[20]={0};
	const snor_part*part=NULL;
	w25q_data*data;
	fdt tree;
	size_t bfpt_count=0;
	size_t id_len=3;
	uint8_t status;
	int r;
	int sfdp_r;
	if(unlikely(!spi||spi->data))RET(EINVAL);
	data=zalloc(sizeof(*data));
	if(unlikely(!data))RET(ENOMEM);
	data->spi=spi;
	data->page_size=SNOR_DEFAULT_PAGE_SIZE;
	data->address_width=3;
	data->addr_mode=SNOR_ADDR_3B;
	data->dev=(device){
		.id="spi-nor",
		.parent=spi->controller->dev,
		.of=spi->of_node,
		.status=DEVICE_STARTED,
	};
	tree=of_node_get_fdt(&spi->of_node);
	data->read_only=tree&&fdt_getprop(tree,spi->of_node.node,"read-only",NULL);
	if(
		snprintf(data->name,sizeof(data->name),"spi-nor-%d.%u",spi->controller->bus_num,spi->chip_select)<=0
	){
		r=EINVAL;
		goto fail;
	}
	mutex_init(&data->lock,data->name);
	if((r=snor_get_optional_resources(data))!=0)goto fail;
	if(spi->of_match&&spi->of_match->data)part=spi->of_match->data;
	else if(id&&id->driver_data)part=(const snor_part*)id->driver_data;
	if(!part){
		if(snor_uses_mem_ops(spi))r=snor_mem_exec(
			data,SNOR_OP_RDID,0,0,0,0,SPI_MEM_DATA_IN,data->id,&id_len,SPI_NBITS_SINGLE,false
		);
		else r=spi_write_then_read(spi,(uint8_t[]){SNOR_OP_RDID},1,data->id,id_len);
		if(r)goto fail_hw;
		data->id_len=(uint8_t)id_len;
		if(snor_has_long_id_prefix(data->id,id_len)){
			uint8_t short_id[3];
			size_t long_len=SNOR_MAX_ID_LEN;
			memcpy(short_id,data->id,sizeof(short_id));
			if(snor_uses_mem_ops(spi))r=snor_mem_exec(
				data,SNOR_OP_RDID,0,0,0,0,SPI_MEM_DATA_IN,data->id,&long_len,SPI_NBITS_SINGLE,false
			);
			else r=spi_write_then_read(
				spi,(uint8_t[]){SNOR_OP_RDID},1,data->id,long_len
			);
			if(!r)data->id_len=(uint8_t)long_len;
			else memcpy(data->id,short_id,sizeof(short_id)),r=0;
		}
		part=snor_find_part(data->id,data->id_len);
	}
	snor_apply_part(data,part);
	sfdp_r=snor_parse_sfdp(data,bfpt,&bfpt_count);
	if(sfdp_r&&!part){
		r=sfdp_r;
		goto fail_hw;
	}
	if(sfdp_r){
		data->size=0;
		data->page_size=SNOR_DEFAULT_PAGE_SIZE;
		data->part_flags=0;
		data->qer=SNOR_QER_NONE;
		data->no_erase=false;
		data->address_width=3;
		data->addr_mode=SNOR_ADDR_3B;
		data->erase_count=0;
		data->sfdp_valid=false;
		data->sfdp_major=0;
		data->sfdp_minor=0;
		data->dedicated_quad_program=false;
		memzero(data->erase_types,sizeof(data->erase_types));
		snor_apply_part(data,part);
	}
	if(!data->size||!data->page_size||data->page_size>SNOR_MAX_PAGE_SIZE){
		r=EINVAL;
		goto fail_hw;
	}
	snor_apply_fixups(data,bfpt,bfpt_count);
	snor_filter_erase_types(data);
	if(!data->no_erase&&!data->erase_count){
		r=EINVAL;
		goto fail_hw;
	}
	snor_sort_erase_types(data);
	if(data->size>SNOR_16M||data->addr_mode==SNOR_ADDR_4B_ALWAYS){
		data->address_width=4;
		if(data->addr_mode!=SNOR_ADDR_4B_OPCODES&&data->addr_mode!=SNOR_ADDR_4B_ALWAYS){
			if(snor_has_property(data,"broken-flash-reset"))
				log_warn(
					"%s: stateful 4-byte mode with broken flash reset",data->name
				);
			if((r=snor_set_4byte_mode(data,true))!=0)goto fail_hw;
			data->entered_4b=true;
		}
	}
	snor_select_protocols(data,bfpt,bfpt_count);
	if(data->read_width==SPI_NBITS_QUAD){
		r=snor_set_quad_enable(data,true,true);
		if(r){
			log_warn(
				"%s: quad enable failed, using single I/O: %s",data->name,strerror(r)
			);
			data->read_opcode=data->addr_mode==SNOR_ADDR_4B_OPCODES?
				SNOR_OP_READ_4B:SNOR_OP_READ;
			data->read_width=SPI_NBITS_SINGLE;
			data->read_dummy_cycles=0;
			data->program_opcode=data->addr_mode==SNOR_ADDR_4B_OPCODES?
				SNOR_OP_PP_4B:SNOR_OP_PP;
			data->program_width=SPI_NBITS_SINGLE;
			r=0;
		}
	}
	if(!snor_read_status(data,&status)&&status&SNOR_SR_BP_MASK&&!data->read_only)
		log_warn(
			"%s: flash block-protection bits are set (SR1=%02x)",data->name,status
		);
	data->mtd=(mtd_info){
		.name=data->name,
		.type=MTD_NORFLASH,
		.flags=(data->read_only?0:MTD_WRITEABLE|MTD_BIT_WRITEABLE)|
			(data->no_erase?MTD_NO_ERASE:0),
		.size=data->size,
		.erasesize=data->no_erase?1:data->erase_types[0].size,
		.writesize=1,
		.dev=&data->dev,
		.priv=data,
		._read=snor_mtd_read,
		._write=snor_mtd_write,
		._erase=snor_mtd_erase,
	};
	spi->data=data;
	if((r=mtd_register(&data->mtd))!=0)goto fail_bound;
	if(tree&&(r=mtd_parse_fixed_partitions(&data->mtd,&spi->of_node))!=0){
		int cleanup=mtd_del_partitions(&data->mtd);
		if(!cleanup)cleanup=mtd_unregister(&data->mtd);
		if(cleanup){
			log_warn(
				"keep failed %s state because MTD rollback failed: %s",data->name,strerror(cleanup)
			);
			return r;
		}
		goto fail_bound;
	}
	log_info(
		"%s at SPI %d.%u: JEDEC %02x%02x%02x, %"FMT_H64" bytes, %u-byte erase%s%s",
		part?part->name:"SFDP SPI NOR",spi->controller->bus_num,spi->chip_select,data->id[0],data->id[1],data->id[2],data->size,
		data->mtd.erasesize,data->sfdp_valid?", SFDP":"",data->read_only?", read-only":""
	);
	return 0;
fail_bound:
	spi->data=NULL;
fail_hw:
	snor_restore_hardware(data);
fail:
	snor_release_resources(data);
	free(data);
	return r;
}

static int snor_remove(spi_device*spi){
	w25q_data*data;
	int r;
	if(!spi||(data=spi->data)==NULL)return 0;
	r=mtd_del_partitions(&data->mtd);
	if(!r)r=mtd_unregister(&data->mtd);
	if(r){
		log_warn(
			"keep %s bound because MTD teardown failed: %s",data->name,strerror(r)
		);
		return r;
	}
	snor_restore_hardware(data);
	snor_release_resources(data);
	spi->data=NULL;
	data->removed=true;
	data->spi=NULL;
	free(data);
	return 0;
}

static const spi_device_id snor_ids[]={
	{.name="w25q"},{.name="spi-nor"},{.name="m25p80"},
	{.name="mr25h128",.driver_data=(uintptr_t)&mr25h128},
	{.name="mr25h256",.driver_data=(uintptr_t)&mr25h256},
	{.name="mr25h10",.driver_data=(uintptr_t)&mr25h10},
	{.name="mr25h40",.driver_data=(uintptr_t)&mr25h40},{}
};

#define MATCH(_compatible) {.compatible=(_compatible)}
#define MATCH_DATA(_compatible,_data) {.compatible=(_compatible),.data=(void*)(_data)}
static const of_match snor_of_matches[]={
	MATCH("jedec,spi-nor"),MATCH("m25p80"),MATCH("spansion,m25p80"),
	MATCH_DATA("everspin,mr25h128",&mr25h128),
	MATCH_DATA("everspin,mr25h256",&mr25h256),
	MATCH_DATA("everspin,mr25h10",&mr25h10),
	MATCH_DATA("everspin,mr25h40",&mr25h40),
	MATCH("atmel,at25df321a"),MATCH("atmel,at25df641"),
	MATCH("atmel,at26df081a"),MATCH("issi,is25lp016d"),
	MATCH("micron,mt25qu02g"),MATCH("mxicy,mx25r1635f"),
	MATCH("mxicy,mx25u6435f"),MATCH("mxicy,mx25v8035f"),
	MATCH("spansion,s25sl12801"),MATCH("spansion,s25fs512s"),
	MATCH("sst,sst25vf016b"),MATCH("sst,sst25vf032b"),
	MATCH("sst,sst25vf040b"),MATCH("microchip,sst25vf016b"),
	MATCH("microchip,sst25vf032b"),MATCH("microchip,sst25vf040b"),
	MATCH("sst,sst26wf016b"),MATCH("sst,sst25wf040b"),
	MATCH("sst,sst25wf080"),MATCH("winbond,w25x80"),
	MATCH("winbond,w25x32"),MATCH("winbond,w25q16"),
	MATCH("winbond,w25q32"),MATCH("winbond,w25q32w"),
	MATCH("winbond,w25q32dw"),MATCH("winbond,w25q64"),
	MATCH("winbond,w25q64dw"),MATCH("winbond,w25q80bl"),
	MATCH("winbond,w25q128"),MATCH("winbond,w25q128fw"),
	MATCH("winbond,w25q256"),MATCH("macronix,mx25l4005a"),
	MATCH("macronix,mx25l1606e"),MATCH("macronix,mx25l6405d"),
	MATCH("macronix,mx25l8005"),MATCH("macronix,mx25l12805d"),
	MATCH("macronix,mx25l25635e"),MATCH("macronix,mx25u4033"),
	MATCH("macronix,mx25u4035"),MATCH("mxicy,mx25l4005a"),
	MATCH("mxicy,mx25l1606e"),MATCH("mxicy,mx25l6405d"),
	MATCH("mxicy,mx25l8005"),MATCH("mxicy,mx25l12805d"),
	MATCH("mxicy,mx25l25635e"),MATCH("mxicy,mx25u4033"),
	MATCH("mxicy,mx25u4035"),MATCH("spansion,s25fl128s"),
	MATCH("spansion,s25fl256s1"),MATCH("spansion,s25fl512s"),
	MATCH("spansion,s25fl008k"),MATCH("spansion,s25fl064k"),
	MATCH("spansion,s25fl164k"),{}
};

spi_driver w25q_driver={
	.name="spi-nor",
	.id_table=snor_ids,
	.of_match_table=snor_of_matches,
	.probe=snor_probe,
	.remove=snor_remove,
};

int w25q_register_driver(void){
	if(w25q_driver.registered)return 0;
	return spi_register_driver(&w25q_driver);
}

int w25q_unregister_driver(void){
	if(!w25q_driver.registered)return 0;
	return spi_unregister_driver(&w25q_driver);
}

static void w25q_init(void){
	int r=w25q_register_driver();
	if(r&&r!=EEXIST)log_warn("failed to register SPI NOR driver: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(w25q_init);
