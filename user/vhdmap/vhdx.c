/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Self-contained Microsoft VHDX v1.00 reader with complete on-disk graph validation:
 * checksums verified before use, duplicate/overlapping regions and metadata rejected,
 * spec size bounds enforced with checked arithmetic, BAT reserved bits and payload
 * aliasing/overlap rejected before exposing any sector.
 */

#include"vhdx.h"
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

#define VHDX_FILE_ID_SIZE 8U
#define VHDX_HEADER_SIZE 4096U
#define VHDX_HEADER1_OFF 0x10000ULL
#define VHDX_HEADER2_OFF 0x20000ULL
#define VHDX_REGION_SIZE 65536U
#define VHDX_REGION1_OFF 0x30000ULL
#define VHDX_REGION2_OFF 0x40000ULL
#define VHDX_MIN_DATA_OFF (1ULL<<20)
#define VHDX_MAX_DISK_SIZE (64ULL<<40)
#define VHDX_MIN_BLOCK_SIZE (1U<<20)
#define VHDX_MAX_BLOCK_SIZE (256U<<20)
#define VHDX_MAX_BAT_BYTES (64U<<20)
#define VHDX_META_TABLE_SIZE 65536U
#define VHDX_MAX_META_ITEMS 2047U
#define VHDX_MAX_REGIONS 2047U

#define VHDX_BAT_STATE_MASK 7ULL
#define VHDX_BAT_RESERVED_MASK (0x1ffffULL<<3)
#define VHDX_BAT_NOT_PRESENT 0U
#define VHDX_BAT_UNDEFINED 1U
#define VHDX_BAT_ZERO 2U
#define VHDX_BAT_UNMAPPED 3U
#define VHDX_BAT_FULLY_PRESENT 6U

static const uint8_t guid_bat[16]={
	0x66,0x77,0xc2,0x2d,0x23,0xf6,0x00,0x42,0x9d,0x64,0x11,0x5e,0x9b,0xfd,0x4a,0x08,
};
static const uint8_t guid_metadata[16]={
	0x06,0xa2,0x7c,0x8b,0x90,0x47,0x9a,0x4b,0xb8,0xfe,0x57,0x5f,0x05,0x0f,0x88,0x6e,
};
static const uint8_t guid_file_params[16]={
	0x37,0x67,0xa1,0xca,0x36,0xfa,0x43,0x4d,0xb3,0xb6,0x33,0xf0,0xaa,0x44,0xe7,0x6b,
};
static const uint8_t guid_disk_size[16]={
	0x24,0x42,0xa5,0x2f,0x1b,0xcd,0x76,0x48,0xb2,0x11,0x5d,0xbe,0xd8,0x3b,0xf4,0xb8,
};
static const uint8_t guid_logical_sector[16]={
	0x1d,0xbf,0x41,0x81,0x6f,0xa9,0x09,0x47,0xba,0x47,0xf2,0x33,0xa8,0xfa,0xab,0x5f,
};
static const uint8_t guid_parent_locator[16]={
	0x2d,0x5f,0xd3,0xa8,0x0b,0xb3,0x4d,0x45,0xab,0xf7,0xd3,0xd8,0x48,0x34,0xab,0x0c,
};
static const uint8_t guid_virtual_disk_id[16]={
	0xab,0x12,0xca,0xbe,0xe6,0xb2,0x23,0x45,0x93,0xef,0xc3,0x09,0xe0,0x00,0xc7,0x46,
};
static const uint8_t guid_physical_sector[16]={
	0xc7,0x48,0xa3,0xcd,0x5d,0x44,0x71,0x44,0x9c,0xc9,0xe9,0x88,0x52,0x51,0xc5,0x56,
};

typedef struct u64_span{
	uint64_t start;
	uint64_t end;
}u64_span;

static uint16_t le16(const uint8_t*p){return (uint16_t)p[0]|((uint16_t)p[1]<<8);}
static uint32_t le32(const uint8_t*p){
	return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}
static uint64_t le64(const uint8_t*p){return (uint64_t)le32(p)|((uint64_t)le32(p+4)<<32);}

static int cmp_span(const void*a,const void*b){
	const u64_span*x=a,*y=b;
	if(x->start!=y->start)return x->start<y->start?-1:1;
	if(x->end!=y->end)return x->end<y->end?-1:1;
	return 0;
}

