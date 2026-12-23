// SPDX-License-Identifier: LGPL-3.0-or-later

#include"../fat.h"

#define FAT_RECOVER_MAX_DEPTH 128U
#define FAT_RECOVER_MIN_NODES 65536U
#define FAT_REF_MARKED 1U
#define FAT_REF_DELETED 2U
#define FAT_REF_TXN_ZERO 4U
#define FAT_REF_ZERO 8U

typedef struct fat_recover_ref{
	uint64_t short_hash;
	uint64_t name_hash;
	uint32_t parent;
	uint32_t index;
	uint32_t start;
	uint32_t flags;
}fat_recover_ref;

_Static_assert(sizeof(fat_recover_ref)<=32,"FAT recovery refs stay compact");

typedef struct fat_recover_frame{
	fat_node dir;
	uint32_t index;
	uint32_t depth;
}fat_recover_frame;

enum recover_sort_mode{
	RECOVER_SORT_SHORT,
	RECOVER_SORT_START,
	RECOVER_SORT_NAME,
};

static uint32_t recover_eoc(fat_super*sb){
	switch(sb->kind){
		case FAT_KIND_12:return 0x0fffU;
		case FAT_KIND_16:return 0xffffU;
		default:return 0x0fffffffU;
	}
}

static bool recover_bit(const uint8_t*bits,uint32_t bit){
	return bits[bit/8U]&(uint8_t)(1U<<(bit%8U));
}

static void recover_set(uint8_t*bits,uint32_t bit){
	bits[bit/8U]|=(uint8_t)(1U<<(bit%8U));
}

static uint64_t recover_entry_offset(fat_super*sb,uint32_t cluster){
	if(sb->kind==FAT_KIND_12)return cluster+cluster/2U;
	if(sb->kind==FAT_KIND_16)return (uint64_t)cluster*2U;
	return (uint64_t)cluster*4U;
}

static uint32_t recover_ref_start(const fat_recover_ref*ref){
	return (ref->flags&FAT_REF_TXN_ZERO)?0:ref->start;
}

static uint64_t recover_hash_bytes(const void*data,size_t len){
	const uint8_t*p=data;
	uint64_t hash=0xcbf29ce484222325ULL;
	for(size_t i=0;i<len;i++){
		hash^=p[i];
		hash*=0x100000001b3ULL;
	}
	return hash;
}

static uint64_t recover_hash_name(const char*name){
	uint64_t hash=0xcbf29ce484222325ULL;
	for(const uint8_t*p=(const uint8_t*)name;*p;p++){
		uint8_t c=*p;
		if(c<0x80)c=(uint8_t)tolower(c);
		hash^=c;
		hash*=0x100000001b3ULL;
	}
	return hash;
}

static uint32_t recover_node_limit(fat_super*sb){
	uint64_t per=(uint64_t)sb->bytes_per_sector*sb->sectors_per_cluster/
		FAT_DIRENT_SIZE;
	uint64_t limit=(uint64_t)sb->data_clusters*per+sb->root_entries;
	if(limit<FAT_RECOVER_MIN_NODES)limit=FAT_RECOVER_MIN_NODES;
	if(limit>UINT32_MAX)limit=UINT32_MAX;
	return (uint32_t)limit;
}

static int recover_add(
	fat_recover_ref**refs,size_t*count,size_t*capacity,
	const fat_dirent*de
){
	fat_recover_ref*next;
	if(*count==*capacity){
		size_t want=*capacity?*capacity*2U:64U;
		if(!(next=realloc(*refs,want*sizeof(*next))))RET(ENOMEM);
		*refs=next,*capacity=want;
	}
	(*refs)[*count]=(fat_recover_ref){
		.short_hash=recover_hash_bytes(de->short_name,11),
		.name_hash=recover_hash_name(de->name),
		.parent=de->parent_cluster,
		.index=de->index,
		.start=de->start,
		.flags=(de->attr&FAT_ATTR_TRANSACTION)?FAT_REF_MARKED:0,
	};
	(*count)++;
	return 0;
}

static void recover_parent(fat_node*parent,fat_super*sb,uint32_t cluster){
	memzero(parent,sizeof(*parent));
	parent->sb=sb,parent->directory=true,parent->start=cluster;
	parent->root=sb->kind!=FAT_KIND_32&&!cluster;
}

static void recover_dir(fat_node*dir,fat_super*sb,uint32_t cluster){
	memzero(dir,sizeof(*dir));
	dir->sb=sb,dir->directory=true,dir->start=cluster;
}

