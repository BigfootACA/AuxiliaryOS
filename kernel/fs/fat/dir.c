/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * FAT short-name and VFAT long-name directory handling
 */

#include"fat.h"

static uint32_t dir_id(fat_node*dir){return dir->start;}

static int dir_cluster_at(fat_node*dir,uint32_t ordinal,uint32_t*out){
	fat_super*sb=dir->sb;
	uint32_t cur=dir->start,next;
	int r;
	if(unlikely(!fat_cluster_valid(sb,cur)))RET(EIO);
	while(ordinal--){
		if(unlikely((r=fat_entry_get(sb,cur,&next))!=0))RET(r);
		if(fat_value_eoc(sb,next))RET(ENOENT);
		if(fat_value_bad(sb,next)||fat_value_reserved(sb,next)||!fat_cluster_valid(sb,next))RET(EIO);
		cur=next;
	}
	*out=cur;
	return 0;
}

int fat_dir_slot_read(fat_super*sb,fat_node*dir,uint32_t index,uint8_t raw[32]){
	uint32_t cluster,per;
	uint64_t off;
	int r;
	if(unlikely(!sb||!dir||!raw||!dir->directory))RET(EINVAL);
	if(dir->root&&sb->kind!=FAT_KIND_32){
		if(index>=sb->root_entries)RET(ENOENT);
		off=(uint64_t)sb->first_root_sector*sb->bytes_per_sector+
			(uint64_t)index*FAT_DIRENT_SIZE;
	}else{
		per=(uint32_t)sb->bytes_per_sector*sb->sectors_per_cluster/FAT_DIRENT_SIZE;
		if(unlikely((r=dir_cluster_at(dir,index/per,&cluster))!=0))RET(r);
		off=fat_cluster_offset(sb,cluster)+(uint64_t)(index%per)*FAT_DIRENT_SIZE;
	}
	return fat_raw_read(sb,off,raw,FAT_DIRENT_SIZE);
}

int fat_dir_slot_write(fat_super*sb,fat_node*dir,uint32_t index,const uint8_t raw[32]){
	uint32_t cluster,per;
	uint64_t off;
	int r;
	if(unlikely(!sb||!dir||!raw||!dir->directory))RET(EINVAL);
	if(dir->root&&sb->kind!=FAT_KIND_32){
		if(index>=sb->root_entries)RET(ENOSPC);
		off=(uint64_t)sb->first_root_sector*sb->bytes_per_sector+
			(uint64_t)index*FAT_DIRENT_SIZE;
	}else{
		per=(uint32_t)sb->bytes_per_sector*sb->sectors_per_cluster/FAT_DIRENT_SIZE;
		if(unlikely((r=dir_cluster_at(dir,index/per,&cluster))!=0))RET(r);
		off=fat_cluster_offset(sb,cluster)+(uint64_t)(index%per)*FAT_DIRENT_SIZE;
	}
	return fat_raw_write(sb,off,raw,FAT_DIRENT_SIZE);
}

static uint8_t short_checksum(const uint8_t name[11]){
	uint8_t sum=0;
	unsigned i;
	for(i=0;i<11;i++)sum=(uint8_t)(((sum&1)?0x80:0)+(sum>>1)+name[i]);
	return sum;
}

static void lfn_piece(const uint8_t raw[32],uint16_t out[13]){
	unsigned i;
	for(i=0;i<5;i++)out[i]=fat_get_le16(raw+1+i*2);
	for(i=0;i<6;i++)out[5+i]=fat_get_le16(raw+14+i*2);
	for(i=0;i<2;i++)out[11+i]=fat_get_le16(raw+28+i*2);
}

