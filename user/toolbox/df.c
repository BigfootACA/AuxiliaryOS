/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include"mount_table.h"
#include<getopt.h>
#include<limits.h>
#include<sys/stat.h>
#include<sys/statfs.h>

enum{
	DF_OPT_NO_SYNC=256,
	DF_OPT_OUTPUT,
	DF_OPT_SYNC,
	DF_OPT_TOTAL,
};

typedef enum df_field{
	DF_SOURCE,
	DF_FSTYPE,
	DF_ITOTAL,
	DF_IUSED,
	DF_IAVAIL,
	DF_IPCENT,
	DF_SIZE,
	DF_USED,
	DF_AVAIL,
	DF_PCENT,
	DF_FILE,
	DF_TARGET,
}df_field;

typedef struct df_row{
	struct toolbox_mount_info mount;
	struct statfs stats;
	const char*file;
	bool valid;
}df_row;

typedef struct df_options{
	bool all;
	bool inodes;
	bool local;
	bool portability;
	bool print_type;
	bool sync;
	bool total;
	bool output_given;
	unsigned human_base;
	unsigned long long block_size;
	char**include_types;
	size_t include_count;
	char**exclude_types;
	size_t exclude_count;
	df_field fields[12];
	size_t field_count;
}df_options;

static unsigned long long saturated_add(unsigned long long a,unsigned long long b){
	return a>UINT64_MAX-b?UINT64_MAX:a+b;
}

static unsigned long long saturated_multiply(unsigned long long a,unsigned long long b){
	return a&&b>UINT64_MAX/a?UINT64_MAX:a*b;
}

static unsigned long long scaled_up(unsigned long long bytes,unsigned long long unit){
	return bytes/unit+(bytes%unit!=0);
}

static unsigned percentage(unsigned long long used,unsigned long long available){
	unsigned long long total=saturated_add(used,available),value;
	if(!total)return 0;
	if(used<=UINT64_MAX/100)value=scaled_up(used*100,total);
	else{
		unsigned long long divisor=total/100+(total%100!=0);
		value=scaled_up(used,divisor?:1);
	}
	return value>999?999:(unsigned)value;
}

static int add_type(char***types,size_t*count,const char*type){
	char**next;
	for(size_t i=0;i<*count;i++)if(!strcmp((*types)[i],type))return 0;
	if(*count==SIZE_MAX/sizeof(**types)){errno=EOVERFLOW;return -1;}
	if(!(next=realloc(*types,(*count+1)*sizeof(**types))))return -1;
	*types=next;
	if(!(next[*count]=strdup(type)))return -1;
	(*count)++;
	return 0;
}

static void free_types(char**types,size_t count){
	for(size_t i=0;i<count;i++)free(types[i]);
	free(types);
}

static bool type_in_list(char*const*types,size_t count,const char*type){
	for(size_t i=0;i<count;i++)if(!strcmp(types[i],type))return true;
	return false;
}

static bool remote_filesystem(const struct toolbox_mount_info*mount){
	static const char*const remote[]={
		"9p","afs","ceph","cifs","coda","fuse.sshfs","glusterfs",
		"ncpfs","nfs","nfs4","smbfs","sshfs",
	};
	for(size_t i=0;i<ARRAY_SIZE(remote);i++)
		if(!strcmp(mount->filesystemtype,remote[i]))return true;
	return strchr(mount->source,':')!=NULL&&mount->source[0]!='/';
}

static bool row_selected(const df_options*options,const df_row*row){
	const char*type=row->mount.filesystemtype;
	if(options->include_count&&!type_in_list(options->include_types,
	   options->include_count,type))return false;
	if(type_in_list(options->exclude_types,options->exclude_count,type))return false;
	if(options->local&&remote_filesystem(&row->mount))return false;
	return true;
}

static unsigned suffix_power(int letter){
	static const char suffixes[]="KMGTPEZYRQ";
	const char*found=strchr(suffixes,toupper((unsigned char)letter));
	return found?(unsigned)(found-suffixes)+1:0;
}