static int recover_chain(fat_super*sb,uint32_t start,uint8_t*used){
	uint32_t cluster=start,value,steps=0;
	int r;
	if(!fat_cluster_valid(sb,start))RET(EIO);
	for(;;){
		if(recover_bit(used,cluster))RET(EIO);
		recover_set(used,cluster);
		if(++steps>sb->max_cluster)RET(ELOOP);
		if((r=fat_entry_get(sb,cluster,&value))!=0)return r;
		if(fat_value_eoc(sb,value))return 0;
		if(
			fat_value_bad(sb,value)||fat_value_reserved(sb,value)||
			!fat_cluster_valid(sb,value)||value==cluster
		){
			if(value==cluster)RET(EIO);
			return fat_entry_set(sb,cluster,recover_eoc(sb));
		}
		cluster=value;
	}
}

static int recover_file_chain(fat_super*sb,const fat_dirent*de,uint8_t*used){
	size_t bytes=(size_t)sb->bytes_per_sector*sb->sectors_per_cluster;
	uint32_t need,cluster=de->start;
	int r;
	if(!bytes)RET(EIO);
	need=(uint32_t)(((uint64_t)de->size+bytes-1U)/bytes);
	if(!need)return 0;
	if(!fat_cluster_valid(sb,de->start)||need>sb->data_clusters)RET(EIO);
	for(uint32_t i=0;i<need;i++){
		uint32_t next;
		if(recover_bit(used,cluster))RET(EIO);
		recover_set(used,cluster);
		if((r=fat_entry_get(sb,cluster,&next))!=0)return r;
		if(i+1==need){
			if(fat_value_eoc(sb,next))return 0;
			return fat_entry_set(sb,cluster,recover_eoc(sb));
		}
		if(
			fat_value_eoc(sb,next)||fat_value_bad(sb,next)||
			fat_value_reserved(sb,next)||!fat_cluster_valid(sb,next)||
			next==cluster
		)RET(EIO);
		cluster=next;
	}
	return 0;
}

static int recover_ref_dirent(
	fat_super*sb,const fat_recover_ref*ref,fat_dirent*de
){
	fat_node parent;
	recover_parent(&parent,sb,ref->parent);
	return fat_dir_dirent_at(&parent,ref->index,de);
}

static int recover_ref_location_compare(const void*a,const void*b){
	const fat_recover_ref*x=a,*y=b;
	if(x->parent!=y->parent)return x->parent<y->parent?-1:1;
	if(x->index!=y->index)return x->index<y->index?-1:1;
	return 0;
}

static const fat_recover_ref*recover_ref_find(
	const fat_recover_ref*refs,size_t count,uint32_t parent,uint32_t index
){
	size_t lo=0,hi=count;
	while(lo<hi){
		size_t mid=lo+(hi-lo)/2U;
		const fat_recover_ref*ref=&refs[mid];
		if(ref->parent<parent||(ref->parent==parent&&ref->index<index))lo=mid+1U;
		else hi=mid;
	}
	if(lo<count&&refs[lo].parent==parent&&refs[lo].index==index)return &refs[lo];
	return NULL;
}

static bool recover_ref_is_deleted(
	const fat_recover_ref*refs,size_t count,const fat_dirent*de
){
	const fat_recover_ref*ref;
	if(!refs||!de)return false;
	ref=recover_ref_find(refs,count,de->parent_cluster,de->index);
	return ref&&(ref->flags&FAT_REF_DELETED);
}

static bool recover_ref_is_zero(
	const fat_recover_ref*refs,size_t count,const fat_dirent*de
){
	const fat_recover_ref*ref;
	if(!refs||!de)return false;
	ref=recover_ref_find(refs,count,de->parent_cluster,de->index);
	return ref&&(ref->flags&FAT_REF_ZERO);
}

static int recover_validate_chain(fat_super*sb,uint32_t start,uint8_t*used){
	uint32_t cluster=start,value,steps=0;
	int r;
	if(!fat_cluster_valid(sb,start))RET(EIO);
	for(;;){
		if(recover_bit(used,cluster))RET(EIO);
		recover_set(used,cluster);
		if(++steps>sb->max_cluster)RET(ELOOP);
		if((r=fat_entry_get(sb,cluster,&value))!=0)return r;
		if(fat_value_eoc(sb,value))return 0;
		if(
			fat_value_bad(sb,value)||fat_value_reserved(sb,value)||
			!fat_cluster_valid(sb,value)||value==cluster
		)RET(EIO);
		cluster=value;
	}
}

