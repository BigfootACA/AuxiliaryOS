#include "spinand-private.h"
#include<errno.h>
#include<string.h>

int spinand_mtd_read(mtd_info*mtd,uint64_t from,size_t len,size_t*retlen,void*buf){
	spinand_data*d=mtd->priv;
	uint8_t*out=buf,status;
	size_t chunk;
	unsigned corrected;
	int r=0,ecc,final=0;
	*retlen=0;
	if(!len)return 0;
	if(unlikely(!d||d->removed||!d->spi))RET(ENODEV);
	CHKRET(mutex_lock(&d->lock));
	while(len){
		chunk=MIN(len,(size_t)(d->chip->page_size-from%d->chip->page_size));
		r=spinand_read_page_cache(d,from/d->chip->page_size,(uint32_t)(from%d->chip->page_size),out,chunk,false,&status);
		if(r)break;
		ecc=spinand_ecc_result(d,status,&corrected);
		if(ecc==EBADMSG){
			d->mtd.ecc_failed++;
			final=EBADMSG;
		}else if(ecc==EUCLEAN){
			d->mtd.ecc_corrected+=corrected;
			if(final!=EBADMSG)final=EUCLEAN;
		}else if(ecc){
			r=ecc;
			break;
		}
		from+=chunk;
		out+=chunk;
		len-=chunk;
		*retlen+=chunk;
	}
	mutex_unlock(&d->lock);
	return r?:final;
}

int spinand_mtd_write(mtd_info*mtd,uint64_t to,size_t len,size_t*retlen,const void*buf){
	spinand_data*d=mtd->priv;
	const uint8_t*in=buf;
	size_t cache_size,chunk;
	int r=0;
	*retlen=0;
	if(!len)return 0;
	if(unlikely(!d||d->removed||!d->spi))RET(ENODEV);
	/* On-die ECC makes a second partial program of the same page unsafe. */
	if(unlikely(to%d->chip->page_size||len%d->chip->page_size))RET(EINVAL);
	cache_size=(size_t)d->chip->page_size+d->chip->oob_size;
	CHKRET(mutex_lock(&d->lock));
	while(len){
		uint32_t offset=(uint32_t)(to%d->chip->page_size);
		chunk=MIN(len,(size_t)(d->chip->page_size-offset));
		memset(d->cache,0xff,cache_size);
		memcpy(d->cache+offset,in,chunk);
		r=spinand_program_page(d,to/d->chip->page_size,d->cache,cache_size,false,NULL);
		if(r)break;
		to+=chunk;
		in+=chunk;
		len-=chunk;
		*retlen+=chunk;
	}
	mutex_unlock(&d->lock);
	return r;
}

static int spinand_block_isbad_locked(spinand_data*d,uint64_t offset,bool*bad){
	uint8_t marker[2];
	uint64_t page=(offset/d->mtd.erasesize)*d->chip->pages_per_block;
	int r;
	if(unlikely(!bad))RET(EINVAL);
	*bad=false;
	for(unsigned i=0;i<2;i++){
		r=spinand_read_page_cache(d,page+i,d->chip->page_size,marker,sizeof(marker),true,NULL);
		if(r==ENOTSUP)r=spinand_read_page_cache(d,page+i,d->chip->page_size,marker,sizeof(marker),false,NULL);
		if(r)return r;
		if(marker[0]!=0xff||marker[1]!=0xff){
			*bad=true;
			break;
		}
	}
	return 0;
}

int spinand_mtd_block_isbad(mtd_info*mtd,uint64_t offset){
	spinand_data*d=mtd->priv;
	bool bad;
	int r;
	if(unlikely(!d||d->removed||!d->spi))RET(ENODEV);
	CHKRET(mutex_lock(&d->lock));
	r=spinand_block_isbad_locked(d,offset,&bad);
	mutex_unlock(&d->lock);
	return r?:bad;
}

