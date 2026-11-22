/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "ntfs"
#include"ntfs.h"
#include<kernel/core/log.h>

static uint64_t ntfs_unsigned(const uint8_t*data,unsigned bytes){
	uint64_t value=0;
	for(unsigned i=0;i<bytes;i++)value|=(uint64_t)data[i]<<(i*8U);
	return value;
}

void ntfs_attr_free(ntfs_attr*attr){
	if(!attr)return;
	free(attr->resident);
	free(attr->runs);
	memzero(attr,sizeof(*attr));
}

void ntfs_attrs_free(ntfs_attr*attrs,size_t count){
	if(!attrs)return;
	for(size_t i=0;i<count;i++)ntfs_attr_free(&attrs[i]);
	free(attrs);
}

int ntfs_fixup(void*data,size_t bytes){
	uint8_t*raw=data;
	uint16_t fix_off,fix_num,stamp;
	if(bytes<NTFS_FIXUP_STRIDE)return EIO;
	fix_off=ntfs_le16(raw+4);
	fix_num=ntfs_le16(raw+6);
	if(fix_off&1U||fix_off+2U*fix_num>bytes||fix_num<2U)return EIO;
	if((uint64_t)(fix_num-1U)*NTFS_FIXUP_STRIDE!=bytes)return EIO;
	stamp=ntfs_le16(raw+fix_off);
	for(uint16_t i=1;i<fix_num;i++){
		uint8_t*end=raw+(uint64_t)i*NTFS_FIXUP_STRIDE-2U;
		if(ntfs_le16(end)!=stamp)return EIO;
		memcpy(end,raw+fix_off+2U*i,2U);
	}
	return 0;
}

int ntfs_raw_read(optical_super*super,uint64_t offset,void*data,size_t length){
	return optical_read(super,offset,data,length);
}

int ntfs_runs_read(optical_super*super,const ntfs_run*runs,size_t count,uint64_t offset,void*data,size_t length,size_t*done){
	ntfs_volume*volume=ntfs_volume_of(super);
	size_t used=0;
	if(!volume||!volume->cluster_size||!runs||!done||(!data&&length))return EINVAL;
	*done=0;
	while(used<length){
		uint64_t current,cluster;
		uint64_t inside;
		const ntfs_run*run=NULL;
		uint64_t run_end,run_bytes,cluster_lcn,at;
		if(ntfs_u64_add(offset,used,&current))return EOVERFLOW;
		cluster=current/volume->cluster_size;
		inside=current%volume->cluster_size;
		for(size_t i=0;i<count;i++){
			if(ntfs_u64_add(runs[i].vcn,runs[i].clusters,&run_end))return EOVERFLOW;
			if(cluster>=runs[i].vcn&&cluster<run_end){
				run=&runs[i];
				break;
			}
		}
		if(!run)return EIO;
		if(ntfs_u64_mul(run->clusters,volume->cluster_size,&run_bytes)||inside>=run_bytes)return EOVERFLOW;
		size_t part=(size_t)MIN((uint64_t)(length-used),run_bytes-inside);
		part=(size_t)MIN((uint64_t)part,volume->cluster_size-inside);
		if(run->sparse)memzero((uint8_t*)data+used,part);
		else{
			if(ntfs_u64_add(run->lcn,cluster-run->vcn,&cluster_lcn)||
				ntfs_u64_mul(cluster_lcn,volume->cluster_size,&at)||
				ntfs_u64_add(at,inside,&at))return EOVERFLOW;
			int r=ntfs_raw_read(super,at,(uint8_t*)data+used,part);
			if(r)return r;
		}
		used+=part;
	}
	*done=used;
	return 0;
}

static int ntfs_name_match(const uint8_t*raw,size_t bytes,size_t offset,const uint16_t*name,size_t units){
	if(!units)return raw[offset+9]==0;
	if(raw[offset+9]!=units)return false;
	size_t size=ntfs_le32(raw+offset+4),start=ntfs_le16(raw+offset+10);
	if(size>bytes-offset||start<24U||start>size||units*2U>size-start)return false;
	return !memcmp(raw+offset+start,name,units*2U);
}