static int utf16_to_utf8(const uint16_t*in,size_t count,char*out,size_t cap){
	size_t i=0,used=0;
	while(i<count&&in[i]&&in[i]!=0xffff){
		uint32_t cp=in[i++];
		if(cp>=0xd800&&cp<=0xdbff){
			uint32_t low;
			if(i>=count||(low=in[i++])<0xdc00||low>0xdfff)RET(EILSEQ);
			cp=0x10000+((cp-0xd800)<<10)+(low-0xdc00);
		}else if(cp>=0xdc00&&cp<=0xdfff)RET(EILSEQ);
		if(cp<0x80){
			if(used+1>=cap)RET(ENAMETOOLONG);
			out[used++]=(char)cp;
		}else if(cp<0x800){
			if(used+2>=cap)RET(ENAMETOOLONG);
			out[used++]=(char)(0xc0|(cp>>6));
			out[used++]=(char)(0x80|(cp&0x3f));
		}else if(cp<0x10000){
			if(used+3>=cap)RET(ENAMETOOLONG);
			out[used++]=(char)(0xe0|(cp>>12));
			out[used++]=(char)(0x80|((cp>>6)&0x3f));
			out[used++]=(char)(0x80|(cp&0x3f));
		}else{
			if(used+4>=cap)RET(ENAMETOOLONG);
			out[used++]=(char)(0xf0|(cp>>18));
			out[used++]=(char)(0x80|((cp>>12)&0x3f));
			out[used++]=(char)(0x80|((cp>>6)&0x3f));
			out[used++]=(char)(0x80|(cp&0x3f));
		}
	}
	if(!used||used>=cap)RET(EILSEQ);
	out[used]=0;
	return 0;
}

static bool lfn_terminated(const uint16_t*name,size_t count){
	size_t i;
	bool ended=false;
	for(i=0;i<count;i++){
		if(ended){if(name[i]!=0xffff)return false;continue;}
		if(name[i]==0)ended=true;
		else if(name[i]==0xffff)return false;
	}
	return true;
}

static int utf8_to_utf16(const char*in,uint16_t*out,size_t cap,size_t*used){
	size_t i=0,n=0,len;
	uint32_t cp,min;
	uint8_t c;
	if(unlikely(!in||!out||!used))RET(EINVAL);
	len=strlen(in);
	while(i<len){
		c=(uint8_t)in[i++];
		if(c<0x80)cp=c,min=0;
		else if((c&0xe0)==0xc0)cp=c&0x1f,min=0x80;
		else if((c&0xf0)==0xe0)cp=c&0x0f,min=0x800;
		else if((c&0xf8)==0xf0)cp=c&0x07,min=0x10000;
		else RET(EILSEQ);
		if(c>=0x80){
			unsigned need=min==0x80?1:min==0x800?2:3,j;
			if(i+need>len)RET(EILSEQ);
			for(j=0;j<need;j++){
				uint8_t tail=(uint8_t)in[i++];
				if((tail&0xc0)!=0x80)RET(EILSEQ);
				cp=(cp<<6)|(tail&0x3f);
			}
			if(cp<min||cp>0x10ffff||(cp>=0xd800&&cp<=0xdfff))RET(EILSEQ);
		}
		if(cp<0x10000){
			if(n>=cap)RET(ENAMETOOLONG);
			out[n++]=(uint16_t)cp;
		}else{
			if(n+2>cap)RET(ENAMETOOLONG);
			cp-=0x10000;
			out[n++]=(uint16_t)(0xd800|(cp>>10));
			out[n++]=(uint16_t)(0xdc00|(cp&0x3ff));
		}
	}
	if(!n)RET(EINVAL);
	*used=n;
	return 0;
}

static void short_format(const uint8_t raw[32],char*out,size_t cap){
	char base[9],ext[4];
	size_t b=8,e=3,i,n=0;
	memcpy(base,raw,8),memcpy(ext,raw+8,3);
	if((uint8_t)base[0]==0x05)base[0]=(char)0xe5;
	while(b&&base[b-1]==' ')b--;
	while(e&&ext[e-1]==' ')e--;
	for(i=0;i<b&&n+1<cap;i++){
		char c=base[i];
		if((raw[12]&0x08)&&c>='A'&&c<='Z')c=(char)(c+('a'-'A'));
		out[n++]=c;
	}
	if(e&&n+1<cap)out[n++]='.';
	for(i=0;i<e&&n+1<cap;i++){
		char c=ext[i];
		if((raw[12]&0x10)&&c>='A'&&c<='Z')c=(char)(c+('a'-'A'));
		out[n++]=c;
	}
	out[n]=0;
}

