/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"ls.h"
#include"date_util.h"
#include<limits.h>

typedef struct entry_info{
	char*display;
	char*owner;
	char*group;
	char path[2048];
	struct stat stat;
	size_t index,width;
	char suffix;
	bool valid;
}entry_info;

static char*account_text(const char*path,unsigned id,bool numeric){
	char*value=NULL;
	if(!numeric)value=lookup_account_name(path,id);
	if(!value&&asprintf(&value,"%u",id)<0)return NULL;
	return value;
}

static char mode_type(mode_t mode){
	if(S_ISDIR(mode))return 'd';
	if(S_ISLNK(mode))return 'l';
	if(S_ISCHR(mode))return 'c';
	if(S_ISBLK(mode))return 'b';
	if(S_ISFIFO(mode))return 'p';
	if(S_ISSOCK(mode))return 's';
	return '-';
}

static void mode_string(mode_t mode,char out[11]){
	static const char bits[]="rwxrwxrwx";
	out[0]=mode_type(mode);
	for(int i=0;i<9;i++)out[i+1]=(mode&(0400>>i))?bits[i]:'-';
	if(mode&S_ISUID)out[3]=(mode&0100)?'s':'S';
	if(mode&S_ISGID)out[6]=(mode&0010)?'s':'S';
	if(mode&S_ISVTX)out[9]=(mode&0001)?'t':'T';
	out[10]=0;
}

static char suffix_for(mode_t mode,ls_indicator indicator){
	if(indicator==LS_INDICATOR_NONE)return 0;
	if(S_ISDIR(mode))return '/';
	if(indicator==LS_INDICATOR_SLASH)return 0;
	if(S_ISLNK(mode))return '@';
	if(S_ISFIFO(mode))return '|';
	if(S_ISSOCK(mode))return '=';
	if(indicator==LS_INDICATOR_CLASSIFY&&(mode&0111))return '*';
	return 0;
}

void ls_format_size(
	unsigned long long value,const ls_options*options,char*out,size_t size
){
	static const char suffix[]="KMGTPEZYRQ";
	unsigned unit=options->si?1000:1024,power=0;
	unsigned long long whole=value,remainder=0;
	while(whole>=unit&&power<ARRAY_SIZE(suffix)){
		remainder=whole%unit;whole/=unit;power++;
	}
	if(!power)snprintf(out,size,"%llu",value);
	else if(whole<10&&remainder){
		unsigned tenth=(unsigned)((remainder*10+unit-1)/unit);
		if(tenth>=10)snprintf(out,size,"%llu%c",whole+1,suffix[power-1]);
		else snprintf(out,size,"%llu.%u%c",whole,tenth,suffix[power-1]);
	}else snprintf(out,size,"%llu%c",whole+(remainder!=0),suffix[power-1]);
}

static unsigned long long ceil_scale(unsigned long long value,unsigned long long unit){
	return value/unit+(value%unit!=0);
}

static size_t display_columns(const char*text){
	size_t length=strlen(text),at=0,width=0;
	while(at<length){
		uint32_t codepoint;
		bool valid;
		size_t used=utf8_decode(text+at,length-at,&codepoint,&valid);
		int columns=valid?unicode_width(codepoint):1;
		width+=columns>0?(size_t)columns:0;
		at+=used;
	}
	return width;
}

static bool shell_safe_byte(unsigned char ch){
	return isalnum(ch)||strchr("_@%+=:,./-",ch)!=NULL;
}