static int recover_validate_file_chain(
	fat_super*sb,const fat_dirent*de,uint8_t*used
){
	size_t bytes=(size_t)sb->bytes_per_sector*sb->sectors_per_cluster;
	uint32_t need,cluster=de->start;
	int r;
	if(!bytes)RET(EIO);
	need=(uint32_t)(((uint64_t)de->size+bytes-1U)/bytes);
	if(!need||!fat_cluster_valid(sb,cluster)||need>sb->data_clusters)RET(EIO);
	for(uint32_t i=0;i<need;i++){
		uint32_t next;
		if(recover_bit(used,cluster))RET(EIO);
		recover_set(used,cluster);
		if((r=fat_entry_get(sb,cluster,&next))!=0)return r;
		if(i+1U==need){
			if(!fat_value_eoc(sb,next))RET(EIO);
			return 0;
		}
		if(fat_value_eoc(sb,next)||fat_value_bad(sb,next)||
			fat_value_reserved(sb,next)||!fat_cluster_valid(sb,next)||
			next==cluster)RET(EIO);
		cluster=next;
	}
	return EIO;
}

static int recover_validate_dotdot(
	fat_super*sb,uint32_t cluster,uint32_t parent
){
	uint8_t raw[32];
	uint64_t off=fat_cluster_offset(sb,cluster)+32U;
	int r;
	if((r=fat_raw_read(sb,off,raw,sizeof(raw)))!=0)return r;
	if(!fat_dotdot_valid(raw))RET(EIO);
	if(fat_get_le16(raw+20)!=(uint16_t)(parent>>16)||
		fat_get_le16(raw+26)!=(uint16_t)parent)RET(EIO);
	return 0;
}

static int recover_validate_walk(
	fat_super*sb,fat_node*dir,const fat_recover_ref*refs,size_t count,
	uint8_t*used,uint8_t*visited
){
	fat_recover_frame*stack;
	uint32_t limit=recover_node_limit(sb);
	size_t top=0,nodes=0;
	int r=0;
	if(unlikely(!(stack=malloc(
		(FAT_RECOVER_MAX_DEPTH+1U)*sizeof(*stack)
	))))RET(ENOMEM);
	stack[0].dir=*dir,stack[0].index=0,stack[0].depth=0,top=1;
	if(sb->kind==FAT_KIND_32&&fat_cluster_valid(sb,dir->start)){
		if((r=recover_validate_chain(sb,dir->start,used)))goto out;
		recover_set(visited,dir->start);
	}
	while(top){
		fat_recover_frame*frame=&stack[top-1];
		fat_dirent de;
		r=fat_dir_nth(&frame->dir,frame->index,&de);
		if(r==ENOENT){top--;continue;}
		if(r)goto out;
		frame->index++;
		if(unlikely(++nodes>limit)){r=EIO;goto out;}
		if(!strcmp(de.name,".")||!strcmp(de.name,".."))continue;
		if(recover_ref_is_deleted(refs,count,&de))continue;
		if(recover_ref_is_zero(refs,count,&de))continue;
		if(
			(de.attr&FAT_ATTR_TRANSACTION)&&
			!(de.attr&FAT_ATTR_DIRECTORY)&&
			(de.start&FAT_TXN_ZERO_START)
		)continue;
		if(de.attr&FAT_ATTR_DIRECTORY){
			fat_recover_frame*child;
			if(!fat_cluster_valid(sb,de.start)||recover_bit(visited,de.start)){
				r=EIO;
				goto out;
			}
			if((r=recover_validate_dotdot(sb,de.start,frame->dir.start)))goto out;
			if((r=recover_validate_chain(sb,de.start,used)))goto out;
			if(frame->depth>=FAT_RECOVER_MAX_DEPTH){r=EIO;goto out;}
			recover_set(visited,de.start);
			child=&stack[top++];
			recover_dir(&child->dir,sb,de.start);
			child->index=0,child->depth=frame->depth+1U;
			continue;
		}
		if(!de.start){
			if(de.size){r=EIO;goto out;}
			continue;
		}
		if((r=recover_validate_chain(sb,de.start,used)))goto out;
	}
	r=0;
out:
	free(stack);
	return r;
}

static int recover_delete(fat_super*sb,const fat_recover_ref*ref){
	fat_node parent;
	fat_dirent de;
	int r;
	recover_parent(&parent,sb,ref->parent);
	if((r=fat_dir_dirent_at(&parent,ref->index,&de))!=0)return r;
	return fat_dir_delete(&parent,&de);
}