static bool name_equal(const char*a,const char*b){
	uint8_t x,y;
	while(*a&&*b){
		x=(uint8_t)*a++,y=(uint8_t)*b++;
		if(x<0x80)x=(uint8_t)tolower(x);
		if(y<0x80)y=(uint8_t)tolower(y);
		if(x!=y)return false;
	}
	return !*a&&!*b;
}

static int scan_dir(fat_node*dir,const char*want,size_t visible,fat_dirent*out){
	uint16_t lfn[260],piece[13];
	uint8_t raw[32],checksum=0,expected=0,count=0;
	uint32_t index;
	size_t seen=0,pos;
	bool have_lfn=false;
	int r;
	for(index=0;;index++){
		if(unlikely((r=fat_dir_slot_read(dir->sb,dir,index,raw))!=0))RET(r);
		if(raw[0]==0)RET(ENOENT);
		if(raw[0]==0xe5){have_lfn=false;expected=count=0;continue;}
		if(raw[11]==FAT_ATTR_LFN){
			uint8_t ordinal=raw[0]&0x1f;
			if((raw[0]&FAT_LFN_LAST)&&ordinal&&ordinal<=20){
				memset(lfn,0xff,sizeof(lfn));
				have_lfn=true,expected=ordinal,checksum=raw[13],count=0;
			}
			if(!have_lfn||!ordinal||ordinal!=expected||raw[12]||
			   fat_get_le16(raw+26)||raw[13]!=checksum){
				have_lfn=false,expected=count=0;
				continue;
			}
			lfn_piece(raw,piece);
			pos=(size_t)(ordinal-1)*13;
			if(pos+13>ARRAYLEN(lfn)){have_lfn=false;continue;}
			memcpy(lfn+pos,piece,sizeof(piece));
			expected--,count++;
			continue;
		}
		if(raw[11]&FAT_ATTR_VOLUME){have_lfn=false;expected=count=0;continue;}
		memzero(out,sizeof(*out));
		memcpy(out->short_name,raw,11);
		short_format(raw,out->name,sizeof(out->name));
		if(have_lfn&&!expected&&checksum==short_checksum(raw)&&
		   lfn_terminated(lfn,(size_t)count*13)&&
		   utf16_to_utf8(lfn,ARRAYLEN(lfn),out->name,sizeof(out->name))==0)
			out->lfn_count=count;
		out->attr=raw[11];
		out->start=((uint32_t)fat_get_le16(raw+20)<<16)|fat_get_le16(raw+26);
		out->size=fat_get_le32(raw+28);
		out->parent_cluster=dir_id(dir),out->index=index;
		if(!want&&(!strcmp(out->name,".")||!strcmp(out->name,".."))){
			have_lfn=false,expected=count=0;
			continue;
		}
		if((want&&name_equal(want,out->name))||(!want&&seen++==visible))return 0;
		have_lfn=false,expected=count=0;
	}
}

int fat_dir_find(fat_node*dir,const char*name,fat_dirent*out){
	if(unlikely(!dir||!name||!name[0]||!out))RET(EINVAL);
	return scan_dir(dir,name,0,out);
}

int fat_dir_nth(fat_node*dir,size_t visible,fat_dirent*out){
	if(unlikely(!dir||!out))RET(EINVAL);
	return scan_dir(dir,NULL,visible,out);
}

static bool short_char(uint8_t c){
	if(c<0x20||c==0x7f||c==' ')return false;
	return !strchr("\"*+,./:;<=>?[\\]|",c);
}

static uint8_t short_sanitize(uint8_t c){
	if(c>='a'&&c<='z')return (uint8_t)(c-('a'-'A'));
	if(c<0x80&&short_char(c))return c;
	return '_';
}