static bool spans_overlap(u64_span*spans,size_t count){
	if(count<2)return false;
	qsort(spans,count,sizeof(*spans),cmp_span);
	for(size_t i=1;i<count;i++)
		if(spans[i].start<spans[i-1].end)return true;
	return false;
}

static uint32_t crc32c_update(uint32_t crc,const uint8_t*data,size_t len){
	for(size_t i=0;i<len;i++){
		crc^=data[i];
		for(unsigned b=0;b<8U;b++)crc=(crc>>1)^((crc&1U)?0x82f63b78U:0U);
	}
	return crc;
}

static uint32_t crc32c_vhdx(const uint8_t*data,size_t len){
	return ~crc32c_update(0xffffffffU,data,len);
}

static int pread_full(int fd,void*buf,size_t len,uint64_t off){
	uint8_t*p=buf;
	while(len){
		ssize_t got=pread(fd,p,len,(off_t)off);
		if(got<0){
			if(errno==EINTR)continue;
			return errno;
		}
		if(got==0)return EIO;
		p+=(size_t)got;
		off+=(uint64_t)got;
		len-=(size_t)got;
	}
	return 0;
}

static bool guid_is_zero(const uint8_t g[16]){
	uint8_t acc=0;
	for(unsigned i=0;i<16U;i++)acc|=g[i];
	return acc==0;
}

static bool header_valid(const uint8_t raw[VHDX_HEADER_SIZE],uint64_t*seq_out){
	static const uint8_t zeros[4]={0,0,0,0};
	if(memcmp(raw,"head",4)!=0)return false;
	uint32_t stored=le32(raw+4);
	uint32_t crc=0xffffffffU;
	crc=crc32c_update(crc,raw,4);
	crc=crc32c_update(crc,zeros,4);
	crc=crc32c_update(crc,raw+8,VHDX_HEADER_SIZE-8);
	if(~crc!=stored)return false;
	if(le16(raw+64)!=0U)return false;
	if(le16(raw+66)!=1U)return false;
	*seq_out=le64(raw+8);
	return true;
}

static int parse_region_table(int fd,uint64_t table_off,uint64_t file_size,
	uint64_t*bat_off,uint32_t*bat_len,uint64_t*meta_off,uint32_t*meta_len,
	u64_span**regions_out,size_t*region_count_out){
	uint8_t*buf=malloc(VHDX_REGION_SIZE);
	if(!buf)return ENOMEM;
	int r=pread_full(fd,buf,VHDX_REGION_SIZE,table_off);
	if(r){free(buf);return r;}
	if(memcmp(buf,"regi",4)!=0){free(buf);return EINVAL;}
	uint32_t stored=le32(buf+4);
	memset(buf+4,0,4);
	if(crc32c_vhdx(buf,VHDX_REGION_SIZE)!=stored){free(buf);return EBADMSG;}
	uint32_t count=le32(buf+8);
	if(!count||count>VHDX_MAX_REGIONS){free(buf);return EINVAL;}

	u64_span*spans=calloc(count,sizeof(*spans));
	if(!spans){free(buf);return ENOMEM;}
	bool has_bat=false,has_meta=false;
	for(uint32_t i=0;i<count;i++){
		const uint8_t*e=buf+16U+i*32U;
		for(uint32_t j=0;j<i;j++)
			if(!memcmp(e,buf+16U+j*32U,16)){r=EINVAL;goto fail;}
		uint64_t roff=le64(e+16);
		uint32_t rlen=le32(e+24);
		uint32_t req=le32(e+28);
		if(!rlen||roff<VHDX_MIN_DATA_OFF||(roff&((1ULL<<20)-1))||(rlen&((1U<<20)-1))||
		   roff>file_size||rlen>file_size-roff){
			r=EINVAL;goto fail;
		}
		spans[i]=(u64_span){.start=roff,.end=roff+rlen};
		if(!memcmp(e,guid_bat,16)){
			if(has_bat){r=EINVAL;goto fail;}
			*bat_off=roff;*bat_len=rlen;has_bat=true;
		}else if(!memcmp(e,guid_metadata,16)){
			if(has_meta){r=EINVAL;goto fail;}
			*meta_off=roff;*meta_len=rlen;has_meta=true;
		}else if(req&1U){
			r=ENOTSUP;goto fail;
		}
	}
	free(buf);
	if(!has_bat||!has_meta){free(spans);return EINVAL;}
	if(spans_overlap(spans,count)){free(spans);return EINVAL;}
	*regions_out=spans;
	*region_count_out=count;
	return 0;
fail:
	free(spans);
	free(buf);
	return r;
}

