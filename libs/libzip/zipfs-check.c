/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include"zipfs-check.h"
#include"zipfs-limits.h"

#define ZIP_EOCD_SIGNATURE      0x06054b50U
#define ZIP_EOCD64_SIGNATURE    0x06064b50U
#define ZIP_LOCATOR_SIGNATURE   0x07064b50U
#define ZIP_EOCD_SIZE           22U
#define ZIP_EOCD64_MIN_SIZE     56U
#define ZIP_LOCATOR_SIZE        20U
#define ZIP_CENTRAL_ENTRY_SIZE  46U
#define ZIP_CENTRAL_SIGNATURE   0x02014b50U
#define ZIP_LOCAL_SIGNATURE     0x04034b50U
#define ZIP_LOCAL_ENTRY_SIZE    30U

static uint16_t get16(const uint8_t*data){
	return (uint16_t)(data[0]|(uint16_t)data[1]<<8);
}

static uint32_t get32(const uint8_t*data){
	return (uint32_t)data[0]|(uint32_t)data[1]<<8|
		(uint32_t)data[2]<<16|(uint32_t)data[3]<<24;
}

static uint64_t get64(const uint8_t*data){
	return (uint64_t)get32(data)|(uint64_t)get32(data+4)<<32;
}

static int read_full(zipfs_read_fn read,void*context,uint64_t offset,void*buffer,size_t length){
	if(!length)return 0;
	return read(context,offset,buffer,length);
}

static int check_central(const zipfs_layout*out,uint64_t limit){
	uint64_t finish;
	if(out->entries>ZIPFS_MAX_ENTRIES)return EFBIG;
	if(out->central_size>ZIPFS_MAX_CENTRAL_DIR_SIZE)return EFBIG;
	if(out->entries>out->central_size/ZIP_CENTRAL_ENTRY_SIZE)return EINVAL;
	finish=out->central_offset+out->central_size;
	if(finish<out->central_offset||finish>limit)return EINVAL;
	return 0;
}

static int extent_compare(const void*left,const void*right){
	const zipfs_extent*a=left,*b=right;
	if(a->start<b->start)return -1;
	if(a->start>b->start)return 1;
	if(a->end<b->end)return -1;
	return a->end>b->end;
}

static void extent_sift(zipfs_extent*extents,size_t root,size_t count){
	for(;;){
		size_t child=root*2U+1U;
		zipfs_extent value;
		if(child>=count)return;
		if(child+1U<count&&extent_compare(extents+child,extents+child+1U)<0)child++;
		if(extent_compare(extents+root,extents+child)>=0)return;
		value=extents[root],extents[root]=extents[child],extents[child]=value;
		root=child;
	}
}

static void extent_sort(zipfs_extent*extents,size_t count){
	for(size_t root=count/2U;root;root--)extent_sift(extents,root-1U,count);
	for(size_t end=count;end>1U;end--){
		zipfs_extent value=extents[0];
		extents[0]=extents[end-1U],extents[end-1U]=value;
		extent_sift(extents,0,end-1U);
	}
}

int zipfs_extents_check(zipfs_extent*extents,size_t count,uint64_t central_offset){
	if(!extents&&count)return EINVAL;
	for(size_t index=0;index<count;index++)
		if(extents[index].end<extents[index].start||extents[index].end>central_offset)return EINVAL;
	extent_sort(extents,count);
	for(size_t index=1;index<count;index++)
		if(extents[index-1].end>extents[index].start)return EINVAL;
	return 0;
}

int zipfs_preflight(zipfs_read_fn read,void*context,uint64_t size,zipfs_layout*out){
	zipfs_layout layout={0};
	uint8_t*data=NULL;
	uint64_t window_start,eocd_offset,eocd64_offset=0;
	size_t window,eocd=0;
	bool found=false;
	int r=0;
	if(!read||!out||size<ZIP_EOCD_SIZE)return EINVAL;
	window=size<ZIPFS_EOCD_WINDOW?(size_t)size:ZIPFS_EOCD_WINDOW;
	window_start=size-window;
	if(!(data=malloc(window)))return ENOMEM;
	if((r=read_full(read,context,window_start,data,window)))goto done;
	for(size_t at=window-ZIP_EOCD_SIZE+1U;at;at--){
		size_t position=at-1U;
		size_t comment;
		if(get32(data+position)!=ZIP_EOCD_SIGNATURE)continue;
		comment=get16(data+position+20);
		if(position+ZIP_EOCD_SIZE+comment!=window)continue;
		eocd=position,found=true;
		break;
	}
	if(!found){
		r=EINVAL;
		goto done;
	}
	eocd_offset=window_start+eocd;
	layout.archive_size=size;
	if(eocd>=ZIP_LOCATOR_SIZE&&get32(data+eocd-ZIP_LOCATOR_SIZE)==ZIP_LOCATOR_SIGNATURE){
		const uint8_t*locator=data+eocd-ZIP_LOCATOR_SIZE;
		if(get32(locator+4)!=0||get32(locator+16)!=1){
			r=EINVAL;
			goto done;
		}
		eocd64_offset=get64(locator+8);
		if(eocd64_offset>eocd_offset||eocd_offset-eocd64_offset<ZIP_EOCD64_MIN_SIZE){
			r=EINVAL;
			goto done;
		}
		uint8_t eocd64[ZIP_EOCD64_MIN_SIZE];
		if((r=read_full(read,context,eocd64_offset,eocd64,sizeof(eocd64))))goto done;
		uint64_t record_size=get64(eocd64+4);
		if(get32(eocd64)!=ZIP_EOCD64_SIGNATURE||record_size<44U||
			record_size>UINT64_MAX-12U||record_size+12U>eocd_offset-eocd64_offset){
			r=EINVAL;
			goto done;
		}
		if(get32(eocd64+16)!=0||get32(eocd64+20)!=0||
			get64(eocd64+24)!=get64(eocd64+32)){
			r=EINVAL;
			goto done;
		}
		layout.entries=get64(eocd64+32);
		layout.central_size=get64(eocd64+40);
		layout.central_offset=get64(eocd64+48);
	}else{
		const uint8_t*record=data+eocd;
		uint16_t disk=get16(record+4);
		uint16_t central_disk=get16(record+6);
		uint16_t disk_entries=get16(record+8);
		layout.entries=get16(record+10);
		layout.central_size=get32(record+12);
		layout.central_offset=get32(record+16);
		if(disk!=0||central_disk!=0||disk_entries!=layout.entries||
			layout.entries==UINT16_MAX||layout.central_size==UINT32_MAX||
			layout.central_offset==UINT32_MAX){
			r=EINVAL;
			goto done;
		}
	}
	if((r=check_central(&layout,eocd64_offset?eocd64_offset:eocd_offset)))goto done;
	*out=layout;
done:
	free(data);
	return r;
}

