/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<inttypes.h>
#include<ipcbus.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/ioctl.h>
#include<sys/stat.h>
#include<unistd.h>
#include<gpt.h>
#include<bootctrl.h>

#define PRIORITY BOOTCTRL_SLOT_PRIORITY
#define ACTIVE BOOTCTRL_SLOT_ACTIVE
#define RETRY BOOTCTRL_SLOT_RETRY
#define SUCCESSFUL BOOTCTRL_SLOT_SUCCESSFUL
#define UNBOOTABLE BOOTCTRL_SLOT_UNBOOTABLE
#define LOCK_PATH "/run/bootctrl.lock"
#define BLKROGET 0x125eU

typedef enum operation {STATUS,MARK,ACTIVATE} operation;

typedef struct disk {
	char*path;
	gpt*table;
	int fd;
	dev_t device;
	bool writable,changed;
} disk;

typedef struct devices {
	disk*disks;
	size_t count;
} devices;

typedef struct boot_options {
	int slot;
	bool disabled,dry,ufs;
} boot_options;

static int slot_number(const char*value,size_t length){
	if(length==2&&value[0]=='_')value++,length--;
	if(length!=1||(*value!='a'&&*value!='b'))return -1;
	return *value-'a';
}

typedef struct slot_entry {
	disk*disk;
	size_t index;
	gpt_entry entry;
} slot_entry;

static int fail(int error){
	errno=error;
	return -1;
}

static int boot_options_read(int bus,boot_options*options){
	ipcbus_result result={0};
	options->slot=-1;
	if(ipcbus_read_property(bus,"/kernel/boot","CommandLine",&result)<0)return -1;
	const char*p=ipcbus_view_string(result.value,NULL);
	int r=p?0:EPROTO;
	if(p){
		int current=bootctrl_get_current_slot(p);
		if(current>=0)options->slot=current;
		else if(current!= -ENOENT)r=-current;
	}
	while(!r&&*p){
		while(isspace((unsigned char)*p))p++;
		const char*end=p;
		while(*end&&!isspace((unsigned char)*end))end++;
		static const char bootdev[]="androidboot.bootdevice=";
		size_t length=end-p;
		if(length==12&&!memcmp(p,"bootctrl=off",12))options->disabled=true;
		else if(length==16&&!memcmp(p,"bootctrl=dry-run",16))options->dry=true;
		else if(length>=sizeof(bootdev)-1&&!memcmp(p,bootdev,sizeof(bootdev)-1)&&
			memmem(p+sizeof(bootdev)-1,length-sizeof(bootdev)+1,"ufs",3))options->ufs=true;
		p=end;
	}
	ipcbus_result_release(bus,&result);
	return r?fail(r):0;
}

static int load_disk(devices*set,const char*path,bool write){
	int fd=open(path,(write?O_RDWR:O_RDONLY)|O_CLOEXEC),ro=0;
	bool writable=write&&fd>=0;
	struct stat st;
	gpt*table=NULL;
	int error;
	if(fd<0&&write&&(errno==EROFS||errno==EACCES))fd=open(path,O_RDONLY|O_CLOEXEC);
	if(fd<0)return -1;
	if(fstat(fd,&st)<0)goto error;
	if(!S_ISBLK(st.st_mode)){errno=ENOTBLK;goto error;}
	for(size_t i=0;i<set->count;i++)if(set->disks[i].device==st.st_rdev){
		close(fd);
		return 0;
	}
	if(gpt_load(fd,0,&table)<0)goto error;
	if(writable&&(ioctl(fd,BLKROGET,&ro)<0||ro))writable=false;
	disk*next=realloc(set->disks,(set->count+1)*sizeof(*next));
	if(!next)goto error;
	set->disks=next;
	char*name=strdup(path);
	if(!name)goto error;
	set->disks[set->count++]=(disk){.path=name,.table=table,.fd=fd,.device=st.st_rdev,.writable=writable};
	return 0;
error:
	error=errno;
	gpt_free(table);
	close(fd);
	return fail(error);
}

