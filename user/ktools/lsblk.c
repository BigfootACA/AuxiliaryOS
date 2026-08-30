/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"block-common.h"

typedef enum lsblk_column{
	LSBLK_NAME,LSBLK_KNAME,LSBLK_PATH,LSBLK_MAJMIN,LSBLK_MAJ,LSBLK_MIN,
	LSBLK_MODE,LSBLK_OWNER,LSBLK_GROUP,LSBLK_SIZE,LSBLK_RO,LSBLK_TYPE,
	LSBLK_LOGSEC,LSBLK_PKNAME,
}lsblk_column;

static const char*column_names[]={
	"NAME","KNAME","PATH","MAJ:MIN","MAJ","MIN","MODE","OWNER",
	"GROUP","SIZE","RO","TYPE","LOG-SEC","PKNAME",
};

static const char*column_help[]={
	"device name","kernel device name","path to the device node",
	"major:minor device number","major device number","minor device number",
	"device node permissions","numeric owner ID","numeric group ID",
	"device size","read-only device","device type",
	"logical sector size","parent kernel device name",
};

typedef struct number_list{
	unsigned values[64];
	size_t count;
}number_list;

typedef struct lsblk_options{
	lsblk_column columns[ARRAY_SIZE(column_names)];
	size_t column_count;
	number_list include,exclude;
	const char*root;
	int sort_column;
	unsigned categories;
	bool all,noempty,bytes,json,pairs,headings,paths,shell,tree,ascii,nodeps,raw;
}lsblk_options;

static void usage(void){
	puts("Usage:\n"
		" lsblk [options] [device ...]\n\n"
		"List information about block device nodes.\n\n"
		"Options:\n"
		" -A, --noempty        omit devices whose reported size is zero\n"
		" -I, --include LIST   show only devices with specified major numbers\n"
		" -J, --json           use JSON output format\n"
		" -O, --output-all     output all supported columns\n"
		" -P, --pairs          use key=\"value\" output format\n"
		" -S, --scsi           show SCSI whole-disk devices\n"
		" -N, --nvme           show NVMe whole-disk devices\n"
		" -v, --virtio         show virtio whole-disk devices\n"
		" -T, --tree[=NAME]    use a device/partition tree\n"
		" -a, --all            include RAM disks and disable built-in filters\n"
		" -b, --bytes          print SIZE in bytes\n"
		" -d, --nodeps         omit partitions\n"
		" -e, --exclude LIST   exclude devices by major number\n"
		" -i, --ascii          use ASCII tree characters\n"
		" -l, --list           use list output format\n"
		" -m, --perms          output NAME,SIZE,OWNER,GROUP,MODE\n"
		" -n, --noheadings     do not print headings\n"
		" -o, --output LIST    select output columns\n"
		" -p, --paths          print complete device paths in NAME\n"
		" -r, --raw            use raw list output\n"
		" -x, --sort COLUMN    sort output by a supported column\n"
		" -y, --shell          make headings and pair keys shell-safe\n"
		"     --sysroot DIR    read device nodes below DIR/dev\n"
		" -H, --list-columns   list the supported columns\n"
		" -h, --help           display this help\n"
		" -V, --version        display version information");
}

static const struct option long_options[]={
	{"noempty",no_argument,NULL,'A'},
	{"include",required_argument,NULL,'I'},
	{"json",no_argument,NULL,'J'},
	{"output-all",no_argument,NULL,'O'},
	{"pairs",no_argument,NULL,'P'},
	{"scsi",no_argument,NULL,'S'},
	{"nvme",no_argument,NULL,'N'},
	{"virtio",no_argument,NULL,'v'},
	{"tree",optional_argument,NULL,'T'},
	{"all",no_argument,NULL,'a'},
	{"bytes",no_argument,NULL,'b'},
	{"nodeps",no_argument,NULL,'d'},
	{"exclude",required_argument,NULL,'e'},
	{"ascii",no_argument,NULL,'i'},
	{"list",no_argument,NULL,'l'},
	{"perms",no_argument,NULL,'m'},
	{"noheadings",no_argument,NULL,'n'},
	{"output",required_argument,NULL,'o'},
	{"paths",no_argument,NULL,'p'},
	{"raw",no_argument,NULL,'r'},
	{"sort",required_argument,NULL,'x'},
	{"shell",no_argument,NULL,'y'},
	{"sysroot",required_argument,NULL,256},
	{"list-columns",no_argument,NULL,'H'},
	{"help",no_argument,NULL,'h'},
	{"version",no_argument,NULL,'V'},
	{NULL,0,NULL,0},
};

