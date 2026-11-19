/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<crc.h>
#include<endian.h>
#include<errno.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<sys/ioctl.h>
#include<sys/stat.h>
#include<unistd.h>
#include"gpt.h"

#define GPT_HEADER_SIZE 92U
#define GPT_ENTRY_SIZE 128U
#define GPT_MAX_BYTES (16U*1024U*1024U)
#define BLKSSZGET 0x1268U
#define BLKGETSIZE64 0x80081272U

typedef struct gpt_copy {
	uint8_t *header,*entries;
	uint64_t header_lba,entries_lba,first,last;
	uint32_t header_size,count,stride;
	size_t bytes,padded;
} gpt_copy;

struct gpt {
	int fd;
	unsigned sector;
	uint64_t blocks;
	gpt_copy copy[2];
	uint8_t*edit;
	bool committed;
};

static int fail(int error){
	errno=error;
	return -1;
}

static uint32_t le32(const uint8_t*p){
	uint32_t v;
	memcpy(&v,p,sizeof(v));
	return le32toh(v);
}

static uint64_t le64(const uint8_t*p){
	uint64_t v;
	memcpy(&v,p,sizeof(v));
	return le64toh(v);
}

static void store32(uint8_t*p,uint32_t v){
	v=htole32(v);
	memcpy(p,&v,sizeof(v));
}

static int transfer(int fd,void*data,size_t size,uint64_t offset,bool write){
	uint8_t*p=data;
	while(size){
		ssize_t n=write?pwrite(fd,p,size,offset):pread(fd,p,size,offset);
		if(n<0&&errno==EINTR)continue;
		if(n<0)return -1;
		if(!n)return fail(EIO);
		p+=n,size-=n,offset+=n;
	}
	return 0;
}

static int geometry(gpt*t,unsigned sector){
	struct stat st;
	uint64_t bytes;
	if(fstat(t->fd,&st)<0)return -1;
	if(S_ISBLK(st.st_mode)){
		int logical;
		if(ioctl(t->fd,BLKSSZGET,&logical)<0||ioctl(t->fd,BLKGETSIZE64,&bytes)<0)return -1;
		if(logical<=0||(sector&&sector!=(unsigned)logical))return fail(EINVAL);
		sector=logical;
	}else if(S_ISREG(st.st_mode)){
		bytes=st.st_size;
		if(!sector)sector=512;
	}else return fail(ENOTBLK);
	if(sector<512||sector>65536||(sector&(sector-1))||bytes%sector||bytes>INT64_MAX)
		return fail(EINVAL);
	t->sector=sector,t->blocks=bytes/sector;
	return t->blocks>=6?0:fail(ENODATA);
}

static uint32_t header_crc(uint8_t*header,size_t size){
	uint32_t saved=le32(header+16),crc;
	store32(header+16,0);
	crc=crc32(header,size);
	store32(header+16,saved);
	return crc;
}

static int read_header(gpt*t,unsigned copy){
	gpt_copy*c=&t->copy[copy];
	c->header_lba=copy?t->blocks-1:1;
	if(!(c->header=malloc(t->sector)))return -1;
	if(transfer(t->fd,c->header,t->sector,c->header_lba*t->sector,false)<0)return -1;
	return memcmp(c->header,"EFI PART",8)?fail(ENODATA):0;
}

static int read_entries(gpt*t,unsigned copy){
	gpt_copy*c=&t->copy[copy];
	uint8_t*h=c->header;
	c->header_size=le32(h+12),c->first=le64(h+40),c->last=le64(h+48);
	c->entries_lba=le64(h+72),c->count=le32(h+80),c->stride=le32(h+84);
	if(le32(h+8)!=0x10000||c->header_size<GPT_HEADER_SIZE||c->header_size>t->sector||
		le32(h+16)!=header_crc(h,c->header_size)||le32(h+20)||
		le64(h+24)!=c->header_lba||le64(h+32)!=t->copy[!copy].header_lba||
		c->first<3||c->first>c->last||c->last>=t->blocks-2||
		!c->count||c->stride<GPT_ENTRY_SIZE||(c->stride&7)||
		c->count>GPT_MAX_BYTES/c->stride)return fail(EILSEQ);
	c->bytes=(size_t)c->count*c->stride;
	c->padded=(c->bytes+t->sector-1)&~((size_t)t->sector-1);
	uint64_t start=copy?c->last+1:2,end=copy?c->header_lba:c->first;
	if(c->entries_lba<start||c->entries_lba>=end||
		c->padded/t->sector>end-c->entries_lba)return fail(EILSEQ);
	if(!(c->entries=malloc(c->padded)))return -1;
	if(transfer(t->fd,c->entries,c->padded,c->entries_lba*t->sector,false)<0)return -1;
	return le32(h+88)==crc32(c->entries,c->bytes)?0:fail(EILSEQ);
}

