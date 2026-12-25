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
	uint64_t blocks,alignment;
	gpt_copy copy[2];
	gpt_copy repair_before[2];
	uint8_t*edit;
	uint8_t*mbr_before,*mbr_after;
	unsigned selected,valid;
	bool committed;
	bool checked_edit;
	bool recovering,repair_pending,creating,hybrid;
	uint8_t loaded_mbr[512];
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

static void store64(uint8_t*p,uint64_t v){
	v=htole64(v);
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

static void mbr_kind(const uint8_t*mbr,bool*protective,bool*other){
	*protective=*other=false;
	if(mbr[510]!=0x55||mbr[511]!=0xaa)return;
	for(unsigned i=0;i<4;i++){
		uint8_t type=mbr[450+i*16];
		if(type==0xee)*protective=true;
		else if(type)*other=true;
	}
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
	bool protective,other;
	mbr_kind(mbr,&protective,&other);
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
	t->valid=3;
	t->hybrid=other;
	memcpy(t->loaded_mbr,mbr,sizeof(mbr));
	*out=t;
	return 0;
invalid:
	errno=EILSEQ;
error:;
	int error=errno;
	gpt_free(t);
	return fail(error);
}

static bool copies_match(const gpt_copy*a,const gpt_copy*b){
	return a->header_size==b->header_size&&a->first==b->first&&a->last==b->last&&
		a->count==b->count&&a->stride==b->stride&&!memcmp(a->header+56,b->header+56,16)&&
		!memcmp(a->header+GPT_HEADER_SIZE,b->header+GPT_HEADER_SIZE,a->header_size-GPT_HEADER_SIZE)&&
		!memcmp(a->entries,b->entries,a->bytes);
}

int gpt_load_ex(int fd,unsigned sector_size,unsigned flags,gpt**out,unsigned*status){
	uint8_t mbr[512];
	gpt*t;
	unsigned valid=0,result=0;
	int errors[2],error;
	bool protective,other;
	if(status)*status=0;
	if(!out||flags&~GPT_LOAD_DEGRADED)return fail(EINVAL);
	if(!flags){
		int r=gpt_load(fd,sector_size,out);
		if(!r&&status)*status=GPT_STATUS_PRIMARY_VALID|GPT_STATUS_BACKUP_VALID|
			((*out)->hybrid?GPT_STATUS_HYBRID:0);
		return r;
	}
	*out=NULL;
	if(!(t=calloc(1,sizeof(*t))))return -1;
	t->fd=fd;
	if(geometry(t,sector_size)<0||transfer(fd,mbr,sizeof(mbr),0,false)<0)goto error;
	mbr_kind(mbr,&protective,&other);
	for(unsigned i=0;i<2;i++)errors[i]=read_header(t,i)<0?errno:0;
	for(unsigned i=0;i<2;i++)if(!errors[i]&&read_entries(t,i)<0)errors[i]=errno;
	for(unsigned i=0;i<2;i++){
		if(errors[i]&&errors[i]!=ENODATA&&errors[i]!=EILSEQ){errno=errors[i];goto error;}
		if(!errors[i])valid|=1U<<i;
	}
	if(!valid&&!protective){errno=ENODATA;goto error;}
	if(!valid||!protective||mbr[510]!=0x55||mbr[511]!=0xaa){errno=EILSEQ;goto error;}
	result=valid;
	if(valid==3&&!copies_match(&t->copy[0],&t->copy[1]))result|=GPT_STATUS_DIVERGED;
	t->valid=valid;
	t->selected=(valid&1)?0:1;
	t->recovering=valid!=3||(result&GPT_STATUS_DIVERGED);
	t->hybrid=other;
	memcpy(t->loaded_mbr,mbr,sizeof(mbr));
	if(other)result|=GPT_STATUS_HYBRID;
	if(status)*status=result;
	*out=t;
	return 0;
error:
	error=errno;
	gpt_free(t);
	return fail(error);
}

static int write_copy(const gpt*t,unsigned i,const gpt_copy*c,uint8_t*scratch);

/* Partitions of a hybrid MBR may not lie where either copy of the table does. */
static bool mbr_overlaps(const gpt*t,const uint8_t*mbr,const gpt_copy*from,
	uint64_t entries_lba)
{
	const uint64_t blocks = from->padded / t->sector;
	const uint64_t used[][2] = {{1, 1}, {t->blocks - 1U, 1},
		{from->entries_lba, blocks}, {entries_lba, blocks}};

	for (unsigned i = 0; i < 4; i++) {
		const uint8_t *entry = mbr + 446 + i * 16;
		uint64_t first = le32(entry + 8), size = le32(entry + 12);

		if (!entry[4] || entry[4] == 0xee)
			continue;
		for (unsigned j = 0; j < sizeof(used) / sizeof(*used); j++)
			if (first < used[j][0] + used[j][1] && used[j][0] < first + size)
				return true;
	}
	return false;
}

static int rebuild_copy(gpt*t,unsigned destination,unsigned source,
	const uint8_t*mbr,uint8_t*scratch)
{
	gpt_copy *from = &t->copy[source], *to = &t->copy[destination];
	uint64_t entries_lba = destination ?
		t->blocks - 1U - (uint64_t)from->padded / t->sector : 2U;

	/* Where a table usually is may be partitions' on this disk. */
	if (destination ? entries_lba <= from->last :
		entries_lba + from->padded / t->sector > from->first)
		return fail(EILSEQ);
	if (mbr_overlaps(t, mbr, from, entries_lba))
		return fail(EILSEQ);
	/* A good checksum does not keep the partitions out of that place. */
	t->selected = source;
	if (gpt_validate(t) < 0)
		return fail(errno == EINVAL ? EILSEQ : errno);
	free(to->header);
	free(to->entries);
	memset(to, 0, sizeof(*to));
	to->header_lba = destination ? t->blocks - 1U : 1U;
	to->entries_lba = entries_lba;
	to->first = from->first;
	to->last = from->last;
	to->header_size = from->header_size;
	to->count = from->count;
	to->stride = from->stride;
	to->bytes = from->bytes;
	to->padded = from->padded;
	if (!(to->header = malloc(t->sector)) ||
		!(to->entries = malloc(to->padded)))
		return -1;
	memcpy(to->header, from->header, t->sector);
	memcpy(to->entries, from->entries, to->padded);
	store64(to->header + 24, to->header_lba);
	store64(to->header + 32, from->header_lba);
	store64(to->header + 72, to->entries_lba);
	store32(to->header + 88, crc32(to->entries, to->bytes));
	store32(to->header + 16, header_crc(to->header, to->header_size));
	return write_copy(t, destination, to, scratch);
}

int gpt_load_recover(int fd, unsigned sector_size, gpt **out)
{
	gpt *table = NULL, *reloaded = NULL;
	uint8_t mbr[512], *scratch = NULL;
	int header_error[2] = {0, 0}, entry_error[2] = {0, 0};
	unsigned valid = 0, valid_index = 0, invalid_index = 1;
	bool protective, other;
	int saved;

	if (!out)
		return fail(EINVAL);
	*out = NULL;
	if (!gpt_load(fd, sector_size, out))
		return 0;
	saved = errno;
	if (!(table = calloc(1, sizeof(*table))))
		return fail(saved);
	table->fd = fd;
	if (geometry(table, sector_size) < 0 ||
		transfer(fd, mbr, sizeof(mbr), 0, false) < 0)
		goto error;
	/* gpt_load would refuse the disk after the repair as it did before. */
	mbr_kind(mbr, &protective, &other);
	if (!protective) {
		errno = saved;
		goto error;
	}
	for (unsigned i = 0; i < 2; i++) {
		header_error[i] = read_header(table, i) < 0 ? errno : 0;
		if (header_error[i] && header_error[i] != ENODATA)
			goto error;
	}
	for (unsigned i = 0; i < 2; i++)
		if (!header_error[i])
			entry_error[i] = read_entries(table, i) < 0 ? errno : 0;
	for (unsigned i = 0; i < 2; i++) {
		if (!header_error[i] && !entry_error[i]) {
			valid++;
			valid_index = i;
		} else {
			invalid_index = i;
		}
	}
	if (valid != 1) {
		errno = saved;
		goto error;
	}
	/* The damaged copy says nothing of its size, if it was read at all. */
	if (!(scratch = malloc(table->copy[valid_index].padded > table->sector ?
		table->copy[valid_index].padded : table->sector)))
		goto error;
	if (rebuild_copy(table, invalid_index, valid_index, mbr, scratch) < 0)
		goto error;
	if (gpt_load(fd, table->sector, &reloaded) < 0)
		goto error;
	free(scratch);
	gpt_free(table);
	*out = reloaded;
	return 0;
error:
	saved = errno ? errno : saved;
	free(scratch);
	gpt_free(reloaded);
	gpt_free(table);
	return fail(saved);
}

int gpt_load_recover_prefer(int fd, unsigned sector_size,
	unsigned preferred_copy, gpt **out)
{
	gpt *table = NULL;
	unsigned status = 0, valid;
	unsigned source;
	int saved;

	if (preferred_copy > 1U || !out)
		return fail(EINVAL);
	*out = NULL;
	if (!gpt_load(fd, sector_size, out))
		return 0;
	saved = errno;
	if (gpt_load_ex(fd, sector_size, GPT_LOAD_DEGRADED, &table, &status) < 0)
		return fail(saved);
	valid = status & (GPT_STATUS_PRIMARY_VALID | GPT_STATUS_BACKUP_VALID);
	if (!valid) {
		saved = EILSEQ;
		goto error;
	}
	if (valid & (1U << preferred_copy))
		source = preferred_copy;
	else
		source = (valid & GPT_STATUS_PRIMARY_VALID) ? GPT_COPY_PRIMARY :
			GPT_COPY_BACKUP;
	if (gpt_repair(table, source) < 0 || gpt_commit(table) < 0) {
		saved = errno;
		goto error;
	}
	gpt_free(table);
	table = NULL;
	if (gpt_load(fd, sector_size, out) < 0)
		return -1;
	return 0;
error:
	gpt_free(table);
	return fail(saved ? saved : EILSEQ);
}

void gpt_free(gpt*t){
	if(!t)return;
	for(unsigned i=0;i<2;i++)free(t->copy[i].header),free(t->copy[i].entries);
	for(unsigned i=0;i<2;i++)free(t->repair_before[i].header),free(t->repair_before[i].entries);
	free(t->mbr_before),free(t->mbr_after);
	free(t->edit);
	free(t);
}

size_t gpt_count(const gpt*t){
	return t->copy[t->selected].count;
}

static const uint8_t*get_entry(const gpt*t,size_t index){
	if(index>=gpt_count(t)){errno=ERANGE;return NULL;}
	const gpt_copy*copy=&t->copy[t->selected];
	const uint8_t*p=(t->edit?:copy->entries)+index*copy->stride;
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

static void decode_entry(const uint8_t*p,gpt_entry*entry){
	memcpy(entry->type,p,16),memcpy(entry->guid,p+16,16);
	entry->first_lba=le64(p+32),entry->last_lba=le64(p+40),entry->attributes=le64(p+48);
	decode_name(p+56,entry->name);
}

int gpt_get(const gpt*t,size_t index,gpt_entry*entry){
	const uint8_t*p=get_entry(t,index);
	if(!p)return -1;
	decode_entry(p,entry);
	if(entry->first_lba<t->copy[t->selected].first||entry->first_lba>entry->last_lba||
		entry->last_lba>t->copy[t->selected].last)return fail(EILSEQ);
	return 0;
}

static bool bytes_zero(const uint8_t*data,size_t size);

int gpt_foreach_change(const gpt*t,gpt_change_fn fn,void*data){
	const gpt_copy*source=&t->copy[t->selected];
	const uint8_t*after=t->edit?:source->entries;
	for(unsigned i=0;i<2;i++){
		const gpt_copy*copy=&t->copy[i];
		if(!(t->valid&(1U<<i))||(i!=t->selected&&!t->repair_pending))continue;
		size_t count=copy->count>source->count?copy->count:source->count;
		for(size_t j=0;j<count;j++){
			const uint8_t*a=j<copy->count?copy->entries+j*copy->stride:NULL;
			const uint8_t*b=j<source->count?after+j*source->stride:NULL;
			gpt_entry old={0},next={0};
			if(a&&bytes_zero(a,16))a=NULL;
			if(b&&bytes_zero(b,16))b=NULL;
			if((!a&&!b)||(a&&b&&copy->stride==source->stride&&!memcmp(a,b,copy->stride)))continue;
			if(a)decode_entry(a,&old);
			if(b)decode_entry(b,&next);
			int r=fn(a?&old:NULL,b?&next:NULL,data);
			if(r)return r;
		}
	}
	return 0;
}

int gpt_set_attributes(gpt*t,size_t index,uint64_t attributes){
	const uint8_t*p=get_entry(t,index);
	if(!p)return -1;
	if(t->committed)return fail(EBUSY);
	if(t->recovering&&!t->repair_pending)return fail(EILSEQ);
	if(le64(p+48)==attributes)return 0;
	if(!t->edit){
		if(!(t->edit=malloc(t->copy[t->selected].bytes)))return -1;
		memcpy(t->edit,t->copy[t->selected].entries,t->copy[t->selected].bytes);
	}
	attributes=htole64(attributes);
	memcpy(t->edit+index*t->copy[t->selected].stride+48,&attributes,sizeof(attributes));
	t->checked_edit=true;
	return 0;
}

static bool bytes_zero(const uint8_t*data,size_t size){
	for(size_t i=0;i<size;i++)if(data[i])return false;
	return true;
}

int gpt_create_ex(int fd,unsigned sector_size,const uint8_t disk_guid[16],unsigned flags,gpt**out){
	gpt*t;
	uint64_t array_blocks,first,last;
	size_t bytes=128U*GPT_ENTRY_SIZE,padded;
	bool protective=false,other=false;
	int error;
	if(!out||!disk_guid||bytes_zero(disk_guid,16)||
	   (flags&~GPT_CREATE_REPLACE_MBR))return fail(EINVAL);
	*out=NULL;
	if(!(t=calloc(1,sizeof(*t))))return -1;
	t->fd=fd;
	if(geometry(t,sector_size)<0)goto error;
	padded=(bytes+t->sector-1)&~((size_t)t->sector-1);
	array_blocks=padded/t->sector;
	if(t->blocks<=array_blocks*2+3){errno=ENOSPC;goto error;}
	first=2+array_blocks,last=t->blocks-2-array_blocks;
	if(!(t->mbr_before=malloc(t->sector))||!(t->mbr_after=malloc(t->sector)))goto error;
	if(transfer(fd,t->mbr_before,t->sector,0,false)<0)goto error;
	mbr_kind(t->mbr_before,&protective,&other);
	if(protective&&other){errno=EROFS;goto error;}
	if(protective||(other&&!(flags&GPT_CREATE_REPLACE_MBR))){errno=EEXIST;goto error;}
	memcpy(t->mbr_after,t->mbr_before,t->sector);
	memset(t->mbr_after+446,0,64);
	t->mbr_after[447]=0,t->mbr_after[448]=2,t->mbr_after[449]=0;
	t->mbr_after[450]=0xee,t->mbr_after[451]=0xff,t->mbr_after[452]=0xff,t->mbr_after[453]=0xff;
	store32(t->mbr_after+454,1);
	store32(t->mbr_after+458,t->blocks-1>UINT32_MAX?UINT32_MAX:(uint32_t)(t->blocks-1));
	t->mbr_after[510]=0x55,t->mbr_after[511]=0xaa;
	for(unsigned i=0;i<2;i++){
		gpt_copy*copy=&t->copy[i],*saved=&t->repair_before[i];
		copy->header_lba=i?t->blocks-1:1;
		copy->entries_lba=i?t->blocks-1-array_blocks:2;
		copy->first=first,copy->last=last,copy->header_size=GPT_HEADER_SIZE;
		copy->count=128,copy->stride=GPT_ENTRY_SIZE,copy->bytes=bytes,copy->padded=padded;
		saved->header_lba=copy->header_lba,saved->entries_lba=copy->entries_lba,saved->padded=padded;
		if(!(copy->header=calloc(1,t->sector))||!(copy->entries=calloc(1,padded))||
		   !(saved->header=malloc(t->sector))||!(saved->entries=malloc(padded)))goto error;
		if(transfer(fd,saved->header,t->sector,saved->header_lba*t->sector,false)<0||
		   transfer(fd,saved->entries,padded,saved->entries_lba*t->sector,false)<0)goto error;
		if(!memcmp(saved->header,"EFI PART",8)){errno=EEXIST;goto error;}
		memcpy(copy->header,"EFI PART",8);
		store32(copy->header+8,0x10000),store32(copy->header+12,GPT_HEADER_SIZE);
		store64(copy->header+24,copy->header_lba),store64(copy->header+32,i?1:t->blocks-1);
		store64(copy->header+40,first),store64(copy->header+48,last);
		memcpy(copy->header+56,disk_guid,16);
		store64(copy->header+72,copy->entries_lba);
		store32(copy->header+80,copy->count),store32(copy->header+84,copy->stride);
		store32(copy->header+88,crc32(copy->entries,bytes));
		store32(copy->header+16,header_crc(copy->header,GPT_HEADER_SIZE));
	}
	if(!(t->edit=calloc(1,bytes)))goto error;
	t->valid=3,t->recovering=true,t->repair_pending=true,t->creating=true;
	*out=t;
	return 0;
error:
	error=errno;
	gpt_free(t);
	return fail(error);
}

int gpt_create(int fd,unsigned sector_size,const uint8_t disk_guid[16],gpt**out){
	return gpt_create_ex(fd,sector_size,disk_guid,0,out);
}

static int encode_name(const char*name,size_t size,uint8_t*out){
	const uint8_t*data=(const uint8_t*)name;
	size_t at=0,units=0;
	memset(out,0,72);
	while(at<size&&data[at]){
		uint32_t code=data[at];
		unsigned length;
		if(code<0x80)length=1;
		else if(code>=0xc2&&code<=0xdf)code&=0x1f,length=2;
		else if(code>=0xe0&&code<=0xef)code&=0x0f,length=3;
		else if(code>=0xf0&&code<=0xf4)code&=7,length=4;
		else return fail(EILSEQ);
		if(length>size-at)return fail(EILSEQ);
		for(unsigned i=1;i<length;i++){
			if((data[at+i]&0xc0)!=0x80)return fail(EILSEQ);
			code=(code<<6)|(data[at+i]&0x3f);
		}
		if((length==2&&code<0x80)||(length==3&&code<0x800)||
		   (length==4&&code<0x10000)||(code>=0xd800&&code<=0xdfff)||code>0x10ffff)
			return fail(EILSEQ);
		if(units+(code>=0x10000?2:1)>36)return fail(ENAMETOOLONG);
		if(code>=0x10000){
			code-=0x10000;
			unsigned high=0xd800+(code>>10),low=0xdc00+(code&0x3ff);
			out[units*2]=(uint8_t)high,out[units*2+1]=(uint8_t)(high>>8),units++;
			code=low;
		}
		out[units*2]=(uint8_t)code,out[units*2+1]=(uint8_t)(code>>8),units++;
		at+=length;
	}
	return at<size?0:fail(ENAMETOOLONG);
}

static int ensure_edit(gpt*t){
	if(t->committed)return fail(EBUSY);
	if(t->recovering&&!t->repair_pending)return fail(EILSEQ);
	if(!t->edit){
		if(!(t->edit=malloc(t->copy[t->selected].bytes)))return -1;
		memcpy(t->edit,t->copy[t->selected].entries,t->copy[t->selected].bytes);
	}
	return 0;
}

int gpt_get_disk_guid(const gpt*t,uint8_t guid[16]){
	if(!t||!guid)return fail(EINVAL);
	memcpy(guid,t->copy[t->selected].header+56,16);
	return 0;
}

int gpt_get_geometry(const gpt*t,unsigned*sector,uint64_t*blocks,
	uint64_t*first_usable,uint64_t*last_usable,uint32_t*count,uint32_t*stride){
	const gpt_copy*copy;
	if(!t)return fail(EINVAL);
	copy=&t->copy[t->selected];
	if(sector)*sector=t->sector;
	if(blocks)*blocks=t->blocks;
	if(first_usable)*first_usable=copy->first;
	if(last_usable)*last_usable=copy->last;
	if(count)*count=copy->count;
	if(stride)*stride=copy->stride;
	return 0;
}

int gpt_set_entry(gpt*t,size_t index,const gpt_entry*entry){
	uint8_t name[72],*data;
	if(!t||!entry)return fail(EINVAL);
	if(index>=gpt_count(t))return fail(ERANGE);
	if(bytes_zero(entry->type,16)||bytes_zero(entry->guid,16))return fail(EINVAL);
	if(entry->first_lba<t->copy[t->selected].first||entry->first_lba>entry->last_lba||
	   entry->last_lba>t->copy[t->selected].last)return fail(ERANGE);
	if(encode_name(entry->name,sizeof(entry->name),name)<0||ensure_edit(t)<0)return -1;
	data=t->edit+index*t->copy[t->selected].stride;
	memcpy(data,entry->type,16),memcpy(data+16,entry->guid,16);
	store64(data+32,entry->first_lba),store64(data+40,entry->last_lba);
	store64(data+48,entry->attributes),memcpy(data+56,name,sizeof(name));
	t->checked_edit=true;
	return 0;
}

int gpt_set_last_lba(gpt*t,size_t index,uint64_t last_lba){
	const uint8_t*p;
	uint8_t*data;
	if(!t)return fail(EINVAL);
	p=get_entry(t,index);
	if(!p)return -1;
	if(last_lba<le64(p+32)||last_lba>t->copy[t->selected].last)
		return fail(ERANGE);
	if(ensure_edit(t)<0)return -1;
	data=t->edit+index*t->copy[t->selected].stride;
	store64(data+40,last_lba),t->checked_edit=true;
	return 0;
}

int gpt_delete_entry(gpt*t,size_t index){
	if(!t)return fail(EINVAL);
	if(!get_entry(t,index))return -1;
	if(ensure_edit(t)<0)return -1;
	memset(t->edit+index*t->copy[t->selected].stride,0,t->copy[t->selected].stride);
	t->checked_edit=true;
	return 0;
}

int gpt_set_alignment(gpt*t,uint64_t bytes){
	if(!t||!bytes||bytes%t->sector)return fail(EINVAL);
	if(t->committed)return fail(EBUSY);
	t->alignment=bytes/t->sector;
	return 0;
}

typedef struct gpt_validation_entry{
	uint64_t first,last;
	uint8_t guid[16];
}gpt_validation_entry;

static int compare_range(const void*first,const void*second){
	const gpt_validation_entry*a=first,*b=second;
	return a->first<b->first?-1:a->first>b->first?1:0;
}

static int compare_guid(const void*first,const void*second){
	const gpt_validation_entry*a=first,*b=second;
	return memcmp(a->guid,b->guid,16);
}

int gpt_validate(const gpt*t){
	const gpt_copy*copy;
	gpt_validation_entry*entries;
	size_t used=0;
	uint64_t alignment;
	int error=0;
	if(!t)return fail(EINVAL);
	copy=&t->copy[t->selected];
	if(!(entries=malloc((size_t)copy->count*sizeof(*entries))))return -1;
	alignment=t->alignment?:1048576U/t->sector;
	if(!alignment)alignment=1;
	for(size_t i=0;i<copy->count;i++){
		const uint8_t*data=(t->edit?:copy->entries)+i*copy->stride;
		const uint8_t*original=copy->entries+i*copy->stride;
		uint64_t first=le64(data+32),last=le64(data+40);
		if(bytes_zero(data,16))continue;
		if(bytes_zero(data+16,16)||first<copy->first||first>last||last>copy->last||
		   (first%alignment&&(bytes_zero(original,16)||first!=le64(original+32)))){
			error=EINVAL;
			goto out;
		}
		entries[used].first=first,entries[used].last=last;
		memcpy(entries[used++].guid,data+16,16);
	}
	qsort(entries,used,sizeof(*entries),compare_range);
	for(size_t i=1;i<used;i++)if(entries[i].first<=entries[i-1].last){error=EINVAL;goto out;}
	qsort(entries,used,sizeof(*entries),compare_guid);
	for(size_t i=1;i<used;i++)if(!memcmp(entries[i-1].guid,entries[i].guid,16)){error=EINVAL;goto out;}
out:
	free(entries);
	return error?fail(error):0;
}

int gpt_discard(gpt*t){
	if(!t)return fail(EINVAL);
	if(t->committed)return fail(EBUSY);
	free(t->edit),t->edit=NULL,t->checked_edit=false;
	for(unsigned i=0;i<2;i++){
		free(t->repair_before[i].header),free(t->repair_before[i].entries);
		memset(&t->repair_before[i],0,sizeof(t->repair_before[i]));
	}
	t->repair_pending=false;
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

int gpt_repair(gpt*t,unsigned source_copy){
	const gpt_copy*source;
	gpt selected;
	uint8_t*edit=NULL;
	int error=0;
	if(!t||source_copy>1)return fail(EINVAL);
	if(t->committed||t->repair_pending||t->edit)return fail(EBUSY);
	if(!t->recovering||!(t->valid&(1U<<source_copy)))return fail(EINVAL);
	selected=*t;
	selected.selected=source_copy;
	if(gpt_validate(&selected)<0)return -1;
	source=&t->copy[source_copy];
	if(!(edit=malloc(source->bytes)))return -1;
	memcpy(edit,source->entries,source->bytes);
	for(unsigned i=0;i<2;i++){
		gpt_copy*saved=&t->repair_before[i];
		uint64_t blocks=source->padded/t->sector;
		saved->header_lba=i?t->blocks-1:1;
		saved->entries_lba=(t->valid&(1U<<i))?t->copy[i].entries_lba:
			(i?t->blocks-1-blocks:2);
		saved->padded=source->padded;
		if((!i&&(saved->entries_lba<2||saved->entries_lba>=source->first||
			blocks>source->first-saved->entries_lba))||
		   (i&&(saved->entries_lba<=source->last||saved->entries_lba>=saved->header_lba||
			blocks>saved->header_lba-saved->entries_lba))){error=EILSEQ;goto fail;}
		if(!(saved->header=malloc(t->sector))||!(saved->entries=malloc(saved->padded))){error=errno;goto fail;}
		if(transfer(t->fd,saved->header,t->sector,saved->header_lba*t->sector,false)<0||
		   transfer(t->fd,saved->entries,saved->padded,saved->entries_lba*t->sector,false)<0){error=errno;goto fail;}
		if(t->copy[i].header&&memcmp(saved->header,t->copy[i].header,t->sector)){error=ESTALE;goto fail;}
		if((t->valid&(1U<<i))&&memcmp(saved->entries,t->copy[i].entries,
		   saved->padded<t->copy[i].padded?saved->padded:t->copy[i].padded)){
			error=ESTALE;goto fail;
		}
	}
	t->selected=source_copy;
	t->edit=edit;
	t->repair_pending=true;
	return 0;
fail:
	for(unsigned i=0;i<2;i++){
		free(t->repair_before[i].header),free(t->repair_before[i].entries);
		memset(&t->repair_before[i],0,sizeof(t->repair_before[i]));
	}
	free(edit);
	return fail(error);
}

static int repair_check(const gpt*t,const gpt_copy*copy,uint8_t*scratch){
	gpt_region header={copy->header_lba*t->sector,t->sector};
	gpt_region entries={copy->entries_lba*t->sector,copy->padded};
	if(compare(t->fd,scratch,copy->header,header)<0)return -1;
	return compare(t->fd,scratch,copy->entries,entries);
}

static int repair_write(const gpt*t,const gpt_copy*copy,uint8_t*scratch){
	if(transfer(t->fd,copy->entries,copy->padded,copy->entries_lba*t->sector,true)<0||
	   transfer(t->fd,copy->header,t->sector,copy->header_lba*t->sector,true)<0||
	   fsync(t->fd)<0)return -1;
	return repair_check(t,copy,scratch);
}

static int repair_transaction(gpt*t,bool revert,bool dry){
	const gpt_copy*source=&t->copy[t->selected];
	gpt_copy next[2]={0};
	gpt current={.fd=t->fd};
	uint8_t*scratch=NULL;
	unsigned touched=0;
	unsigned first=revert?t->selected:(t->selected^1U);
	bool mbr_touched=false;
	int error=0;
	if(geometry(&current,t->sector)<0)return -1;
	if(current.blocks!=t->blocks)return fail(ESTALE);
	if(!(scratch=malloc(source->padded>t->sector?source->padded:t->sector)))return -1;
	for(unsigned i=0;i<2;i++){
		const gpt_copy*before=&t->repair_before[i];
		next[i].header_lba=before->header_lba;
		next[i].entries_lba=before->entries_lba;
		next[i].padded=before->padded;
		if(!(next[i].header=malloc(t->sector))||!(next[i].entries=malloc(before->padded))){error=errno;goto out;}
		memcpy(next[i].header,before->header,t->sector);
		memcpy(next[i].header,source->header,source->header_size);
		memcpy(next[i].entries,before->entries,before->padded);
		memcpy(next[i].entries,t->edit,source->bytes);
		store64(next[i].header+24,next[i].header_lba);
		store64(next[i].header+32,i?1:t->blocks-1);
		store64(next[i].header+72,next[i].entries_lba);
		store32(next[i].header+88,crc32(t->edit,source->bytes));
		store32(next[i].header+16,header_crc(next[i].header,source->header_size));
		if(repair_check(t,revert?&next[i]:before,scratch)<0){error=errno;goto out;}
	}
	if(t->creating&&compare(t->fd,scratch,revert?t->mbr_after:t->mbr_before,
		(gpt_region){0,t->sector})<0){error=errno;goto out;}
	if(dry)goto out;
	for(unsigned n=0;n<2;n++){
		unsigned i=n?(first^1U):first;
		touched|=1U<<i;
		if(repair_write(t,revert?&t->repair_before[i]:&next[i],scratch)<0){
			error=errno;
			goto restore;
		}
	}
	if(t->creating){
		const uint8_t*mbr=revert?t->mbr_before:t->mbr_after;
		mbr_touched=true;
		if(transfer(t->fd,(void*)mbr,t->sector,0,true)<0||fsync(t->fd)<0||
		   compare(t->fd,scratch,mbr,(gpt_region){0,t->sector})<0){error=errno;goto restore;}
	}
	t->committed=!revert;
	goto out;
restore:
	if(mbr_touched){
		const uint8_t*mbr=revert?t->mbr_after:t->mbr_before;
		if(transfer(t->fd,(void*)mbr,t->sector,0,true)<0||fsync(t->fd)<0||
		   compare(t->fd,scratch,mbr,(gpt_region){0,t->sector})<0)error=EUCLEAN;
	}
	for(unsigned n=0;n<2;n++){
		unsigned j=n?first:(first^1U);
		if(!(touched&(1U<<j)))continue;
		if(repair_write(t,revert?&next[j]:&t->repair_before[j],scratch)<0){
			error=EUCLEAN;
			break;
		}
	}
out:
	for(unsigned i=0;i<2;i++)free(next[i].header),free(next[i].entries);
	free(scratch);
	return error?fail(error):0;
}

static int check_copy(const gpt*t,unsigned i,const gpt_copy*c,uint8_t*scratch){
	gpt_region header,entries;
	if(gpt_regions(t,i,&header,&entries)<0)return -1;
	if(compare(t->fd,scratch,c->header,header)<0)return -1;
	return compare(t->fd,scratch,c->entries,entries);
}

static int write_copy(const gpt*t,unsigned i,const gpt_copy*c,uint8_t*scratch){
	gpt_region header,entries;
	if(gpt_regions(t,i,&header,&entries)<0)return -1;
	if(transfer(t->fd,c->entries,entries.size,entries.offset,true)<0||
		transfer(t->fd,c->header,header.size,header.offset,true)<0||
		fsync(t->fd)<0)return -1;
	return check_copy(t,i,c,scratch);
}

static int transaction(gpt*t,bool revert,bool dry){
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
	if(dry)goto out;
	for(int i=1;i>=0;i--){
		touched|=1U<<i;
		if(write_copy(t,i,revert?&t->copy[i]:&next[i],scratch)<0){
			error=errno;
			for(unsigned j=0;j<2;j++)if(touched&(1U<<j)){
				if(write_copy(t,j,revert?&next[j]:&t->copy[j],scratch)<0){
					error=EUCLEAN;
					break;
				}
			}
			goto out;
		}
	}
	t->committed=!revert;
out:
	for(unsigned i=0;i<2;i++)free(next[i].header),free(next[i].entries);
	free(scratch);
	return error?fail(error):0;
}

static int commit(gpt*t,bool dry){
	uint8_t mbr[512];
	if(!t)return fail(EINVAL);
	if(t->hybrid)return fail(EROFS);
	if(gpt_validate(t)<0)return -1;
	if(t->committed)return fail(EBUSY);
	if(!t->creating&&(t->checked_edit||t->repair_pending)){
		if(transfer(t->fd,mbr,sizeof(mbr),0,false)<0)return -1;
		if(memcmp(t->loaded_mbr,mbr,sizeof(mbr)))return fail(ESTALE);
	}
	if(t->repair_pending)return repair_transaction(t,false,dry);
	if(t->recovering)return fail(EILSEQ);
	return t->checked_edit?transaction(t,false,dry):0;
}

int gpt_commit(gpt*t){
	return commit(t,false);
}

int gpt_check_commit(gpt*t){
	return commit(t,true);
}

int gpt_revert(gpt*t){
	if(!t)return fail(EINVAL);
	if(t->repair_pending)return t->committed?repair_transaction(t,true,false):0;
	return t->committed?transaction(t,true,false):0;
}