static bool parse_block_size(
	const char*text,unsigned long long*out,unsigned*human_base
){
	char*end;
	unsigned long long value,multiplier=1;
	unsigned power=0,base=1024;
	if(!text||!*text)return false;
	if(!strcmp(text,"human-readable")){
		*out=1;
		if(human_base)*human_base=1024;
		return true;
	}
	if(!strcmp(text,"si")){
		*out=1;
		if(human_base)*human_base=1000;
		return true;
	}
	errno=0;
	if(suffix_power((unsigned char)text[0]))value=1,end=(char*)text;
	else{
		value=strtoull(text,&end,10);
		if(errno||end==text)return false;
	}
	if(*end){
		power=suffix_power((unsigned char)*end++);
		if(!power)return false;
		if(!strcmp(end,"B"))base=1000;
		else if(!strcmp(end,"iB")||!*end)base=1024;
		else return false;
		for(unsigned i=0;i<power;i++){
			if(multiplier>UINT64_MAX/base)return false;
			multiplier*=base;
		}
	}
	if(!value||value>UINT64_MAX/multiplier)return false;
	*out=value*multiplier;
	if(human_base)*human_base=0;
	return true;
}

static unsigned long long environment_block_size(unsigned*human_base){
	const char*names[]={"DF_BLOCK_SIZE","BLOCK_SIZE","BLOCKSIZE"};
	unsigned long long size;
	for(size_t i=0;i<ARRAY_SIZE(names);i++){
		const char*value=env_get(environ,names[i]);
		if(value&&parse_block_size(value,&size,human_base))return size;
	}
	if(human_base)*human_base=0;
	return env_get(environ,"POSIXLY_CORRECT")?512:1024;
}

static bool field_by_name(const char*name,size_t length,df_field*out){
	static const struct{const char*name;df_field field;} fields[]={
		{"source",DF_SOURCE},{"fstype",DF_FSTYPE},{"itotal",DF_ITOTAL},
		{"iused",DF_IUSED},{"iavail",DF_IAVAIL},{"ipcent",DF_IPCENT},
		{"size",DF_SIZE},{"used",DF_USED},{"avail",DF_AVAIL},
		{"pcent",DF_PCENT},{"file",DF_FILE},{"target",DF_TARGET},
	};
	for(size_t i=0;i<ARRAY_SIZE(fields);i++)if(strlen(fields[i].name)==length&&
	   !strncmp(name,fields[i].name,length)){
		*out=fields[i].field;return true;
	}
	return false;
}

static int parse_output_fields(df_options*options,const char*list){
	const char*at=list;
	uint16_t seen=0;
	options->field_count=0;
	if(!list){
		for(unsigned field=DF_SOURCE;field<=DF_TARGET;field++)
			options->fields[options->field_count++]=(df_field)field;
		return 0;
	}
	if(!*list){errno=EINVAL;return -1;}
	while(*at){
		const char*end=strchrnul(at,',');
		df_field field;
		if(!field_by_name(at,(size_t)(end-at),&field)){errno=EINVAL;return -1;}
		if(seen&(1U<<field)){errno=EINVAL;return -1;}
		seen|=(uint16_t)(1U<<field);
		if(options->field_count>=ARRAY_SIZE(options->fields)){errno=E2BIG;return -1;}
		options->fields[options->field_count++]=field;
		at=*end?end+1:end;
	}
	return 0;
}

static void default_fields(df_options*options){
	options->field_count=0;
	options->fields[options->field_count++]=DF_SOURCE;
	if(options->print_type)options->fields[options->field_count++]=DF_FSTYPE;
	if(options->inodes){
		options->fields[options->field_count++]=DF_ITOTAL;
		options->fields[options->field_count++]=DF_IUSED;
		options->fields[options->field_count++]=DF_IAVAIL;
		options->fields[options->field_count++]=DF_IPCENT;
	}else{
		options->fields[options->field_count++]=DF_SIZE;
		options->fields[options->field_count++]=DF_USED;
		options->fields[options->field_count++]=DF_AVAIL;
		options->fields[options->field_count++]=DF_PCENT;
	}
	options->fields[options->field_count++]=DF_TARGET;
}

