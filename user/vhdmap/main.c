/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Map a VHDX file on a mounted filesystem as a partition-scanned device-mapper
 * disk using in-tree VHDX parsing, Linux FS_IOC_FIEMAP, and Linux /dev/mapper/control.
 */

#include"vhdx.h"
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<linux/dm-ioctl.h>
#include<linux/fiemap.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/ioctl.h>
#include<sys/stat.h>
#include<unistd.h>

#define SECTOR_SIZE 512ULL
#define DM_CTL_PATH "/dev/mapper/control"
#define MAX_DM_TARGETS 4096U
#define FIEMAP_BATCH 64U
#define FIEMAP_REJECT_FLAGS ( \
	FIEMAP_EXTENT_UNKNOWN|FIEMAP_EXTENT_DELALLOC|FIEMAP_EXTENT_ENCODED| \
	FIEMAP_EXTENT_DATA_ENCRYPTED|FIEMAP_EXTENT_NOT_ALIGNED| \
	FIEMAP_EXTENT_DATA_INLINE|FIEMAP_EXTENT_UNWRITTEN|FIEMAP_EXTENT_SHARED)

typedef struct file_extents{
	struct fiemap_extent*items;
	size_t count;
	size_t cap;
}file_extents;

typedef struct dm_spec_entry{
	uint64_t start;
	uint64_t length;
	uint64_t file_sector;
	bool is_zero;
}dm_spec_entry;

typedef struct dm_builder{
	const file_extents*extents;
	dm_spec_entry*entries;
	size_t count;
	size_t cap;
}dm_builder;

static int load_fiemap(int fd,uint64_t file_size,file_extents*out){
	memset(out,0,sizeof(*out));
	size_t buf_sz=sizeof(struct fiemap)+FIEMAP_BATCH*sizeof(struct fiemap_extent);
	struct fiemap*fm=malloc(buf_sz);
	if(!fm)return ENOMEM;
	uint64_t pos=0;
	int r=0;
	while(pos<file_size){
		memset(fm,0,buf_sz);
		fm->fm_start=pos;
		fm->fm_length=file_size-pos;
		fm->fm_flags=FIEMAP_FLAG_SYNC;
		fm->fm_extent_count=FIEMAP_BATCH;
		if(ioctl(fd,FS_IOC_FIEMAP,fm)<0){r=errno;break;}
		if(!fm->fm_mapped_extents)break;
		bool saw_last=false;
		for(uint32_t i=0;i<fm->fm_mapped_extents;i++){
			const struct fiemap_extent*e=&fm->fm_extents[i];
			if(e->fe_flags&FIEMAP_REJECT_FLAGS){r=ENOTSUP;break;}
			if((e->fe_logical%SECTOR_SIZE)||(e->fe_physical%SECTOR_SIZE)||(e->fe_length%SECTOR_SIZE)){
				r=EINVAL;break;
			}
			if(out->count==out->cap){
				size_t ncap=out->cap?out->cap*2U:64U;
				struct fiemap_extent*n=realloc(out->items,ncap*sizeof(*n));
				if(!n){r=ENOMEM;break;}
				out->items=n;out->cap=ncap;
			}
			out->items[out->count++]=*e;
			pos=e->fe_logical+e->fe_length;
			if(e->fe_flags&FIEMAP_EXTENT_LAST)saw_last=true;
		}
		if(r||saw_last)break;
	}
	free(fm);
	if(r){free(out->items);memset(out,0,sizeof(*out));}
	return r;
}

static int push_entry(dm_builder*b,uint64_t start,uint64_t length,uint64_t file_sector,bool is_zero){
	if(!length)return 0;
	if(b->count>0){
		dm_spec_entry*prev=&b->entries[b->count-1];
		if(prev->is_zero==is_zero&&prev->start+prev->length==start&&
		   (is_zero||prev->file_sector+prev->length==file_sector)){
			prev->length+=length;
			return 0;
		}
	}
	if(b->count>=MAX_DM_TARGETS)return E2BIG;
	if(b->count==b->cap){
		size_t ncap=b->cap?b->cap*2U:64U;
		dm_spec_entry*n=realloc(b->entries,ncap*sizeof(*n));
		if(!n)return ENOMEM;
		b->entries=n;b->cap=ncap;
	}
	b->entries[b->count++]=(dm_spec_entry){
		.start=start,.length=length,.file_sector=file_sector,.is_zero=is_zero,
	};
	return 0;
}

