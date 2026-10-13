#define TAG "spinand"
#include "spinand-private.h"
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>

static int spinand_probe(spi_device*spi,const spi_device_id*id_entry){
	spinand_data*d;
	const spinand_chip*chip=NULL;
	uint8_t id[6];
	uint64_t size;
	size_t cache_size;
	int formatted,r;
	(void)id_entry;
	if(unlikely(!spi||spi->data))RET(EINVAL);
	d=zalloc(sizeof(*d));
	if(unlikely(!d))RET(ENOMEM);
	d->spi=spi;
	d->selected_target=UINT8_MAX;
	mutex_init(&d->lock,"spinand");
	if((r=spinand_reset(d)))goto fail;
	for(uint8_t method=SPINAND_ID_OPCODE;method<=SPINAND_ID_OPCODE_DUMMY;method++){
		memset(id,0xff,sizeof(id));
		if((r=spinand_read_id(d,method,id)))goto fail;
		if((chip=spinand_match_id(id,method)))break;
	}
	if(!chip){
		r=ENODEV;
		goto fail;
	}
	d->chip=chip;
	if(unlikely(!chip->targets||chip->targets>SPINAND_MAX_TARGETS)){
		r=EOVERFLOW;
		goto fail;
	}
	cache_size=(size_t)chip->page_size+chip->oob_size;
	d->cache=malloc(cache_size);
	if(unlikely(!d->cache)){
		r=ENOMEM;
		goto fail;
	}
	for(unsigned target=0;target<chip->targets;target++)
		if((r=spinand_init_target(d,target)))goto fail;
	if((r=spinand_select_target(d,0)))goto fail;
	size=(uint64_t)chip->page_size*chip->pages_per_block*chip->blocks_per_lun*chip->luns_per_target*chip->targets;
	formatted=snprintf(d->name,sizeof(d->name),"spinand-%d.%u",spi->controller->bus_num,spi->chip_select);
	if(formatted<=0){
		r=EINVAL;
		goto fail;
	}
	d->mtd=(mtd_info){
		.name=d->name,
		.type=MTD_NANDFLASH,
		.flags=spinand_has_property(d,"read-only")?0:MTD_WRITEABLE,
		.size=size,
		.erasesize=(uint32_t)chip->page_size*chip->pages_per_block,
		.writesize=chip->page_size,
		.oobsize=chip->oob_size,
		/* The local MTD API has no portable manufacturer OOB layout. */
		.oobavail=0,
		.ecc_strength=chip->ecc_strength,
		.ecc_step_size=chip->ecc_step_size,
		.dev=spi->controller->dev,
		.priv=d,
		._read=spinand_mtd_read,
		._write=spinand_mtd_write,
		._erase=spinand_mtd_erase,
		._read_oob=spinand_mtd_read_oob,
		._write_oob=spinand_mtd_write_oob,
		._block_isbad=spinand_mtd_block_isbad,
		._block_markbad=spinand_mtd_block_markbad,
	};
	spi->data=d;
	if((r=mtd_register(&d->mtd)))goto fail_bound;
	if((r=mtd_parse_fixed_partitions(&d->mtd,&spi->of_node))){
		int cleanup=mtd_del_partitions(&d->mtd);
		if(!cleanup)cleanup=mtd_unregister(&d->mtd);
		if(cleanup){
			log_warn("keep failed %s state because MTD rollback failed: %s",d->name,strerror(cleanup));
			/* Keep the SPI backing object alive for its remove callback. */
			return 0;
		}
		goto fail_bound;
	}
	log_info(
		"%s SPI NAND at SPI %d.%u: %"FMT_H64" bytes, page %u, erase %u",
		chip->model,spi->controller->bus_num,spi->chip_select,size,chip->page_size,d->mtd.erasesize
	);
	return 0;
fail_bound:
	spi->data=NULL;
fail:
	{
		int restore=spinand_restore_targets(d);
		if(restore){
			/* The remove path retains ownership and can retry state restoration. */
			d->mtd_detached=true;
			spi->data=d;
			log_warn("keep detached SPI NAND binding after restore failure: %s",strerror(restore));
			return 0;
		}
	}
	free(d->cache);
	free(d);
	return r;
}

static int spinand_remove(spi_device*spi){
	spinand_data*d;
	int r;
	if(!spi||(d=spi->data)==NULL)return 0;
	if(!d->mtd_detached){
		r=mtd_del_partitions(&d->mtd);
		if(!r)r=mtd_unregister(&d->mtd);
		if(r){
			log_warn("keep %s bound because MTD teardown failed: %s",d->name,strerror(r));
			return r;
		}
		d->mtd_detached=true;
	}
	r=spinand_restore_targets(d);
	if(r){
		log_warn("keep detached %s binding after restore failure: %s",d->name[0]?d->name:"SPI NAND",strerror(r));
		return r;
	}
	spi->data=NULL;
	d->removed=true;
	d->spi=NULL;
	free(d->cache);
	free(d);
	return 0;
}

static const spi_device_id spinand_ids[]={{.name="spi-nand"},{.name="spinand"},{}};
static const of_match spinand_of_matches[]={{.compatible="spi-nand"},{}};

static spi_driver spinand_driver={
	.name="spinand",
	.id_table=spinand_ids,
	.of_match_table=spinand_of_matches,
	.probe=spinand_probe,
	.remove=spinand_remove,
};

static void spinand_init(void){
	int r=spi_register_driver(&spinand_driver);
	if(r&&r!=EEXIST)log_warn("failed to register SPI NAND driver: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(spinand_init);