static int scan_disks(int bus,devices*set,bool write){
	ipcbus_writer query={0};
	ipcbus_result result={0};
	int error=0;
	bool more;
	ipcbus_writer_init(&query,NULL,0);
	do{
		int r=query.len?
			ipcbus_call_method_writer(bus,"/kernel/block","BlockListPage",&query,&result):
			ipcbus_call_method(bus,"/kernel/block","BlockListPage",NULL,&result);
		if(r<0||result.status<0){error=r<0?errno:-result.status;break;}
		ipcbus_view entries=ipcbus_view_get(result.value,"entries");
		ipcbus_view next=ipcbus_view_get(result.value,"next");
		if(ipcbus_view_type(entries)!=IPCBUS_TYPE_ARRAY||!next.at){error=EPROTO;break;}
		for(size_t i=0;i<ipcbus_view_count(entries);i++){
			ipcbus_view entry=ipcbus_view_at(entries,i);
			bool removable;
			if(!ipcbus_view_is_null(ipcbus_view_get(entry,"parent")))continue;
			if(!ipcbus_view_bool(ipcbus_view_get(entry,"removable"),&removable)){error=EPROTO;break;}
			if(removable)continue;
			const char*name=ipcbus_view_string(ipcbus_view_get(entry,"name"),NULL);
			char path[256];
			if(!name||!*name||strchr(name,'/')||snprintf(path,sizeof(path),"/dev/%s",name)>=(int)sizeof(path)){
				error=EPROTO;
				break;
			}
			if(load_disk(set,path,write)<0){
				error=errno;
				if(error==ENOMEM||error==EMFILE||error==ENFILE){
					fprintf(stderr,"bootctrl: %s: %s\n",path,strerror(error));
					break;
				}
				if(error==ENODATA||error==EILSEQ)
					fprintf(stderr,"bootctrl: skipping %s: invalid GPT\n",path);
				else
					fprintf(stderr,"bootctrl: warning: skipping %s: %s\n",path,strerror(error));
				error=0;
			}
		}
		more=!ipcbus_view_is_null(next);
		ipcbus_writer_reset(&query);
		if(more&&!error){
			ipcbus_write_map_begin(&query);
			ipcbus_write_key(&query,"cursor");
			ipcbus_write_view(&query,next);
			ipcbus_write_map_end(&query);
			if(query.error)error=query.error;
		}
		ipcbus_result_release(bus,&result);
	}while(more&&!error);
	ipcbus_result_release(bus,&result);
	ipcbus_writer_fini(&query);
	return error?fail(error):0;
}

static void free_disks(devices*set){
	for(size_t i=0;i<set->count;i++){
		disk*d=&set->disks[i];
		gpt_free(d->table);
		close(d->fd);
		free(d->path);
	}
	free(set->disks);
}

static int inventory(devices*set,int current,slot_entry slots[2],bool list){
	if(list)printf("current-slot %c\n",current>=0?'a'+current:'-');
	for(size_t i=0;i<set->count;i++){
		disk*d=&set->disks[i];
		if(list)for(unsigned j=0;j<2;j++){
			gpt_region h,e;
			gpt_regions(d->table,j,&h,&e);
			printf("region %s %s-header %" PRIu64 " %zu\n",d->path,j?"backup":"primary",h.offset,h.size);
			printf("region %s %s-entries %" PRIu64 " %zu\n",d->path,j?"backup":"primary",e.offset,e.size);
		}
		for(size_t j=0;j<gpt_count(d->table);j++){
			gpt_entry e;
			if(gpt_get(d->table,j,&e)<0){
				if(errno==EILSEQ){
					fprintf(stderr,"bootctrl: skipping invalid entry %s %zu\n",d->path,j+1);
					continue;
				}
				if(errno!=ENOENT)return -1;
				continue;
			}
			uint64_t attr=e.attributes;
			bootctrl_slot_info slot_info;
			int known_slot=-1;
			for(unsigned slot=0;slot<BOOTCTRL_SLOT_COUNT;slot++)
				if(bootctrl_get_slot_info(&e,slot,&slot_info)==0){known_slot=(int)slot;break;}
			if(list)printf("entry %s %zu %s 0x%016" PRIx64 " priority=%u active=%u retry=%u successful=%u unbootable=%u\n",
				d->path,j+1,e.name,attr,(unsigned)((attr&PRIORITY)>>48),!!(attr&ACTIVE),
				(unsigned)((attr&RETRY)>>51),!!(attr&SUCCESSFUL),!!(attr&UNBOOTABLE));
			if(known_slot<0)continue;
			int slot=known_slot;
			if(slots[slot].disk)return fail(ENOTUNIQ);
			slots[slot]=(slot_entry){.disk=d,.index=j,.entry=e};
		}
	}
	return 0;
}

static int change(slot_entry*s,uint64_t attributes){
	uint64_t old=s->entry.attributes;
	if(old==attributes)return 0;
	printf("change %s %zu %s 0x%016" PRIx64 " -> 0x%016" PRIx64 "\n",
		s->disk->path,s->index+1,s->entry.name,old,attributes);
	if(gpt_set_attributes(s->disk->table,s->index,attributes)<0)return -1;
	s->disk->changed=true;
	return 0;
}

