/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Map VHDX files on mounted filesystems as partition-scanned device-mapper
 * disks using in-tree VHDX parsing, Linux FS_IOC_FIEMAP, and Linux /dev/mapper/control.
 */

#include"follow.h"
#include"vhdx.h"
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<getopt.h>
#include<linux/dm-ioctl.h>
#include<linux/fiemap.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>
#include<sys/file.h>
#include<sys/ioctl.h>
#include<sys/stat.h>
#include<time.h>
#include<unistd.h>

#define SECTOR_SIZE 512ULL
#define DM_CTL_PATH "/dev/mapper/control"
#define SOURCE_DIR "/run/vhdmap"
#define SCAN_LOCK "/run/vhdmap.lock"
#define ANDROID_DATA "/android-data"
#define BOOT_SWITCH "vhdmap.scan=1"
#define FBE_SWITCH "qcom_qtee.query=keymint-ro-fbe"
#define SCAN_DEFAULT_DEPTH 2U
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

typedef struct map_options{
	bool dry;
}map_options;

typedef struct scan_dirent64{
	uint64_t ino;
	int64_t off;
	uint16_t reclen;
	uint8_t type;
	char name[];
}scan_dirent64;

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
		uint64_t take=e_end-cur_f;
		if(take>rem)take=rem;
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

/* Always read-only: the blocks belong to the filesystem the file is on. */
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

static bool resolve_mount_source(const char*path,char*dev_out,size_t dev_size){
	FILE*fp=fopen("/proc/mounts","r");
	if(!fp)return false;
	char line[512];
	size_t best=0;
	bool found=false;
	while(fgets(line,sizeof(line),fp)){
		char src[128],mnt[256],fstype[64],opts[128];
		if(sscanf(line,"%127s %255s %63s %127s",src,mnt,fstype,opts)!=4)continue;
		size_t mlen=strlen(mnt);
		if(mlen<best)continue;
		bool match=(mlen==1&&mnt[0]=='/')||
			(!strncmp(path,mnt,mlen)&&(path[mlen]=='/'||path[mlen]==0));
		if(match){
			const char*base=strrchr(src,'/');
			snprintf(dev_out,dev_size,"%s",base?base+1:src);
			best=mlen;
			found=true;
		}
	}
	fclose(fp);
	return found;
}

static void record_source(const char*disk,const char*path){
	char dev[128]="vhdx";
	(void)resolve_mount_source(path,dev,sizeof(dev));
	(void)mkdir(SOURCE_DIR,0755);
	char out_path[256];
	snprintf(out_path,sizeof(out_path),"%s/%s",SOURCE_DIR,disk);
	int fd=open(out_path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0644);
	if(fd<0){perror(out_path);return;}
	char line[640];
	int n=snprintf(line,sizeof(line),"%s %s\n",dev,path);
	if(n>0){
		size_t wr=(size_t)(n<(int)sizeof(line)?n:(int)sizeof(line)-1);
		if(write(fd,line,wr)<0)perror(out_path);
	}
	close(fd);
}

/* Whether the record of disk names path, and that disk is still there. */
static bool disk_maps(const char*disk,const char*path){
	char at[320],line[640];
	struct stat st;
	snprintf(at,sizeof(at),"%s/%s",SOURCE_DIR,disk);
	int fd=open(at,O_RDONLY|O_CLOEXEC);
	if(fd<0)return false;
	ssize_t n=read(fd,line,sizeof(line)-1U);
	close(fd);
	if(n<=0)return false;
	line[n]=0;
	line[strcspn(line,"\n")]=0;
	const char*source=strchr(line,' ');
	if(!source||strcmp(source+1,path))return false;
	snprintf(at,sizeof(at),"/dev/%s",disk);
	return !stat(at,&st)&&S_ISBLK(st.st_mode);
}