char*ls_quoted_name(const char*name,ls_quote quote){
	size_t length=strlen(name),capacity=length*4+3,used=0;
	char*out=malloc(capacity);
	if(!out)return NULL;
	if(quote==LS_QUOTE_SHELL||quote==LS_QUOTE_SHELL_ALWAYS||
	   quote==LS_QUOTE_SHELL_ESCAPE||quote==LS_QUOTE_SHELL_ESCAPE_ALWAYS){
		bool always=quote==LS_QUOTE_SHELL_ALWAYS||quote==LS_QUOTE_SHELL_ESCAPE_ALWAYS;
		bool escape=quote==LS_QUOTE_SHELL_ESCAPE||quote==LS_QUOTE_SHELL_ESCAPE_ALWAYS;
		bool safe=true,control=false,apostrophe=false,double_special=false;
		for(size_t i=0;i<length;i++){
			unsigned char ch=(unsigned char)name[i];
			if(!shell_safe_byte(ch))safe=false;
			if(!isprint(ch))control=true;
			if(ch=='\'')apostrophe=true;
			if(ch=='"'||ch=='$'||ch=='`'||ch=='\\')double_special=true;
		}
		if(safe&&!always){memcpy(out,name,length+1);return out;}
		if(escape&&control){
			out[used++]='$';out[used++]='\'';
			for(size_t i=0;i<length;i++){
				unsigned char ch=(unsigned char)name[i];
				if(isprint(ch)&&ch!='\\'&&ch!='\''){out[used++]=(char)ch;continue;}
				out[used++]='\\';
				switch(ch){
					case '\a':out[used++]='a';break;case '\b':out[used++]='b';break;
					case '\f':out[used++]='f';break;case '\n':out[used++]='n';break;
					case '\r':out[used++]='r';break;case '\t':out[used++]='t';break;
					case '\v':out[used++]='v';break;case '\\':out[used++]='\\';break;
					case '\'':out[used++]='\'';break;
					default:
						out[used++]=(char)('0'+((ch>>6)&7));
						out[used++]=(char)('0'+((ch>>3)&7));
						out[used++]=(char)('0'+(ch&7));break;
				}
			}
			out[used++]='\'';out[used]=0;return out;
		}
		if(apostrophe&&!double_special){
			out[used++]='"';
			memcpy(out+used,name,length);used+=length;out[used++]='"';out[used]=0;return out;
		}
		out[used++]='\'';
		for(size_t i=0;i<length;i++)if(name[i]=='\''){
			out[used++]='\'';out[used++]='\\';out[used++]='\'';out[used++]='\'';
		}else out[used++]=name[i];
		out[used++]='\'';out[used]=0;return out;
	}
	if(quote==LS_QUOTE_DOUBLE)out[used++]='"';
	for(size_t i=0;i<length;i++){
		unsigned char ch=(unsigned char)name[i];
		if(quote==LS_QUOTE_QUESTION&&!isprint(ch)){out[used++]='?';continue;}
		if(quote==LS_QUOTE_LITERAL||(isprint(ch)&&
		   quote!=LS_QUOTE_DOUBLE&&!(quote==LS_QUOTE_ESCAPE&&
		   (ch=='\\'||isspace(ch))))){
			out[used++]=(char)ch;continue;
		}
		if(quote==LS_QUOTE_DOUBLE&&isprint(ch)&&ch!='\\'&&ch!='"'){
			out[used++]=(char)ch;continue;
		}
		out[used++]='\\';
		switch(ch){
			case '\a':out[used++]='a';break;
			case '\b':out[used++]='b';break;
			case '\f':out[used++]='f';break;
			case '\n':out[used++]='n';break;
			case '\r':out[used++]='r';break;
			case '\t':out[used++]='t';break;
			case '\v':out[used++]='v';break;
			case '\\':out[used++]='\\';break;
			case '"':out[used++]='"';break;
			default:
				out[used++]=(char)('0'+((ch>>6)&7));
				out[used++]=(char)('0'+((ch>>3)&7));
				out[used++]=(char)('0'+(ch&7));
				break;
		}
	}
	if(quote==LS_QUOTE_DOUBLE)out[used++]='"';
	out[used]=0;
	return out;
}