static bool direct_short(const char*name,uint8_t raw[11]){
	const char*dot=strrchr(name,'.');
	size_t base,ext=0,i;
	bool lower=false;
	if(dot==name)dot=NULL;
	base=dot?(size_t)(dot-name):strlen(name);
	if(dot)ext=strlen(dot+1);
	if(!base||base>8||ext>3)return false;
	memset(raw,' ',11);
	for(i=0;i<base;i++){
		uint8_t c=(uint8_t)name[i];
		if(!short_char(c)||c>=0x80)return false;
		if(c>='a'&&c<='z')lower=true,c=(uint8_t)(c-('a'-'A'));
		raw[i]=c;
	}
	for(i=0;i<ext;i++){
		uint8_t c=(uint8_t)dot[1+i];
		if(!short_char(c)||c>=0x80)return false;
		if(c>='a'&&c<='z')lower=true,c=(uint8_t)(c-('a'-'A'));
		raw[8+i]=c;
	}
	/* An LFN preserves mixed/lower case without relying on NT case bits. */
	return !lower;
}

static int short_exists(fat_node*dir,const uint8_t name[11],bool*exists){
	uint8_t raw[32];
	uint32_t i;
	int r;
	*exists=false;
	for(i=0;;i++){
		r=fat_dir_slot_read(dir->sb,dir,i,raw);
		if(r==ENOENT)return 0;
		if(r)RET(r);
		if(raw[0]==0)return 0;
		if(raw[0]!=0xe5&&raw[11]!=FAT_ATTR_LFN&&!memcmp(raw,name,11)){
			*exists=true;
			return 0;
		}
	}
}

static int make_short(fat_node*dir,const char*name,uint8_t raw[11],bool*needs_lfn){
	const char*dot=strrchr(name,'.');
	uint8_t base[8],ext[3];
	size_t base_len,ext_len=0,i,digits,prefix;
	unsigned n;
	bool exists;
	int r;
	if(direct_short(name,raw)){
		if(unlikely((r=short_exists(dir,raw,&exists))!=0))RET(r);
		if(!exists){*needs_lfn=false;return 0;}
	}
	*needs_lfn=true;
	if(dot==name)dot=NULL;
	base_len=dot?(size_t)(dot-name):strlen(name);
	if(dot)ext_len=MIN(strlen(dot+1),(size_t)3);
	for(i=0;i<8;i++)base[i]='_';
	for(i=0;i<MIN(base_len,(size_t)8);i++)base[i]=short_sanitize((uint8_t)name[i]);
	memset(ext,' ',sizeof(ext));
	for(i=0;i<ext_len;i++)ext[i]=short_sanitize((uint8_t)dot[1+i]);
	for(n=1;n<1000000;n++){
		unsigned v=n;
		for(digits=1;v>=10;digits++)v/=10;
		prefix=8-1-digits;
		memset(raw,' ',11);
		memcpy(raw,base,MIN(prefix,base_len?:1));
		raw[prefix]='~';
		v=n;
		for(i=0;i<digits;i++)raw[prefix+digits-i]=(uint8_t)('0'+v%10),v/=10;
		memcpy(raw+8,ext,3);
		if(unlikely((r=short_exists(dir,raw,&exists))!=0))RET(r);
		if(!exists)return 0;
	}
	RET(ENOSPC);
}