/* Whether an earlier scan already made a disk of path. */
static bool already_mapped(const char*path){
	int fd=open(SOURCE_DIR,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
	if(fd<0)return false;
	uint8_t*buf=malloc(4096U);
	bool found=false;
	ssize_t len;
	while(buf&&!found&&(len=getdents64(fd,buf,4096U))>0){
		for(ssize_t off=0;!found&&off<len;){
			const scan_dirent64*de=(const scan_dirent64*)(buf+off);
			if(!de->reclen)break;
			off+=de->reclen;
			if(de->name[0]!='.')found=disk_maps(de->name,path);
		}
	}
	free(buf);
	close(fd);
	return found;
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

static int map_one_vhdx(const char*path,const char*label_arg,const map_options*opt){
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
		fprintf(stderr,"vhdmap: %s: block map failed: %s\n",path,strerror(r));
		free(b.entries);close(fd);return 1;
	}
	char label[DM_NAME_LEN];
	if(label_arg&&label_arg[0])snprintf(label,sizeof(label),"%s",label_arg);
	else derive_label(path,label,sizeof(label));

	if(opt&&opt->dry){
		printf("vhdmap: dry-run %s -> %s (%zu targets, %llu MiB)\n",
			path,label,b.count,(unsigned long long)(info.disk_size>>20));
		free(b.entries);close(fd);return 0;
	}

	char dm_name[DM_NAME_LEN]={0};
	r=dm_map_file(label,fd,&b,dm_name,sizeof(dm_name));
	free(b.entries);
	close(fd);
	if(r){
		fprintf(stderr,"vhdmap: %s: dm create failed: %s\n",path,strerror(r));
		return 1;
	}
	printf("created /dev/%s (%s)\n",dm_name,label);
	record_source(dm_name,path);
	return 0;
}

static void scan_dir_tree(const char*dir,unsigned depth,const map_options*opt,
	unsigned*mapped,unsigned*failed){
	int fd=open(dir,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
	if(fd<0)return;
	uint8_t*buf=malloc(4096U);
	if(!buf){close(fd);return;}
	ssize_t len;
	while((len=getdents64(fd,buf,4096U))>0){
		for(ssize_t off=0;off<len;){
			scan_dirent64*de=(scan_dirent64*)(buf+off);
			if(!de->reclen)break;
			off+=de->reclen;
			if(!strcmp(de->name,".")||!strcmp(de->name,".."))continue;
			char child[512];
			int n=snprintf(child,sizeof(child),"%s%s%s",dir,
				dir[0]&&dir[strlen(dir)-1]=='/'?"":"/",de->name);
			if(n<0||(size_t)n>=sizeof(child))continue;
			struct stat st;
			if(lstat(child,&st)<0)continue;
			if(S_ISDIR(st.st_mode)){
				if(depth)scan_dir_tree(child,depth-1,opt,mapped,failed);
			}else if(S_ISREG(st.st_mode)){
				size_t nlen=strlen(de->name);
				if(nlen>5&&!strncasecmp(de->name+nlen-5,".vhdx",5)&&(opt->dry||!already_mapped(child))){
					printf("vhdmap: %s\n",child);
					if(map_one_vhdx(child,NULL,opt))(*failed)++;
					else (*mapped)++;
				}
			}
		}
	}
	free(buf);
	close(fd);
}

static bool mount_has_ro(const char*opts){
	const char*p=opts;
	while(p&&*p){
		const char*c=strchr(p,',');
		size_t l=c?(size_t)(c-p):strlen(p);
		if(l==2&&!memcmp(p,"ro",2))return true;
		p=c?c+1:NULL;
	}
	return false;
}

static bool wait_mount_ready(const char*dir,unsigned seconds){
	for(unsigned tick=0;;tick++){
		char dev[128];
		bool mnt_ok=!dir||!strcmp(dir,"/")||resolve_mount_source(dir,dev,sizeof(dev));
		if(mnt_ok){
			if(!dir||strcmp(dir,ANDROID_DATA))return true;
			struct stat st;
			if(!stat("/dev/userdata-view",&st)&&S_ISBLK(st.st_mode))return true;
		}
		if(tick>=seconds*10U)return false;
		struct timespec t={0,100000000};
		nanosleep(&t,NULL);
	}
}

static int scan_mounts_locked(const char*dir,unsigned depth,const map_options*opt){
	unsigned mapped=0,failed=0;
	if(dir&&dir[0]&&strcmp(dir,"/")){
		scan_dir_tree(dir,depth,opt,&mapped,&failed);
		printf("vhdmap: %u mapped, %u failed\n",mapped,failed);
		return failed?1:0;
	}
	FILE*fp=fopen("/proc/mounts","r");
	if(!fp){perror("/proc/mounts");return 1;}
	char line[512];
	while(fgets(line,sizeof(line),fp)){
		char src[128],mnt[256],fstype[64],opts[128];
		if(sscanf(line,"%127s %255s %63s %127s",src,mnt,fstype,opts)!=4)continue;
		if(strcmp(fstype,"f2fs")&&strcmp(fstype,"android_data"))continue;
		if(!mount_has_ro(opts))continue;
		scan_dir_tree(mnt,depth,opt,&mapped,&failed);
	}
	fclose(fp);
	printf("vhdmap: %u mapped, %u failed\n",mapped,failed);
	return failed?1:0;
}

/* One scan at a time, so that two never make a disk of the same file. */
static int scan_mounts(const char*dir,unsigned depth,const map_options*opt){
	int lock=opt->dry?-1:open(SCAN_LOCK,O_RDWR|O_CREAT|O_CLOEXEC,0600);
	if(!opt->dry&&(lock<0||flock(lock,LOCK_EX)<0)){
		perror(SCAN_LOCK);
		if(lock>=0)close(lock);
		return 1;
	}
	int r=scan_mounts_locked(dir,depth,opt);
	if(lock>=0)close(lock);
	return r;
}

/* For the service: whatever VHDX files the userdata mounted now has. */
static void scan_android_data(void){
	static const map_options opt={0};
	if(wait_mount_ready(ANDROID_DATA,0))(void)scan_mounts(ANDROID_DATA,1,&opt);
	(void)fflush(stdout);
}

/* Whether word is one of the kernel command line's words. */
static bool cmdline_has(const char*word){
	char*line=malloc(8192U);
	bool found=false;
	if(!line)return false;
	int fd=open("/proc/cmdline",O_RDONLY|O_CLOEXEC);
	ssize_t n=fd<0?-1:read(fd,line,8191U);
	if(fd>=0)close(fd);
	if(n>0){
		char*save=NULL;
		line[n]=0;
		for(char*at=strtok_r(line," \t\n",&save);at&&!found;at=strtok_r(NULL," \t\n",&save))
			found=!strcmp(at,word);
	}
	free(line);
	return found;
}

static void usage(void){
	puts("Usage: vhdmap [OPTION]... FILE");
	puts("       vhdmap --scan[=DIR] [--depth N] [OPTION]...");
	puts("  -s, --scan[=DIR]  scan read-only f2fs mounts or DIR for *.vhdx");
	puts("  -d, --depth N     directory levels below DIR to scan (default 2)");
	puts("  -W, --wait N      wait up to N seconds for DIR mount on FBE boots");
	puts("  -n, --dry-run     parse VHDX and FIEMAP without creating dm device");
	puts("  -l, --label NAME  dm device name (default: file basename)");
	puts("  -b, --boot        do nothing unless the kernel command line has " BOOT_SWITCH);
	puts("  -f, --follow      stay, apply the /storage/android-data settings and map as they say");
#ifdef VHDMAP_SELFTEST
	puts("  --selftest        run built-in VHDX parser validation selftests");
#endif
	puts("  -h, --help        show this help");
}

int main(int argc,char**argv){
	static const struct option options[]={
		{"scan",optional_argument,NULL,'s'},
		{"depth",required_argument,NULL,'d'},
		{"wait",required_argument,NULL,'W'},
		{"dry-run",no_argument,NULL,'n'},
		{"label",required_argument,NULL,'l'},
		{"boot",no_argument,NULL,'b'},
		{"follow",no_argument,NULL,'f'},
#ifdef VHDMAP_SELFTEST
		{"selftest",no_argument,NULL,'T'},
#endif
		{"help",no_argument,NULL,'h'},
		{NULL,0,NULL,0},
	};
	map_options opt={0};
	const char*label=NULL,*scan_dir=NULL;
	unsigned depth=SCAN_DEFAULT_DEPTH,wait_sec=0;
	bool boot=false;
	int c;
	while((c=getopt_long(argc,argv,"s::d:W:nl:bfh",options,NULL))!=-1)switch(c){
		case 's':scan_dir=optarg?optarg:"/";break;
		case 'd':depth=(unsigned)strtoul(optarg,NULL,0);break;
		case 'W':wait_sec=(unsigned)strtoul(optarg,NULL,0);break;
		case 'n':opt.dry=true;break;
		case 'l':label=optarg;break;
		case 'b':boot=true;break;
		/* Without the FBE view there is no userdata object to follow. */
		case 'f':return cmdline_has(FBE_SWITCH)?follow_run(scan_android_data):0;
#ifdef VHDMAP_SELFTEST
		case 'T':return vhdx_selftest();
#endif
		case 'h':usage();return 0;
		default:usage();return 2;
	}
	if(scan_dir){
		if(argc!=optind){usage();return 2;}
		if(boot&&!cmdline_has(BOOT_SWITCH))return 0;
		if(wait_sec){
			if(!cmdline_has(FBE_SWITCH)){printf("vhdmap: FBE view not expected on this boot\n");return 0;}
			if(!wait_mount_ready(scan_dir,wait_sec)){printf("vhdmap: %s not mounted after %u s\n",scan_dir,wait_sec);return 0;}
		}
		return scan_mounts(scan_dir,depth,&opt);
	}
	if(argc-optind!=1){usage();return 2;}
	return map_one_vhdx(argv[optind],label,&opt);
}