static bool same_name(const char*left,size_t length,const char*right){
	if(strlen(right)!=length)return false;
	for(size_t i=0;i<length;i++)
		if(toupper((unsigned char)left[i])!=toupper((unsigned char)right[i]))
			return false;
	return true;
}

static int find_column_n(const char*name,size_t length){
	for(size_t i=0;i<ARRAY_SIZE(column_names);i++)
		if(same_name(name,length,column_names[i]))return (int)i;
	return -1;
}

static int find_column(const char*name){return find_column_n(name,strlen(name));}

static int parse_columns(lsblk_options*options,const char*text){
	const char*at=text,*comma;
	size_t count=0;
	bool append=false;
	if(*at=='+')append=true,at++,count=options->column_count;
	if(!*at)return -1;
	while(*at){
		int column;
		comma=strchrnul(at,',');
		column=find_column_n(at,(size_t)(comma-at));
		if(column<0||count>=ARRAY_SIZE(options->columns))return -1;
		options->columns[count++]=(lsblk_column)column;
		if(!*comma)break;
		at=comma+1;
	}
	if(!append&&count==0)return -1;
	options->column_count=count;
	return 0;
}

static int parse_numbers(const char*text,number_list*list){
	const char*at=text,*comma;
	list->count=0;
	while(*at){
		char value[24];
		uint64_t number;
		size_t length;
		comma=strchrnul(at,',');
		length=(size_t)(comma-at);
		if(!length||length>=sizeof(value)||list->count>=ARRAY_SIZE(list->values))
			return -1;
		memcpy(value,at,length),value[length]=0;
		if(!ktool_parse_u64(value,&number,10)||number>(uint64_t)(unsigned)-1)
			return -1;
		list->values[list->count++]=(unsigned)number;
		if(!*comma)break;
		at=comma+1;
	}
	return list->count?0:-1;
}

static bool number_in(const number_list*list,unsigned value){
	for(size_t i=0;i<list->count;i++)if(list->values[i]==value)return true;
	return false;
}

static void set_columns(lsblk_options*options,const lsblk_column*columns,
	size_t count){
	memcpy(options->columns,columns,count*sizeof(*columns));
	options->column_count=count;
}

static const char*column_value(const ktool_block_device*device,
	lsblk_column column,const lsblk_options*options,const char*prefix,
	char*buffer,size_t size){
	switch(column){
		case LSBLK_NAME:
			snprintf(buffer,size,"%s%s",prefix,
				options->paths?device->path:device->name);break;
		case LSBLK_KNAME:return device->name;
		case LSBLK_PATH:return device->path;
		case LSBLK_MAJMIN:snprintf(buffer,size,"%u:%u",
			major(device->stat.st_rdev),minor(device->stat.st_rdev));break;
		case LSBLK_MAJ:snprintf(buffer,size,"%u",major(device->stat.st_rdev));break;
		case LSBLK_MIN:snprintf(buffer,size,"%u",minor(device->stat.st_rdev));break;
		case LSBLK_MODE:ktool_block_format_mode(buffer,size,device->stat.st_mode);break;
		case LSBLK_OWNER:snprintf(buffer,size,"%u",device->stat.st_uid);break;
		case LSBLK_GROUP:snprintf(buffer,size,"%u",device->stat.st_gid);break;
		case LSBLK_SIZE:
			if(!device->have_size)return "-";
			return ktool_block_format_size(buffer,size,device->size,options->bytes,false);
		case LSBLK_RO:
			if(!device->have_read_only)return "-";
			return device->read_only?"1":"0";
		case LSBLK_TYPE:return device->partition?"part":"disk";
		case LSBLK_LOGSEC:
			if(!device->have_logical_sector)return "-";
			snprintf(buffer,size,"%u",device->logical_sector);break;
		case LSBLK_PKNAME:return device->partition?device->parent:"";
		default:return "-";
	}
	return buffer;
}

static void escaped(const char*value,bool json){
	for(const unsigned char*at=(const unsigned char*)value;*at;at++){
		if(*at=='"'||*at=='\\')printf("\\%c",*at);
		else if(*at=='\n')put(json?"\\n":"\\x0a");
		else if(*at=='\r')put(json?"\\r":"\\x0d");
		else if(*at=='\t')put(json?"\\t":"\\x09");
		else if(*at<0x20)printf(json?"\\u%04x":"\\x%02x",(unsigned)*at);
		else putchar(*at);
	}
}