static int recover_clear_marker(fat_super*sb,const fat_recover_ref*ref){
	fat_node parent;
	uint8_t raw[32];
	int r;
	recover_parent(&parent,sb,ref->parent);
	if((r=fat_dir_slot_read(sb,&parent,ref->index,raw))!=0)return r;
	if(!(raw[11]&FAT_ATTR_TRANSACTION))return 0;
	raw[11]&=(uint8_t)~FAT_ATTR_TRANSACTION;
	if(ref->flags&FAT_REF_TXN_ZERO){
		fat_put_le16(raw+20,0);
		fat_put_le16(raw+26,0);
		fat_put_le32(raw+28,0);
	}
	return fat_dir_slot_write(sb,&parent,ref->index,raw);
}

static int recover_name_compare(const char*a,const char*b){
	uint8_t x,y;
	while(*a&&*b){
		x=(uint8_t)*a++,y=(uint8_t)*b++;
		if(x<0x80)x=(uint8_t)tolower(x);
		if(y<0x80)y=(uint8_t)tolower(y);
		if(x!=y)return x<y?-1:1;
	}
	return *a?1:*b?-1:0;
}

static bool recover_name_equal(const char*a,const char*b){
	return recover_name_compare(a,b)==0;
}

static int recover_sort_compare(
	const fat_recover_ref*refs,uint32_t a,uint32_t b,unsigned mode
){
	const fat_recover_ref*x=&refs[a],*y=&refs[b];
	if(mode==RECOVER_SORT_SHORT){
		if(x->parent!=y->parent)return x->parent<y->parent?-1:1;
		if(x->short_hash!=y->short_hash)
			return x->short_hash<y->short_hash?-1:1;
		return x->index<y->index?-1:x->index>y->index?1:0;
	}
	if(mode==RECOVER_SORT_START){
		uint32_t xs=recover_ref_start(x),ys=recover_ref_start(y);
		if(xs!=ys)return xs<ys?-1:1;
		return x->index<y->index?-1:x->index>y->index?1:0;
	}
	if(x->parent!=y->parent)return x->parent<y->parent?-1:1;
	if(x->name_hash!=y->name_hash)
		return x->name_hash<y->name_hash?-1:1;
	return x->index<y->index?-1:x->index>y->index?1:0;
}

static void recover_sort_indices(
	uint32_t*order,uint32_t*tmp,size_t count,
	const fat_recover_ref*refs,unsigned mode
){
	for(size_t i=0;i<count;i++)order[i]=(uint32_t)i;
	for(size_t width=1;width<count;width*=2U){
		for(size_t left=0;left<count;left+=width*2U){
			size_t mid=MIN(left+width,count);
			size_t right=MIN(left+width*2U,count);
			size_t a=left,b=mid,k=left;
			while(a<mid&&b<right){
				if(recover_sort_compare(
					refs,order[a],order[b],mode
				)<=0)tmp[k++]=order[a++];
				else tmp[k++]=order[b++];
			}
			while(a<mid)tmp[k++]=order[a++];
			while(b<right)tmp[k++]=order[b++];
		}
		memcpy(order,tmp,count*sizeof(*order));
	}
}

static int recover_clear_zero_chain(fat_super*sb,const fat_dirent*de){
	fat_node parent;
	uint8_t raw[32];
	int r;
	recover_parent(&parent,sb,de->parent_cluster);
	if((r=fat_dir_slot_read(sb,&parent,de->index,raw)))return r;
	fat_put_le16(raw+20,0),fat_put_le16(raw+26,0);
	fat_put_le32(raw+28,0);
	return fat_dir_slot_write(sb,&parent,de->index,raw);
}

