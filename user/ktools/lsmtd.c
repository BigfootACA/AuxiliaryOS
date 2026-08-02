/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"mtd-common.h"

typedef enum mtd_column{
	COL_DEVICE,COL_DEVNO,COL_NAME,COL_TYPE,COL_SIZE,COL_ERASE_SIZE,
	COL_ERASE_COUNT,COL_MIN_IO,COL_SUB_SIZE,COL_OOB_SIZE,COL_RO,
	COL_CORRUPTED,COL_REGIONS,COL_BAD_BLOCKS,COL_MAX_EC,COL_FREE,
	COL_FREE_LEB,COL_BAD_COUNT,COL_BAD_RSVD,
}mtd_column;

static const char*column_names[]={
	"DEVICE","MAJ:MIN","NAME","TYPE","SIZE","EB-SIZE","EB-COUNT",
	"MIN-IO","SUB-SIZE","OOB-SIZE","RO","CORRUPTED","REGIONS","BB",
	"MAX-EC","FREE","FREE-LEB","BAD-COUNT","BAD-RSVD",
};

static void lsmtd_usage(void){
	puts("Usage: lsmtd [options] [device ...]\n\n"
	     "  -u, --si-units       use powers of 1000\n"
	     "  -b, --bytes          print sizes in bytes\n"
	     "  -i, --ascii          use ASCII characters only\n"
	     "  -l, --list           use list output format\n"
	     "  -n, --noheadings     do not print headings\n"
	     "  -r, --raw            use raw output\n"
	     "  -P, --pairs          use key=\"value\" output\n"
	     "  -J, --json           use JSON output\n"
	     "  -o, --output LIST    select columns\n"
	     "  -O, --output-all     print all supported columns\n"
	     "  -x, --sort COLUMN    sort by a displayed column\n"
	     "  -m, --no-ubi         omit UBI devices and volumes\n"
	     "  -h, --help           display this help\n"
	     "  -V, --version        output version information\n\n"
	     "Columns: DEVICE,MAJ:MIN,NAME,TYPE,SIZE,EB-SIZE,EB-COUNT,MIN-IO,\n"
	     "         SUB-SIZE,OOB-SIZE,RO,CORRUPTED,REGIONS,BB,MAX-EC,FREE,\n"
	     "         FREE-LEB,BAD-COUNT,BAD-RSVD");
}

static const struct option long_options[]={
	{"si-units",no_argument,NULL,'u'},
	{"bytes",no_argument,NULL,'b'},
	{"ascii",no_argument,NULL,'i'},
	{"list",no_argument,NULL,'l'},
	{"noheadings",no_argument,NULL,'n'},
	{"raw",no_argument,NULL,'r'},
	{"pairs",no_argument,NULL,'P'},
	{"json",no_argument,NULL,'J'},
	{"output",required_argument,NULL,'o'},
	{"output-all",no_argument,NULL,'O'},
	{"sort",required_argument,NULL,'x'},
	{"no-ubi",no_argument,NULL,'m'},
	{"help",no_argument,NULL,'h'},
	{"version",no_argument,NULL,'V'},
	{NULL,0,NULL,0},
};

static int find_column(const char*name,size_t length){
	for(size_t i=0;i<ARRAY_SIZE(column_names);i++)
		if(strlen(column_names[i])==length&&!memcmp(column_names[i],name,length))
			return (int)i;
	return -1;
}

static int parse_columns(const char*text,mtd_column*columns,size_t*count){
	const char*at=text,*comma;
	*count=0;
	while(*at){
		int column;
		comma=strchrnul(at,',');
		column=find_column(at,(size_t)(comma-at));
		if(column<0||*count>=ARRAY_SIZE(column_names))return -1;
		columns[(*count)++]=(mtd_column)column;
		if(!*comma)break;
		at=comma+1;
	}
	return *count?0:-1;
}