static int ntfs_attr_parse(optical_super*super,const uint8_t*raw,size_t bytes,size_t offset,ntfs_attr*attr){
	ntfs_volume*volume=ntfs_volume_of(super);
	const uint8_t*base=raw+offset;
	uint32_t size;
	if(offset>bytes||bytes-offset<24U)return EIO;
	size=ntfs_le32(base+4);
	if(size<24U||size>bytes-offset)return EIO;
	attr->type=ntfs_le32(base);
	attr->flags=ntfs_le16(base+12);
	if(!base[8]){
		uint32_t data_size=ntfs_le32(base+16);
		uint16_t data_off=ntfs_le16(base+20);
		if(data_off<24U||data_off>size||data_size>size-data_off)return EIO;
		attr->size=attr->valid=data_size;
		attr->resident_size=data_size;
		if(data_size&&!(attr->resident=malloc(data_size)))return ENOMEM;
		if(data_size)memcpy(attr->resident,base+data_off,data_size);
		return 0;
	}
	if(base[8]!=1U||size<64U)return EIO;
	attr->vcn=ntfs_le64(base+16);
	attr->last_vcn=ntfs_le64(base+24);
	attr->compression=base[34];
	attr->allocated=ntfs_le64(base+40);
	if(attr->flags&(NTFS_ATTR_COMPRESSED|NTFS_ATTR_SPARSE)){
		if(size<72U)return EIO;
		attr->allocated=ntfs_le64(base+64);
	}
	attr->size=ntfs_le64(base+48);
	attr->valid=ntfs_le64(base+56);
	if(!attr->vcn&&attr->valid>attr->size)return EIO;
	if(attr->last_vcn<attr->vcn||attr->last_vcn>super->bytes/volume->cluster_size)return EIO;
	{
		size_t at=ntfs_le16(base+32);
		uint64_t previous=0,vcn=attr->vcn,maximum=super->bytes/volume->cluster_size;
		if(at<64U||at>=size)return EIO;
		while(at<size&&base[at]){
			uint8_t header=base[at++];
			unsigned length_bytes=header&15U,offset_bytes=header>>4U;
			uint64_t clusters,delta;
			bool sparse=!offset_bytes;
			if(!length_bytes||length_bytes>8U||offset_bytes>8U||at+length_bytes+offset_bytes>size)return EIO;
			clusters=ntfs_unsigned(base+at,length_bytes);
			at+=length_bytes;
			if(!clusters||attr->last_vcn==UINT64_MAX||clusters>attr->last_vcn+1U-vcn)return EIO;
			if(!sparse){
				delta=ntfs_unsigned(base+at,offset_bytes);
				if(offset_bytes<8U&&(delta&(1ULL<<(offset_bytes*8U-1U))))delta|=~((1ULL<<(offset_bytes*8U))-1U);
				if((int64_t)delta<0){
					uint64_t back=0U-delta;
					if(back>previous)return EIO;
					previous-=back;
				}else{
					if(delta>maximum-previous)return EIO;
					previous+=delta;
				}
				if(previous>=maximum||clusters>maximum-previous)return EIO;
			}
			at+=offset_bytes;
			ntfs_run*run=realloc(attr->runs,(attr->run_count+1U)*sizeof(*run));
			if(!run)return ENOMEM;
			attr->runs=run;
			attr->runs[attr->run_count++]=(ntfs_run){
				.vcn=vcn,
				.lcn=previous,
				.clusters=clusters,
				.sparse=sparse,
			};
			if(ntfs_u64_add(vcn,clusters,&vcn))return EOVERFLOW;
		}
		if(at==size||vcn!=attr->last_vcn+1U)return EIO;
	}
	return 0;
}