static int recover_collect(
	fat_super*sb,fat_node*dir,fat_recover_ref**refs,
	size_t*count,size_t*capacity,uint8_t*visited
){
	fat_recover_frame*stack;
	uint32_t limit=recover_node_limit(sb);
	size_t top=0,nodes=0;
	int r=0;
	if(unlikely(!(stack=malloc(
		(FAT_RECOVER_MAX_DEPTH+1U)*sizeof(*stack)
	))))RET(ENOMEM);
	stack[0].dir=*dir;
	stack[0].index=0;
	stack[0].depth=0;
	top=1;
	if(sb->kind==FAT_KIND_32&&fat_cluster_valid(sb,dir->start))
		recover_set(visited,dir->start);
	while(top){
		fat_recover_frame*frame=&stack[top-1];
		fat_dirent de;
		r=fat_dir_nth(&frame->dir,frame->index,&de);
		if(r==ENOENT){
			top--;
			continue;
		}
		if(r)goto out;
		frame->index++;
		if(unlikely(++nodes>limit)){
			log_warn(
				"FAT recovery stopped: node count exceeds %u",
				limit
			);
			r=EIO;
			goto out;
		}
		if(!strcmp(de.name,".")||!strcmp(de.name,".."))continue;
		if(
			(de.attr&FAT_ATTR_TRANSACTION)&&
			!(de.attr&FAT_ATTR_DIRECTORY)&&
			(de.start&FAT_TXN_ZERO_START)
		){
			if(unlikely(de.size>UINT16_MAX)){
				r=EIO;
				goto out;
			}
			if((r=recover_add(refs,count,capacity,&de)))goto out;
			(*refs)[*count-1].flags|=
				FAT_REF_TXN_ZERO|((uint32_t)de.size<<16);
			continue;
		}
		if(!(de.attr&FAT_ATTR_DIRECTORY)&&!de.size&&de.start){
			if((r=recover_add(refs,count,capacity,&de)))goto out;
			(*refs)[*count-1].flags|=FAT_REF_ZERO;
			continue;
		}
		if(!de.start){
			if(de.attr&FAT_ATTR_DIRECTORY||de.size){
				r=EIO;
				goto out;
			}
		}
		if((r=recover_add(refs,count,capacity,&de)))goto out;
		if(de.attr&FAT_ATTR_DIRECTORY){
			fat_recover_frame*child;
			if(!fat_cluster_valid(sb,de.start)){
				r=EIO;
				goto out;
			}
			if(recover_bit(visited,de.start))continue;
			if(frame->depth>=FAT_RECOVER_MAX_DEPTH){
				log_warn(
					"FAT recovery stopped: "
					"directory depth exceeds %u",
					FAT_RECOVER_MAX_DEPTH
				);
				r=EIO;
				goto out;
			}
			recover_set(visited,de.start);
			child=&stack[top++];
			recover_dir(&child->dir,sb,de.start);
			child->index=0;
			child->depth=frame->depth+1U;
		}
	}
	r=0;
out:
	free(stack);
	return r;
}

static int recover_conflict_short(
	fat_super*sb,fat_recover_ref*refs,uint32_t*order,size_t count
){
	size_t i=0;
	int r;
	while(i<count){
		uint32_t parent=refs[order[i]].parent;
		uint64_t hash=refs[order[i]].short_hash;
		size_t end=i+1;
		while(
			end<count&&
			refs[order[end]].parent==parent&&
			refs[order[end]].short_hash==hash
		)end++;
		if(end-i<=1){
			i=end;
			continue;
		}
		size_t pos=i;
		while(pos<end){
			fat_dirent key;
			uint8_t short_name[11];
			bool marked=false,plain=false;
			size_t write;
			if(refs[order[pos]].flags&FAT_REF_DELETED){
				pos++;
				continue;
			}
			if((r=recover_ref_dirent(
				sb,&refs[order[pos]],&key
			)))return r;
			memcpy(short_name,key.short_name,11);
			write=pos+1;
			for(size_t j=pos+1;j<end;j++){
				uint32_t at=order[j];
				uint32_t swap;
				fat_dirent de;
				if(refs[at].flags&FAT_REF_DELETED)continue;
				if((r=recover_ref_dirent(sb,&refs[at],&de)))return r;
				if(memcmp(de.short_name,short_name,11)!=0)continue;
				swap=order[write],order[write]=order[j],order[j]=swap;
				write++;
			}
			for(size_t k=pos;k<write;k++){
				uint32_t at=order[k];
				if(refs[at].flags&FAT_REF_DELETED)continue;
				if(refs[at].flags&FAT_REF_MARKED)marked=true;
				else plain=true;
			}
			if(marked&&plain)for(size_t k=pos;k<write;k++){
				uint32_t at=order[k];
				if(refs[at].flags&FAT_REF_DELETED)continue;
				if(!(refs[at].flags&FAT_REF_MARKED))continue;
				refs[at].flags|=FAT_REF_DELETED;
			}
			pos=write;
		}
		i=end;
	}
	return 0;
}

