/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * FAT short-name and VFAT long-name directory handling
 */

#include"../fat.h"

static uint32_t dir_id(fat_node*dir){
	return dir->start;
}

/*
 * A scan asks for consecutive slots, so the walk resumes where the previous
 * one stopped instead of following the chain from the first cluster for
 * every slot. Any table write moves sb->chains and drops the cursor.
 */
static int dir_cluster_at(fat_node*dir,uint32_t ordinal,uint32_t*out){
	fat_super*sb=dir->sb;
	uint32_t cur=dir->start,at=0,next;
	unsigned walked=0;
	int r;
	if(unlikely(!fat_cluster_valid(sb,cur)))RET(EIO);
	if(unlikely((uint64_t)ordinal>=sb->data_clusters))RET(ELOOP);
	if(dir->dir_start==dir->start&&dir->dir_chains==sb->chains&&
		fat_cluster_valid(sb,dir->dir_cluster)&&dir->dir_ordinal<=ordinal)
		cur=dir->dir_cluster,at=dir->dir_ordinal;
	for(;at<ordinal;at++){
		if(unlikely(walked++>=sb->data_clusters))RET(ELOOP);
		if(unlikely((r=fat_entry_get(sb,cur,&next))!=0))RET(r);
		if(fat_value_eoc(sb,next))RET(ENOENT);
		if(fat_value_bad(sb,next)||fat_value_reserved(sb,next)||!fat_cluster_valid(sb,next))RET(EIO);
		if(next==cur)RET(ELOOP);
		cur=next;
	}
	dir->dir_start=dir->start,dir->dir_chains=sb->chains;
	dir->dir_ordinal=at,dir->dir_cluster=cur;
	*out=cur;
	return 0;
}

static int read_slots(fat_super*sb,fat_node*dir,uint32_t index,void*raw,unsigned count){
	uint32_t cluster,per;
	uint64_t off;
	int r;
	if(unlikely(!sb||!dir||!raw||!dir->directory))RET(EINVAL);
	if(dir->root&&sb->kind!=FAT_KIND_32){
		if(index>=sb->root_entries)RET(ENOENT);
		count=MIN(count,sb->root_entries-index);
		off=(uint64_t)sb->first_root_sector*sb->bytes_per_sector+
			(uint64_t)index*FAT_DIRENT_SIZE;
	}else{
		per=(uint32_t)sb->bytes_per_sector*sb->sectors_per_cluster/FAT_DIRENT_SIZE;
		if(unlikely((r=dir_cluster_at(dir,index/per,&cluster))!=0))RET(r);
		off=fat_cluster_offset(sb,cluster)+(uint64_t)(index%per)*FAT_DIRENT_SIZE;
	}
	return fat_meta_read(sb,off,raw,count*FAT_DIRENT_SIZE);
}

int fat_dir_slot_read(fat_super*sb,fat_node*dir,uint32_t index,uint8_t raw[32]){
	return read_slots(sb,dir,index,raw,1);
}

/* Scans start at slot zero. A sector-sized batch never crosses a cluster. */
static int next_slot(fat_node*dir,uint32_t index,uint8_t sector[BLOCK_SECTOR_SIZE],uint8_t**raw){
	unsigned slots=BLOCK_SECTOR_SIZE/FAT_DIRENT_SIZE;
	if(dir->root&&dir->sb->kind!=FAT_KIND_32&&index>=dir->sb->root_entries)return ENOENT;
	*raw=sector+(index%slots)*FAT_DIRENT_SIZE;
	return index%slots?0:read_slots(dir->sb,dir,index,sector,slots);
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
	return fat_meta_write(sb,off,raw,FAT_DIRENT_SIZE);
}