static int add_row(df_row**rows,size_t*count,const df_row*row){
	df_row*next;
	if(*count==SIZE_MAX/sizeof(**rows)){errno=EOVERFLOW;return -1;}
	if(!(next=realloc(*rows,(*count+1)*sizeof(**rows))))return -1;
	*rows=next;
	next[(*count)++]=*row;
	return 0;
}

static int row_from_mount(df_row*row,const struct toolbox_mount_info*mount,
	const char*file,bool allow_inaccessible){
	memset(row,0,sizeof(*row));
	row->mount=*mount,row->file=file;
	if(statfs(file?:mount->target,&row->stats)<0){
		perror_msg(file?:mount->target);
		if(!allow_inaccessible)return -1;
		return 1;
	}
	row->valid=true;
	return 0;
}

static int collect_rows(
	const df_options*options,int argc,char**argv,int operand,
	df_row**rows,size_t*row_count
){
	struct toolbox_mount_info*mounts=NULL;
	size_t mount_count=0;
	bool explicit_files=operand<argc;
	bool had_error=false;
	if(mount_table_snapshot(&mounts,&mount_count)<0&& !explicit_files){
		perror_msg(NULL);return -1;
	}
	if(!explicit_files){
		for(size_t i=0;i<mount_count;i++){
			df_row row;
			int result=row_from_mount(&row,&mounts[i],NULL,options->all);
			if(result<0){had_error=true;continue;}
			if(result>0)had_error=true;
			if(!row_selected(options,&row))continue;
			if(!options->all&&row.valid&&row.stats.f_blocks==0)continue;
			if(!options->all){
				bool duplicate=false;
				for(size_t old=0;old<*row_count;old++)
					if((*rows)[old].mount.dev==row.mount.dev&&
					   !strcmp((*rows)[old].mount.source,row.mount.source)){
						duplicate=true;break;
					}
				if(duplicate)continue;
			}
			if(add_row(rows,row_count,&row)<0){free(mounts);return -1;}
		}
	}else for(int i=operand;i<argc;i++){
		struct toolbox_mount_info*synthetic=NULL,*selected=NULL;
		const struct toolbox_mount_info*found=NULL;
		char*resolved=NULL;
		size_t length;
		df_row row;
		if(canonicalize_existing_path(argv[i],&resolved,&length)==0)
			found=mount_table_for_path(mounts,mount_count,resolved);
		if(found)selected=(struct toolbox_mount_info*)found;
		else{
			struct stat st;
			if(!(synthetic=calloc(1,sizeof(*synthetic)))){
				free(resolved);free(mounts);return -1;
			}
			synthetic->size=sizeof(*synthetic);
			strlcpy(synthetic->source,argv[i],sizeof(synthetic->source));
			strlcpy(synthetic->target,resolved?:argv[i],sizeof(synthetic->target));
			strlcpy(synthetic->filesystemtype,"-",sizeof(synthetic->filesystemtype));
			if(stat(argv[i],&st)==0)synthetic->dev=st.st_dev;
			selected=synthetic;
		}
		if(row_from_mount(&row,selected,argv[i],false)<0)had_error=true;
		else if(row_selected(options,&row)&&add_row(rows,row_count,&row)<0){
			free(synthetic);free(resolved);free(mounts);return -1;
		}
		free(synthetic);free(resolved);
	}
	free(mounts);
	return had_error?1:0;
}