static size_t ntfs_attr_memory(const ntfs_attr*attr){
	return attr->resident_size+attr->run_count*sizeof(*attr->runs);
}

static int ntfs_attr_append(ntfs_attr**attrs,size_t*count,size_t*capacity,size_t*memory,ntfs_attr*attr){
	size_t used=ntfs_attr_memory(attr);
	if(*count>=NTFS_ATTR_SEGMENTS_MAX||used>NTFS_ATTR_MEMORY_MAX-*memory)return EFBIG;
	if(*count==*capacity){
		size_t next=*capacity?*capacity*2U:8U;
		if(next>NTFS_ATTR_SEGMENTS_MAX)next=NTFS_ATTR_SEGMENTS_MAX;
		if(next<=*capacity||next>SIZE_MAX/sizeof(**attrs))return EFBIG;
		ntfs_attr*list=realloc(*attrs,next*sizeof(*list));
		if(!list)return ENOMEM;
		*attrs=list;
		*capacity=next;
	}
	(*attrs)[(*count)++]=*attr;
	*memory+=used;
	memzero(attr,sizeof(*attr));
	return 0;
}

static int ntfs_collect_direct(optical_super*super,const uint8_t*raw,uint32_t type,const uint16_t*name,size_t name_units,ntfs_attr**attrs,size_t*count){
	size_t capacity=*count,offset=ntfs_le16(raw+20),used=ntfs_le32(raw+24);
	size_t memory=0;
	for(size_t i=0;i<*count;i++)memory+=ntfs_attr_memory(&(*attrs)[i]);
	if(used>ntfs_volume_of(super)->record_size||offset>=used)return EIO;
	while(offset+24U<=used){
		uint32_t current=ntfs_le32(raw+offset);
		uint32_t size=ntfs_le32(raw+offset+4);
		ntfs_attr attr;
		int r;
		if(current==NTFS_ATTR_END)break;
		if(size<24U||size>used-offset||(size&7U))return EIO;
		if((type==0xffffffffU||current==type)&&ntfs_name_match(raw,used,offset,name,name_units)){
			memzero(&attr,sizeof(attr));
			r=ntfs_attr_parse(super,raw,used,offset,&attr);
			if(!r)r=ntfs_attr_append(attrs,count,&capacity,&memory,&attr);
			if(r){ntfs_attr_free(&attr);return r;}
		}
		offset+=size;
	}
	return 0;
}

int ntfs_attrs_data(optical_super*super,ntfs_attr*attrs,size_t count,uint8_t**data,size_t*size){
	ntfs_volume*volume=ntfs_volume_of(super);
	uint64_t total=0;
	*data=NULL;
	*size=0;
	for(size_t i=0;i<count;i++)if(!attrs[i].vcn){
		total=attrs[i].size;
		break;
	}
	if(!total)return 0;
	if(total>NTFS_DIRECTORY_MAX)return EFBIG;
	if(!(*data=calloc(1,(size_t)total)))return ENOMEM;
	for(size_t i=0;i<count;i++){
		ntfs_attr*attr=&attrs[i];
			uint64_t begin;
			if(ntfs_u64_mul(attr->vcn,volume->cluster_size,&begin)){
				free(*data);
				*data=NULL;
				return EOVERFLOW;
			}
		if(begin>=total)continue;
		if(attr->resident){
			size_t length=(size_t)MIN((uint64_t)attr->resident_size,total-begin);
			memcpy(*data+begin,attr->resident,length);
		}else{
			size_t done=0,length=(size_t)MIN(attr->allocated,total-begin);
			int r=ntfs_runs_read(super,attr->runs,attr->run_count,begin,*data+begin,length,&done);
			if(r||done!=length){
				free(*data);
				*data=NULL;
				return r?:EIO;
			}
		}
	}
	*size=(size_t)total;
	return 0;
}

