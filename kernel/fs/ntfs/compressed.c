/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "ntfs"
#include"ntfs.h"
#include<kernel/core/log.h>

#define LZNT_CHUNK_SIZE 4096U

static const size_t lznt_max_offset[]={0x10,0x20,0x40,0x80,0x100,0x200,0x400,0x800,0x1000};

static int lznt_chunk(uint8_t*out,size_t out_size,const uint8_t*input,size_t input_size,size_t*produced){
	size_t used=0;
	uint8_t flags=0;
	unsigned bit=8;
	while(used<out_size){
		unsigned index=0;
		uint16_t pair;
		size_t offset,length;
		if(bit==8U){
			if(!input_size)break;
			flags=*input++;
			input_size--;
			bit=0;
		}
		if(!(flags&(1U<<bit))){
			if(!input_size)return EIO;
			out[used++]=*input++;
			input_size--;
		}else{
			if(input_size<2U)return EIO;
			pair=(uint16_t)input[0]|((uint16_t)input[1]<<8);
			input+=2;
			input_size-=2;
			index=0;
			while(index<ARRAYLEN(lznt_max_offset)-1U&&used>lznt_max_offset[index])index++;
			length=3U+(pair&((1U<<(12U-index))-1U));
			offset=1U+(pair>>(12U-index));
			if(offset>used)return EIO;
			if(used+length>out_size)length=out_size-used;
			for(size_t i=0;i<length;i++)out[used+i]=out[used+i-offset];
			used+=length;
		}
		bit++;
	}
	*produced=used;
	return 0;
}

static int lznt_decompress(const uint8_t*input,size_t input_size,uint8_t*out,size_t out_size){
	size_t in=0,used=0;
	if(input_size<2U)return EIO;
	while(used<out_size){
		uint16_t header;
		size_t chunk_size;
		size_t produced=0;
		if(input_size-in<2U)break;
		header=(uint16_t)input[in]|((uint16_t)input[in+1]<<8);
		if(!header)break;
		chunk_size=3U+(header&(LZNT_CHUNK_SIZE-1U));
		if(chunk_size>input_size-in)return EIO;
		if(header&0x8000U){
			int r=lznt_chunk(out+used,MIN(out_size-used,(size_t)LZNT_CHUNK_SIZE),input+in+2,chunk_size-2,&produced);
			if(r)return r;
		}else{
			produced=MIN(out_size-used,(size_t)LZNT_CHUNK_SIZE);
			if(produced>chunk_size-2U)return EIO;
			memcpy(out+used,input+in+2,produced);
		}
		used+=produced;
		in+=chunk_size;
		if(!produced)break;
	}
	if(used<out_size)memzero(out+used,out_size-used);
	return 0;
}

static int ntfs_extent_read(optical_node*node,uint64_t offset,void*data,size_t length){
	size_t used=0;
	uint64_t logical=0;
	uint8_t*bytes=data;
	for(size_t i=0;i<node->extent_count&&used<length;i++){
		optical_extent*extent=&node->extents[i];
		uint64_t end,at;
		if(ntfs_u64_add(logical,extent->length,&end))return EOVERFLOW;
		if(offset>=end){
			logical=end;
			continue;
		}
		uint64_t inside=offset>logical?offset-logical:0;
		size_t part=(size_t)MIN((uint64_t)(length-used),extent->length-inside);
		if(extent->hole)memzero(bytes+used,part);
		else{
			if(ntfs_u64_add(extent->offset,inside,&at))return EOVERFLOW;
			int r=optical_read(node->super,at,bytes+used,part);
			if(r)return r;
		}
		used+=part;
		if(ntfs_u64_add(offset,part,&offset))return EOVERFLOW;
		logical=end;
	}
	return used==length?0:EIO;
}

static int ntfs_unit_data(optical_node*node,uint64_t offset,uint64_t length,uint64_t*result){
	uint64_t logical=0;
	uint64_t allocated=0;
	uint64_t request_end;
	if(ntfs_u64_add(offset,length,&request_end))return EOVERFLOW;
	for(size_t i=0;i<node->extent_count;i++){
		optical_extent*extent=&node->extents[i];
		uint64_t end,allocated_end;
		if(ntfs_u64_add(logical,extent->length,&end))return EOVERFLOW;
		if(end<=offset){
			logical=end;
			continue;
		}
		if(logical>=request_end)break;
		if(ntfs_u64_add(offset,allocated,&allocated_end))return EOVERFLOW;
		if(extent->hole||logical>allocated_end)break;
		if(allocated_end>=end){
			logical=end;
			continue;
		}
		uint64_t part=MIN(end-allocated_end,length-allocated);
		allocated+=part;
		logical=end;
		if(allocated>=length)break;
	}
	*result=allocated;
	return 0;
}

void ntfs_compressed_release(optical_node*node){
	if(node&&node->private){
		free(node->private);
		node->private=NULL;
	}
}

int ntfs_compressed_read(optical_node*node,uint64_t offset,void*data,size_t length){
	ntfs_compression*compression=node?node->private:NULL;
	uint8_t*compressed=NULL,*plain=NULL;
	int r=0;
	if(!compression||!compression->unit_size)return EIO;
	if(!(compressed=malloc(compression->unit_size)))return ENOMEM;
	if(!(plain=malloc(compression->unit_size))){free(compressed);return ENOMEM;}
	while(length){
		uint64_t base;
		if(!compression->unit_size||ntfs_u64_mul(offset/compression->unit_size,
			compression->unit_size,&base)){r=EOVERFLOW;break;}
		uint64_t inside=offset-base;
		if(base>node->size||inside>=node->size-base){r=EIO;break;}
		size_t want=(size_t)MIN((uint64_t)compression->unit_size,node->size-base);
		size_t copy=MIN(length,want-(size_t)inside);
		uint64_t allocated;
		if(offset>=compression->valid)memzero(data,copy);
		else{
			if((r=ntfs_unit_data(node,base,compression->unit_size,&allocated)))break;
			if(!allocated)memzero(data,copy);
			else if(allocated>=compression->unit_size){
				if((r=ntfs_extent_read(node,base,compressed,want)))break;
				memcpy(data,compressed+inside,copy);
			}else{
				if((r=ntfs_extent_read(node,base,compressed,(size_t)allocated)))break;
				if((r=lznt_decompress(compressed,(size_t)allocated,plain,want)))break;
				memcpy(data,plain+inside,copy);
			}
				if(offset>UINT64_MAX-copy){r=EOVERFLOW;break;}
				if(offset+copy>compression->valid){
				size_t valid=compression->valid>offset?(size_t)(compression->valid-offset):0;
				if(valid<copy)memzero((uint8_t*)data+valid,copy-valid);
			}
		}
		data=(uint8_t*)data+copy;
		if(ntfs_u64_add(offset,copy,&offset)){r=EOVERFLOW;break;}
		length-=copy;
	}
	free(compressed);
	free(plain);
	return r;
}
