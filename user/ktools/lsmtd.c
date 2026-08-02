/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"mtd-common.h"

typedef enum mtd_column{
	COL_DEVICE,COL_DEVNO,COL_NAME,COL_TYPE,COL_SIZE,COL_ERASE_SIZE,
	COL_ERASE_COUNT,COL_MIN_IO,COL_SUB_SIZE,COL_OOB_SIZE,COL_RO,
	COL_REGIONS,COL_BAD_BLOCKS,
}mtd_column;

static const char*column_names[]={
	"DEVICE","MAJ:MIN","NAME","TYPE","SIZE","EB-SIZE","EB-COUNT",
	"MIN-IO","SUB-SIZE","OOB-SIZE","RO","REGIONS","BB",
};

static void lsmtd_usage(void){
	puts("Usage: lsmtd [options] [device ...]\n\n"
	     "  -u, --si-units       use powers of 1000\n"
	     "  -b, --bytes          print sizes in bytes\n"
	     "  -n, --noheadings     do not print headings\n"
	     "  -r, --raw            use raw output\n"
	     "  -P, --pairs          use key=\"value\" output\n"
	     "  -J, --json           use JSON output\n"
	     "  -o, --output LIST    select columns\n"
	     "  -O, --output-all     print all supported columns\n"
	     "  -h, --help           display this help\n"
	     "  -V, --version        output version information");
}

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
		case COL_REGIONS:
			fd=open(device->path,O_RDONLY);
			if(fd>=0){(void)ioctl(fd,MEMGETREGIONCOUNT,&regions);close(fd);}
			snprintf(buffer,size,"%d",regions);break;
		case COL_BAD_BLOCKS:return mtd_type_is_nand_user(&device->info)?"1":"0";
		default:return "-";
	}
	return buffer;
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
	int arg=1,status=1;
	memcpy(columns,defaults,sizeof(defaults));
	while(arg<argc&&argv[arg][0]=='-'){
		const char*option=argv[arg++];
		if(!strcmp(option,"--"))break;
		if(!strcmp(option,"-h")||!strcmp(option,"--help")){lsmtd_usage();return 0;}
		if(!strcmp(option,"-V")||!strcmp(option,"--version")){
			puts("lsmtd (ktools) 1.0");return 0;
		}
		if(!strcmp(option,"-u")||!strcmp(option,"--si-units"))si=true;
		else if(!strcmp(option,"-b")||!strcmp(option,"--bytes"))bytes=true;
		else if(!strcmp(option,"-n")||!strcmp(option,"--noheadings"))headings=false;
		else if(!strcmp(option,"-r")||!strcmp(option,"--raw"))raw=true,headings=false;
		else if(!strcmp(option,"-P")||!strcmp(option,"--pairs"))pairs=true,headings=false;
		else if(!strcmp(option,"-J")||!strcmp(option,"--json"))json=true,headings=false;
		else if(!strcmp(option,"-i")||!strcmp(option,"--ascii")||
		   !strcmp(option,"-l")||!strcmp(option,"--list")||
		   !strcmp(option,"-m")||!strcmp(option,"--no-ubi"))continue;
		else if(!strcmp(option,"-O")||!strcmp(option,"--output-all")){
			column_count=ARRAY_SIZE(column_names);
			for(size_t i=0;i<column_count;i++)columns[i]=(mtd_column)i;
		}else if(!strcmp(option,"-o")||!strcmp(option,"--output")){
			if(arg>=argc||parse_columns(argv[arg++],columns,&column_count)<0){
				ktool_error("invalid output column list");return 1;
			}
		}else if(!strncmp(option,"--output=",9)){
			if(parse_columns(option+9,columns,&column_count)<0){
				ktool_error("invalid output column list");return 1;
			}
		}else if(!strcmp(option,"-x")||!strcmp(option,"--sort")){
			if(arg>=argc||strcmp(argv[arg++],"DEVICE")){
				ktool_error("only DEVICE sorting is supported");return 1;
			}
		}else{ktool_error("unrecognized option '%s'",option);return 1;}
	}
	if((raw?1:0)+(pairs?1:0)+(json?1:0)>1){
		ktool_error("raw, pairs, and JSON output are mutually exclusive");return 1;
	}
	if(arg==argc){
		if(ktool_mtd_scan(&devices,&device_count)<0){ktool_perror("/dev");return 1;}
	}else{
		device_count=(size_t)(argc-arg);
		if(!(devices=calloc(device_count,sizeof(*devices)))){ktool_perror(NULL);return 1;}
		for(size_t i=0;i<device_count;i++)if(explicit_device(argv[arg+(int)i],
		   &devices[i])<0){ktool_perror(argv[arg+(int)i]);goto out;}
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