static int ntfs_attr_list(optical_super*super,const uint8_t*raw,uint8_t**data,size_t*size){
	ntfs_attr*attrs=NULL;
	size_t count=0;
	int r;
	if((r=ntfs_collect_direct(super,raw,NTFS_ATTR_LIST,NULL,0,&attrs,&count)))goto out;
	if(!count){
		r=ENOENT;
		goto out;
	}
	r=ntfs_attrs_data(super,attrs,count,data,size);
out:
	ntfs_attrs_free(attrs,count);
	return r;
}

static int ntfs_attr_by_id(optical_super*super,const uint8_t*raw,uint32_t type,uint16_t id,ntfs_attr*attr,bool*matched){
	size_t offset=ntfs_le16(raw+20),used=ntfs_le32(raw+24);
	*matched=false;
	if(used>ntfs_volume_of(super)->record_size||offset>=used)return EIO;
	while(offset+24U<=used){
		uint32_t current=ntfs_le32(raw+offset);
		uint32_t size=ntfs_le32(raw+offset+4);
		if(current==NTFS_ATTR_END)break;
		if(size<24U||size>used-offset)return EIO;
		if(current==type&&ntfs_le16(raw+offset+14)==id){
			*matched=true;
			return ntfs_attr_parse(super,raw,used,offset,attr);
		}
		offset+=size;
	}
	return 0;
}

int ntfs_attr_segments(ntfs_volume*volume,optical_super*super,uint64_t record,const uint8_t*raw,uint32_t type,const uint16_t*name,size_t name_units,ntfs_attr**attrs,size_t*count){
	uint8_t*list=NULL;
	size_t list_size=0,offset=0,capacity=0,entries=0,reads=0,memory=0;
	int r;
	*attrs=NULL;
	*count=0;
	if((r=ntfs_collect_direct(super,raw,type,name,name_units,attrs,count)))goto fail;
	capacity=*count;
	for(size_t i=0;i<*count;i++)memory+=ntfs_attr_memory(&(*attrs)[i]);
	r=ntfs_attr_list(super,raw,&list,&list_size);
	if(r==ENOENT)r=0;
	if(r)goto fail;
	while(list&&offset+0x1aU<=list_size){
		uint32_t entry_type=ntfs_le32(list+offset);
		uint16_t entry_size=ntfs_le16(list+offset+4);
		uint8_t name_length=list[offset+6],name_offset=list[offset+7];
		uint64_t vcn=ntfs_le64(list+offset+8);
		uint64_t ref=ntfs_ref_record(list+offset+16);
		uint16_t id=ntfs_le16(list+offset+24);
		bool match=entry_type==type;
		if(entry_size<0x1aU||entry_size>list_size-offset){r=EIO;goto fail;}
		if(++entries>NTFS_ATTR_LIST_ENTRIES_MAX){r=EFBIG;goto fail;}
		if(match&&name_units){
			if(name_length!=name_units||name_offset+name_units*2U>entry_size)match=false;
			else if(memcmp(list+offset+name_offset,name,name_units*2U))match=false;
		}else if(match&&name_length)match=false;
		if(match&&ref!=record){
			uint8_t*ext=NULL;
			ntfs_attr attr;
			bool found;
			if(++reads>NTFS_ATTR_EXTERNAL_READS_MAX){r=EFBIG;goto fail;}
			if((r=ntfs_record_read(volume,super,ref,&ext)))goto fail;
			memzero(&attr,sizeof(attr));
			r=ntfs_attr_by_id(super,ext,type,id,&attr,&found);
			free(ext);
			if(r){ntfs_attr_free(&attr);goto fail;}
			if(found&&vcn>=attr.vcn&&vcn<=attr.last_vcn){
				if((r=ntfs_attr_append(attrs,count,&capacity,&memory,&attr))){ntfs_attr_free(&attr);goto fail;}
			}else ntfs_attr_free(&attr);
		}
		offset+=entry_size;
	}
	for(size_t i=1;i<*count;i++){
		ntfs_attr attr=(*attrs)[i];
		size_t at=i;
		while(at&&(*attrs)[at-1].vcn>attr.vcn){
			(*attrs)[at]=(*attrs)[at-1];
			at--;
		}
		(*attrs)[at]=attr;
	}
	free(list);
	return 0;
fail:
	free(list);
	ntfs_attrs_free(*attrs,*count);
	*attrs=NULL;
	*count=0;
	return r;
}