static int dir_capacity(fat_node*dir,uint32_t*slots,uint32_t*clusters){
	fat_super*sb=dir->sb;
	uint32_t cur,next,count=0,per;
	int r;
	if(dir->root&&sb->kind!=FAT_KIND_32){
		*slots=sb->root_entries;
		if(clusters)*clusters=0;
		return 0;
	}
	cur=dir->start;
	if(unlikely(!fat_cluster_valid(sb,cur)))RET(EIO);
	for(;;){
		if(unlikely(++count>sb->data_clusters))RET(ELOOP);
		if(unlikely((r=fat_entry_get(sb,cur,&next))!=0))RET(r);
		if(fat_value_eoc(sb,next))break;
		if(fat_value_bad(sb,next)||fat_value_reserved(sb,next)||!fat_cluster_valid(sb,next))RET(EIO);
		cur=next;
	}
	per=(uint32_t)sb->bytes_per_sector*sb->sectors_per_cluster/FAT_DIRENT_SIZE;
	if(unlikely(count>UINT32_MAX/per))RET(EOVERFLOW);
	*slots=count*per;
	if(clusters)*clusters=count;
	return 0;
}

static int find_slots(fat_node*dir,uint32_t needed,uint32_t*first){
	uint8_t raw[32];
	uint32_t slots=0,clusters=0,run=0,i,per,want;
	int r;
	if(unlikely((r=dir_capacity(dir,&slots,&clusters))!=0))RET(r);
	for(i=0;i<slots;i++){
		if(unlikely((r=fat_dir_slot_read(dir->sb,dir,i,raw))!=0))RET(r);
		if(raw[0]==0||raw[0]==0xe5){
			if(++run==needed){*first=i+1-needed;return 0;}
		}else run=0;
	}
	if(dir->root&&dir->sb->kind!=FAT_KIND_32)RET(ENOSPC);
	per=(uint32_t)dir->sb->bytes_per_sector*dir->sb->sectors_per_cluster/FAT_DIRENT_SIZE;
	want=clusters+(needed+per-1)/per;
	if(unlikely((r=fat_chain_resize(dir,want))!=0))RET(r);
	*first=slots;
	return 0;
}

static void lfn_raw(uint8_t raw[32],const uint16_t*name,size_t units,
	uint8_t ordinal,uint8_t total,uint8_t checksum){
	uint16_t piece[13];
	size_t start=(size_t)(ordinal-1)*13,i;
	memset(raw,0xff,32),memset(piece,0xff,sizeof(piece));
	for(i=0;i<13&&start+i<units;i++)piece[i]=name[start+i];
	if(i<13)piece[i]=0;
	raw[0]=ordinal|(ordinal==total?FAT_LFN_LAST:0);
	for(i=0;i<5;i++)fat_put_le16(raw+1+i*2,piece[i]);
	raw[11]=FAT_ATTR_LFN,raw[12]=0,raw[13]=checksum;
	for(i=0;i<6;i++)fat_put_le16(raw+14+i*2,piece[5+i]);
	fat_put_le16(raw+26,0);
	for(i=0;i<2;i++)fat_put_le16(raw+28+i*2,piece[11+i]);
}

static int write_new_entry(fat_node*dir,const char*name,uint8_t attr,
	uint32_t start,uint32_t size,const uint8_t*metadata,fat_dirent*out){
	uint16_t unicode[255];
	uint8_t short_name[11],raw[32],lfn_count=0,checksum;
	uint32_t first=0,i;
	size_t units=0;
	bool needs_lfn;
	int r;
	size_t name_len=strlen(name);
	if(unlikely(!name_len||name[name_len-1]==' '||name[name_len-1]=='.'))RET(EINVAL);
	for(i=0;i<name_len;i++)if((uint8_t)name[i]<0x20||
	   (name[i]>0&&strchr("\"*/:<>?\\|",name[i])))RET(EINVAL);
	if(unlikely((r=make_short(dir,name,short_name,&needs_lfn))!=0))RET(r);
	if(needs_lfn){
		if(unlikely((r=utf8_to_utf16(name,unicode,ARRAYLEN(unicode),&units))!=0))RET(r);
		lfn_count=(uint8_t)((units+12)/13);
	}
	if(unlikely((r=find_slots(dir,(uint32_t)lfn_count+1,&first))!=0))RET(r);
	checksum=short_checksum(short_name);
	for(i=0;i<lfn_count;i++){
		uint8_t ordinal=(uint8_t)(lfn_count-i);
		lfn_raw(raw,unicode,units,ordinal,lfn_count,checksum);
		if(unlikely((r=fat_dir_slot_write(dir->sb,dir,first+i,raw))!=0))goto rollback;
	}
	memzero(raw,sizeof(raw));
	memcpy(raw,short_name,11),raw[11]=attr;
	if(metadata){
		memcpy(raw+13,metadata+13,7);
		memcpy(raw+22,metadata+22,4);
	}
	fat_put_le16(raw+20,(uint16_t)(start>>16));
	fat_put_le16(raw+26,(uint16_t)start);
	fat_put_le32(raw+28,size);
	if(unlikely((r=fat_dir_slot_write(dir->sb,dir,first+lfn_count,raw))!=0))goto rollback;
	memzero(out,sizeof(*out));
	strlcpy(out->name,name,sizeof(out->name));
	memcpy(out->short_name,short_name,11),out->attr=attr;
	out->start=start,out->size=size,out->parent_cluster=dir_id(dir);
	out->index=first+lfn_count,out->lfn_count=lfn_count;
	return 0;
rollback:
	memset(raw,0,sizeof(raw));
	for(i=0;i<lfn_count+1;i++)fat_dir_slot_write(dir->sb,dir,first+i,raw);
	return r;
}