int gpt_load(int fd,unsigned sector_size,gpt**out){
	uint8_t mbr[512];
	gpt*t;
	int errors[2];
	if(!out)return fail(EINVAL);
	*out=NULL;
	if(!(t=calloc(1,sizeof(*t))))return -1;
	t->fd=fd;
	if(geometry(t,sector_size)<0)goto error;
	if(transfer(fd,mbr,sizeof(mbr),0,false)<0)goto error;
	bool protective=false;
	for(unsigned i=0;i<4;i++)if(mbr[450+i*16]==0xee)protective=true;
	for(unsigned i=0;i<2;i++)errors[i]=read_header(t,i)<0?errno:0;
	for(unsigned i=0;i<2;i++)if(errors[i]&&errors[i]!=ENODATA){
		errno=errors[i];
		goto error;
	}
	if(errors[0]&&errors[1]&&!protective){
		errno=ENODATA;
		goto error;
	}
	if(errors[0]||errors[1])goto invalid;
	if(!protective||mbr[510]!=0x55||mbr[511]!=0xaa)goto invalid;
	for(unsigned i=0;i<2;i++)if(read_entries(t,i)<0)goto error;
	gpt_copy*a=&t->copy[0],*b=&t->copy[1];
	if(a->header_size!=b->header_size||a->first!=b->first||a->last!=b->last||
		a->count!=b->count||a->stride!=b->stride||memcmp(a->header+56,b->header+56,16)||
		memcmp(a->header+GPT_HEADER_SIZE,b->header+GPT_HEADER_SIZE,a->header_size-GPT_HEADER_SIZE)||
		memcmp(a->entries,b->entries,a->bytes))goto invalid;
	*out=t;
	return 0;
invalid:
	errno=EILSEQ;
error:;
	int error=errno;
	gpt_free(t);
	return fail(error);
}

void gpt_free(gpt*t){
	if(!t)return;
	for(unsigned i=0;i<2;i++)free(t->copy[i].header),free(t->copy[i].entries);
	free(t->edit);
	free(t);
}

size_t gpt_count(const gpt*t){
	return t->copy[0].count;
}

static const uint8_t*get_entry(const gpt*t,size_t index){
	if(index>=gpt_count(t)){errno=ERANGE;return NULL;}
	const uint8_t*p=(t->edit?:t->copy[0].entries)+index*t->copy[0].stride;
	for(unsigned i=0;i<16;i++)if(p[i])return p;
	errno=ENOENT;
	return NULL;
}

static unsigned name_unit(const uint8_t*p){
	return (unsigned)p[0]|(unsigned)p[1]<<8;
}

static void decode_name(const uint8_t*p,char*name){
	for(unsigned i=0;i<36;i++){
		unsigned c=name_unit(p+i*2);
		if(!c)break;
		if(c>=0xd800&&c<=0xdbff&&i+1<36){
			unsigned next=name_unit(p+(i+1)*2);
			if(next>=0xdc00&&next<=0xdfff)c=0x10000+((c-0xd800)<<10)+(next-0xdc00),i++;
		}
		if(c>=0xd800&&c<=0xdfff)c=0xfffd;
		if(c<0x80)*name++=c;
		else if(c<0x800)*name++=0xc0|(c>>6),*name++=0x80|(c&63);
		else{
			if(c>=0x10000)*name++=0xf0|(c>>18),*name++=0x80|((c>>12)&63);
			else *name++=0xe0|(c>>12);
			*name++=0x80|((c>>6)&63),*name++=0x80|(c&63);
		}
	}
	*name=0;
}