static const char*column_value(
	const ktool_mtd_device*device,mtd_column column,char*buffer,size_t size,
	bool bytes,bool si
){
	int fd,regions=0;
	switch(column){
		case COL_DEVICE:return device->path;
		case COL_DEVNO:
			snprintf(buffer,size,"%u:%u",KTOOL_MTD_MAJOR,device->index*2);break;
		case COL_NAME:return "-";
		case COL_TYPE:return ktool_mtd_type_name(device->info.type);
		case COL_SIZE:return ktool_mtd_format_size(buffer,size,
			device->info.size,bytes,si);
		case COL_ERASE_SIZE:return ktool_mtd_format_size(buffer,size,
			device->info.erasesize,bytes,si);
		case COL_ERASE_COUNT:
			snprintf(buffer,size,"%u",device->info.erasesize?
				device->info.size/device->info.erasesize:0);break;
		case COL_MIN_IO:return ktool_mtd_format_size(buffer,size,
			device->info.writesize,bytes,si);
		case COL_SUB_SIZE:return ktool_mtd_format_size(buffer,size,
			device->info.writesize,bytes,si);
		case COL_OOB_SIZE:return ktool_mtd_format_size(buffer,size,
			device->info.oobsize,bytes,si);
		case COL_RO:return (device->info.flags&MTD_WRITEABLE)?"0":"1";
		case COL_CORRUPTED:
		case COL_MAX_EC:
		case COL_FREE:
		case COL_FREE_LEB:
		case COL_BAD_RSVD:return "-";
		case COL_REGIONS:
			fd=open(device->path,O_RDONLY);
			if(fd>=0){(void)ioctl(fd,MEMGETREGIONCOUNT,&regions);close(fd);}
			snprintf(buffer,size,"%d",regions);break;
		case COL_BAD_BLOCKS:return mtd_type_is_nand_user(&device->info)?"1":"0";
		case COL_BAD_COUNT:{
			uint64_t count=0;
			if(!mtd_type_is_nand_user(&device->info)||!device->info.erasesize)
				return "0";
			fd=open(device->path,O_RDONLY);
			if(fd<0)return "-";
			for(uint64_t offset=0;offset<device->info.size;
			    offset+=device->info.erasesize){
				int64_t at=(int64_t)offset;
				int bad=ioctl(fd,MEMGETBADBLOCK,&at);
				if(bad<0){close(fd);return "-";}
				if(bad)count++;
			}
			close(fd);
			snprintf(buffer,size,"%llu",(unsigned long long)count);
			break;
		}
		default:return "-";
	}
	return buffer;
}

static int compare_devices(
	const ktool_mtd_device*left,const ktool_mtd_device*right,mtd_column column
){
	uint64_t a=0,b=0;
	bool numeric=true;
	switch(column){
		case COL_DEVICE:case COL_DEVNO:a=left->index,b=right->index;break;
		case COL_SIZE:a=left->info.size,b=right->info.size;break;
		case COL_ERASE_SIZE:a=left->info.erasesize,b=right->info.erasesize;break;
		case COL_ERASE_COUNT:
			a=left->info.erasesize?left->info.size/left->info.erasesize:0;
			b=right->info.erasesize?right->info.size/right->info.erasesize:0;break;
		case COL_MIN_IO:case COL_SUB_SIZE:
			a=left->info.writesize,b=right->info.writesize;break;
		case COL_OOB_SIZE:a=left->info.oobsize,b=right->info.oobsize;break;
		case COL_RO:a=!(left->info.flags&MTD_WRITEABLE);
			b=!(right->info.flags&MTD_WRITEABLE);break;
		case COL_BAD_BLOCKS:a=mtd_type_is_nand_user(&left->info);
			b=mtd_type_is_nand_user(&right->info);break;
		default:numeric=false;break;
	}
	if(numeric)return a>b?1:a<b?-1:0;
	char left_value[64],right_value[64];
	return strcmp(
		column_value(left,column,left_value,sizeof(left_value),true,false),
		column_value(right,column,right_value,sizeof(right_value),true,false)
	);
}

static void print_row(
	const ktool_mtd_device*device,const mtd_column*columns,size_t count,
	bool bytes,bool si,bool pairs
){
	for(size_t i=0;i<count;i++){
		char value[64];
		const char*text=column_value(device,columns[i],value,sizeof(value),bytes,si);
		if(pairs)printf("%s%s=\"%s\"",i?" ":"",column_names[columns[i]],text);
		else printf("%s%s",i?" ":"",text);
	}
	putchar('\n');
}