static const char*output_name(lsblk_column column,bool shell,char*buffer){
	const char*name=column_names[column];
	if(!shell)return name;
	strlcpy(buffer,name,16);
	for(char*at=buffer;*at;at++)if(*at==':'||*at=='-')*at='_';
	return buffer;
}

static size_t text_width(const char*text){
	size_t width=0;
	for(const unsigned char*at=(const unsigned char*)text;*at;at++)
		if((*at&0xc0U)!=0x80U)width++;
	return width;
}

static bool column_right_aligned(lsblk_column column){
	switch(column){
		case LSBLK_SIZE:
		case LSBLK_RO:
		case LSBLK_LOGSEC:return true;
		default:return false;
	}
}

static void print_spaces(size_t count){
	while(count--)putchar(' ');
}

static void print_plain_row(const ktool_block_device*device,
	const lsblk_options*options,const char*prefix,const size_t*widths){
	for(size_t i=0;i<options->column_count;i++){
		char value[384];
		const char*text=column_value(device,options->columns[i],options,prefix,
			value,sizeof(value));
		if(options->pairs){
			char name[16];
			printf("%s%s=\"",i?" ":"",output_name(options->columns[i],
				options->shell,name));
			escaped(!strcmp(text,"-")?"":text,false),putchar('"');
		}else if(options->raw)printf("%s%s",i?" ":"",text);
		else{
			size_t width=text_width(text);
			if(i)putchar(' ');
			if(column_right_aligned(options->columns[i])&&width<widths[i])
				print_spaces(widths[i]-width);
			put(text);
			if(i+1U<options->column_count&&!column_right_aligned(options->columns[i])&&width<widths[i])
				print_spaces(widths[i]-width);
		}
	}
	putchar('\n');
}

static bool json_number(lsblk_column column,const lsblk_options*options){
	return column==LSBLK_MAJ||column==LSBLK_MIN||column==LSBLK_LOGSEC||
		(column==LSBLK_SIZE&&options->bytes);
}

static void json_field(const ktool_block_device*device,lsblk_column column,
	const lsblk_options*options){
	char value[384],key[16];
	const char*text=column_value(device,column,options,"",value,sizeof(value));
	strlcpy(key,column_names[column],sizeof(key));
	for(char*at=key;*at;at++)*at=(char)tolower((unsigned char)*at);
	putchar('"'),escaped(key,true),put("\":");
	if(!strcmp(text,"-")){put("null");return;}
	if(column==LSBLK_RO){put(device->read_only?"true":"false");return;}
	if(json_number(column,options)){put(text);return;}
	putchar('"'),escaped(text,true),putchar('"');
}

static bool visible_parent(ktool_block_device*const*rows,size_t count,
	const ktool_block_device*device){
	if(!device->partition)return false;
	for(size_t i=0;i<count;i++)if(!strcmp(rows[i]->name,device->parent))return true;
	return false;
}

static size_t child_count(ktool_block_device*const*rows,size_t count,
	const ktool_block_device*device){
	size_t children=0;
	for(size_t i=0;i<count;i++)
		if(rows[i]->partition&&!strcmp(rows[i]->parent,device->name))children++;
	return children;
}

static void print_tree_row(ktool_block_device*const*rows,size_t count,
	const ktool_block_device*device,const lsblk_options*options,const size_t*widths,bool last){
	const char*prefix=device->partition?
		(options->ascii?(last?"`-":"|-"):(last?"\342\224\224\342\224\200":"\342\224\234\342\224\200")):"";
	print_plain_row(device,options,prefix,widths);
	size_t left=child_count(rows,count,device);
	for(size_t i=0;i<count;i++)if(rows[i]->partition&&
		!strcmp(rows[i]->parent,device->name))print_tree_row(rows,count,rows[i],
		options,widths,--left==0);
}