int gpt_get(const gpt*t,size_t index,gpt_entry*entry){
	const uint8_t*p=get_entry(t,index);
	if(!p)return -1;
	memcpy(entry->type,p,16),memcpy(entry->guid,p+16,16);
	entry->first_lba=le64(p+32),entry->last_lba=le64(p+40),entry->attributes=le64(p+48);
	if(entry->first_lba<t->copy[0].first||entry->first_lba>entry->last_lba||
		entry->last_lba>t->copy[0].last)return fail(EILSEQ);
	decode_name(p+56,entry->name);
	return 0;
}

int gpt_set_attributes(gpt*t,size_t index,uint64_t attributes){
	const uint8_t*p=get_entry(t,index);
	if(!p)return -1;
	if(t->committed)return fail(EBUSY);
	if(le64(p+48)==attributes)return 0;
	if(!t->edit){
		if(!(t->edit=malloc(t->copy[0].bytes)))return -1;
		memcpy(t->edit,t->copy[0].entries,t->copy[0].bytes);
	}
	attributes=htole64(attributes);
	memcpy(t->edit+index*t->copy[0].stride+48,&attributes,sizeof(attributes));
	return 0;
}

int gpt_regions(const gpt*t,unsigned copy,gpt_region*header,gpt_region*entries){
	if(copy>1)return fail(EINVAL);
	const gpt_copy*c=&t->copy[copy];
	*header=(gpt_region){c->header_lba*t->sector,t->sector};
	*entries=(gpt_region){c->entries_lba*t->sector,c->padded};
	return 0;
}

static int compare(int fd,uint8_t*scratch,const uint8_t*expected,gpt_region region){
	if(transfer(fd,scratch,region.size,region.offset,false)<0)return -1;
	return memcmp(scratch,expected,region.size)?fail(ESTALE):0;
}

static int check_copy(const gpt*t,unsigned i,const gpt_copy*c,uint8_t*scratch){
	gpt_region header,entries;
	gpt_regions(t,i,&header,&entries);
	if(compare(t->fd,scratch,c->header,header)<0)return -1;
	return compare(t->fd,scratch,c->entries,entries);
}

static int write_copy(const gpt*t,unsigned i,const gpt_copy*c,uint8_t*scratch){
	gpt_region header,entries;
	gpt_regions(t,i,&header,&entries);
	if(transfer(t->fd,c->entries,entries.size,entries.offset,true)<0||
		transfer(t->fd,c->header,header.size,header.offset,true)<0||
		fsync(t->fd)<0)return -1;
	return check_copy(t,i,c,scratch);
}

static int transaction(gpt*t,bool revert){
	gpt_copy next[2]={0};
	uint8_t*scratch=NULL;
	int error=0;
	unsigned touched=0;
	if(!t->edit||!memcmp(t->edit,t->copy[0].entries,t->copy[0].bytes))return 0;
	gpt current={.fd=t->fd};
	if(geometry(&current,t->sector)<0)return -1;
	if(current.blocks!=t->blocks)return fail(ESTALE);
	if(!(scratch=malloc(t->copy[0].padded>t->sector?t->copy[0].padded:t->sector)))return -1;
	for(unsigned i=0;i<2;i++){
		const gpt_copy*c=&t->copy[i];
		if(!(next[i].header=malloc(t->sector))||!(next[i].entries=malloc(c->padded))){
			error=errno;
			goto out;
		}
		memcpy(next[i].header,c->header,t->sector);
		memcpy(next[i].entries,c->entries,c->padded);
		memcpy(next[i].entries,t->edit,c->bytes);
		store32(next[i].header+88,crc32(t->edit,c->bytes));
		store32(next[i].header+16,header_crc(next[i].header,c->header_size));
		if(check_copy(t,i,revert?&next[i]:c,scratch)<0){
			error=errno;
			goto out;
		}
	}
	for(int i=1;i>=0;i--){
		touched|=1U<<i;
		if(write_copy(t,i,revert?&t->copy[i]:&next[i],scratch)<0){
			error=errno;
			for(int j=1;j>=0;j--)if((touched&(1U<<j))&&
				write_copy(t,j,revert?&next[j]:&t->copy[j],scratch)<0)error=EUCLEAN;
			goto out;
		}
	}
	t->committed=!revert;
out:
	for(unsigned i=0;i<2;i++)free(next[i].header),free(next[i].entries);
	free(scratch);
	return error?fail(error):0;
}

int gpt_commit(gpt*t){
	return t->committed?fail(EBUSY):transaction(t,false);
}

int gpt_revert(gpt*t){
	return t->committed?transaction(t,true):0;
}
