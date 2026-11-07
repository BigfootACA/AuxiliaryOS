/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Compressed files. The logical file is split into lclusters; an index entry
 * per lcluster says whether a physical cluster (one block here: big
 * pclusters, tail packing and fragments are refused at open) starts in it,
 * where (clusterofs), and in which block (pblk). An extent runs from one
 * head to the next and decodes from its block alone. The index decoding
 * follows Linux fs/erofs/zmap.c.
 */

#define TAG "erofs"
#include"erofs.h"
#include<kernel/core/log.h>

#define EROFS_INDEX_SIZE 8U
#define EROFS_ADVISE_UNSUPPORTED \
	(EROFS_ADVISE_BIG_PCLUSTER_1|EROFS_ADVISE_BIG_PCLUSTER_2|EROFS_ADVISE_INLINE_PCLUSTER|EROFS_ADVISE_FRAGMENT_PCLUSTER)
#define EROFS_FRAGMENT_INODE 0x80U

typedef struct erofs_lcluster{
	uint64_t lcn;
	uint8_t type;
	uint16_t clusterofs;
	uint16_t delta;
	uint32_t pblk;
}erofs_lcluster;

/* Index entries never cross a block: full ones are 8-byte aligned, compact packs aligned to their size. */
static const uint8_t*erofs_meta(erofs_compressed*c,uint64_t position,size_t length){
	const uint32_t block_size=erofs_volume_of(c->super)->block_size;
	uint64_t base=position&~(uint64_t)(block_size-1U);
	if(position-base+length>block_size)return NULL;
	if(!c->meta_valid||c->meta_offset!=base){
		c->meta_valid=false;
		if(optical_read(c->super,base,c->meta,block_size))return NULL;
		c->meta_offset=base;
		c->meta_valid=true;
	}
	return c->meta+(position-base);
}

static int erofs_load_full(erofs_compressed*c,uint64_t lcn,erofs_lcluster*m){
	const uint8_t*entry=erofs_meta(c,c->index_base+lcn*EROFS_INDEX_SIZE,EROFS_INDEX_SIZE);
	if(!entry)return EIO;
	m->lcn=lcn;
	m->type=optical_le16(entry)&3U;
	if(m->type==EROFS_LCLUSTER_NONHEAD){
		m->clusterofs=(uint16_t)(1U<<c->lcluster_bits);
		m->delta=optical_le16(entry+4);
		/* A compressed block count only appears with big pclusters. */
		if(m->delta&EROFS_LI_D0_CBLKCNT)return EIO;
	}else{
		m->clusterofs=optical_le16(entry+2);
		m->pblk=optical_le32(entry+4);
	}
	return 0;
}

static unsigned erofs_compact_bits(unsigned lobits,const uint8_t*in,unsigned position,uint8_t*type){
	unsigned value=optical_le32(in+position/8U)>>(position&7U);
	*type=(uint8_t)((value>>lobits)&3U);
	return value&((1U<<lobits)-1U);
}