static void calculate_widths(ktool_block_device*const*rows,size_t count,const lsblk_options*options,size_t*widths){
	for(size_t i=0;i<options->column_count;i++){
		char name[16];
		widths[i]=text_width(output_name(options->columns[i],options->shell,name));
	}
	for(size_t row=0;row<count;row++)for(size_t column=0;column<options->column_count;column++){
		char value[384];
		const char*prefix=options->tree&&rows[row]->partition?
			(options->ascii?"|-":"\342\224\234\342\224\200"):"";
		const char*text=column_value(rows[row],options->columns[column],options,prefix,value,sizeof(value));
		size_t width=text_width(text);
		if(width>widths[column])widths[column]=width;
	}
}

static void print_headings(const lsblk_options*options,const size_t*widths){
	for(size_t i=0;i<options->column_count;i++){
		char name[16];
		const char*text=output_name(options->columns[i],options->shell,name);
		size_t width=text_width(text);
		if(i)putchar(' ');
		if(!options->raw&&column_right_aligned(options->columns[i])&&width<widths[i])
			print_spaces(widths[i]-width);
		put(text);
		if(!options->raw&&i+1U<options->column_count&&!column_right_aligned(options->columns[i])&&width<widths[i])
			print_spaces(widths[i]-width);
	}
	putchar('\n');
}

static void print_json_row(ktool_block_device*const*rows,size_t count,
	const ktool_block_device*device,const lsblk_options*options){
	putchar('{');
	for(size_t i=0;i<options->column_count;i++){
		if(i)putchar(',');
		json_field(device,options->columns[i],options);
	}
	size_t children=options->tree?child_count(rows,count,device):0;
	if(children){
		put(",\"children\":[");
		bool first=true;
		for(size_t i=0;i<count;i++)if(rows[i]->partition&&
			!strcmp(rows[i]->parent,device->name)){
			if(!first)putchar(',');
			print_json_row(rows,count,rows[i],options),first=false;
		}
		putchar(']');
	}
	putchar('}');
}

static int compare_rows(const ktool_block_device*left,
	const ktool_block_device*right,const lsblk_options*options){
	lsblk_column column=(lsblk_column)options->sort_column;
	uint64_t a=0,b=0;
	switch(column){
		case LSBLK_MAJMIN:
			a=major(left->stat.st_rdev),b=major(right->stat.st_rdev);
			if(a!=b)break;
			a=minor(left->stat.st_rdev),b=minor(right->stat.st_rdev);break;
		case LSBLK_MAJ:a=major(left->stat.st_rdev),b=major(right->stat.st_rdev);break;
		case LSBLK_MIN:a=minor(left->stat.st_rdev),b=minor(right->stat.st_rdev);break;
		case LSBLK_SIZE:a=left->size,b=right->size;break;
		case LSBLK_RO:a=left->read_only,b=right->read_only;break;
		case LSBLK_LOGSEC:a=left->logical_sector,b=right->logical_sector;break;
		default:{
			char av[384],bv[384];
			return strcmp(column_value(left,column,options,"",av,sizeof(av)),
				column_value(right,column,options,"",bv,sizeof(bv)));
		}
	}
	return a>b?1:a<b?-1:0;
}

static bool selected(const ktool_block_device*device,const lsblk_options*options){
	unsigned major_number=major(device->stat.st_rdev);
	if(options->noempty&&ktool_block_is_empty(device))return false;
	if(!options->all&&major_number==1)return false;
	if(options->nodeps&&device->partition)return false;
	if(options->include.count&&!number_in(&options->include,major_number))return false;
	if(number_in(&options->exclude,major_number))return false;
	if(options->categories){
		if(device->partition)return false;
		if((options->categories&1)&&device->scsi)return true;
		if((options->categories&2)&&device->nvme)return true;
		if((options->categories&4)&&device->virtio)return true;
		return false;
	}
	return true;
}

static void list_columns(void){
	for(size_t i=0;i<ARRAY_SIZE(column_names);i++)
		printf("%10s  %s\n",column_names[i],column_help[i]);
}