static void format_human(unsigned long long bytes,unsigned base,char*buffer,size_t size){
	static const char suffixes[]="BKMGTPEZYRQ";
	unsigned power=0;
	unsigned long long divisor=1,whole,remainder,tenth;
	while(power+1<sizeof(suffixes)-1&&bytes/divisor>=base){
		if(divisor>UINT64_MAX/base)break;
		divisor*=base,power++;
	}
	whole=bytes/divisor,remainder=bytes%divisor;
	tenth=divisor?((remainder/(divisor/10?:1))%10):0;
	if(power&&whole<10&&remainder)
		snprintf(buffer,size,"%llu.%llu%c",whole,tenth,suffixes[power]);
	else if(power){
		if(remainder>=divisor/2)whole++;
		snprintf(buffer,size,"%llu%c",whole,suffixes[power]);
	}else snprintf(buffer,size,"%llu",whole);
}

static void format_count(const df_options*options,unsigned long long value,
	unsigned long long fragment,char*buffer,size_t size){
	unsigned long long bytes=saturated_multiply(value,fragment);
	if(options->human_base)format_human(bytes,options->human_base,buffer,size);
	else snprintf(buffer,size,"%llu",scaled_up(bytes,options->block_size));
}

static const char*field_header(df_field field,const df_options*options,
	char*buffer,size_t size){
	switch(field){
		case DF_SOURCE:return "Filesystem";
		case DF_FSTYPE:return "Type";
		case DF_ITOTAL:return "Inodes";
		case DF_IUSED:return "IUsed";
		case DF_IAVAIL:return "IFree";
		case DF_IPCENT:return "IUse%";
		case DF_SIZE:
			if(options->human_base)return "Size";
			if(options->block_size==1024)
				return options->portability?"1024-blocks":"1K-blocks";
			{
				static const char suffixes[]="KMGTPEZYRQ";
				unsigned long long scale=1,units=0;
				size_t chosen=0;
				for(size_t i=0;i<sizeof(suffixes)-1;i++){
					if(scale>UINT64_MAX/1024)break;
					scale*=1024;
					if(options->block_size%scale==0){
						units=options->block_size/scale,chosen=i+1;
					}
				}
				if(chosen){
					snprintf(buffer,size,"%llu%c-blocks",units,suffixes[chosen-1]);
					return buffer;
				}
			}
			snprintf(buffer,size,"%lluB-blocks",options->block_size);return buffer;
		case DF_USED:return "Used";
		case DF_AVAIL:return "Available";
		case DF_PCENT:return "Use%";
		case DF_FILE:return "File";
		case DF_TARGET:return "Mounted on";
	}
	return "?";
}

static void field_value(df_field field,const df_options*options,const df_row*row,
	char*buffer,size_t size){
	unsigned long long fragment=(unsigned long long)(row->stats.f_frsize?:row->stats.f_bsize);
	unsigned long long used=row->stats.f_blocks>=row->stats.f_bfree?
		row->stats.f_blocks-row->stats.f_bfree:0;
	if(!row->valid&&field!=DF_SOURCE&&field!=DF_FSTYPE&&field!=DF_FILE&&field!=DF_TARGET){
		strlcpy(buffer,"-",size);return;
	}
	switch(field){
		case DF_SOURCE:strlcpy(buffer,row->mount.source,size);break;
		case DF_FSTYPE:strlcpy(buffer,row->mount.filesystemtype,size);break;
		case DF_ITOTAL:snprintf(buffer,size,"%llu",(unsigned long long)row->stats.f_files);break;
		case DF_IUSED:snprintf(buffer,size,"%llu",(unsigned long long)
			(row->stats.f_files>=row->stats.f_ffree?row->stats.f_files-row->stats.f_ffree:0));break;
		case DF_IAVAIL:snprintf(buffer,size,"%llu",(unsigned long long)row->stats.f_ffree);break;
		case DF_IPCENT:{
			unsigned long long iused=row->stats.f_files>=row->stats.f_ffree?
				row->stats.f_files-row->stats.f_ffree:0;
			if(!row->stats.f_files)strlcpy(buffer,"-",size);
			else snprintf(buffer,size,"%u%%",percentage(iused,row->stats.f_ffree));
			break;
		}
		case DF_SIZE:format_count(options,row->stats.f_blocks,fragment,buffer,size);break;
		case DF_USED:format_count(options,used,fragment,buffer,size);break;
		case DF_AVAIL:format_count(options,row->stats.f_bavail,fragment,buffer,size);break;
		case DF_PCENT:
			if(!row->stats.f_blocks)strlcpy(buffer,"-",size);
			else snprintf(buffer,size,"%u%%",percentage(used,row->stats.f_bavail));
			break;
		case DF_FILE:strlcpy(buffer,row->file?:"-",size);break;
		case DF_TARGET:strlcpy(buffer,row->mount.target,size);break;
	}
}