static int recover_conflict_start(
	fat_super*sb,fat_recover_ref*refs,uint32_t*order,size_t count
){
	size_t i=0;
	while(i<count){
		uint32_t start=recover_ref_start(&refs[order[i]]);
		size_t end=i+1,keep=SIZE_MAX,marked=0,plain=0;
		while(
			end<count&&
			recover_ref_start(&refs[order[end]])==start
		)end++;
		if(start){
			for(size_t k=i;k<end;k++){
				uint32_t at=order[k];
				if(refs[at].flags&FAT_REF_DELETED)continue;
				if(refs[at].flags&FAT_REF_MARKED)marked++;
				else plain++;
				if(keep==SIZE_MAX)keep=at;
				else if(
					(refs[at].flags&FAT_REF_MARKED)&&
					!(refs[keep].flags&FAT_REF_MARKED)
				)keep=at;
			}
			if(!marked&&plain>1U){
				/* Ambiguous user entries are never deleted automatically. */
				sb->read_only=true;
				sb->failed=true;
				sb->last_error=EUCLEAN;
				return 0;
			}
			for(size_t k=i;k<end;k++){
				uint32_t at=order[k];
				if(at==keep||(refs[at].flags&FAT_REF_DELETED))continue;
				refs[at].flags|=FAT_REF_DELETED;
			}
		}
		i=end;
	}
	return 0;
}

static int recover_conflict_zero(
	fat_super*sb,fat_recover_ref*refs,size_t count
){
	int r;
	for(size_t i=0;i<count;i++){
		fat_recover_ref*ref=&refs[i];
		uint32_t parent,index;
		if(
			(ref->flags&(FAT_REF_MARKED|FAT_REF_TXN_ZERO|
				FAT_REF_DELETED))!=(FAT_REF_MARKED|FAT_REF_TXN_ZERO)
		)continue;
		parent=ref->start&~FAT_TXN_ZERO_START;
		index=ref->flags>>16;
		for(size_t j=0;j<count;j++){
			fat_recover_ref*src=&refs[j];
			fat_dirent de;
			if(src==ref||(src->flags&(FAT_REF_MARKED|FAT_REF_DELETED)))
				continue;
			if(src->parent!=parent||src->index!=index)continue;
			if((r=recover_ref_dirent(sb,src,&de)))return r;
			if(
				(de.attr&FAT_ATTR_TRANSACTION)||
				(de.attr&FAT_ATTR_DIRECTORY)||de.size
			)continue;
			src->flags|=FAT_REF_DELETED;
			break;
		}
	}
	return 0;
}

static int recover_conflict_name(
	fat_super*sb,fat_recover_ref*refs,uint32_t*order,size_t count
){
	size_t i=0;
	int r;
	while(i<count){
		uint32_t parent=refs[order[i]].parent;
		uint64_t hash=refs[order[i]].name_hash;
		size_t end=i+1;
		while(
			end<count&&
			refs[order[end]].parent==parent&&
			refs[order[end]].name_hash==hash
		)end++;
		if(end-i<=1){
			i=end;
			continue;
		}
		size_t pos=i;
		while(pos<end){
			fat_dirent key;
			bool marked=false;
			size_t write;
			if(refs[order[pos]].flags&FAT_REF_DELETED){
				pos++;
				continue;
			}
			if((r=recover_ref_dirent(
				sb,&refs[order[pos]],&key
			)))return r;
			write=pos+1;
			for(size_t j=pos+1;j<end;j++){
				uint32_t at=order[j];
				uint32_t swap;
				fat_dirent de;
				if(refs[at].flags&FAT_REF_DELETED)continue;
				if((r=recover_ref_dirent(sb,&refs[at],&de)))return r;
				if(!recover_name_equal(key.name,de.name))continue;
				swap=order[write],order[write]=order[j],order[j]=swap;
				write++;
			}
			for(size_t k=pos;k<write;k++){
				uint32_t at=order[k];
				if(refs[at].flags&FAT_REF_DELETED)continue;
				if(refs[at].flags&FAT_REF_MARKED)marked=true;
			}
			if(marked)for(size_t k=pos;k<write;k++){
				uint32_t at=order[k];
				if(refs[at].flags&FAT_REF_DELETED)continue;
				if(refs[at].flags&FAT_REF_MARKED)continue;
				refs[at].flags|=FAT_REF_DELETED;
			}
			pos=write;
		}
		i=end;
	}
	return 0;
}