int ntfs_record_read(ntfs_volume*volume,optical_super*super,uint64_t record,uint8_t**output){
	uint8_t*raw;
	uint64_t offset;
	size_t done=0;
	int r;
	*output=NULL;
	if(record>UINT64_MAX/volume->record_size)return EOVERFLOW;
	offset=record*volume->record_size;
	if(!(raw=malloc(volume->record_size)))return ENOMEM;
	if(volume->mft_runs&&volume->mft_run_count){
		r=ntfs_runs_read(super,volume->mft_runs,volume->mft_run_count,offset,raw,volume->record_size,&done);
		if(!r&&done!=volume->record_size)r=EIO;
	}else{
		uint64_t at;
		if(ntfs_u64_mul(volume->mft_cluster,volume->cluster_size,&at)||
			ntfs_u64_add(at,offset,&at))r=EOVERFLOW;
		else r=ntfs_raw_read(super,at,raw,volume->record_size);
	}
	if(r)goto fail;
	if(memcmp(raw,"FILE",4)){
		r=EIO;
		goto fail;
	}
	if((r=ntfs_fixup(raw,volume->record_size)))goto fail;
	if(ntfs_le16(raw+20)<48U||ntfs_le32(raw+24)>volume->record_size||
		ntfs_le16(raw+20)>=ntfs_le32(raw+24)){
		r=EIO;
		goto fail;
	}
	*output=raw;
	return 0;
fail:
	free(raw);
	return r;
}

int ntfs_load_metadata(optical_super*super,uint64_t record,ntfs_attr**attrs,size_t*count){
	ntfs_volume*volume=ntfs_volume_of(super);
	uint8_t*raw=NULL;
	int r;
	*attrs=NULL;
	*count=0;
	if((r=ntfs_record_read(volume,super,record,&raw)))return r;
	r=ntfs_collect_direct(super,raw,0xffffffffU,NULL,0,attrs,count);
	free(raw);
	return r;
}

static int64_t ntfs_time(uint64_t value,uint64_t*nsec){
	if(!value)return 0;
	if(nsec)*nsec=(value%10000000U)*100U;
	return (int64_t)(value/10000000U)-11644473600LL;
}

static void ntfs_times_from_standard(optical_node*node,const uint8_t*data,size_t size){
	uint64_t nsec=0;
	if(size<0x30U)return;
	node->birth=ntfs_time(ntfs_le64(data),NULL);
	node->times.modify=ntfs_time(ntfs_le64(data+8),&node->times.modify_nsec);
	node->times.change=ntfs_time(ntfs_le64(data+16),&node->times.change_nsec);
	node->times.access=ntfs_time(ntfs_le64(data+24),&nsec);
	node->times.access_nsec=nsec;
}