static int apply_changes(devices*set){
	for(size_t i=0;i<set->count;i++)
		if(set->disks[i].changed&&!set->disks[i].writable)return fail(EROFS);
	for(size_t i=0;i<set->count;i++){
		disk*d=&set->disks[i];
		if(!d->changed||gpt_commit(d->table)==0)continue;
		int error=errno;
		while(i--){
			disk*previous=&set->disks[i];
			if(previous->changed&&gpt_revert(previous->table)<0)error=EUCLEAN;
		}
		return fail(error);
	}
	return 0;
}

static int run(devices*set,operation op,int slot,bool dry,bool ufs){
	slot_entry slots[2]={0};
	if(inventory(set,slot,slots,op==STATUS)<0)return -1;
	if(op==STATUS)return 0;
	if(!slots[slot].disk)return fail(ENOENT);
	if(op==ACTIVATE&&!slots[!slot].disk)return fail(ENOENT);
	slot_entry *target=&slots[slot],*other=&slots[!slot];
	uint64_t attr=target->entry.attributes;
	if(op==MARK){
		if((attr&SUCCESSFUL)&&!(attr&UNBOOTABLE)){
			puts("bootctrl: current slot already successful");
			return 0;
		}
		if(change(target,(attr|SUCCESSFUL)&~UNBOOTABLE)<0)return -1;
	}else{
		/* UFS firmware can also require changing its boot LUN. */
		if(ufs||memcmp(target->entry.type,other->entry.type,sizeof(target->entry.type)))return fail(EOPNOTSUPP);
		if(change(target,(attr|PRIORITY|ACTIVE|RETRY)&~(SUCCESSFUL|UNBOOTABLE))<0||
			change(other,(other->entry.attributes&~(PRIORITY|ACTIVE))|(UINT64_C(2)<<48))<0)return -1;
	}
	if(dry){puts("bootctrl: dry run");return 0;}
	if(apply_changes(set)<0)return -1;
	puts("bootctrl: GPT update verified");
	return 0;
}

int main(int argc,char**argv){
	if(getuid()!=0||geteuid()!=0){
		fprintf(stderr,"bootctrl: root required\n");
		return 1;
	}
	int arg=1,slot=-1,bus=-1,error=0;
	bool dry=arg<argc&&!strcmp(argv[arg],"--dry-run"),automatic=false,locked=false;
	operation op;
	boot_options options={0};
	devices set={0};
	if(dry)arg++;
	if(arg==argc)goto usage;
	if(!strcmp(argv[arg],"status"))op=STATUS;
	else if(!strcmp(argv[arg],"mark-successful"))op=MARK;
	else if(!strcmp(argv[arg],"boot-completed"))op=MARK,automatic=true;
	else if(!strcmp(argv[arg],"set-active"))op=ACTIVATE;
	else goto usage;
	arg++;
	if(op==ACTIVATE){
		if(arg==argc||(slot=slot_number(argv[arg],strlen(argv[arg])))<0)goto usage;
		arg++;
	}
	if(automatic&&arg!=argc)goto usage;
	if((bus=ipcbus_create())<0||boot_options_read(bus,&options)<0)goto failed;
	if(op!=ACTIVATE)slot=options.slot;
	if(automatic&&(options.disabled||slot<0))goto out;
	if(op==MARK&&slot<0){errno=ENOENT;goto failed;}
	if(automatic)dry|=options.dry;
	if(op!=STATUS&&!dry){
		if(mkdir(LOCK_PATH,0700)<0)goto failed;
		locked=true;
	}
	bool write=op!=STATUS&&!dry;
	if(arg==argc){
		if(scan_disks(bus,&set,write)<0)goto failed;
	}else for(;arg<argc;arg++)if(load_disk(&set,argv[arg],write)<0){
		fprintf(stderr,"bootctrl: %s: %s\n",argv[arg],strerror(errno));
		goto failed;
	}
	if(run(&set,op,slot,dry,options.ufs)<0)goto failed;
	goto out;
failed:
	error=errno;
	fprintf(stderr,"bootctrl: %s\n",strerror(error));
out:
	free_disks(&set);
	if(locked)rmdir(LOCK_PATH);
	if(bus>=0)ipcbus_destroy(bus);
	return error?1:0;
usage:
	fprintf(stderr,"usage: bootctrl [--dry-run] status | mark-successful | set-active a|b [DISK ...]\n");
	return 2;
}