int spinand_mtd_block_markbad(mtd_info*mtd,uint64_t offset){
	spinand_data*d=mtd->priv;
	uint64_t page;
	size_t cache_size;
	bool bad;
	int r;
	if(unlikely(!d||d->removed||!d->spi))RET(ENODEV);
	CHKRET(mutex_lock(&d->lock));
	r=spinand_block_isbad_locked(d,offset,&bad);
	if(r)goto out;
	if(bad)goto out;
	page=(offset/d->mtd.erasesize)*d->chip->pages_per_block;
	cache_size=(size_t)d->chip->page_size+d->chip->oob_size;
	memset(d->cache,0xff,cache_size);
	d->cache[d->chip->page_size]=0;
	d->cache[d->chip->page_size+1]=0;
	for(unsigned i=0;i<2;i++){
		r=spinand_program_page(d,page+i,d->cache,cache_size,true,NULL);
		if(r==ENOTSUP)r=spinand_program_page(d,page+i,d->cache,cache_size,false,NULL);
		if(r)break;
	}
	if(!r)d->mtd.badblocks++;
out:
	mutex_unlock(&d->lock);
	return r;
}

int spinand_mtd_read_oob(mtd_info*mtd,uint64_t from,uint32_t ooboffs,size_t len,size_t*retlen,void*buf){
	spinand_data*d=mtd->priv;
	int r;
	*retlen=0;
	if(unlikely(!d||d->removed||!d->spi))RET(ENODEV);
	if(unlikely(from%d->chip->page_size))RET(EINVAL);
	if(!len)return 0;
	CHKRET(mutex_lock(&d->lock));
	r=spinand_read_page_cache(d,from/d->chip->page_size,d->chip->page_size+ooboffs,buf,len,true,NULL);
	if(!r)*retlen=len;
	mutex_unlock(&d->lock);
	return r;
}

int spinand_mtd_write_oob(mtd_info*mtd,uint64_t to,uint32_t ooboffs,size_t len,size_t*retlen,const void*buf){
	spinand_data*d=mtd->priv;
	size_t cache_size;
	int r;
	*retlen=0;
	if(unlikely(!d||d->removed||!d->spi))RET(ENODEV);
	if(unlikely(to%d->chip->page_size))RET(EINVAL);
	if(!len)return 0;
	cache_size=(size_t)d->chip->page_size+d->chip->oob_size;
	CHKRET(mutex_lock(&d->lock));
	memset(d->cache,0xff,cache_size);
	memcpy(d->cache+d->chip->page_size+ooboffs,buf,len);
	r=spinand_program_page(d,to/d->chip->page_size,d->cache,cache_size,true,NULL);
	if(!r)*retlen=len;
	mutex_unlock(&d->lock);
	return r;
}

int spinand_mtd_erase(mtd_info*mtd,mtd_erase_info*erase){
	spinand_data*d=mtd->priv;
	uint64_t address,end,page;
	uint32_t row;
	uint8_t status;
	bool bad;
	int r=0;
	if(unlikely(!d||d->removed||!d->spi||!erase||erase->addr>UINT64_MAX-erase->len))RET(EINVAL);
	end=erase->addr+erase->len;
	CHKRET(mutex_lock(&d->lock));
	for(address=erase->addr;address<end;address+=mtd->erasesize){
		r=spinand_block_isbad_locked(d,address,&bad);
		if(r)break;
		if(bad){
			r=EIO;
			break;
		}
		page=address/d->chip->page_size;
		r=spinand_local_row(d,page,&row);
		if(!r)r=spinand_write_enable(d);
		if(!r)r=spinand_exec(d,SPINAND_CMD_BLOCK_ERASE,3,row,0,SPI_MEM_NO_DATA,NULL,0);
		if(!r)r=spinand_wait_ready(d,SPINAND_ERASE_TIMEOUT_MS,&status);
		(void)spinand_write_disable(d);
		if(r)break;
		if(status&SPINAND_STATUS_ERASE_FAIL){
			r=EIO;
			break;
		}
	}
	mutex_unlock(&d->lock);
	return r;
}