static bool left_aligned_field(df_field field){
	return field==DF_SOURCE||field==DF_FSTYPE||field==DF_FILE||field==DF_TARGET;
}

static int print_cell(const char*value,size_t width,bool left,bool last){
	if(last)return printf("%s",value)<0?-1:0;
	return printf(left?"%-*s":"%*s",(int)width,value)<0?-1:0;
}

static int print_rows(const df_options*options,const df_row*rows,size_t count){
	size_t buffer_size=TOOLBOX_MOUNT_SOURCE_MAX+64;
	char*buffer=malloc(buffer_size);
	size_t widths[ARRAY_SIZE(options->fields)]={0};
	int status=-1;
	if(!buffer)return -1;
	for(size_t field=0;field<options->field_count;field++){
		const char*header=field_header(options->fields[field],options,buffer,buffer_size);
		widths[field]=strlen(header);
	}
	for(size_t row=0;row<count;row++)for(size_t field=0;
	    field<options->field_count;field++){
		field_value(options->fields[field],options,&rows[row],buffer,buffer_size);
		widths[field]=MAX(widths[field],strlen(buffer));
	}
	for(size_t field=0;field<options->field_count;field++){
		if(field&&printf(" ")<0)goto done;
		const char*header=field_header(options->fields[field],options,buffer,buffer_size);
		if(print_cell(header,widths[field],left_aligned_field(options->fields[field]),
		   field+1==options->field_count)<0)goto done;
	}
	if(printf("\n")<0)goto done;
	for(size_t row=0;row<count;row++){
		for(size_t field=0;field<options->field_count;field++){
			if(field&&printf(" ")<0)goto done;
			field_value(options->fields[field],options,&rows[row],buffer,buffer_size);
			if(print_cell(buffer,widths[field],left_aligned_field(options->fields[field]),
			   field+1==options->field_count)<0)goto done;
		}
		if(printf("\n")<0)goto done;
	}
	status=0;
done:
	free(buffer);
	return status;
}

static int add_total_row(df_row**rows,size_t*count){
	df_row total;
	memset(&total,0,sizeof(total));
	total.mount.size=sizeof(total.mount);
	strlcpy(total.mount.source,"total",sizeof(total.mount.source));
	strlcpy(total.mount.filesystemtype,"-",sizeof(total.mount.filesystemtype));
	strlcpy(total.mount.target,"-",sizeof(total.mount.target));
	total.valid=true,total.stats.f_bsize=1,total.stats.f_frsize=1;
	for(size_t i=0;i<*count;i++)if((*rows)[i].valid){
		unsigned long long fragment=(unsigned long long)
			((*rows)[i].stats.f_frsize?:(*rows)[i].stats.f_bsize);
		unsigned long long blocks=saturated_multiply((*rows)[i].stats.f_blocks,fragment);
		unsigned long long free=saturated_multiply((*rows)[i].stats.f_bfree,fragment);
		unsigned long long avail=saturated_multiply((*rows)[i].stats.f_bavail,fragment);
		total.stats.f_blocks=saturated_add(total.stats.f_blocks,blocks);
		total.stats.f_bfree=saturated_add(total.stats.f_bfree,free);
		total.stats.f_bavail=saturated_add(total.stats.f_bavail,avail);
		total.stats.f_files=saturated_add(total.stats.f_files,(*rows)[i].stats.f_files);
		total.stats.f_ffree=saturated_add(total.stats.f_ffree,(*rows)[i].stats.f_ffree);
	}
	return add_row(rows,count,&total);
}