int fat_dir_slot_write_recovery(fat_super*sb,fat_node*dir,uint32_t index,const uint8_t raw[32]){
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
	return fat_raw_write_recovery(sb,off,raw,FAT_DIRENT_SIZE);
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
		if(ended){
			if(name[i]!=0xffff)return false;
			continue;
		}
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
	uint32_t index=0;
	size_t seen=0,pos;
	bool have_lfn=false;
	int r;
	if(!want&&dir->scan_valid&&dir->scan_version==dir->sb->dir_version&&
		dir->scan_visible!=SIZE_MAX&&visible==dir->scan_visible+1&&dir->scan_index!=UINT32_MAX)
		index=dir->scan_index+1,seen=visible;
	for(;;index++){
		if(!dir->root&&dir->sb->kind==FAT_KIND_32&&
			(uint64_t)index>=(uint64_t)dir->sb->data_clusters*
			dir->sb->bytes_per_sector*dir->sb->sectors_per_cluster/FAT_DIRENT_SIZE)
			RET(ELOOP);
		if(unlikely((r=fat_dir_slot_read(dir->sb,dir,index,raw))!=0))RET(r);
		if(raw[0]==0)RET(ENOENT);
		if(raw[0]==0xe5){
			have_lfn=false,expected=count=0;
			continue;
		}
		if(raw[11]==FAT_ATTR_LFN){
			uint8_t ordinal=raw[0]&0x1f;
			if((raw[0]&FAT_LFN_LAST)&&ordinal&&ordinal<=20){
				memset(lfn,0xff,sizeof(lfn));
				have_lfn=true,expected=ordinal,checksum=raw[13],count=0;
			}
			if(
				!have_lfn||!ordinal||ordinal!=expected||raw[12]||fat_get_le16(raw+26)||raw[13]!=checksum
			){
				have_lfn=false,expected=count=0;
				continue;
			}
			lfn_piece(raw,piece);
			pos=(size_t)(ordinal-1)*13;
			if(pos+13>ARRAYLEN(lfn)){
				have_lfn=false;
				continue;
			}
			memcpy(lfn+pos,piece,sizeof(piece));
			expected--,count++;
			continue;
		}
		if(raw[11]&FAT_ATTR_VOLUME){
			have_lfn=false,expected=count=0;
			continue;
		}
		memzero(out,sizeof(*out));
		memcpy(out->short_name,raw,11);
		short_format(raw,out->name,sizeof(out->name));
		if(
			have_lfn&&!expected&&checksum==short_checksum(raw)&&
			lfn_terminated(lfn,(size_t)count*13)&&utf16_to_utf8(lfn,ARRAYLEN(lfn),out->name,sizeof(out->name))==0
		)
			out->lfn_count=count;
		out->attr=raw[11];
		out->start=((uint32_t)fat_get_le16(raw+20)<<16)|fat_get_le16(raw+26);
		out->size=fat_get_le32(raw+28);
		out->parent_cluster=dir_id(dir),out->index=index;
		if(!want&&(!strcmp(out->name,".")||!strcmp(out->name,".."))){
			have_lfn=false,expected=count=0;
			continue;
		}
		if((want&&name_equal(want,out->name))||(!want&&seen++==visible)){
			if(!want){
				dir->scan_valid=true,dir->scan_visible=visible,dir->scan_index=index;
				dir->scan_version=dir->sb->dir_version;
			}
			return 0;
		}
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
	uint8_t sector[BLOCK_SECTOR_SIZE],*raw;
	uint32_t i;
	int r;
	*exists=false;
	for(i=0;;i++){
		r=next_slot(dir,i,sector,&raw);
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
		if(!exists){
			*needs_lfn=false;
			return 0;
		}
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

static int clean_lfn_slots(fat_node*dir,const uint32_t*slots,size_t count){
	uint8_t raw[32];
	int r;
	for(size_t i=0;i<count;i++){
		if((r=fat_dir_slot_read(dir->sb,dir,slots[i],raw))!=0)return r;
		if(raw[0]==0||raw[0]==0xe5)continue;
		raw[0]=0xe5;
		if((r=fat_dir_slot_write(dir->sb,dir,slots[i],raw))!=0)return r;
	}
	return 0;
}

int fat_dir_clean_orphans(fat_node*dir){
	fat_super*sb=dir?dir->sb:NULL;
	uint32_t slots=0,clusters=0,index,pending[20];
	uint16_t lfn[260],piece[13];
	uint8_t raw[32],checksum=0,expected=0;
	size_t pending_count=0,count=0,pos;
	bool have=false,valid=false;
	int r;
	if(unlikely(!sb||!dir||!dir->directory))RET(EINVAL);
	if(unlikely((r=dir_capacity(dir,&slots,&clusters)))!=0)RET(r);
	for(index=0;index<slots;index++){
		r=fat_dir_slot_read(sb,dir,index,raw);
		if(r==ENOENT)break;
		if(r)return r;
		if(raw[0]==0)break;
		if(raw[0]==0xe5){
			if(pending_count&&(r=clean_lfn_slots(dir,pending,pending_count)))return r;
			pending_count=0,have=false,valid=false,expected=0,count=0;
			continue;
		}
		if(raw[11]==FAT_ATTR_LFN){
			uint8_t ordinal=raw[0]&0x1f;
			if((raw[0]&FAT_LFN_LAST)&&ordinal&&ordinal<=20){
				if(pending_count&&(r=clean_lfn_slots(dir,pending,pending_count)))return r;
				memset(lfn,0xff,sizeof(lfn));
				pending_count=0;
				have=true,valid=!raw[12]&&!fat_get_le16(raw+26);
				expected=ordinal,checksum=raw[13],count=0;
			}else if(
				!have||!valid||!ordinal||ordinal!=expected||
				raw[12]||fat_get_le16(raw+26)||raw[13]!=checksum
			){
				have=false,valid=false;
			}
			if(pending_count==ARRAYLEN(pending)){
				if((r=clean_lfn_slots(dir,pending,pending_count)))return r;
				pending_count=0,have=false,valid=false,expected=0,count=0;
			}
			pending[pending_count++]=index;
			if(valid){
				lfn_piece(raw,piece);
				pos=(size_t)(ordinal-1)*13;
				if(pos+13>ARRAYLEN(lfn))have=false,valid=false;
				else memcpy(lfn+pos,piece,sizeof(piece));
				if(valid)expected--,count++;
			}
			continue;
		}
		if(pending_count){
			bool keep=have&&valid&&!expected&&!(raw[11]&FAT_ATTR_VOLUME)&&
				checksum==short_checksum(raw)&&
				lfn_terminated(lfn,count*13);
			if(!keep&&(r=clean_lfn_slots(dir,pending,pending_count)))return r;
			pending_count=0;
		}
		have=false,valid=false,expected=0,count=0;
	}
	if(pending_count&&(r=clean_lfn_slots(dir,pending,pending_count)))return r;
	return 0;
}

static int find_slots(
	fat_node*dir,uint32_t needed,uint32_t*first,uint32_t*end,uint32_t*limit
){
	uint8_t raw[32];
	uint32_t slots=0,clusters=0,run=0,i,per,want;
	int r;
	if(unlikely((r=dir_capacity(dir,&slots,&clusters))!=0))RET(r);
	*end=*limit=slots;
	for(i=0;i<slots;i++){
		if(i<*end){
			if(unlikely((r=fat_dir_slot_read(dir->sb,dir,i,raw))!=0))RET(r);
			if(!raw[0])*end=i;
		}
		if(i>=*end||raw[0]==0xe5){
			if(++run==needed){
				*first=i+1-needed;
				return 0;
			}
		}else run=0;
	}
	if(dir->root&&dir->sb->kind!=FAT_KIND_32)RET(ENOSPC);
	per=(uint32_t)dir->sb->bytes_per_sector*dir->sb->sectors_per_cluster/FAT_DIRENT_SIZE;
	/* An old end marker must not hide an entry in the new cluster. */
	want=clusters+(needed-run+per-1)/per;
	if(unlikely(want>UINT32_MAX/per))RET(EOVERFLOW);
	if(unlikely((r=fat_chain_resize(dir,want))!=0))RET(r);
	*first=slots-run,*limit=want*per;
	return 0;
}

static void lfn_raw(
	uint8_t raw[32],const uint16_t*name,size_t units,
	uint8_t ordinal,uint8_t total,uint8_t checksum
){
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

int fat_write_new_entry(fat_node*dir,const char*name,uint8_t attr,uint32_t start,uint32_t size,const uint8_t*metadata,fat_dirent*out){
	uint16_t unicode[255];
	uint8_t short_name[11],raw[32],lfn_count=0,checksum;
	uint32_t first=0,end=0,limit=0,i,next;
	size_t units=0;
	bool needs_lfn;
	int r;
	size_t name_len=strlen(name);
	if(unlikely(!name_len||name[name_len-1]==' '||name[name_len-1]=='.'))RET(EINVAL);
	for(i=0;i<name_len;i++)if(
		(uint8_t)name[i]<0x20||(name[i]>0&&strchr("\"*/:<>?\\|",name[i]))
	)RET(EINVAL);
	if(unlikely((r=make_short(dir,name,short_name,&needs_lfn))!=0))RET(r);
	if(needs_lfn){
		if(unlikely((r=utf8_to_utf16(name,unicode,ARRAYLEN(unicode),&units))!=0))RET(r);
		lfn_count=(uint8_t)((units+12)/13);
	}
	if(unlikely((r=find_slots(dir,(uint32_t)lfn_count+1,&first,&end,&limit))!=0))RET(r);
	next=first+(uint32_t)lfn_count+1U;
	if(end<next&&next<limit){
		/* Protect the new end before overwriting the old one. */
		memzero(raw,sizeof(raw));
		if(unlikely((r=fat_dir_slot_write(dir->sb,dir,next,raw))!=0))RET(r);
	}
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
	}else fat_metadata_stamp_now(raw);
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
	memzero(raw,sizeof(raw));
	for(uint32_t count=i+1;count>0;count--){
		uint32_t index=first+count-1;
		raw[0]=index<end?0xe5:0;
		if(fat_dir_slot_write_recovery(dir->sb,dir,index,raw)!=0){
			dir->sb->read_only=true;
			log_warn("FAT directory rollback failed at slot %u; volume is read-only",index);
		}
	}
	return r;
}
