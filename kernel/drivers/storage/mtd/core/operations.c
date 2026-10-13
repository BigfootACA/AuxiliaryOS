/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include "mtd-core.h"

static bool mtd_range_valid(mtd_info*mtd,uint64_t off,uint64_t len){
	return mtd&&off<=mtd->size&&len<=mtd->size-off;
}

int mtd_read(mtd_info*mtd,uint64_t from,size_t len,size_t*retlen,void*buf){
	int r;
	if(retlen)*retlen=0;
	if(unlikely(!mtd||!retlen||(!buf&&len)))RET(EINVAL);
	if(unlikely(!mtd->_read))RET(ENOTSUP);
	if(unlikely(!mtd_range_valid(mtd,from,len)))RET(EINVAL);
	CHKRET(mtd_get_live(mtd));
	r=mtd->_read(mtd,from,len,retlen,buf);
	mtd_put_live(mtd);
	return r;
}

int mtd_write(mtd_info*mtd,uint64_t to,size_t len,size_t*retlen,const void*buf){
	int r;
	if(retlen)*retlen=0;
	if(unlikely(!mtd||!retlen||(!buf&&len)))RET(EINVAL);
	if(unlikely(!(mtd->flags&MTD_WRITEABLE)))RET(EROFS);
	if(unlikely(!mtd->_write))RET(ENOTSUP);
	if(unlikely(!mtd_range_valid(mtd,to,len)))RET(EINVAL);
	CHKRET(mtd_get_live(mtd));
	r=mtd->_write(mtd,to,len,retlen,buf);
	mtd_put_live(mtd);
	return r;
}

int mtd_erase(mtd_info*mtd,uint64_t addr,uint64_t len){
	mtd_erase_info erase={.addr=addr,.len=len};
	int r;
	if(unlikely(!mtd))RET(EINVAL);
	if(unlikely(!(mtd->flags&MTD_WRITEABLE)))RET(EROFS);
	if(unlikely(!mtd->_erase))RET(ENOTSUP);
	if(unlikely(!mtd_range_valid(mtd,addr,len)))RET(EINVAL);
	if(unlikely(!mtd->erasesize||addr%mtd->erasesize||len%mtd->erasesize))RET(EINVAL);
	CHKRET(mtd_get_live(mtd));
	r=mtd->_erase(mtd,&erase);
	mtd_put_live(mtd);
	return r;
}

int mtd_read_oob(
	mtd_info*mtd,uint64_t from,uint32_t ooboffs,size_t len,size_t*retlen,void*buf
){
	int r;
	if(retlen)*retlen=0;
	if(unlikely(!mtd||!retlen||(!buf&&len)))RET(EINVAL);
	if(unlikely(!mtd->_read_oob))RET(ENOTSUP);
	if(unlikely(from>=mtd->size||ooboffs>mtd->oobsize||len>mtd->oobsize-ooboffs))RET(EINVAL);
	CHKRET(mtd_get_live(mtd));
	r=mtd->_read_oob(mtd,from,ooboffs,len,retlen,buf);
	mtd_put_live(mtd);
	return r;
}

int mtd_write_oob(
	mtd_info*mtd,uint64_t to,uint32_t ooboffs,size_t len,size_t*retlen,const void*buf
){
	int r;
	if(retlen)*retlen=0;
	if(unlikely(!mtd||!retlen||(!buf&&len)))RET(EINVAL);
	if(unlikely(!(mtd->flags&MTD_WRITEABLE)))RET(EROFS);
	if(unlikely(!mtd->_write_oob))RET(ENOTSUP);
	if(unlikely(to>=mtd->size||ooboffs>mtd->oobsize||len>mtd->oobsize-ooboffs))RET(EINVAL);
	CHKRET(mtd_get_live(mtd));
	r=mtd->_write_oob(mtd,to,ooboffs,len,retlen,buf);
	mtd_put_live(mtd);
	return r;
}

int mtd_block_isbad(mtd_info*mtd,uint64_t offset){
	int r;
	if(unlikely(!mtd||offset>=mtd->size))RET(EINVAL);
	if(!mtd->_block_isbad)return 0;
	CHKRET(mtd_get_live(mtd));
	r=mtd->_block_isbad(mtd,offset);
	mtd_put_live(mtd);
	return r;
}

int mtd_block_markbad(mtd_info*mtd,uint64_t offset){
	int r;
	if(unlikely(!mtd||offset>=mtd->size))RET(EINVAL);
	if(unlikely(!(mtd->flags&MTD_WRITEABLE)))RET(EROFS);
	if(unlikely(!mtd->_block_markbad))RET(ENOTSUP);
	CHKRET(mtd_get_live(mtd));
	r=mtd->_block_markbad(mtd,offset);
	mtd_put_live(mtd);
	return r;
}
