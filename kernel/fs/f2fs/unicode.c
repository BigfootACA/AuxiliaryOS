/* SPDX-License-Identifier: GPL-2.0-only */
#include "utf8n.h"
#include <errno.h>
#include <string.h>

#define UNICODE_AGE(major,minor,revision) \
	(((unsigned int)(major)<<16)|((unsigned int)(minor)<<8)|(revision))

static const struct utf8data*find_table_version(const struct utf8data*table,
	size_t count,unsigned int version){
	if(!table||!count)return NULL;
	for(size_t i=count;i;i--)
		if(version>=table[i-1].maxage)return &table[i-1];
	return NULL;
}

int fs_unicode_map_init(fs_unicode_map*map,unsigned int version){
	fs_unicode_map prepared={.version=version,.tables=&utf8_data_table};
	if(!map)return EINVAL;
	if(!utf8version_is_supported(&prepared,version))return ENOTSUP;
	prepared.ntab[UTF8_NFDI]=find_table_version(utf8_data_table.utf8nfdidata,
		utf8_data_table.utf8nfdidata_size,version);
	prepared.ntab[UTF8_NFDICF]=find_table_version(utf8_data_table.utf8nfdicfdata,
		utf8_data_table.utf8nfdicfdata_size,version);
	if(!prepared.ntab[UTF8_NFDI]||!prepared.ntab[UTF8_NFDICF])return ENOTSUP;
	*map=prepared;
	return 0;
}

int fs_unicode_validate(const fs_unicode_map*map,const char*name,size_t length){
	if(!map||(!name&&length))return EINVAL;
	return utf8nlen(map,UTF8_NFDI,name,length)<0?EILSEQ:0;
}

int fs_unicode_casefold(const fs_unicode_map*map,const char*name,size_t length,
	uint8_t*output,size_t capacity,size_t*used){
	struct utf8cursor cursor;
	size_t count=0;
	int r;
	if(!map||(!name&&length)||(!output&&capacity)||!used)return EINVAL;
	if((r=utf8ncursor(&cursor,map,UTF8_NFDICF,name,length)))return EILSEQ;
	while(count<capacity){
		int byte=utf8byte(&cursor);
		if(byte<0)return EILSEQ;
		if(!byte){*used=count;return 0;}
		output[count++]=(uint8_t)byte;
	}
	return ENAMETOOLONG;
}