static int erofs_load_compact(erofs_compressed*c,uint64_t lcn,erofs_lcluster*m){
	const unsigned lbits=c->lcluster_bits,lobits=MAX(lbits,12U);
	const uint64_t total=c->total_blocks;
	uint64_t initial,packed=0,position=c->index_base;
	unsigned shift=2,count,pack,encode,lo,blocks;
	const uint8_t*in;
	uint8_t type;
	int i;
	if(lcn>=total||lbits>14U)return EIO;
	m->lcn=lcn;
	/* 4-byte entries up to 32-byte alignment, then 2-byte packs of 16, then 4-byte entries. */
	initial=((32U-c->index_base%32U)/4U)&7U;
	if((c->advise&EROFS_ADVISE_COMPACTED_2B)&&initial<total)packed=(total-initial)/16U*16U;
	if(lcn>=initial){
		position+=initial*4U;
		lcn-=initial;
		if(lcn<packed)shift=1;
		else{
			position+=packed*2U;
			lcn-=packed;
		}
	}
	position+=lcn<<shift;
	if(shift==2)count=2;
	else if(lbits<=12U)count=16;
	else return ENOTSUP;
	pack=count<<shift;
	if(!(in=erofs_meta(c,position&~(uint64_t)(pack-1U),pack)))return EIO;
	encode=(pack-4U)*8U/count;
	i=(int)((position&(pack-1U))>>shift);
	lo=erofs_compact_bits(lobits,in,encode*(unsigned)i,&type);
	m->type=type;
	if(type==EROFS_LCLUSTER_NONHEAD){
		m->clusterofs=(uint16_t)(1U<<lbits);
		if(lo&EROFS_LI_D0_CBLKCNT)return EIO;
		if(i+1!=(int)count){
			m->delta=(uint16_t)lo;
			return 0;
		}
		/* The pack's last entry stores the distance to the next head; derive the one back from its neighbour. */
		lo=erofs_compact_bits(lobits,in,encode*(unsigned)(i-1),&type);
		if(type!=EROFS_LCLUSTER_NONHEAD)lo=0;
		else if(lo&EROFS_LI_D0_CBLKCNT)return EIO;
		m->delta=(uint16_t)(lo+1U);
		return 0;
	}
	m->clusterofs=(uint16_t)lo;
	m->delta=0;
	/* The pack stores one base block; heads before this one in the pack each used a block. */
	blocks=1;
	while(i>0){
		--i;
		lo=erofs_compact_bits(lobits,in,encode*(unsigned)i,&type);
		if(type==EROFS_LCLUSTER_NONHEAD)i-=(int)lo;
		if(i>=0)blocks++;
	}
	m->pblk=optical_le32(in+pack-4U)+blocks;
	return 0;
}

static int erofs_load_lcluster(erofs_compressed*c,uint64_t lcn,erofs_lcluster*m){
	int r=c->layout==EROFS_COMPRESSED_COMPACT?erofs_load_compact(c,lcn,m):erofs_load_full(c,lcn,m);
	if(r)return r;
	if(m->type!=EROFS_LCLUSTER_NONHEAD&&m->clusterofs>=1U<<c->lcluster_bits)return EIO;
	return 0;
}

static int erofs_lookback(erofs_compressed*c,erofs_lcluster*m,unsigned distance){
	unsigned steps=0;
	for(;;){
		int r;
		if(++steps>(EROFS_PCLUSTER_MAX_DSIZE>>c->lcluster_bits)+1U)return EIO;
		if(!distance||m->lcn<distance)return EIO;
		if((r=erofs_load_lcluster(c,m->lcn-distance,m)))return r;
		if(m->type!=EROFS_LCLUSTER_NONHEAD)return 0;
		distance=m->delta;
	}
}

/* The extent holding byte la: its start, end, head type and block. */
static int erofs_map(erofs_compressed*c,uint64_t size,uint64_t la,uint64_t*start,uint64_t*end,erofs_lcluster*head){
	const unsigned lbits=c->lcluster_bits;
	const uint64_t clusters=(size+(1ULL<<lbits)-1U)>>lbits;
	erofs_lcluster next;
	uint64_t lcn=la>>lbits;
	int r;
	if((r=erofs_load_lcluster(c,lcn,head)))return r;
	if(head->type==EROFS_LCLUSTER_NONHEAD)r=erofs_lookback(c,head,head->delta);
	else if((la&((1ULL<<lbits)-1U))<head->clusterofs)r=lcn?erofs_lookback(c,head,1):EIO;
	if(r)return r;
	*start=(head->lcn<<lbits)|head->clusterofs;
	*end=size;
	for(lcn=head->lcn+1U;lcn<clusters;lcn++){
		if((uint64_t)lcn-head->lcn>(EROFS_PCLUSTER_MAX_DSIZE>>lbits)+1U)
			return EIO;
		if((r=erofs_load_lcluster(c,lcn,&next)))return r;
		if(next.type==EROFS_LCLUSTER_NONHEAD)continue;
		*end=MIN((lcn<<lbits)|next.clusterofs,size);
		break;
	}
	return *start<=la&&la<*end?0:EIO;
}