static int ntfs_map_data(optical_super*super,optical_node*node,ntfs_attr*attrs,size_t count){
	ntfs_volume*volume=ntfs_volume_of(super);
	ntfs_attr*first=NULL;
	for(size_t i=0;i<count;i++)if(!attrs[i].vcn){
		first=&attrs[i];
		break;
	}
	if(!first){
		if(!count){
			node->size=0;
			return 0;
		}
		return EIO;
	}
	if(first->flags&NTFS_ATTR_ENCRYPTED)return ENOKEY;
	if(first->resident){
		node->size=first->resident_size;
		node->allocated=first->resident_size;
		if(first->resident_size){
			if(!(node->inline_data=malloc(first->resident_size)))return ENOMEM;
			memcpy(node->inline_data,first->resident,first->resident_size);
			node->inline_size=first->resident_size;
		}
		return 0;
	}
	node->size=0;
	node->allocated=0;
	if(first->flags&NTFS_ATTR_COMPRESSED){
		if(first->compression!=4U||volume->cluster_size>4096U)return EOPNOTSUPP;
		for(size_t i=0;i<count;i++)for(size_t r=0;r<attrs[i].run_count;r++){
			ntfs_run*run=&attrs[i].runs[r];
			uint64_t length,offset;
			if(ntfs_u64_mul(run->clusters,volume->cluster_size,&length)||
				(!run->sparse&&ntfs_u64_mul(run->lcn,volume->cluster_size,&offset)))return EOVERFLOW;
			if(run->sparse)offset=0;
			if(run->vcn!=node->size/volume->cluster_size)return EIO;
			int error=optical_node_extent(node,offset,length,run->sparse);
			if(error)return error;
		}
		node->size=first->size;
		node->allocated=first->allocated;
		if((node->private=zalloc(sizeof(ntfs_compression)))==NULL)return ENOMEM;
		((ntfs_compression*)node->private)->unit_size=volume->cluster_size<<MIN((unsigned)first->compression,8U);
		((ntfs_compression*)node->private)->valid=first->valid;
		node->read=ntfs_compressed_read;
		node->release=ntfs_compressed_release;
		return 0;
	}
	for(size_t i=0;i<count;i++)for(size_t r=0;r<attrs[i].run_count;r++){
		ntfs_run*run=&attrs[i].runs[r];
		uint64_t offset,length,physical=0;
		if(ntfs_u64_mul(run->vcn,volume->cluster_size,&offset)||
			ntfs_u64_mul(run->clusters,volume->cluster_size,&length)||
			(!run->sparse&&ntfs_u64_mul(run->lcn,volume->cluster_size,&physical)))return EOVERFLOW;
		if(offset>=first->valid)continue;
		length=MIN(length,first->valid-offset);
		if(offset>node->size){
			int error=optical_node_extent(node,0,offset-node->size,true);
			if(error)return error;
		}
		if(offset<node->size){
			uint64_t skip=node->size-offset;
			if(skip>=length)continue;
			if(run->sparse)length-=skip;
			else{
				/* A segment overlap is corruption rather than a second mapping. */
				return EIO;
			}
		}
		int error=optical_node_extent(node,run->sparse?0:physical,length,run->sparse);
		if(error)return error;
	}
	if(node->size<first->valid){
		int error=optical_node_extent(node,0,first->valid-node->size,true);
		if(error)return error;
	}
	if(node->size<first->size){
		int error=optical_node_extent(node,0,first->size-node->size,true);
		if(error)return error;
	}
	node->allocated=first->allocated;
	return 0;
}

