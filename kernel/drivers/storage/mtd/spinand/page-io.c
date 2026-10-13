#include "spinand-private.h"
#include<errno.h>

static uint64_t spinand_pages_per_target(spinand_data*d){
	return (uint64_t)d->chip->pages_per_block*d->chip->blocks_per_lun*d->chip->luns_per_target;
}

int spinand_local_row(spinand_data*d,uint64_t absolute_page,uint32_t*row){
	uint64_t pages=spinand_pages_per_target(d);
	unsigned target;
	if(unlikely(!pages||!row))RET(EINVAL);
	target=(unsigned)(absolute_page/pages);
	if(unlikely(target>=d->chip->targets))RET(EINVAL);
	CHKRET(spinand_select_target(d,target));
	absolute_page%=pages;
	if(unlikely(absolute_page>0xffffff))RET(EOVERFLOW);
	*row=(uint32_t)absolute_page;
	return 0;
}

static uint32_t spinand_cache_column(spinand_data*d,uint32_t row,uint32_t column,bool write){
	uint32_t plane;
	if(d->chip->planes_per_lun<2)return column;
	plane=(row/d->chip->pages_per_block)%d->chip->planes_per_lun;
	if((write&&(d->chip->flags&SPINAND_F_PROG_PLANE))||(!write&&(d->chip->flags&SPINAND_F_READ_PLANE)))
		column|=plane*((uint32_t)d->chip->page_size*2U);
	return column;
}

static int spinand_set_ecc(spinand_data*d,bool enable,uint8_t*old_cfg){
	uint8_t cfg,next;
	CHKRET(spinand_get_feature(d,SPINAND_REG_CFG,&cfg));
	if(old_cfg)*old_cfg=cfg;
	next=enable?cfg|SPINAND_CFG_ECC_ENABLE:cfg&~SPINAND_CFG_ECC_ENABLE;
	if(next==cfg)return 0;
	return spinand_set_feature(d,SPINAND_REG_CFG,next);
}

int spinand_read_page_cache(spinand_data*d,uint64_t page,uint32_t column,void*buf,size_t length,bool raw,uint8_t*status){
	uint8_t cfg=0,st=0;
	uint8_t address_width,dummy_bytes;
	uint32_t row;
	int r,restore=0;
	CHKRET(spinand_local_row(d,page,&row));
	if(raw&&(d->chip->flags&SPINAND_F_NO_RAW))return ENOTSUP;
	if(raw&&unlikely((r=spinand_set_ecc(d,false,&cfg))!=0))return r;
	r=spinand_exec(d,SPINAND_CMD_PAGE_READ,3,row,0,SPI_MEM_NO_DATA,NULL,0);
	if(!r)r=spinand_wait_ready(d,SPINAND_READ_TIMEOUT_MS,&st);
	if(!r){
		column=spinand_cache_column(d,row,column,false);
		address_width=d->chip->flags&SPINAND_F_CACHE_ADDR3?3:2;
		dummy_bytes=d->chip->flags&SPINAND_F_CACHE_ADDR3?0:1;
		r=spinand_exec(d,SPINAND_CMD_READ_CACHE,address_width,column,dummy_bytes,SPI_MEM_DATA_IN,buf,length);
	}
	if(raw)restore=spinand_set_feature(d,SPINAND_REG_CFG,cfg);
	if(!r&&restore)r=restore;
	if(status)*status=st;
	return r;
}

int spinand_program_page(spinand_data*d,uint64_t page,const void*buf,size_t length,bool raw,uint8_t*status){
	uint8_t cfg=0,st=0;
	uint32_t row,column=0;
	int r,restore=0;
	CHKRET(spinand_local_row(d,page,&row));
	if(raw&&(d->chip->flags&SPINAND_F_NO_RAW))return ENOTSUP;
	if(raw&&unlikely((r=spinand_set_ecc(d,false,&cfg))!=0))return r;
	column=spinand_cache_column(d,row,column,true);
	r=spinand_write_enable(d);
	/* A complete page plus OOB image starts with a fresh cache load. */
	if(!r)r=spinand_exec(d,SPINAND_CMD_PROGRAM_LOAD,2,column,0,SPI_MEM_DATA_OUT,(void*)buf,length);
	if(!r)r=spinand_exec(d,SPINAND_CMD_PROGRAM_EXEC,3,row,0,SPI_MEM_NO_DATA,NULL,0);
	if(!r)r=spinand_wait_ready(d,SPINAND_PROGRAM_TIMEOUT_MS,&st);
	if(!r&&(st&SPINAND_STATUS_PROG_FAIL))r=EIO;
	(void)spinand_write_disable(d);
	if(raw)restore=spinand_set_feature(d,SPINAND_REG_CFG,cfg);
	if(!r&&restore)r=restore;
	if(status)*status=st;
	return r;
}

int spinand_ecc_result(spinand_data*d,uint8_t status,unsigned*corrected){
	unsigned code,count=0;
	if(unlikely(!corrected))RET(EINVAL);
	*corrected=0;
	switch(d->chip->ecc_scheme){
		case SPINAND_ECC_STATUS3_CORRECTED:
			code=(status>>4)&3U;
			if(code==2)return EBADMSG;
			if(code==1||code==3)count=d->chip->ecc_strength;
			break;
		case SPINAND_ECC_MASK7_BAD2:
			code=(status>>4)&7U;
			if(code==2)return EBADMSG;
			if(code==1)count=3;
			else if(code==3)count=6;
			else if(code==5)count=8;
			else if(code)return EINVAL;
			break;
		case SPINAND_ECC_MASK7_BAD7:
			code=(status>>4)&7U;
			if(code==7)return EBADMSG;
			if(code==1)count=3;
			else if(code)count=code+2;
			break;
		case SPINAND_ECC_SKYHIGH:
			code=(status>>4)&3U;
			if(code==3)return EBADMSG;
			if(code==1)count=2;
			else if(code==2)count=6;
			break;
		case SPINAND_ECC_FORESEE_SQA:
			code=(status>>4)&3U;
			if(code>1)return EBADMSG;
			if(code)count=d->chip->ecc_strength;
			break;
		case SPINAND_ECC_XTX_A:
			code=status&0x3cU;
			if(code==0x20)return EBADMSG;
			if(code==0x30)count=8;
			else if(code&&code<0x20)count=code>>2;
			else if(code)return EINVAL;
			break;
		case SPINAND_ECC_STANDARD:
		default:
			code=(status>>4)&3U;
			if(code==2)return EBADMSG;
			if(code==1)count=d->chip->ecc_strength;
			else if(code)return EINVAL;
			break;
	}
	*corrected=count;
	return count?EUCLEAN:0;
}