static int parse_metadata(int fd,uint64_t meta_off,uint32_t meta_len,vhdx_info*out){
	if(meta_len<VHDX_META_TABLE_SIZE)return EINVAL;
	uint8_t*hdr=malloc(VHDX_META_TABLE_SIZE);
	if(!hdr)return ENOMEM;
	int r=pread_full(fd,hdr,VHDX_META_TABLE_SIZE,meta_off);
	if(r){free(hdr);return r;}
	if(memcmp(hdr,"metadata",8)!=0){free(hdr);return EINVAL;}
	uint16_t count=le16(hdr+10);
	if(!count||count>VHDX_MAX_META_ITEMS){free(hdr);return EINVAL;}

	u64_span*item_spans=calloc(count,sizeof(*item_spans));
	if(!item_spans){free(hdr);return ENOMEM;}
	size_t nspans=0;
	bool have_params=false,have_size=false,have_sector=false,have_vdid=false,have_psec=false;
	for(uint16_t i=0;i<count;i++){
		const uint8_t*e=hdr+32U+i*32U;
		uint32_t ioff=le32(e+16);
		uint32_t ilen=le32(e+20);
		uint32_t flags=le32(e+24);
		if(ilen>0){
			if(ioff<VHDX_META_TABLE_SIZE||ioff>meta_len||ilen>meta_len-ioff){
				r=EINVAL;goto fail;
			}
			item_spans[nspans++]=(u64_span){.start=ioff,.end=(uint64_t)ioff+ilen};
		}
		if(!memcmp(e,guid_file_params,16)){
			if(have_params||ilen<8U){r=EINVAL;goto fail;}
			uint8_t v[8];
			if((r=pread_full(fd,v,sizeof(v),meta_off+ioff)))goto fail;
			uint32_t bs=le32(v);
			uint32_t pf=le32(v+4);
			if(bs<VHDX_MIN_BLOCK_SIZE||bs>VHDX_MAX_BLOCK_SIZE||(bs&(bs-1U))){
				r=EINVAL;goto fail;
			}
			if(pf&2U){r=ENOTSUP;goto fail;}
			out->block_size=bs;
			out->has_parent=false;
			have_params=true;
		}else if(!memcmp(e,guid_disk_size,16)){
			if(have_size||ilen<8U){r=EINVAL;goto fail;}
			uint8_t v[8];
			if((r=pread_full(fd,v,sizeof(v),meta_off+ioff)))goto fail;
			out->disk_size=le64(v);
			have_size=true;
		}else if(!memcmp(e,guid_logical_sector,16)){
			if(have_sector||ilen<4U){r=EINVAL;goto fail;}
			uint8_t v[4];
			if((r=pread_full(fd,v,sizeof(v),meta_off+ioff)))goto fail;
			uint32_t ss=le32(v);
			if(ss!=512U&&ss!=4096U){r=EINVAL;goto fail;}
			out->sector_size=ss;
			have_sector=true;
		}else if(!memcmp(e,guid_virtual_disk_id,16)){
			if(have_vdid||ilen<16U){r=EINVAL;goto fail;}
			have_vdid=true;
		}else if(!memcmp(e,guid_physical_sector,16)){
			if(have_psec||ilen<4U){r=EINVAL;goto fail;}
			uint8_t v[4];
			if((r=pread_full(fd,v,sizeof(v),meta_off+ioff)))goto fail;
			uint32_t ps=le32(v);
			if(ps!=512U&&ps!=4096U){r=EINVAL;goto fail;}
			have_psec=true;
		}else if(!memcmp(e,guid_parent_locator,16)){
			r=ENOTSUP;goto fail;
		}else if(flags&4U){
			r=ENOTSUP;goto fail;
		}
	}
	free(hdr);
	hdr=NULL;
	if(spans_overlap(item_spans,nspans)){r=EINVAL;goto fail;}
	free(item_spans);
	item_spans=NULL;

	if(!have_params||!have_size||!have_sector)return EINVAL;
	if(!out->disk_size||out->disk_size>VHDX_MAX_DISK_SIZE||(out->disk_size%out->sector_size))
		return EINVAL;
	uint64_t ratio=((1ULL<<23)*out->sector_size)/out->block_size;
	if(!ratio||ratio>UINT32_MAX)return EINVAL;
	out->chunk_ratio=(uint32_t)ratio;
	out->num_blocks=(out->disk_size-1ULL)/out->block_size+1ULL;
	return 0;
fail:
	free(item_spans);
	free(hdr);
	return r;
}