static int init_dot_entries(fat_node*parent,uint32_t cluster){
	uint8_t raw[32];
	uint32_t up=parent->root?0:parent->start;
	uint64_t off=fat_cluster_offset(parent->sb,cluster);
	int r;
	memzero(raw,sizeof(raw));
	memset(raw,' ',11),raw[0]='.',raw[11]=FAT_ATTR_DIRECTORY;
	fat_put_le16(raw+20,(uint16_t)(cluster>>16));
	fat_put_le16(raw+26,(uint16_t)cluster);
	if(unlikely((r=fat_raw_write(parent->sb,off,raw,sizeof(raw)))!=0))RET(r);
	memzero(raw,sizeof(raw));
	memset(raw,' ',11),raw[0]='.',raw[1]='.',raw[11]=FAT_ATTR_DIRECTORY;
	fat_put_le16(raw+20,(uint16_t)(up>>16));
	fat_put_le16(raw+26,(uint16_t)up);
	return fat_raw_write(parent->sb,off+32,raw,sizeof(raw));
}

int fat_dir_create(fat_node*dir,const char*name,bool directory,fat_dirent*out){
	uint32_t cluster=0;
	int r;
	if(unlikely(!dir||!name||!name[0]||!out))RET(EINVAL);
	if(unlikely(dir->sb->read_only))RET(EROFS);
	if(fat_dir_find(dir,name,out)==0)RET(EEXIST);
	if(directory){
		if(unlikely((r=fat_cluster_alloc(dir->sb,&cluster))!=0))RET(r);
		if(unlikely((r=init_dot_entries(dir,cluster))!=0)){
			fat_chain_free(dir->sb,cluster);
			RET(r);
		}
	}
	r=write_new_entry(dir,name,directory?FAT_ATTR_DIRECTORY:FAT_ATTR_ARCHIVE,
		cluster,0,NULL,out);
	if(r&&cluster)fat_chain_free(dir->sb,cluster);
	return r;
}

int fat_dir_delete(fat_node*dir,const fat_dirent*de){
	uint8_t raw[32];
	uint32_t first,i;
	int r,first_error=0;
	if(unlikely(!dir||!de||de->index<de->lfn_count))RET(EINVAL);
	first=de->index-de->lfn_count;
	/* Delete the short entry first so a partial failure cannot expose debris. */
	if(unlikely((r=fat_dir_slot_read(dir->sb,dir,de->index,raw))!=0))RET(r);
	raw[0]=0xe5;
	if(unlikely((r=fat_dir_slot_write(dir->sb,dir,de->index,raw))!=0))RET(r);
	for(i=first;i<de->index;i++){
		if((r=fat_dir_slot_read(dir->sb,dir,i,raw))!=0){if(!first_error)first_error=r;continue;}
		raw[0]=0xe5;
		if((r=fat_dir_slot_write(dir->sb,dir,i,raw))!=0&&!first_error)first_error=r;
	}
	return first_error;
}