static int map_block_cb(void*ctx,uint64_t virt_off,uint64_t file_off,uint64_t length,bool present){
	dm_builder*b=ctx;
	if((virt_off%SECTOR_SIZE)||(length%SECTOR_SIZE))return EINVAL;
	if(!present)return push_entry(b,virt_off/SECTOR_SIZE,length/SECTOR_SIZE,0,true);
	if(file_off%SECTOR_SIZE)return EINVAL;

	uint64_t cur_v=virt_off,cur_f=file_off,rem=length;
	for(size_t i=0;i<b->extents->count&&rem;i++){
		const struct fiemap_extent*e=&b->extents->items[i];
		uint64_t e_end=e->fe_logical+e->fe_length;
		if(e_end<=cur_f)continue;
		if(e->fe_logical>cur_f){
			uint64_t hole=e->fe_logical-cur_f;
			if(hole>rem)hole=rem;
			int r=push_entry(b,cur_v/SECTOR_SIZE,hole/SECTOR_SIZE,0,true);
			if(r)return r;
			cur_v+=hole;cur_f+=hole;rem-=hole;
			if(!rem)break;
		}
		uint64_t avail=e_end-cur_f;
		uint64_t take=avail<rem?avail:rem;
		int r=push_entry(b,cur_v/SECTOR_SIZE,take/SECTOR_SIZE,cur_f/SECTOR_SIZE,false);
		if(r)return r;
		cur_v+=take;cur_f+=take;rem-=take;
	}
	if(rem)return push_entry(b,cur_v/SECTOR_SIZE,rem/SECTOR_SIZE,0,true);
	return 0;
}

static void init_dm_header(struct dm_ioctl*io,size_t data_size,const char*name,uint32_t flags){
	memset(io,0,sizeof(*io));
	io->version[0]=DM_VERSION_MAJOR;
	io->version[1]=DM_VERSION_MINOR;
	io->version[2]=DM_VERSION_PATCHLEVEL;
	io->data_size=(uint32_t)data_size;
	io->data_start=sizeof(*io);
	io->flags=flags;
	if(name)snprintf(io->name,sizeof(io->name),"%s",name);
}

static size_t align8(size_t n){return (n+7U)&~7U;}

static int dm_map_file(const char*label,int vhdx_fd,const dm_builder*b,
	char*dm_name_out,size_t dm_name_size){
	int ctl=open(DM_CTL_PATH,O_RDWR|O_CLOEXEC);
	if(ctl<0)return errno;

	struct dm_ioctl io;
	init_dm_header(&io,sizeof(io),label,DM_READONLY_FLAG);
	if(ioctl(ctl,DM_DEV_CREATE,&io)<0){
		int e=errno;close(ctl);return e;
	}

	char fd_path[64];
	snprintf(fd_path,sizeof(fd_path),"/proc/self/fd/%d",vhdx_fd);

	size_t payload_size=0;
	for(size_t i=0;i<b->count;i++){
		char params[128];
		int plen=b->entries[i].is_zero?0:
			snprintf(params,sizeof(params),"%s %llu",fd_path,(unsigned long long)b->entries[i].file_sector);
		payload_size+=align8(sizeof(struct dm_target_spec)+(size_t)plen+1U);
	}
	size_t total=sizeof(struct dm_ioctl)+payload_size;
	uint8_t*buf=calloc(1,total);
	if(!buf){
		init_dm_header(&io,sizeof(io),label,0);
		(void)ioctl(ctl,DM_DEV_REMOVE,&io);
		close(ctl);
		return ENOMEM;
	}
	struct dm_ioctl*load=(struct dm_ioctl*)buf;
	init_dm_header(load,total,label,DM_READONLY_FLAG);
	load->target_count=(uint32_t)b->count;
	size_t off=sizeof(*load);
	for(size_t i=0;i<b->count;i++){
		struct dm_target_spec*sp=(struct dm_target_spec*)(buf+off);
		sp->sector_start=b->entries[i].start;
		sp->length=b->entries[i].length;
		char*params=(char*)(sp+1);
		size_t plen=0;
		if(b->entries[i].is_zero){
			snprintf(sp->target_type,sizeof(sp->target_type),"zero");
			params[0]=0;plen=1;
		}else{
			snprintf(sp->target_type,sizeof(sp->target_type),"linear");
			plen=(size_t)snprintf(params,128,"%s %llu",fd_path,
				(unsigned long long)b->entries[i].file_sector)+1U;
		}
		size_t step=align8(sizeof(*sp)+plen);
		sp->next=(i+1U<b->count)?(uint32_t)step:0U;
		off+=step;
	}
	int r=0;
	if(ioctl(ctl,DM_TABLE_LOAD,load)<0)r=errno;
	free(buf);
	if(!r){
		init_dm_header(&io,sizeof(io),label,0);
		if(ioctl(ctl,DM_DEV_SUSPEND,&io)<0)r=errno;
		else if(dm_name_out)snprintf(dm_name_out,dm_name_size,"%s",io.name);
	}
	if(r){
		init_dm_header(&io,sizeof(io),label,0);
		(void)ioctl(ctl,DM_DEV_REMOVE,&io);
	}
	close(ctl);
	return r;
}