static int validate_bat(int fd,const vhdx_info*info,const u64_span*regions,size_t nregions){
	if(!info->num_blocks)return EINVAL;
	if(info->bat_length>VHDX_MAX_BAT_BYTES)return EFBIG;
	uint64_t sb_entries=(info->num_blocks-1ULL)/info->chunk_ratio;
	if(info->num_blocks>UINT64_MAX-sb_entries)return EOVERFLOW;
	uint64_t total_entries=info->num_blocks+sb_entries;
	if(total_entries>info->bat_length/8ULL)return EINVAL;

	uint8_t*bat=malloc(info->bat_length);
	if(!bat)return ENOMEM;
	int r=pread_full(fd,bat,info->bat_length,info->bat_offset);
	if(r){free(bat);return r;}

	u64_span*payloads=calloc(info->num_blocks,sizeof(*payloads));
	if(!payloads){free(bat);return ENOMEM;}
	size_t npayloads=0;
	for(uint64_t i=0;i<info->num_blocks;i++){
		uint64_t bat_idx=i+(i/info->chunk_ratio);
		uint64_t entry=le64(bat+bat_idx*8ULL);
		if(entry&VHDX_BAT_RESERVED_MASK){r=EINVAL;goto out;}
		uint32_t state=(uint32_t)(entry&VHDX_BAT_STATE_MASK);
		if(state==VHDX_BAT_FULLY_PRESENT){
			uint64_t foff=(entry>>20)<<20;
			if(foff<VHDX_MIN_DATA_OFF||foff>info->file_size||
			   info->block_size>info->file_size-foff){
				r=EINVAL;goto out;
			}
			uint64_t fend=foff+info->block_size;
			for(size_t j=0;j<nregions;j++){
				if(foff<regions[j].end&&fend>regions[j].start){
					r=EINVAL;goto out;
				}
			}
			payloads[npayloads++]=(u64_span){.start=foff,.end=fend};
		}else if(state!=VHDX_BAT_NOT_PRESENT&&state!=VHDX_BAT_UNDEFINED&&
		         state!=VHDX_BAT_ZERO&&state!=VHDX_BAT_UNMAPPED){
			r=ENOTSUP;goto out;
		}
	}
	if(spans_overlap(payloads,npayloads))r=EINVAL;
out:
	free(payloads);
	free(bat);
	return r;
}

int vhdx_open(int fd,uint64_t file_size,vhdx_info*out){
	if(!out||file_size<VHDX_MIN_DATA_OFF)return EINVAL;
	memset(out,0,sizeof(*out));
	out->file_size=file_size;
	uint8_t id[VHDX_FILE_ID_SIZE];
	int r=pread_full(fd,id,sizeof(id),0);
	if(r)return r;
	if(memcmp(id,"vhdxfile",8)!=0)return EINVAL;

	uint8_t*hdrs=malloc(VHDX_HEADER_SIZE*2U);
	if(!hdrs)return ENOMEM;
	uint8_t*h1=hdrs,*h2=hdrs+VHDX_HEADER_SIZE;
	if((r=pread_full(fd,h1,VHDX_HEADER_SIZE,VHDX_HEADER1_OFF))){free(hdrs);return r;}
	if((r=pread_full(fd,h2,VHDX_HEADER_SIZE,VHDX_HEADER2_OFF))){free(hdrs);return r;}
	uint64_t s1=0,s2=0;
	bool v1=header_valid(h1,&s1),v2=header_valid(h2,&s2);
	if(!v1&&!v2){free(hdrs);return EBADMSG;}
	const uint8_t*hdr=(v1&&(!v2||s1>=s2))?h1:h2;
	bool log_active=!guid_is_zero(hdr+48);
	free(hdrs);
	if(log_active)return ENOTSUP;

	uint64_t meta_off=0;
	uint32_t meta_len=0;
	u64_span*regions=NULL;
	size_t nregions=0;
	r=parse_region_table(fd,VHDX_REGION1_OFF,file_size,
		&out->bat_offset,&out->bat_length,&meta_off,&meta_len,&regions,&nregions);
	if(r)r=parse_region_table(fd,VHDX_REGION2_OFF,file_size,
		&out->bat_offset,&out->bat_length,&meta_off,&meta_len,&regions,&nregions);
	if(r)return r;

	r=parse_metadata(fd,meta_off,meta_len,out);
	if(!r)r=validate_bat(fd,out,regions,nregions);
	free(regions);
	return r;
}