static int explicit_device(const char*spec,ktool_mtd_device*device){
	struct stat st;
	int fd;
	memset(device,0,sizeof(*device));
	if((fd=ktool_mtd_open(spec,O_RDONLY,device->path,sizeof(device->path)))<0)return -1;
	if(ktool_mtd_get_info(fd,&device->info)<0||fstat(fd,&st)<0){close(fd);return -1;}
	close(fd);
	if(!S_ISCHR(st.st_mode)||major(st.st_rdev)!=KTOOL_MTD_MAJOR||
	   (minor(st.st_rdev)&1)){errno=ENODEV;return -1;}
	device->index=minor(st.st_rdev)/2;
	return 0;
}

int lsmtd_main(int argc,char**argv){
	static const mtd_column defaults[]={COL_DEVICE,COL_DEVNO,COL_NAME,COL_TYPE,
		COL_SIZE,COL_ERASE_SIZE,COL_ERASE_COUNT,COL_MIN_IO,COL_OOB_SIZE,COL_RO};
	mtd_column columns[ARRAY_SIZE(column_names)];
	ktool_mtd_device*devices=NULL;
	size_t column_count=ARRAY_SIZE(defaults),device_count=0;
	bool bytes=false,si=false,headings=true,raw=false,pairs=false,json=false;
	int option,sort_column=-1,status=1;
	memcpy(columns,defaults,sizeof(defaults));
	optind=0;
	while((option=getopt_long(argc,argv,"ubilnrPJo:Ox:mhV",long_options,NULL))>=0)
		switch(option){
		case 'u':si=true;break;
		case 'b':bytes=true;break;
		case 'n':headings=false;break;
		case 'r':raw=true,headings=false;break;
		case 'P':pairs=true,headings=false;break;
		case 'J':json=true,headings=false;break;
		case 'i':case 'l':case 'm':break;
		case 'O':
			column_count=ARRAY_SIZE(column_names);
			for(size_t i=0;i<column_count;i++)columns[i]=(mtd_column)i;
			break;
		case 'o':
			if(parse_columns(optarg,columns,&column_count)<0){
				ktool_error("invalid output column list");return 1;
			}
			break;
		case 'x':
			sort_column=find_column(optarg,strlen(optarg));
			if(sort_column<0){ktool_error("unknown sort column '%s'",optarg);return 1;}
			break;
		case 'h':lsmtd_usage();return 0;
		case 'V':puts("lsmtd (ktools) 1.0");return 0;
		default:lsmtd_usage();return 1;
	}
	if((raw?1:0)+(pairs?1:0)+(json?1:0)>1){
		ktool_error("raw, pairs, and JSON output are mutually exclusive");return 1;
	}
	if(optind==argc){
		if(ktool_mtd_scan(&devices,&device_count)<0){ktool_perror("/dev");return 1;}
	}else{
		device_count=(size_t)(argc-optind);
		if(!(devices=calloc(device_count,sizeof(*devices)))){ktool_perror(NULL);return 1;}
		for(size_t i=0;i<device_count;i++)if(explicit_device(argv[optind+(int)i],
		   &devices[i])<0){ktool_perror(argv[optind+(int)i]);goto out;}
	}
	if(sort_column>=0)for(size_t i=1;i<device_count;i++){
		ktool_mtd_device item=devices[i];
		size_t at=i;
		while(at&&compare_devices(&devices[at-1],&item,
		   (mtd_column)sort_column)>0)devices[at]=devices[at-1],at--;
		devices[at]=item;
	}
	if(headings)for(size_t i=0;i<column_count;i++)
		printf("%s%s",i?" ":"",column_names[columns[i]]);
	if(headings)putchar('\n');
	if(json)puts("{\"mtddevices\":[");
	for(size_t i=0;i<device_count;i++){
		if(json){
			printf("%s  {",i?",\n":"");
			for(size_t c=0;c<column_count;c++){
				char value[64];
				printf("%s\"%s\":\"%s\"",c?",":"",column_names[columns[c]],
					column_value(&devices[i],columns[c],value,sizeof(value),bytes,si));
			}
			putchar('}');
		}else print_row(&devices[i],columns,column_count,bytes,si,pairs);
	}
	if(json)puts("\n]}");
	status=0;
	out:
	ktool_mtd_scan_free(devices);
	return status;
}