static void derive_label(const char*path,char*out,size_t out_size){
	const char*base=strrchr(path,'/');
	base=base?base+1:path;
	size_t len=strlen(base);
	if(len>5&&!strcasecmp(base+len-5,".vhdx"))len-=5;
	if(len>=out_size)len=out_size-1;
	size_t j=0;
	for(size_t i=0;i<len;i++){
		unsigned char c=(unsigned char)base[i];
		out[j++]=(isalnum(c)||c=='-'||c=='_'||c=='.')?(char)c:'_';
	}
	out[j]=0;
	if(!out[0])snprintf(out,out_size,"vhdx");
}

static int map_one_vhdx(const char*path,const char*label_arg){
	int fd=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
	if(fd<0){perror(path);return 1;}
	struct stat st;
	if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)||st.st_size<=0){
		fprintf(stderr,"vhdmap: %s: not a regular non-empty file\n",path);
		close(fd);return 1;
	}
	vhdx_info info;
	int r=vhdx_open(fd,(uint64_t)st.st_size,&info);
	if(r){
		fprintf(stderr,"vhdmap: %s: invalid VHDX: %s\n",path,strerror(r));
		close(fd);return 1;
	}
	file_extents ext;
	r=load_fiemap(fd,(uint64_t)st.st_size,&ext);
	if(r){
		fprintf(stderr,"vhdmap: %s: FIEMAP rejected: %s\n",path,strerror(r));
		close(fd);return 1;
	}
	dm_builder b={.extents=&ext};
	r=vhdx_for_each_block(fd,&info,map_block_cb,&b);
	free(ext.items);
	if(r){
		fprintf(stderr,"vhdmap: %s: block mapping failed: %s\n",path,strerror(r));
		free(b.entries);close(fd);return 1;
	}
	char label[DM_NAME_LEN];
	if(label_arg&&label_arg[0])snprintf(label,sizeof(label),"%s",label_arg);
	else derive_label(path,label,sizeof(label));
	char dm_name[DM_NAME_LEN]={0};
	r=dm_map_file(label,fd,&b,dm_name,sizeof(dm_name));
	free(b.entries);
	close(fd);
	if(r){
		fprintf(stderr,"vhdmap: %s: dm map failed: %s\n",path,strerror(r));
		return 1;
	}
	printf("/dev/%s\n",dm_name);
	return 0;
}

int main(int argc,char**argv){
	if(argc==3&&!strcmp(argv[1],"--remove")){
		int ctl=open(DM_CTL_PATH,O_RDWR|O_CLOEXEC);
		if(ctl<0){perror(DM_CTL_PATH);return 1;}
		struct dm_ioctl io;
		init_dm_header(&io,sizeof(io),argv[2],0);
		int r=ioctl(ctl,DM_DEV_REMOVE,&io)<0?errno:0;
		close(ctl);
		if(r){fprintf(stderr,"vhdmap: remove %s: %s\n",argv[2],strerror(r));return 1;}
		return 0;
	}
	if(argc<2){
		fprintf(stderr,"usage: vhdmap <file.vhdx> [label] | vhdmap --remove <name>\n");
		return 2;
	}
	return map_one_vhdx(argv[1],argc>=3?argv[2]:NULL);
}