int lsblk_main(int argc,char**argv){
	static const lsblk_column defaults[]={
		LSBLK_NAME,LSBLK_MAJMIN,LSBLK_SIZE,LSBLK_RO,LSBLK_TYPE,
	};
	static const lsblk_column perms[]={
		LSBLK_NAME,LSBLK_SIZE,LSBLK_OWNER,LSBLK_GROUP,LSBLK_MODE,
	};
	lsblk_options options={.root="/",.sort_column=-1,.headings=true,.tree=true};
	ktool_block_device*devices=NULL,**rows=NULL;
	size_t widths[ARRAY_SIZE(column_names)]={0};
	size_t device_count=0,row_count=0;
	int option,status=1;
	set_columns(&options,defaults,ARRAY_SIZE(defaults));
	optind=0;
	while((option=getopt_long(argc,argv,"AI:JOPSNT::abde:ilmno:prx:yvHhV",
		long_options,NULL))>=0)switch(option){
		case 'A':options.noempty=true;break;
		case 'I':if(parse_numbers(optarg,&options.include)<0){
			ktool_error("invalid major number list '%s'",optarg);return 1;}break;
		case 'J':options.json=true;break;
		case 'O':options.column_count=ARRAY_SIZE(column_names);
			for(size_t i=0;i<options.column_count;i++)options.columns[i]=(lsblk_column)i;
			break;
		case 'P':options.pairs=true,options.tree=false;break;
		case 'S':options.categories|=1;break;
		case 'N':options.categories|=2;break;
		case 'v':options.categories|=4;break;
		case 'T':
			if(optarg&&find_column(optarg)!=LSBLK_NAME){
				ktool_error("only NAME can be used as the tree column");return 1;
			}
			options.tree=true;break;
		case 'a':options.all=true,options.noempty=false;break;
		case 'b':options.bytes=true;break;
		case 'd':options.nodeps=true;break;
		case 'e':if(parse_numbers(optarg,&options.exclude)<0){
			ktool_error("invalid major number list '%s'",optarg);return 1;}break;
		case 'i':options.ascii=true;break;
		case 'l':options.tree=false;break;
		case 'm':set_columns(&options,perms,ARRAY_SIZE(perms));break;
		case 'n':options.headings=false;break;
		case 'o':if(parse_columns(&options,optarg)<0){
			ktool_error("unknown or invalid output column list '%s'",optarg);return 1;
			}break;
		case 'p':options.paths=true;break;
		case 'r':options.tree=false,options.raw=true;break;
		case 'x':options.sort_column=find_column(optarg);
			if(options.sort_column<0){ktool_error("unknown sort column '%s'",optarg);return 1;}
			options.tree=false;break;
		case 'y':options.shell=true;break;
		case 256:options.root=optarg;break;
		case 'H':list_columns();return 0;
		case 'h':usage();return 0;
		case 'V':puts("lsblk (ktools) 1.0");return 0;
		default:usage();return 1;
	}
	if(options.json&&options.pairs){
		ktool_error("JSON and pairs output are mutually exclusive");return 1;
	}
	if(optind==argc){
		if(ktool_block_scan(options.root,&devices,&device_count)<0){
			ktool_perror("/dev");return 1;
		}
	}else{
		device_count=(size_t)(argc-optind);
		if(!(devices=calloc(device_count,sizeof(*devices)))){ktool_perror(NULL);return 1;}
		for(size_t i=0;i<device_count;i++)
			if(ktool_block_load(options.root,argv[optind+(int)i],&devices[i])<0){
				ktool_perror(argv[optind+(int)i]);goto out;
			}
	}
	if(device_count&&!(rows=malloc(device_count*sizeof(*rows)))){
		ktool_perror(NULL);goto out;
	}
	for(size_t i=0;i<device_count;i++)if(selected(&devices[i],&options))
		rows[row_count++]=&devices[i];
	if(options.sort_column>=0)for(size_t i=1;i<row_count;i++){
		ktool_block_device*item=rows[i];
		size_t at=i;
		while(at&&compare_rows(rows[at-1],item,&options)>0)
			rows[at]=rows[at-1],at--;
		rows[at]=item;
	}
	if(options.json){
		put("{\"blockdevices\":[");
		bool first=true;
		for(size_t i=0;i<row_count;i++)if(!options.tree||
			!visible_parent(rows,row_count,rows[i])){
			if(!first)putchar(',');
			print_json_row(rows,row_count,rows[i],&options),first=false;
		}
		puts("]}");
		status=0;goto out;
	}
	if(!options.pairs)calculate_widths(rows,row_count,&options,widths);
	if(options.headings&&!options.pairs)print_headings(&options,widths);
	if(options.tree){
		for(size_t i=0;i<row_count;i++)if(!visible_parent(rows,row_count,rows[i]))
			print_tree_row(rows,row_count,rows[i],&options,widths,true);
	}else for(size_t i=0;i<row_count;i++)print_plain_row(rows[i],&options,"",widths);
	status=0;
	out:
	free(rows),ktool_block_free(devices);
	return status;
}