int df_main(int argc,char**argv){
	static const struct option long_options[]={
		{"all",no_argument,NULL,'a'},{"block-size",required_argument,NULL,'B'},
		{"human-readable",no_argument,NULL,'h'},{"si",no_argument,NULL,'H'},
		{"inodes",no_argument,NULL,'i'},{"local",no_argument,NULL,'l'},
		{"no-sync",no_argument,NULL,DF_OPT_NO_SYNC},{"output",optional_argument,NULL,DF_OPT_OUTPUT},
		{"portability",no_argument,NULL,'P'},{"sync",no_argument,NULL,DF_OPT_SYNC},
		{"total",no_argument,NULL,DF_OPT_TOTAL},{"type",required_argument,NULL,'t'},
		{"print-type",no_argument,NULL,'T'},{"exclude-type",required_argument,NULL,'x'},
		{"help",no_argument,NULL,1000},{"version",no_argument,NULL,1001},
		{NULL,0,NULL,0},
	};
	df_options options={0};
	df_row*rows=NULL;
	size_t row_count=0;
	int option,status=1,collection_status;
	options.block_size=environment_block_size(&options.human_base);
	optind=0;
	while((option=getopt_long(argc,argv,"aB:hHiklPt:Tvx:",long_options,NULL))!=-1)
		switch(option){
			case'a':options.all=true;break;
			case'B':
				if(!parse_block_size(optarg,&options.block_size,&options.human_base)){
					error_msg("invalid --block-size argument '%s'",optarg);goto done;
				}
				break;
			case'h':options.human_base=1024;break;
			case'H':options.human_base=1000;break;
			case'i':options.inodes=true;break;
			case'k':options.block_size=1024;options.human_base=0;break;
			case'l':options.local=true;break;
			case'P':options.portability=true;break;
			case't':if(add_type(&options.include_types,&options.include_count,optarg)<0){
				perror_msg(NULL);goto done;
			}break;
			case'T':options.print_type=true;break;
			case'v':break;
			case'x':if(add_type(&options.exclude_types,&options.exclude_count,optarg)<0){
				perror_msg(NULL);goto done;
			}break;
			case DF_OPT_NO_SYNC:options.sync=false;break;
			case DF_OPT_OUTPUT:
				if(options.output_given){error_msg("option --output may be specified only once");goto done;}
				options.output_given=true;
				if(parse_output_fields(&options,optarg)<0){
					error_msg("invalid field list '%s'",optarg?:"");goto done;
				}
				break;
			case DF_OPT_SYNC:options.sync=true;break;
			case DF_OPT_TOTAL:options.total=true;break;
			case 1000:status=toolbox_print_help("df")<0?1:0;goto done;
			case 1001:status=toolbox_print_version("df")<0?1:0;goto done;
			default:goto done;
		}
	if(options.output_given&&(options.inodes||options.portability||options.print_type)){
		error_msg("options --output, -i, -P and -T are mutually exclusive");goto done;
	}
	for(size_t include=0;include<options.include_count;include++)
		if(type_in_list(options.exclude_types,options.exclude_count,
		   options.include_types[include])){
			error_msg("file system type %s both selected and excluded",
				options.include_types[include]);
			goto done;
		}
	if(!options.output_given)default_fields(&options);
	if(options.sync)sync();
	collection_status=collect_rows(&options,argc,argv,optind,&rows,&row_count);
	if(collection_status<0){
		if(errno==ENOMEM||errno==EOVERFLOW)perror_msg(NULL);
		goto done;
	}
	if(!row_count){
		if(!collection_status)error_msg("no file systems processed");
		goto done;
	}
	if(options.total&&add_total_row(&rows,&row_count)<0){perror_msg(NULL);goto done;}
	if(print_rows(&options,rows,row_count)<0){perror_msg("standard output");goto done;}
	status=collection_status?1:0;
done:
	free(rows);
	free_types(options.include_types,options.include_count);
	free_types(options.exclude_types,options.exclude_count);
	return status;
}