static int recover_walk(
	fat_super*sb,fat_node*dir,uint8_t*used,uint8_t*visited
){
	fat_recover_frame*stack;
	uint32_t limit=recover_node_limit(sb);
	size_t top=0,nodes=0;
	int r=0;
	if(unlikely(!(stack=malloc(
		(FAT_RECOVER_MAX_DEPTH+1U)*sizeof(*stack)
	))))RET(ENOMEM);
	stack[0].dir=*dir;
	stack[0].index=0;
	stack[0].depth=0;
	top=1;
	if((r=fat_dir_clean_orphans(&stack[0].dir)))goto out;
	while(top){
		fat_recover_frame*frame=&stack[top-1];
		fat_dirent de;
		r=fat_dir_nth(&frame->dir,frame->index,&de);
		if(r==ENOENT){
			top--;
			continue;
		}
		if(r)goto out;
		frame->index++;
		if(unlikely(++nodes>limit)){
			log_warn(
				"FAT recovery stopped: node count exceeds %u",
				limit
			);
			r=EIO;
			goto out;
		}
		if(!strcmp(de.name,".")||!strcmp(de.name,".."))continue;
		if(de.attr&FAT_ATTR_DIRECTORY){
			fat_recover_frame*child;
			if(!fat_cluster_valid(sb,de.start)){
				r=EIO;
				goto out;
			}
			if((r=recover_chain(sb,de.start,used)))goto out;
			if(recover_bit(visited,de.start)){
				r=ELOOP;
				goto out;
			}
			if(frame->depth>=FAT_RECOVER_MAX_DEPTH){
				log_warn(
					"FAT recovery stopped: "
					"directory depth exceeds %u",
					FAT_RECOVER_MAX_DEPTH
				);
				r=EIO;
				goto out;
			}
			recover_set(visited,de.start);
			child=&stack[top++];
			recover_dir(&child->dir,sb,de.start);
			child->index=0;
			child->depth=frame->depth+1U;
			if((r=fat_dir_clean_orphans(&child->dir)))goto out;
		}else if(de.size){
			if(!de.start){
				r=EIO;
				goto out;
			}
			if((r=recover_validate_file_chain(sb,&de,used)))goto out;
		}else if(de.start){
			if((r=recover_clear_zero_chain(sb,&de)))goto out;
		}
	}
	r=0;
out:
	free(stack);
	return r;
}

static int recover_free_orphans(fat_super*sb,const uint8_t*used){
	uint32_t cluster,value;
	uint64_t table_start,table_size,end,entry;
	uint8_t*buffer=NULL;
	size_t buffer_size,want,at;
	int r=0;
	if(sb->kind!=FAT_KIND_32){
		uint8_t*cache=malloc(16384);
		uint64_t table_start=((uint64_t)sb->first_fat_sector+
			(uint64_t)sb->active_fat*sb->sectors_per_fat)*sb->bytes_per_sector;
		uint64_t table_size=(uint64_t)sb->sectors_per_fat*sb->bytes_per_sector;
		uint64_t cache_base=0;
		size_t cache_len=0;
		bool cache_valid=false;
		if(!cache)RET(ENOMEM);
		for(cluster=2;cluster<=sb->max_cluster;cluster++){
			if(recover_bit(used,cluster))continue;
			uint64_t rel=recover_entry_offset(sb,cluster);
			uint8_t raw[2];
			if(unlikely(rel+2U>table_size)){r=EIO;break;}
			if(!cache_valid||rel<cache_base||rel+2U>cache_base+cache_len){
				cache_base=(rel/16384U)*16384U;
				cache_len=MIN((uint64_t)16384U,table_size-cache_base);
				if((r=fat_raw_read(sb,table_start+cache_base,cache,cache_len)))break;
				cache_valid=true;
			}
			if(rel+2U<=cache_base+cache_len){
				memcpy(raw,cache+rel-cache_base,2);
				if(sb->kind==FAT_KIND_16)value=fat_get_le16(raw);
				else{
					uint32_t packed=fat_get_le16(raw);
					value=(cluster&1)?packed>>4:packed&0x0fff;
				}
			}else if((r=fat_entry_get(sb,cluster,&value))!=0)break;
			if(value&&!fat_value_bad(sb,value)&&(r=fat_entry_set(sb,cluster,0))!=0)
				break;
		}
		free(cache);
		if(r)return r;
		return 0;
	}
	table_start=((uint64_t)sb->first_fat_sector+
		(uint64_t)sb->active_fat*sb->sectors_per_fat)*sb->bytes_per_sector;
	table_size=(uint64_t)sb->sectors_per_fat*sb->bytes_per_sector;
	end=MIN((uint64_t)(sb->max_cluster+1U)*4U,table_size);
	buffer_size=MIN((uint64_t)16384U,table_size-8U);
	if(buffer_size<4U)RET(EIO);
	if(!(buffer=malloc(buffer_size)))RET(ENOMEM);
	for(entry=8;entry+4U<=end;entry+=(uint64_t)buffer_size){
		bool changed=false;
		want=MIN((uint64_t)buffer_size,end-entry)&~(size_t)3U;
		if(!want)break;
		if((r=fat_raw_read(sb,table_start+entry,buffer,want))!=0)break;
		for(at=0;at<want;at+=4U){
			cluster=(uint32_t)((entry+at)/4U);
			value=fat_get_le32(buffer+at);
			if(!recover_bit(used,cluster)&&value&&!fat_value_bad(sb,value)){
				fat_put_le32(buffer+at,value&0xf0000000U);
				changed=true;
			}
		}
		if(changed&&(r=fat_raw_write(sb,table_start+entry,buffer,want))!=0)
			break;
	}
	free(buffer);
	if(r)return r;
	sb->chains++;
	return 0;
}