static int read_bat_entry(int fd,const vhdx_info*info,uint64_t block_idx,uint64_t*entry_out){
	uint64_t bat_idx=block_idx+(block_idx/info->chunk_ratio);
	uint64_t off=info->bat_offset+bat_idx*8ULL;
	uint8_t raw[8];
	int r=pread_full(fd,raw,sizeof(raw),off);
	if(r)return r;
	*entry_out=le64(raw);
	return 0;
}

int vhdx_for_each_block(int fd,const vhdx_info*info,vhdx_block_cb cb,void*ctx){
	if(!info||!cb||info->bat_length>VHDX_MAX_BAT_BYTES)return EINVAL;
	uint8_t*bat=malloc(info->bat_length);
	if(!bat)return ENOMEM;
	int r=pread_full(fd,bat,info->bat_length,info->bat_offset);
	if(r){free(bat);return r;}
	for(uint64_t i=0;i<info->num_blocks;i++){
		uint64_t bat_idx=i+(i/info->chunk_ratio);
		uint64_t entry=le64(bat+bat_idx*8ULL);
		if(entry&VHDX_BAT_RESERVED_MASK){r=EINVAL;break;}
		uint32_t state=(uint32_t)(entry&VHDX_BAT_STATE_MASK);
		uint64_t virt_off=i*info->block_size;
		uint64_t rem=info->disk_size-virt_off;
		uint64_t len=rem<info->block_size?rem:info->block_size;
		if(state==VHDX_BAT_FULLY_PRESENT){
			uint64_t foff=(entry>>20)<<20;
			if(foff<VHDX_MIN_DATA_OFF||foff>info->file_size||info->block_size>info->file_size-foff){
				r=EINVAL;break;
			}
			r=cb(ctx,virt_off,foff,len,true);
		}else if(state==VHDX_BAT_NOT_PRESENT||state==VHDX_BAT_UNDEFINED||
		         state==VHDX_BAT_ZERO||state==VHDX_BAT_UNMAPPED){
			r=cb(ctx,virt_off,0,len,false);
		}else{
			r=ENOTSUP;
		}
		if(r)break;
	}
	free(bat);
	return r;
}

int vhdx_read(int fd,const vhdx_info*info,uint64_t offset,void*buf,size_t len){
	if(!info||(!buf&&len)||offset>info->disk_size||len>info->disk_size-offset)return EINVAL;
	uint8_t*out=buf;
	while(len){
		uint64_t blk=offset/info->block_size;
		uint64_t inside=offset%info->block_size;
		size_t chunk=info->block_size-inside<len?(size_t)(info->block_size-inside):len;
		uint64_t entry=0;
		int r=read_bat_entry(fd,info,blk,&entry);
		if(r)return r;
		if(entry&VHDX_BAT_RESERVED_MASK)return EINVAL;
		uint32_t state=(uint32_t)(entry&VHDX_BAT_STATE_MASK);
		if(state==VHDX_BAT_FULLY_PRESENT){
			uint64_t foff=((entry>>20)<<20)+inside;
			if((r=pread_full(fd,out,chunk,foff)))return r;
		}else if(state==VHDX_BAT_NOT_PRESENT||state==VHDX_BAT_UNDEFINED||
		         state==VHDX_BAT_ZERO||state==VHDX_BAT_UNMAPPED){
			memset(out,0,chunk);
		}else return ENOTSUP;
		out+=chunk;
		offset+=chunk;
		len-=chunk;
	}
	return 0;
}