static bool color_for(const entry_info*entry,char out[64]){
	const char*colors=env_get(environ,"LS_COLORS"),*key,*fallback;
	const char*chosen=NULL;
	size_t chosen_length=0,name_length=strlen(base_name(entry->path));
	if(S_ISDIR(entry->stat.st_mode))key="di",fallback="01;34";
	else if(S_ISLNK(entry->stat.st_mode))key="ln",fallback="01;36";
	else if(S_ISFIFO(entry->stat.st_mode))key="pi",fallback="33";
	else if(S_ISSOCK(entry->stat.st_mode))key="so",fallback="01;35";
	else if(S_ISBLK(entry->stat.st_mode))key="bd",fallback="01;33";
	else if(S_ISCHR(entry->stat.st_mode))key="cd",fallback="01;33";
	else if(entry->stat.st_mode&0111)key="ex",fallback="01;32";
	else key="fi",fallback=NULL;
	if(!colors){
		if(!fallback)return false;
		snprintf(out,64,"\033[%sm",fallback);return true;
	}
	for(const char*at=colors;*at;){
		const char*end=strchr(at,':'),*equal;
		size_t length=end?(size_t)(end-at):strlen(at),pattern_length;
		if(!(equal=memchr(at,'=',length))){at=end?end+1:at+length;continue;}
		pattern_length=(size_t)(equal-at);
		if((pattern_length==2&&!memcmp(at,key,2))||
		   (at[0]=='*'&&pattern_length-1<=name_length&&
		    !memcmp(base_name(entry->path)+name_length-(pattern_length-1),at+1,pattern_length-1))){
			chosen=equal+1;chosen_length=length-pattern_length-1;
		}
		at=end?end+1:at+length;
	}
	if(!chosen||!chosen_length||chosen_length+3>=64)return false;
	out[0]='\033';out[1]='[';memcpy(out+2,chosen,chosen_length);
	out[chosen_length+2]='m';out[chosen_length+3]=0;return true;
}

static int emit_name(const entry_info*entry,const ls_options*options){
	char color[64];
	bool colored=options->color&&color_for(entry,color);
	bool linked=false;
	if(options->hyperlink){
		char*resolved=NULL;
		size_t length;
		if(canonicalize_existing_path(entry->path,&resolved,&length)==0){
			if(full_write(1,"\033]8;;file://",12)<0||full_write(1,resolved,length)<0||
			   full_write(1,"\033\\",2)<0){free(resolved);return -1;}
			free(resolved);linked=true;
		}
	}
	if(colored&&full_write(1,color,strlen(color))<0)return -1;
	if(full_write(1,entry->display,strlen(entry->display))<0)return -1;
	if(colored&&full_write(1,"\033[0m",4)<0)return -1;
	if(linked&&full_write(1,"\033]8;;\033\\",7)<0)return -1;
	if(entry->suffix&&full_write(1,&entry->suffix,1)<0)return -1;
	return 0;
}

static void selected_time(const struct stat*st,const ls_options*options,timespec*stamp){
	if(options->time==LS_TIME_ACCESS){stamp->tv_sec=st->st_atime;stamp->tv_nsec=(int64_t)st->st_atime_nsec;}
	else if(options->time==LS_TIME_CHANGE){stamp->tv_sec=st->st_ctime;stamp->tv_nsec=(int64_t)st->st_ctime_nsec;}
	else{stamp->tv_sec=st->st_mtime;stamp->tv_nsec=(int64_t)st->st_mtime_nsec;}
}

static int print_prefix(
	const entry_info*entry,const ls_options*options,size_t inode_width,size_t block_width
){
	if(options->inode&&printf("%*llu ",(int)inode_width,entry->stat.st_ino)<0)return -1;
	if(options->blocks){
		char value[32];
		unsigned long long bytes=entry->stat.st_blocks>0?
			(unsigned long long)entry->stat.st_blocks*512:0;
		if(options->human)ls_format_size(bytes,options,value,sizeof(value));
		else snprintf(value,sizeof(value),"%llu%s",ceil_scale(bytes,options->block_size),
			options->block_suffix?:"");
		if(printf("%*s ",(int)block_width,value)<0)return -1;
	}
	return 0;
}