static int ntfs_load_reparse(optical_node*node,ntfs_attr*attrs,size_t count){
	for(size_t i=0;i<count;i++){
		ntfs_attr*attr=&attrs[i];
		uint32_t tag;
		uint16_t data_length,print_offset,print_length,path_offset;
		const uint8_t*path;
		uint8_t*data=attr->resident;
		size_t size=attr->resident_size;
		if(!data||size<8U)continue;
		tag=ntfs_le32(data);
		if(tag!=NTFS_REPARSE_SYMLINK&&tag!=NTFS_REPARSE_MOUNT_POINT)continue;
		data_length=ntfs_le16(data+4);
		if((size_t)data_length+8U>size)continue;
		path_offset=tag==NTFS_REPARSE_SYMLINK?0x14U:0x10U;
		if(size<path_offset||8U+data_length<path_offset)return EIO;
		print_offset=ntfs_le16(data+12);
		print_length=ntfs_le16(data+14);
		if((uint64_t)path_offset+print_offset+print_length>8U+data_length||(print_length&1U))continue;
		path=data+path_offset+print_offset;
		if(!print_length)continue;
		if(!(node->link=malloc((size_t)print_length/2U*4U+1U)))return ENOMEM;
		size_t used=0;
		if(optical_utf16_to_utf8((const uint16_t*)path,print_length/2U,node->link,(size_t)print_length/2U*4U+1U,&used)){
			free(node->link);
			node->link=NULL;
			return EILSEQ;
		}
		for(size_t j=0;j<used;j++)if(node->link[j]=='\\')node->link[j]='/';
		if(tag==NTFS_REPARSE_MOUNT_POINT){
			char*colon=strchr(node->link,':');
			char*target=colon?colon+1:NULL;
			size_t parents=node->depth?node->depth-1U:0,length;
			char*translated;
			if(!target||parents>SIZE_MAX/3U){
				free(node->link);
				node->link=NULL;
				return EINVAL;
			}
			if(*target=='/')target++;
			length=strlen(target);
			if(parents*3U+length+1U>FILE_PATH_MAX){
				free(node->link);
				node->link=NULL;
				return ENAMETOOLONG;
			}
			if(!(translated=malloc(parents*3U+length+1U))){
				free(node->link);
				node->link=NULL;
				return ENOMEM;
			}
			for(size_t j=0;j<parents;j++)memcpy(translated+j*3U,"../",3U);
			memcpy(translated+parents*3U,target,length+1U);
			free(node->link);
			node->link=translated;
		}
		node->type=FILE_SYMLINK;
		node->mode=S_IFLNK|0777;
		return 0;
	}
	return 0;
}

static int ntfs_load_record_depth(optical_super*super,uint64_t record,
	unsigned depth,optical_node**output);

int ntfs_load_entry(optical_node*directory,uint64_t record,optical_node**node){
	if(!directory||!node)return EINVAL;
	return ntfs_load_record_depth(directory->super,record,directory->depth+1U,node);
}

static int ntfs_load_interix(optical_node*node){
	static const char magic[]="IntxLNK\1";
	size_t units,used=0;
	if(!node->inline_data||node->inline_size<sizeof(magic)-1U)return 0;
	if(memcmp(node->inline_data,magic,sizeof(magic)-1U))return 0;
	if((node->inline_size-(sizeof(magic)-1U))&1U)return EIO;
	units=(node->inline_size-(sizeof(magic)-1U))/2U;
	if(!(node->link=malloc(units*4U+1U)))return ENOMEM;
	if(optical_utf16_to_utf8((const uint16_t*)(node->inline_data+sizeof(magic)-1U),
		units,node->link,units*4U+1U,&used)){
		free(node->link);
		node->link=NULL;
		return EILSEQ;
	}
	for(size_t i=0;i<used;i++)if(node->link[i]=='\\')node->link[i]='/';
	node->type=FILE_SYMLINK;
	node->mode=S_IFLNK|0777;
	return 0;
}