static int node_parent(fat_node*node,fat_node*fake){
	memzero(fake,sizeof(*fake));
	fake->sb=node->sb,fake->directory=true,fake->start=node->parent_cluster;
	if(!node->parent_cluster&&node->sb->kind!=FAT_KIND_32)fake->root=true;
	return 0;
}

int fat_dir_update(fat_node*node){
	fat_node parent;
	uint8_t raw[32];
	int r;
	if(unlikely(!node||node->root))RET(EINVAL);
	if(node->unlinked)return 0;
	node_parent(node,&parent);
	if(unlikely((r=fat_dir_slot_read(node->sb,&parent,node->dir_index,raw))!=0))RET(r);
	if(unlikely(raw[0]==0||raw[0]==0xe5||raw[11]==FAT_ATTR_LFN))RET(ESTALE);
	fat_put_le16(raw+20,(uint16_t)(node->start>>16));
	fat_put_le16(raw+26,(uint16_t)node->start);
	fat_put_le32(raw+28,node->directory?0:node->size);
	return fat_dir_slot_write(node->sb,&parent,node->dir_index,raw);
}

int fat_dir_empty(fat_node*dir){
	fat_dirent de;
	size_t i;
	int r;
	for(i=0;;i++){
		r=fat_dir_nth(dir,i,&de);
		if(r==ENOENT)return 0;
		if(r)RET(r);
		if(strcmp(de.name,".")&&strcmp(de.name,".."))RET(ENOTEMPTY);
	}
}

int fat_dir_relocate(fat_node*node,fat_node*dir,const char*name){
	fat_node old_parent;
	fat_dirent old,newde,existing;
	uint8_t dotdot[32],metadata[32];
	uint32_t old_up,new_up;
	bool moved_dir;
	int r;
	if(unlikely(!node||!dir||!name||!name[0]||node->root))RET(EINVAL);
	if(!fat_dir_find(dir,name,&existing)&&
	   (existing.parent_cluster!=node->parent_cluster||existing.index!=node->dir_index))
		RET(EEXIST);
	node_parent(node,&old_parent);
	if(unlikely((r=fat_dir_slot_read(node->sb,&old_parent,node->dir_index,metadata))!=0))RET(r);
	old_up=old_parent.root?0:old_parent.start;
	new_up=dir->root?0:dir->start;
	moved_dir=node->directory&&old_up!=new_up;
	memzero(&old,sizeof(old));
	old.parent_cluster=node->parent_cluster,old.index=node->dir_index;
	old.lfn_count=node->lfn_count;
	if(unlikely((r=write_new_entry(dir,name,node->attr,node->start,node->size,
		metadata,&newde))!=0))RET(r);
	if(moved_dir){
		if(unlikely((r=fat_dir_slot_read(node->sb,node,1,dotdot))!=0))goto new_rollback;
		fat_put_le16(dotdot+20,(uint16_t)(new_up>>16));
		fat_put_le16(dotdot+26,(uint16_t)new_up);
		if(unlikely((r=fat_dir_slot_write(node->sb,node,1,dotdot))!=0))goto new_rollback;
	}
	if(unlikely((r=fat_dir_delete(&old_parent,&old))!=0)){
		if(moved_dir){
			fat_put_le16(dotdot+20,(uint16_t)(old_up>>16));
			fat_put_le16(dotdot+26,(uint16_t)old_up);
			fat_dir_slot_write(node->sb,node,1,dotdot);
		}
		fat_dir_delete(dir,&newde);
		RET(r);
	}
	node->parent_cluster=newde.parent_cluster,node->dir_index=newde.index;
	node->lfn_count=newde.lfn_count;
	return 0;
new_rollback:
	fat_dir_delete(dir,&newde);
	return r;
}