static int print_long(
	const entry_info*entry,const ls_options*options,size_t inode_width,
	size_t block_width,size_t links_width,size_t uid_width,size_t gid_width,
	size_t size_width
){
	char mode[11],date[256],size[64];
	timespec stamp;
	mode_string(entry->stat.st_mode,mode);
	selected_time(&entry->stat,options,&stamp);
	if(date_format_time(date,sizeof(date),options->time_format,&stamp,false)!=0)
		snprintf(date,sizeof(date),"%lld",(long long)stamp.tv_sec);
	if(S_ISCHR(entry->stat.st_mode)||S_ISBLK(entry->stat.st_mode))
		snprintf(size,sizeof(size),"%u, %u",major(entry->stat.st_rdev),minor(entry->stat.st_rdev));
	else if(options->human)ls_format_size(
		entry->stat.st_size<0?0:(unsigned long long)entry->stat.st_size,
		options,size,sizeof(size)
	);
	else if(options->scale_sizes)snprintf(
		size,sizeof(size),"%llu%s",
		ceil_scale(entry->stat.st_size<0?0:(unsigned long long)entry->stat.st_size,
			options->block_size),options->block_suffix?:""
	);
	else snprintf(size,sizeof(size),"%lld",(long long)entry->stat.st_size);
	if(print_prefix(entry,options,inode_width,block_width)<0||
	   printf("%s %*llu",mode,(int)links_width,
		(unsigned long long)entry->stat.st_nlink)<0)return -1;
	if(options->show_owner&&printf(" %*s",(int)uid_width,entry->owner)<0)return -1;
	if(options->show_group&&printf(" %*s",(int)gid_width,entry->group)<0)return -1;
	if(printf(" %*s %s ",(int)size_width,size,date)<0||emit_name(entry,options)<0)return -1;
	if(S_ISLNK(entry->stat.st_mode)){
		char*target=read_link_alloc(entry->path);
		if(target){
			char*display;
			if(!(display=ls_quoted_name(target,options->quote))){free(target);return -1;}
			if(full_write(1," -> ",4)<0||full_write(1,display,strlen(display))<0){
				free(display);free(target);return -1;
			}
			free(display);free(target);
		}
	}
	return full_write(1,options->zero?"\0":"\n",1);
}

static size_t output_width(const ls_options*options){
	const char*columns;
	unsigned long long value;
	struct winsize size;
	if(options->width_set)return options->width?:SIZE_MAX;
	columns=env_get(environ,"COLUMNS");
	if(columns&&parse_ull(columns,&value,10)&&value<=(unsigned long long)SIZE_MAX)return (size_t)value;
	if(isatty(1)&&ioctl(1,TIOCGWINSZ,&size)==0&&size.ws_col)return size.ws_col;
	return 80;
}

static int write_spaces(size_t count){
	static const char spaces[]="                                ";
	while(count){
		size_t chunk=MIN(count,sizeof(spaces)-1);
		if(full_write(1,spaces,chunk)<0)return -1;
		count-=chunk;
	}
	return 0;
}

static int emit_short(
	const entry_info*entry,const ls_options*options,size_t inode_width,size_t block_width
){
	return print_prefix(entry,options,inode_width,block_width)<0||emit_name(entry,options)<0?-1:0;
}

static int print_columns(
	entry_info*entries,size_t count,size_t max_width,const ls_options*options,
	size_t inode_width,size_t block_width
){
	size_t columns,rows,row,column,index,column_width;
	if(max_width>SIZE_MAX-2){errno=EOVERFLOW;return -1;}
	column_width=max_width+2;
	columns=column_width?output_width(options)/column_width:count;
	if(columns<1)columns=1;
	if(columns>count)columns=count;
	rows=count/columns+(count%columns!=0);
	for(row=0;row<rows;row++){
		for(column=0;column<columns;column++){
			bool has_next;
			index=options->format==LS_FORMAT_HORIZONTAL?row*columns+column:row+column*rows;
			if(index>=count)break;
			if(emit_short(&entries[index],options,inode_width,block_width)<0)return -1;
			has_next=options->format==LS_FORMAT_HORIZONTAL?
				column+1<columns&&index+1<count:index+rows<count;
			if(has_next&&write_spaces(column_width-entries[index].width)<0)return -1;
		}
		if(full_write(1,"\n",1)<0)return -1;
	}
	return 0;
}

static int print_commas(
	entry_info*entries,size_t count,const ls_options*options,size_t inode_width,size_t block_width
){
	size_t column=0,width=output_width(options);
	for(size_t i=0;i<count;i++){
		size_t needed=entries[i].width+(i?2:0);
		if(i&&column&&width!=SIZE_MAX&&column+needed>width){
			if(full_write(1,",\n",2)<0)return -1;
			column=0;
		}else if(i){if(full_write(1,", ",2)<0)return -1;column+=2;}
		if(emit_short(&entries[i],options,inode_width,block_width)<0)return -1;
		column+=entries[i].width;
	}
	return full_write(1,"\n",1);
}

static size_t number_width(unsigned long long value){
	size_t width=1;
	while(value>=10){value/=10;width++;}
	return width;
}