static int ntfs_load_record_depth(optical_super*super,uint64_t record,
	unsigned depth,optical_node**output){
	ntfs_volume*volume=ntfs_volume_of(super);
	ntfs_attr*data_attrs=NULL,*standard=NULL,*reparse=NULL;
	size_t data_count=0,standard_count=0,reparse_count=0;
	uint8_t*raw=NULL;
	optical_node*node;
	uint16_t flags;
	int r;
	*output=NULL;
	if((r=ntfs_record_read(volume,super,record,&raw)))return r;
	flags=ntfs_le16(raw+22);
	if(!(flags&1U)){
		r=EIO;
		goto out;
	}
	if(!(node=optical_node_new(super,record))){r=ENOMEM;goto out;}
	node->ino=record+2U;
	node->depth=depth;
	node->mode=(flags&2U)?S_IFDIR|0555:S_IFREG|0444;
	node->type=(flags&2U)?FILE_FOLDER:FILE_NORMAL;
	if((r=ntfs_attr_segments(volume,super,record,raw,NTFS_ATTR_STANDARD,NULL,0,&standard,&standard_count)))goto fail;
	if(standard_count&&standard[0].resident)ntfs_times_from_standard(node,standard[0].resident,standard[0].resident_size);
	if(standard_count&&standard[0].resident&&standard[0].resident_size>=0x24U){
		uint32_t attributes=ntfs_le32(standard[0].resident+0x20);
		if(attributes&NTFS_FILE_DIRECTORY){
			node->type=FILE_FOLDER;
			node->mode=(node->mode&S_IFMT)|0555;
		}
		if(attributes&NTFS_FILE_READONLY)node->mode&=~0222;
	}
	if((r=ntfs_attr_segments(volume,super,record,raw,NTFS_ATTR_REPARSE,NULL,0,&reparse,&reparse_count)))goto fail;
	if((r=ntfs_load_reparse(node,reparse,reparse_count)))goto fail;
	if(node->type==FILE_FOLDER){
		if((r=ntfs_load_directory(super,record,node)))goto fail;
	}else if(node->type==FILE_NORMAL){
		if((r=ntfs_attr_segments(volume,super,record,raw,NTFS_ATTR_DATA,NULL,0,&data_attrs,&data_count)))goto fail;
		if((r=ntfs_map_data(super,node,data_attrs,data_count)))goto fail;
		if((r=ntfs_load_interix(node)))goto fail;
	}
	free(raw);
	ntfs_attrs_free(standard,standard_count);
	ntfs_attrs_free(reparse,reparse_count);
	ntfs_attrs_free(data_attrs,data_count);
	*output=node;
	return 0;
fail:
	optical_node_put(node);
out:
	free(raw);
	ntfs_attrs_free(standard,standard_count);
	ntfs_attrs_free(reparse,reparse_count);
	ntfs_attrs_free(data_attrs,data_count);
	return r;
}

int ntfs_load_record(optical_super*super,uint64_t record,optical_node**output){
	return ntfs_load_record_depth(super,record,0,output);
}

int ntfs_load_upcase(optical_super*super){
	ntfs_volume*volume=ntfs_volume_of(super);
	ntfs_attr*attrs=NULL;
	uint8_t*data=NULL;
	size_t count=0,size=0;
	int r;
	{
		uint8_t*raw=NULL;
		if((r=ntfs_record_read(volume,super,NTFS_MFT_UPCASE,&raw)))return r;
		r=ntfs_attr_segments(volume,super,NTFS_MFT_UPCASE,raw,NTFS_ATTR_DATA,NULL,0,&attrs,&count);
		free(raw);
		if(r)goto out;
	}
	if((r=ntfs_attrs_data(super,attrs,count,&data,&size)))goto out;
	if(size<65536U*2U||(size&1U)){
		r=EINVAL;
		goto out;
	}
	if(!(volume->upcase=malloc(65536U*sizeof(uint16_t)))){
		r=ENOMEM;
		goto out;
	}
	for(size_t i=0;i<65536U;i++)volume->upcase[i]=ntfs_le16(data+i*2U);
out:
	free(data);
	ntfs_attrs_free(attrs,count);
	return r;
}

bool ntfs_name_equal(optical_super*super,const char*left,const char*right){
	ntfs_volume*volume=ntfs_volume_of(super);
	uint16_t a[NTFS_NAME_MAX+1],b[NTFS_NAME_MAX+1];
	size_t al=0,bl=0;
	if(!volume||!volume->upcase)return false;
	if(optical_utf8_to_utf16(left,a,ARRAYLEN(a),&al)||optical_utf8_to_utf16(right,b,ARRAYLEN(b),&bl))return false;
	if(al!=bl)return false;
	for(size_t i=0;i<al;i++)if(volume->upcase[a[i]]!=volume->upcase[b[i]])return false;
	return true;
}