int fat_recover_dirty(fat_super*sb){
	fat_recover_ref*refs=NULL;
	fat_node root;
	uint8_t*used=NULL,*visited=NULL;
	uint32_t*order=NULL,*tmp=NULL;
	size_t count=0,capacity=0,i,bitmap;
	uint32_t free_count;
	int r=0;
	if(unlikely(!sb))RET(EINVAL);
	if(sb->read_only)return 0;
	bitmap=(sb->max_cluster+8U)/8U;
	used=(uint8_t*)calloc(bitmap,1);
	visited=(uint8_t*)calloc(bitmap,1);
	if(!used||!visited){r=ENOMEM;goto out;}
	recover_parent(&root,sb,sb->root_cluster);
	if((r=recover_collect(sb,&root,&refs,&count,&capacity,visited)))goto out;
	if(count>1U)qsort(refs,count,sizeof(*refs),recover_ref_location_compare);
	if(count>1U){
		if(unlikely(
			!(order=malloc(count*sizeof(*order)))||
			!(tmp=malloc(count*sizeof(*tmp)))
		)){r=ENOMEM;goto out;}
		recover_sort_indices(
			order,tmp,count,refs,RECOVER_SORT_SHORT
		);
		if((r=recover_conflict_short(sb,refs,order,count)))goto out;
		recover_sort_indices(
			order,tmp,count,refs,RECOVER_SORT_START
		);
		if((r=recover_conflict_start(sb,refs,order,count)))goto out;
		recover_sort_indices(
			order,tmp,count,refs,RECOVER_SORT_NAME
		);
		if((r=recover_conflict_name(sb,refs,order,count)))goto out;
		if((r=recover_conflict_zero(sb,refs,count)))goto out;
	}
	if(sb->read_only)goto out;
	memzero(used,bitmap);
	memzero(visited,bitmap);
	recover_parent(&root,sb,sb->root_cluster);
	if((r=recover_validate_walk(sb,&root,refs,count,used,visited)))goto out;
	for(i=0;i<count;i++)if(refs[i].flags&FAT_REF_DELETED){
		if((r=recover_delete(sb,&refs[i])))goto out;
	}
	for(i=0;i<count;i++)if(refs[i].flags&FAT_REF_ZERO){
		fat_dirent de;
		if(refs[i].flags&FAT_REF_DELETED)continue;
		if((r=recover_ref_dirent(sb,&refs[i],&de)))goto out;
		if((r=recover_clear_zero_chain(sb,&de)))goto out;
	}
	memzero(used,bitmap);
	memzero(visited,bitmap);
	recover_parent(&root,sb,sb->root_cluster);
	if(sb->kind==FAT_KIND_32){
		if(!fat_cluster_valid(sb,sb->root_cluster)){r=EIO;goto out;}
		if((r=recover_chain(sb,sb->root_cluster,used)))goto out;
		recover_set(visited,sb->root_cluster);
	}
	if((r=recover_walk(sb,&root,used,visited)))goto out;
	if((r=recover_free_orphans(sb,used)))goto out;
	if((r=fat_recount_free(sb,&free_count)))goto out;
	sb->free_clusters=free_count;
	sb->free_count_valid=true;
	sb->free_count_recounted=true;
	for(i=0;i<count;i++)if(
		(refs[i].flags&(FAT_REF_DELETED|FAT_REF_MARKED))==FAT_REF_MARKED
	)if((r=recover_clear_marker(sb,&refs[i]))!=0)goto out;
	if(!r)r=fat_mirror_repair(sb);
out:
	free(order);
	free(tmp);
	free(refs);
	free(used);
	free(visited);
	return r;
}