static int erofs_decode(optical_node*node,erofs_compressed*c,uint64_t la){
	erofs_volume*volume=erofs_volume_of(c->super);
	const uint32_t block_size=volume->block_size;
	uint64_t start,end;
	erofs_lcluster head;
	size_t length,produced,pad=0;
	unsigned algorithm;
	int r;
	c->output_length=0;
	if((r=erofs_map(c,node->size,la,&start,&end,&head)))return r;
	if(end-start>EROFS_PCLUSTER_MAX_DSIZE)return EIO;
	length=(size_t)(end-start);
	if(length>c->output_capacity){
		uint8_t*output=realloc(c->output,length);
		if(!output)return ENOMEM;
		c->output=output;
		c->output_capacity=length;
	}
	if((r=optical_read(c->super,(uint64_t)head.pblk<<volume->block_bits,c->input,block_size)))return r;
	if(head.type==EROFS_LCLUSTER_PLAIN){
		/* Stored raw: from the block start, or interlaced at the extent's offset in a block. */
		if(length>block_size)return EIO;
		if(c->advise&EROFS_ADVISE_INTERLACED_PCLUSTER)
			for(size_t i=0;i<length;i++)c->output[i]=c->input[(start+i)&(block_size-1U)];
		else memcpy(c->output,c->input,length);
	}else{
		algorithm=head.type==EROFS_LCLUSTER_HEAD1?c->algorithms&15U:c->algorithms>>4;
		if(algorithm!=EROFS_COMPRESSION_LZ4)return ENOTSUP;
		/* With 0padding the stream is right-aligned in its block behind zero bytes. */
		if(volume->incompat&EROFS_INCOMPAT_LZ4_0PADDING){
			while(pad<block_size&&!c->input[pad])pad++;
			if(pad==block_size)return EIO;
		}
		if((r=optical_lz4_decompress(c->input+pad,block_size-pad,c->output,length,&produced)))return r;
		if(produced!=length)return EIO;
	}
	c->output_start=start;
	c->output_length=length;
	return 0;
}

static int erofs_compressed_read(optical_node*node,uint64_t offset,void*data,size_t length){
	erofs_compressed*c=node->private;
	uint8_t*out=data;
	int r;
	if((r=mutex_lock(&c->lock)))return r;
	while(length){
		size_t inside,part;
		if(!c->output_length||offset<c->output_start||offset-c->output_start>=c->output_length)
			if((r=erofs_decode(node,c,offset)))break;
		inside=(size_t)(offset-c->output_start);
		part=MIN(length,c->output_length-inside);
		memcpy(out,c->output+inside,part);
		out+=part;
		offset+=part;
		length-=part;
	}
	mutex_unlock(&c->lock);
	return r;
}

static void erofs_compressed_release(optical_node*node){
	erofs_compressed*c=node->private;
	if(!c)return;
	free(c->meta);
	free(c->input);
	free(c->output);
	free(c);
	node->private=NULL;
}

int erofs_compressed_init(optical_node*node,uint64_t inode_end,uint8_t layout){
	erofs_volume*volume=erofs_volume_of(node->super);
	uint64_t header=(inode_end+7U)&~(uint64_t)7U;
	erofs_compressed*c;
	uint8_t raw[8];
	uint16_t advise;
	int r;
	if((r=optical_read(node->super,header,raw,sizeof(raw))))return r;
	advise=optical_le16(raw+4);
	if((raw[7]&EROFS_FRAGMENT_INODE)||(advise&EROFS_ADVISE_UNSUPPORTED)||
		(layout==EROFS_COMPRESSED_FULL&&(advise&EROFS_ADVISE_EXTENTS))){
		log_warn("%s: inode %"FMT_U64" uses unsupported compression layout (advise 0x%x)",
			node->super->disk->name,node->location,advise);
		return ENOTSUP;
	}
	if(volume->block_bits+(raw[7]&15U)>20U)return EIO;
	if(!(c=zalloc(sizeof(*c))))return ENOMEM;
	c->super=node->super;
	c->layout=layout;
	c->advise=advise;
	c->algorithms=raw[6];
	c->lcluster_bits=(uint8_t)(volume->block_bits+(raw[7]&15U));
	/* Full indexes skip two reserved entries after the header; compact ones start right after it. */
	c->index_base=header+8U+(layout==EROFS_COMPRESSED_FULL?8U:0U);
	c->total_blocks=(node->size+volume->block_size-1U)>>volume->block_bits;
	mutex_init(&c->lock,"erofs-compressed");
	c->meta=malloc(volume->block_size);
	c->input=malloc(volume->block_size);
	if(!c->meta||!c->input){
		free(c->meta);
		free(c->input);
		free(c);
		return ENOMEM;
	}
	node->private=c;
	node->read=erofs_compressed_read;
	node->release=erofs_compressed_release;
	return 0;
}