/* The fields the library will split one extra area into, and their data. */
static int count_fields(const uint8_t*data,size_t length,zipfs_layout*layout){
	unsigned fields=0;
	for(size_t at=0;length-at>=4U;){
		size_t size=get16(data+at+2);
		at+=4U;
		if(size>length-at)return EINVAL;
		at+=size,layout->extra_bytes+=size;
		if(++fields>ZIPFS_MAX_HEADER_FIELDS)return EFBIG;
	}
	layout->extra_fields+=fields;
	return layout->extra_fields>ZIPFS_MAX_EXTRA_FIELDS?EFBIG:0;
}

/* A local header offset too large for its slot is in the zip64 field, after the sizes that are there too. */
static int zip64_offset(const uint8_t*header,const uint8_t*extra,size_t length,uint64_t*offset){
	size_t skip=(get32(header+24)==UINT32_MAX?8U:0U)+(get32(header+20)==UINT32_MAX?8U:0U);
	for(size_t at=0;length-at>=4U;){
		size_t size=get16(extra+at+2);
		if(size>length-at-4U)break;
		if(get16(extra+at)==1U){
			if(size<skip+8U)break;
			*offset=get64(extra+at+4U+skip);
			return 0;
		}
		at+=4U+size;
	}
	return EINVAL;
}

int zipfs_extra_fields(zipfs_read_fn read,void*context,zipfs_layout*layout){
	uint8_t header[ZIP_CENTRAL_ENTRY_SIZE],*extra;
	uint64_t at,end;
	int r=0;
	if(!read||!layout)return EINVAL;
	at=layout->central_offset,end=at+layout->central_size;
	layout->extra_fields=layout->extra_bytes=0;
	if(!(extra=malloc(UINT16_MAX)))return ENOMEM;
	/* The library parses every record there is, whatever the end record says. */
	uint64_t entries=0;
	for(;at<end;entries++){
		if(entries==ZIPFS_MAX_ENTRIES){r=EFBIG;break;}
		if(end-at<ZIP_CENTRAL_ENTRY_SIZE){r=EINVAL;break;}
		if((r=read_full(read,context,at,header,ZIP_CENTRAL_ENTRY_SIZE)))break;
		size_t name=get16(header+28),length=get16(header+30),comment=get16(header+32);
		uint64_t offset=get32(header+42);
		if(get32(header)!=ZIP_CENTRAL_SIGNATURE||name+length+comment>end-at-ZIP_CENTRAL_ENTRY_SIZE){r=EINVAL;break;}
		if((r=read_full(read,context,at+ZIP_CENTRAL_ENTRY_SIZE+name,extra,length)))break;
		if((r=count_fields(extra,length,layout)))break;
		if(offset==UINT32_MAX&&(r=zip64_offset(header,extra,length,&offset)))break;
		at+=ZIP_CENTRAL_ENTRY_SIZE+name+length+comment;

		/* Local headers lie before the central directory. */
		if(offset>layout->central_offset||layout->central_offset-offset<ZIP_LOCAL_ENTRY_SIZE){r=EINVAL;break;}
		if((r=read_full(read,context,offset,header,ZIP_LOCAL_ENTRY_SIZE)))break;
		name=get16(header+26),length=get16(header+28);
		if(get32(header)!=ZIP_LOCAL_SIGNATURE||name+length>layout->central_offset-offset-ZIP_LOCAL_ENTRY_SIZE){r=EINVAL;break;}
		if((r=read_full(read,context,offset+ZIP_LOCAL_ENTRY_SIZE+name,extra,length)))break;
		if((r=count_fields(extra,length,layout)))break;
	}
	free(extra);
	/* Only InfoZIP's end record without zip64, which keeps the count modulo 65536, may differ. */
	if(!r&&entries!=layout->entries){
		if(layout->entries>UINT16_MAX||(entries&UINT16_MAX)!=layout->entries)return EINVAL;
		layout->entries=entries;
	}
	return r;
}