int ls_print_names(
	const char*directory,char**names,size_t count,const ls_options*options
){
	entry_info*entries;
	size_t used=0,max_width=0,inode_width=0,block_width=0;
	size_t links_width=0,uid_width=0,gid_width=0,size_width=0;
	int status=0;
	if(!count)return 0;
	if(!(entries=calloc(count,sizeof(*entries))))return -1;
	for(size_t i=0;i<count;i++){
		entry_info*entry=&entries[used];
		char size[64];
		unsigned long long bytes;
		if(ls_entry_stat(directory,names[i],options,entry->path,&entry->stat)<0){
			perror_msg(names[i]);status=1;continue;
		}
		if(!(entry->display=ls_quoted_name(names[i],options->quote))){status=1;break;}
		entry->index=i;entry->valid=true;
		entry->suffix=suffix_for(entry->stat.st_mode,options->indicator);
		entry->width=display_columns(entry->display)+(entry->suffix!=0);
		inode_width=MAX(inode_width,number_width(entry->stat.st_ino));
		links_width=MAX(links_width,number_width(entry->stat.st_nlink));
		if(options->show_owner){
			entry->owner=account_text("/etc/passwd",entry->stat.st_uid,options->numeric_ids);
			if(!entry->owner){status=1;break;}
			uid_width=MAX(uid_width,strlen(entry->owner));
		}
		if(options->show_group){
			entry->group=account_text("/etc/group",entry->stat.st_gid,options->numeric_ids);
			if(!entry->group){status=1;break;}
			gid_width=MAX(gid_width,strlen(entry->group));
		}
		bytes=entry->stat.st_blocks>0?(unsigned long long)entry->stat.st_blocks*512:0;
		if(options->human)ls_format_size(bytes,options,size,sizeof(size));
		else snprintf(size,sizeof(size),"%llu%s",ceil_scale(bytes,options->block_size),
			options->block_suffix?:"");
		block_width=MAX(block_width,strlen(size));
		if(S_ISCHR(entry->stat.st_mode)||S_ISBLK(entry->stat.st_mode))
			snprintf(size,sizeof(size),"%u, %u",major(entry->stat.st_rdev),minor(entry->stat.st_rdev));
		else if(options->human)ls_format_size(
			entry->stat.st_size<0?0:(unsigned long long)entry->stat.st_size,options,size,sizeof(size)
		);
		else if(options->scale_sizes)snprintf(
			size,sizeof(size),"%llu%s",
			ceil_scale(entry->stat.st_size<0?0:(unsigned long long)entry->stat.st_size,
				options->block_size),options->block_suffix?:""
		);
		else snprintf(size,sizeof(size),"%lld",(long long)entry->stat.st_size);
		size_width=MAX(size_width,strlen(size));
		entry->width+=(options->inode?inode_width+1:0)+(options->blocks?block_width+1:0);
		max_width=MAX(max_width,entry->width);used++;
	}
	if(status&&used==0)goto done;
	/* Prefix widths can grow after an early entry; normalize display widths. */
	max_width=0;
	for(size_t i=0;i<used;i++){
		entries[i].width=display_columns(entries[i].display)+(entries[i].suffix!=0)+
			(options->inode?inode_width+1:0)+(options->blocks?block_width+1:0);
		max_width=MAX(max_width,entries[i].width);
	}
	if(options->format==LS_FORMAT_LONG){
		for(size_t i=0;i<used;i++)if(print_long(
			&entries[i],options,inode_width,block_width,links_width,
			uid_width,gid_width,size_width
		)<0){perror_msg(names[entries[i].index]);status=1;break;}
	}else if(options->format==LS_FORMAT_SINGLE){
		for(size_t i=0;i<used;i++)if(emit_short(&entries[i],options,inode_width,block_width)<0||
		   full_write(1,options->zero?"\0":"\n",1)<0){perror_msg(NULL);status=1;break;}
	}else if(options->format==LS_FORMAT_COMMAS){
		if(print_commas(entries,used,options,inode_width,block_width)<0){perror_msg(NULL);status=1;}
	}else if(print_columns(entries,used,max_width,options,inode_width,block_width)<0){
		perror_msg(NULL);status=1;
	}
done:
	for(size_t i=0;i<count;i++){
		free(entries[i].display);free(entries[i].owner);free(entries[i].group);
	}
	free(entries);
	return status;
}
