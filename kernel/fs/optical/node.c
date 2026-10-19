/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"optical.h"
#include<kernel/mm/page.h>

optical_node*optical_node_new(optical_super*super,uint64_t location){
	optical_node*node=zalloc(sizeof(*node));
	if(!node)return NULL;
	node->super=super;
	node->refs=1;
	node->location=location;
	node->ino=location+2;
	node->type=FILE_NORMAL;
	node->mode=S_IFREG|0444;
	mutex_init(&node->cache_lock,"optical-read-cache");
	return node;
}

optical_node*optical_node_get(optical_node*node){
	if(node)__atomic_add_fetch(&node->refs,1,__ATOMIC_RELAXED);
	return node;
}

void optical_node_put(optical_node*node){
	if(!node||__atomic_sub_fetch(&node->refs,1,__ATOMIC_ACQ_REL))return;
	if(node->release)node->release(node);
	free(node->extents);
	free(node->inline_data);
	free(node->link);
	mm_slab_free(node->read_cache);
	free(node);
}

int optical_node_extent(optical_node*node,uint64_t offset,uint64_t length,bool hole){
	if(!node)return EINVAL;
	if(!length)return 0;
	if(!hole&&(offset>node->super->bytes||length>node->super->bytes-offset))return EIO;
	if(node->size>UINT64_MAX-length||(!hole&&node->allocated>UINT64_MAX-length))return EOVERFLOW;
	if(node->extent_count==node->extent_capacity){
		size_t capacity=node->extent_capacity?node->extent_capacity*2:4;
		if(capacity<node->extent_capacity||capacity>SIZE_MAX/sizeof(*node->extents))return EOVERFLOW;
		optical_extent*extents=realloc(node->extents,capacity*sizeof(*extents));
		if(!extents)return ENOMEM;
		node->extents=extents;
		node->extent_capacity=capacity;
	}
	node->extents[node->extent_count++]=(optical_extent){offset,length,hole};
	node->size+=length;
	if(!hole)node->allocated+=length;
	return 0;
}

int optical_node_read(optical_node*node,uint64_t offset,void*data,size_t length,size_t*done){
	if(!node||!done||(!data&&length))return EINVAL;
	*done=0;
	int error=optical_check_media(node->super);
	if(error||offset>=node->size||!length)return error;
	length=(size_t)MIN((uint64_t)length,node->size-offset);
	if(node->read&&!node->inline_data){
		if((error=node->read(node,offset,data,length)))return error;
		*done=length;
		return optical_check_media(node->super);
	}
	if(node->inline_data){
		if(offset>node->inline_size||length>node->inline_size-offset)return EIO;
		memcpy(data,node->inline_data+(size_t)offset,length);
		*done=length;
		return optical_check_media(node->super);
	}
	uint64_t start=0;
	for(size_t i=0;i<node->extent_count&&*done<length;i++){
		optical_extent*extent=&node->extents[i];
		uint64_t end=start+extent->length;
		if(offset>=end){
			start=end;
			continue;
		}
		uint64_t inside=offset>start?offset-start:0;
		size_t part=(size_t)MIN((uint64_t)(length-*done),extent->length-inside);
		if(extent->hole)memzero((uint8_t*)data+*done,part);
		else if((error=optical_read(node->super,extent->offset+inside,(uint8_t*)data+*done,part)))return error;
		*done+=part;
		offset+=part;
		start=end;
	}
	return *done==length?0:EIO;
}

int optical_utf8(uint32_t codepoint,char*text,size_t capacity,size_t*length){
	if(!text||!length||!codepoint||codepoint>0x10ffff||(codepoint>=0xd800&&codepoint<=0xdfff))return EILSEQ;
	size_t count=codepoint<0x80?1:codepoint<0x800?2:codepoint<0x10000?3:4;
	if(*length>=capacity||count>=capacity-*length)return ENAMETOOLONG;
	if(count==1)text[(*length)++]=(char)codepoint;
	else{
		unsigned shift=(unsigned)(count-1)*6;
		text[(*length)++]=(char)((count==2?0xc0:count==3?0xe0:0xf0)|(codepoint>>shift));
		while(shift){
			shift-=6;
			text[(*length)++]=(char)(0x80|((codepoint>>shift)&63));
		}
	}
	text[*length]=0;
	return 0;
}

int64_t optical_time(unsigned year,unsigned month,unsigned day,unsigned hour,unsigned minute,unsigned second,int timezone){
	static const unsigned days[]={31,28,31,30,31,30,31,31,30,31,30,31};
	if(year<1||year>9999||!month||month>12||!day||hour>23||minute>59||second>60)return 0;
	bool leap=!(year%4)&&(year%100||!(year%400));
	if(day>days[month-1]+(month==2&&leap))return 0;
	int64_t y=year;
	y-=month<=2;
	int64_t era=y/400,yoe=y-era*400;
	int64_t doy=(153*((int)month+(month>2?-3:9))+2)/5+day-1;
	int64_t value=era*146097+yoe*365+yoe/4-yoe/100+doy-719468;
	return value*86400+hour*3600+minute*60+second-(int64_t)timezone*60;
}
