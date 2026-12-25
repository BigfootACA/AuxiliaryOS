/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"toolbox.h"
#include"mount_table.h"
#include<getopt.h>
#include<limits.h>
#include<sys/mount.h>
#include<sys/stat.h>
#include<sys/wait.h>

enum{
	OPT_MAP_GROUPS=256,
	OPT_MAP_USERS,
	OPT_OPTIONS_MODE,
	OPT_OPTIONS_SOURCE,
	OPT_OPTIONS_SOURCE_FORCE,
	OPT_ONLYONCE,
	OPT_SOURCE,
	OPT_TARGET,
	OPT_TARGET_PREFIX,
	OPT_MAKE_SHARED,
	OPT_MAKE_SLAVE,
	OPT_MAKE_PRIVATE,
	OPT_MAKE_UNBINDABLE,
	OPT_MAKE_RSHARED,
	OPT_MAKE_RSLAVE,
	OPT_MAKE_RPRIVATE,
	OPT_MAKE_RUNBINDABLE,
	OPT_FAKE,
	OPT_NOFOLLOW,
};

static bool type_list_selected(const char*list,const char*type);

static int unsupported(const char*what){
	errno=ENOTSUP;
	perror_msg(what);
	return 1;
}

static int print_mount_entry(const struct toolbox_mount_info*entry){
	char options[TOOLBOX_MOUNT_OPTIONS_MAX+160];
	size_t used=0;
	const struct{uint64_t flag;const char*name;} names[]={
		{MS_NOSUID,"nosuid"},{MS_NODEV,"nodev"},{MS_NOEXEC,"noexec"},
		{MS_SYNCHRONOUS,"sync"},{MS_NOATIME,"noatime"},
		{MS_NODIRATIME,"nodiratime"},{MS_RELATIME,"relatime"},
		{MS_STRICTATIME,"strictatime"},{MS_LAZYTIME,"lazytime"},
		{MS_NOSYMFOLLOW,"nosymfollow"},
	};
	used=(size_t)snprintf(options,sizeof(options),"%s",
		entry->flags&MS_RDONLY?"ro":"rw");
	for(size_t i=0;i<ARRAY_SIZE(names)&&used<sizeof(options);i++)
		if(entry->flags&names[i].flag){
			int length=snprintf(options+used,sizeof(options)-used,",%s",names[i].name);
			if(length<0)return -1;
			used+=MIN((size_t)length,sizeof(options)-used);
		}
	if(entry->options[0]&&used<sizeof(options)){
		int length=snprintf(
			options+used,sizeof(options)-used,",%s",entry->options
		);
		if(length<0)return -1;
	}
	return printf("%s on %s type %s (%s)\n",
		entry->source,entry->target,entry->filesystemtype,options)<0?-1:0;
}

static int list_mounts(const char*source,const char*target,const char*types){
	struct toolbox_mount_info*entries=NULL;
	size_t count=0;
	bool found=false;
	if(mount_table_snapshot(&entries,&count)<0){perror_msg(NULL);return 1;}
	for(size_t i=0;i<count;i++){
		if(source&&strcmp(source,entries[i].source))continue;
		if(target&&strcmp(target,entries[i].target))continue;
		if(types&&!type_list_selected(types,entries[i].filesystemtype))continue;
		found=true;
		if(print_mount_entry(&entries[i])<0){
			free(entries);perror_msg("standard output");return 1;
		}
	}
	free(entries);
	if((source||target)&&!found){errno=ENOENT;perror_msg(source?:target);return 1;}
	return 0;
}

static int append_mount_data(char**data,const char*option){
	size_t old=*data?strlen(*data):0,length=strlen(option);
	char*next;
	if(old>SIZE_MAX-length-2){errno=EOVERFLOW;return -1;}
	if(!(next=realloc(*data,old+length+2)))return -1;
	if(old)next[old++]=',';
	memcpy(next+old,option,length+1);
	*data=next;
	return 0;
}

static bool operation_option(const char*option){
	static const char*const names[]={
		"move","remount","shared","slave","private",
		"unbindable","rshared","rslave","rprivate","runbindable",
	};
	for(size_t i=0;i<ARRAY_SIZE(names);i++)if(!strcmp(option,names[i]))return true;
	return false;
}

static int parse_mount_options(
	const char*text,unsigned long*flags,char**data,bool*make_directory,
	char**mkdir_mode,bool*unsupported_operation,bool*explicit_rw,
	bool*defaults_seen
){
	char*copy=strdup(text),*save=NULL;
	if(!copy)return -1;
	for(char*option=strtok_r(copy,",",&save);option;
	    option=strtok_r(NULL,",",&save)){
		if(!strcmp(option,"defaults")){
			if(defaults_seen)*defaults_seen=true;
			continue;
		}
		if(!strcmp(option,"ro")){
			*flags|=MS_RDONLY;
			if(explicit_rw)*explicit_rw=false;
		}
		else if(!strcmp(option,"rw")){
			*flags&=~MS_RDONLY;
			if(explicit_rw)*explicit_rw=true;
		}
		else if(!strcmp(option,"nosuid"))*flags|=MS_NOSUID;
		else if(!strcmp(option,"suid"))*flags&=~MS_NOSUID;
		else if(!strcmp(option,"nodev"))*flags|=MS_NODEV;
		else if(!strcmp(option,"dev"))*flags&=~MS_NODEV;
		else if(!strcmp(option,"noexec"))*flags|=MS_NOEXEC;
		else if(!strcmp(option,"exec"))*flags&=~MS_NOEXEC;
		else if(!strcmp(option,"sync"))*flags|=MS_SYNCHRONOUS;
		else if(!strcmp(option,"async"))*flags&=~MS_SYNCHRONOUS;
		else if(!strcmp(option,"dirsync"))*flags|=MS_DIRSYNC;
		else if(!strcmp(option,"noatime"))*flags|=MS_NOATIME;
		else if(!strcmp(option,"atime"))*flags&=~MS_NOATIME;
		else if(!strcmp(option,"nodiratime"))*flags|=MS_NODIRATIME;
		else if(!strcmp(option,"diratime"))*flags&=~MS_NODIRATIME;
		else if(!strcmp(option,"relatime"))*flags|=MS_RELATIME;
		else if(!strcmp(option,"norelatime"))*flags&=~MS_RELATIME;
		else if(!strcmp(option,"strictatime"))*flags|=MS_STRICTATIME;
		else if(!strcmp(option,"nostrictatime"))*flags&=~MS_STRICTATIME;
		else if(!strcmp(option,"lazytime"))*flags|=MS_LAZYTIME;
		else if(!strcmp(option,"nolazytime"))*flags&=~MS_LAZYTIME;
		else if(!strcmp(option,"nosymfollow"))*flags|=MS_NOSYMFOLLOW;
		else if(!strcmp(option,"symfollow"))*flags&=~MS_NOSYMFOLLOW;
		else if(!strcmp(option,"bind"))*flags|=MS_BIND;
		else if(!strcmp(option,"rbind"))*flags|=MS_BIND|MS_REC;
		else if(!strcmp(option,"auto")||!strcmp(option,"noauto")||
		        !strcmp(option,"user")||!strcmp(option,"users")||
		        !strcmp(option,"owner")||!strcmp(option,"group")||
		        !strcmp(option,"nofail")||!strcmp(option,"_netdev")||
		        !strncmp(option,"x-",2))continue;
		else if(!strcmp(option,"X-mount.mkdir"))*make_directory=true;
		else if(!strncmp(option,"X-mount.mkdir=",14)){
			*make_directory=true;
			free(*mkdir_mode);
			if(!(*mkdir_mode=strdup(option+14))){free(copy);return -1;}
		}else if(operation_option(option))*unsupported_operation=true;
		else if(append_mount_data(data,option)<0){free(copy);return -1;}
	}
	free(copy);
	return 0;
}

static bool mount_type_write_gated(const char*type){
	return type&&(!strcmp(type,"fat")||!strcmp(type,"f2fs")||
		!strcmp(type,"ext2")||!strcmp(type,"ext3")||!strcmp(type,"ext4"));
}

static bool special_source(const char*source){
	static const char*const prefixes[]={
		"LABEL=","UUID=","PARTLABEL=","PARTUUID=","ID=",
	};
	for(size_t i=0;i<ARRAY_SIZE(prefixes);i++)
		if(!strncmp(source,prefixes[i],strlen(prefixes[i])))return true;
	return false;
}

static int parse_directory_mode(const char*text,mode_t*out){
	unsigned long long numeric;
	if(!text||!*text){*out=0755;return 0;}
	if(parse_ull(text,&numeric,8)){
		if(numeric>07777){errno=EINVAL;return -1;}
		*out=(mode_t)numeric;
		return 0;
	}
	if(parse_file_mode(text,0777,true,out))return 0;
	errno=EINVAL;
	return -1;
}

typedef struct fstab_entry{
	char*source;
	char*target;
	char*type;
	char*options;
}fstab_entry;

static void fstab_unescape(char*text){
	char*read=text,*write=text;
	while(*read){
		if(read[0]=='\\'&&read[1]>='0'&&read[1]<='7'&&
		   read[2]>='0'&&read[2]<='7'&&read[3]>='0'&&read[3]<='7'){
			*write++=(char)(((read[1]-'0')<<6)|((read[2]-'0')<<3)|(read[3]-'0'));
			read+=4;
		}else *write++=*read++;
	}
	*write=0;
}

static void free_fstab(fstab_entry*entries,size_t count){
	for(size_t i=0;i<count;i++){
		free(entries[i].source);free(entries[i].target);
		free(entries[i].type);free(entries[i].options);
	}
	free(entries);
}

static int add_fstab_entry(fstab_entry**entries,size_t*count,char**fields){
	fstab_entry*next;
	if(*count==SIZE_MAX/sizeof(**entries)){errno=EOVERFLOW;return -1;}
	if(!(next=realloc(*entries,(*count+1)*sizeof(**entries))))return -1;
	*entries=next;
	memset(&next[*count],0,sizeof(next[*count]));
	for(unsigned i=0;i<4;i++)fstab_unescape(fields[i]);
	if(!(next[*count].source=strdup(fields[0]))||
	   !(next[*count].target=strdup(fields[1]))||
	   !(next[*count].type=strdup(fields[2]))||
	   !(next[*count].options=strdup(fields[3]))){
		free(next[*count].source);free(next[*count].target);
		free(next[*count].type);free(next[*count].options);
		return -1;
	}
	(*count)++;
	return 0;
}

static int read_fstab(const char*path,fstab_entry**entries,size_t*count){
	char*data=read_all(path,NULL),*line,*next;
	if(!data)return -1;
	*entries=NULL,*count=0;
	for(line=data;line&&*line;line=next){
		char*fields[4],*cursor;
		unsigned used=0;
		next=strchr(line,'\n');
		if(next)*next++=0;
		cursor=line;
		while(*cursor){
			while(isspace((unsigned char)*cursor))cursor++;
			if(!*cursor||*cursor=='#')break;
			if(used<ARRAY_SIZE(fields))fields[used++]=cursor;
			while(*cursor&&!isspace((unsigned char)*cursor))cursor++;
			if(*cursor)*cursor++=0;
		}
		if(!used)continue;
		if(used<4){free_fstab(*entries,*count);free(data);errno=EINVAL;return -1;}
		if(add_fstab_entry(entries,count,fields)<0){
			free_fstab(*entries,*count);free(data);return -1;
		}
	}
	free(data);
	return 0;
}

static bool option_list_has(const char*list,const char*name){
	const char*at=list;
	if(!list)return false;
	while(*at){
		const char*end=strchrnul(at,',');
		if((size_t)(end-at)==strlen(name)&&!strncmp(at,name,(size_t)(end-at)))return true;
		at=*end?end+1:end;
	}
	return false;
}

static bool fstab_test_options(const char*options,const char*tests){
	const char*at=tests;
	if(!tests)return true;
	while(*at){
		const char*end=strchrnul(at,',');
		bool negate=end-at>2&&!strncmp(at,"no",2);
		char name[128];
		size_t length=(size_t)(end-at)-(negate?2:0);
		if(!length||length>=sizeof(name))return false;
		memcpy(name,at+(negate?2:0),length),name[length]=0;
		if(option_list_has(options,name)==negate)return false;
		at=*end?end+1:end;
	}
	return true;
}

static bool mount_test_options(
	const struct toolbox_mount_info*entry,const char*tests
){
	char options[TOOLBOX_MOUNT_OPTIONS_MAX+192];
	int length=snprintf(options,sizeof(options),"%s,%s,%s,%s,%s,%s,%s,%s,%s%s%s",
		entry->flags&MS_RDONLY?"ro":"rw",
		entry->flags&MS_NOSUID?"nosuid":"suid",
		entry->flags&MS_NODEV?"nodev":"dev",
		entry->flags&MS_NOEXEC?"noexec":"exec",
		entry->flags&MS_SYNCHRONOUS?"sync":"async",
		entry->flags&MS_NOATIME?"noatime":"atime",
		entry->flags&MS_NODIRATIME?"nodiratime":"diratime",
		entry->flags&MS_RELATIME?"relatime":"norelatime",
		entry->flags&MS_NOSYMFOLLOW?"nosymfollow":"symfollow",
		entry->options[0]?",":"",entry->options);
	if(length<0||(size_t)length>=sizeof(options))return false;
	return fstab_test_options(options,tests);
}

static bool type_list_selected(const char*list,const char*type){
	bool has_positive=false,positive_match=false,negative_match=false;
	const char*at=list;
	if(!list)return true;
	while(*at){
		const char*end=strchrnul(at,',');
		bool negative=end-at>2&&!strncmp(at,"no",2);
		const char*name=at+(negative?2:0);
		size_t length=(size_t)(end-name);
		if(!negative)has_positive=true;
		if(length==strlen(type)&&!strncmp(name,type,length)){
			if(negative)negative_match=true;else positive_match=true;
		}
		at=*end?end+1:end;
	}
	return !negative_match&&(!has_positive||positive_match);
}

static const char*probe_filesystem_type(const char*source){
	unsigned char header[2048];
	ssize_t length;
	int fd=open(source,O_RDONLY);
	if(fd<0)return NULL;
	length=read(fd,header,sizeof(header));
	{
		int saved=errno;
		close(fd),errno=saved;
	}
	if(length>=1082&&header[1080]==0x53&&header[1081]==0xef){
		if(length<1124)return "ext4";
		uint32_t compat=(uint32_t)header[1116]|((uint32_t)header[1117]<<8)|
			((uint32_t)header[1118]<<16)|((uint32_t)header[1119]<<24);
		uint32_t incompat=(uint32_t)header[1120]|((uint32_t)header[1121]<<8)|
			((uint32_t)header[1122]<<16)|((uint32_t)header[1123]<<24);
		if(incompat&(0x0040U|0x0080U|0x0200U|0x8000U|0x10000U))return "ext4";
		return compat&0x0004U?"ext3":"ext2";
	}
	if(length>=90&&((!memcmp(header+54,"FAT12   ",8))||
	   (!memcmp(header+54,"FAT16   ",8))||(!memcmp(header+82,"FAT32   ",8))))return "fat";
	errno=ENODEV;
	return NULL;
}

static int prefixed_mount_target(const char*prefix,const char*target,char**result){
	if(!prefix){*result=NULL;return 0;}
	if(!*prefix){errno=EINVAL;return -1;}
	return asprintf(result,"%s%s%s",prefix,
		prefix[strlen(prefix)-1]=='/'||target[0]=='/'?"":"/",target)<0?-1:0;
}

static int mount_already_present(const char*source,const char*target){
	struct toolbox_mount_info*entries=NULL;
	size_t count=0;
	int result=0;
	if(mount_table_snapshot(&entries,&count)<0)return -1;
	for(size_t i=0;i<count;i++)if(!strcmp(entries[i].source,source)&&
	   !strcmp(entries[i].target,target)){
		result=1;
		break;
	}
	free(entries);
	return result;
}

/*
 * A bind takes the flags of its source and ignores any others, so what is asked
 * for on top is set on the new mount afterwards. For --rbind that is the top one.
 */
static int bind_add_flags(const char*target,unsigned long flags){
	struct toolbox_mount_info*entries=NULL;
	size_t count=0,length;
	char*resolved=NULL;
	bool found=false;
	int result=-1,saved;
	if(canonicalize_existing_path(target,&resolved,&length)<0)return -1;
	if(mount_table_snapshot(&entries,&count)<0)goto done;
	for(size_t i=0;i<count;i++)if(!strcmp(entries[i].target,resolved)){
		flags|=(unsigned long)entries[i].flags;
		found=true;
	}
	if(!found){errno=ENOENT;goto done;}
	result=mount(NULL,resolved,NULL,MS_REMOUNT|MS_BIND|flags,NULL);
done:
	saved=errno;
	free(entries);free(resolved);
	errno=saved;
	return result;
}

static int bind_mount(const char*source,const char*target,unsigned long flags){
	unsigned long added=flags&~(unsigned long)(MS_BIND|MS_REC);
	int saved;
	if(mount(source,target,NULL,flags&(MS_BIND|MS_REC),NULL)<0)return -1;
	if(!added||bind_add_flags(target,added)==0)return 0;
	/* Not left behind with less protection than was asked for. */
	saved=errno;
	(void)umount2(target,MNT_DETACH);
	errno=saved;
	return -1;
}

static int perform_mount(
	const char*source,const char*target,const char*type,const char*fstab_options,
	const char*command_options,const char*target_prefix,bool make_directory,
	const char*command_mkdir_mode,bool onlyonce,bool dry_run,bool verbose
){
	unsigned long flags=0;
	char*data=NULL,*prefixed=NULL,*mkdir_mode=command_mkdir_mode?strdup(command_mkdir_mode):NULL;
	bool unsupported_operation=false,explicit_rw=false,defaults_seen=false;
	int status=1;
	if(command_mkdir_mode&&!mkdir_mode){perror_msg(NULL);return 1;}
	if(fstab_options&&parse_mount_options(fstab_options,&flags,&data,&make_directory,
	   &mkdir_mode,&unsupported_operation,&explicit_rw,&defaults_seen)<0){perror_msg(NULL);goto done;}
	if(command_options&&parse_mount_options(command_options,&flags,&data,&make_directory,
	   &mkdir_mode,&unsupported_operation,&explicit_rw,&defaults_seen)<0){perror_msg(NULL);goto done;}
	if(unsupported_operation){status=unsupported("requested mount operation");goto done;}
	if(!source||special_source(source)){
		status=unsupported("filesystem label or UUID lookup");goto done;
	}
	if(flags&MS_BIND)type="none";
	else if(!type||!strcmp(type,"auto")||strchr(type,',')){
		const char*probed=probe_filesystem_type(source);
		if(!probed){perror_msg(source);goto done;}
		if(type&&strchr(type,',')&&!type_list_selected(type,probed)){
			errno=ENODEV;perror_msg(source);goto done;
		}
		type=probed;
	}
	if(!strcmp(type,"vfat")||!strcmp(type,"msdos"))type="fat";
	if(defaults_seen&&mount_type_write_gated(type)&&!explicit_rw)
		fprintf(stderr,"mount: defaults leaves gated filesystem %s read-only; use rw\n",type);
	/* The kernel carries write consent in mount data for gated filesystems. */
	if(explicit_rw&&mount_type_write_gated(type)&&append_mount_data(&data,"rw")<0){
		perror_msg(NULL);goto done;
	}
	if(prefixed_mount_target(target_prefix,target,&prefixed)<0){perror_msg(NULL);goto done;}
	if(prefixed)target=prefixed;
	if(onlyonce){
		int present=mount_already_present(source,target);
		if(present<0){perror_msg(NULL);goto done;}
		if(present){errno=EBUSY;perror_msg(target);goto done;}
	}
	if(make_directory&&!dry_run){
		struct stat st;
		mode_t mode;
		if(stat(target,&st)<0){
			if(errno!=ENOENT){perror_msg(target);goto done;}
			if(parse_directory_mode(mkdir_mode,&mode)<0){perror_msg(mkdir_mode);goto done;}
			if(mkdir(target,mode)<0){perror_msg(target);goto done;}
		}else if(!S_ISDIR(st.st_mode)){errno=ENOTDIR;perror_msg(target);goto done;}
	}
	if(verbose&&printf("mount: %s on %s type %s%s%s\n",source,target,type,
		data?" options ":"",data?:"")<0){perror_msg("standard output");goto done;}
	if(!dry_run&&(flags&MS_BIND?bind_mount(source,target,flags):
	   mount(!strcmp(source,"none")?NULL:source,target,type,flags,data))<0){
		perror_msg(target);goto done;
	}
	status=0;
done:
	free(data);free(prefixed);free(mkdir_mode);
	return status;
}

int mount_main(int argc,char**argv){
	static const struct option long_options[]={
		{"all",no_argument,NULL,'a'},{"no-canonicalize",no_argument,NULL,'c'},
		{"fake",no_argument,NULL,'f'},{"fork",no_argument,NULL,'F'},
		{"fstab",required_argument,NULL,'T'},{"internal-only",no_argument,NULL,'i'},
		{"show-labels",no_argument,NULL,'l'},{"map-groups",required_argument,NULL,OPT_MAP_GROUPS},
		{"map-users",required_argument,NULL,OPT_MAP_USERS},{"mkdir",optional_argument,NULL,'m'},
		{"no-mtab",no_argument,NULL,'n'},{"options-mode",required_argument,NULL,OPT_OPTIONS_MODE},
		{"options-source",required_argument,NULL,OPT_OPTIONS_SOURCE},
		{"options-source-force",no_argument,NULL,OPT_OPTIONS_SOURCE_FORCE},
		{"onlyonce",no_argument,NULL,OPT_ONLYONCE},{"options",required_argument,NULL,'o'},
		{"test-opts",required_argument,NULL,'O'},{"read-only",no_argument,NULL,'r'},
		{"types",required_argument,NULL,'t'},{"source",required_argument,NULL,OPT_SOURCE},
		{"target",required_argument,NULL,OPT_TARGET},{"target-prefix",required_argument,NULL,OPT_TARGET_PREFIX},
		{"verbose",no_argument,NULL,'v'},{"rw",no_argument,NULL,'w'},
		{"read-write",no_argument,NULL,'w'},{"namespace",required_argument,NULL,'N'},
		{"label",required_argument,NULL,'L'},{"uuid",required_argument,NULL,'U'},
		{"bind",no_argument,NULL,'B'},{"move",no_argument,NULL,'M'},
		{"rbind",no_argument,NULL,'R'},{"make-shared",no_argument,NULL,OPT_MAKE_SHARED},
		{"make-slave",no_argument,NULL,OPT_MAKE_SLAVE},
		{"make-private",no_argument,NULL,OPT_MAKE_PRIVATE},
		{"make-unbindable",no_argument,NULL,OPT_MAKE_UNBINDABLE},
		{"make-rshared",no_argument,NULL,OPT_MAKE_RSHARED},
		{"make-rslave",no_argument,NULL,OPT_MAKE_RSLAVE},
		{"make-rprivate",no_argument,NULL,OPT_MAKE_RPRIVATE},
		{"make-runbindable",no_argument,NULL,OPT_MAKE_RUNBINDABLE},
		{"help",no_argument,NULL,'h'},{"version",no_argument,NULL,'V'},
		{NULL,0,NULL,0},
	};
	const char*source=NULL,*target=NULL,*type=NULL,*target_prefix=NULL;
	const char*fstab_path="/etc/fstab",*test_options=NULL;
	char*command_options=NULL,*mkdir_mode=NULL;
	bool all=false,dry_run=false,verbose=false,make_directory=false;
	bool unsupported_operation=false,show_labels=false,fork_mounts=false;
	bool source_option=false,target_option=false,onlyonce=false;
	int option,status=1;
	optind=0;
	while((option=getopt_long(argc,argv,"acfFT:ilm::no:O:rt:vwN:L:U:BMRhV",
		long_options,NULL))!=-1)switch(option){
		case'a':all=true;break;
		case'c':case'i':case'n':break;
		case'f':dry_run=true;break;
		case'F':fork_mounts=true;break;
		case'T':fstab_path=optarg;break;
		case'O':test_options=optarg;break;
		case'l':show_labels=true;break;
		case'm':
			make_directory=true;
			if(optarg){
				free(mkdir_mode);
				if(!(mkdir_mode=strdup(optarg))){perror_msg(NULL);goto done;}
			}
			break;
		case'o':
			if(append_mount_data(&command_options,optarg)<0){perror_msg(NULL);goto done;}
			break;
		case'r':if(append_mount_data(&command_options,"ro")<0){perror_msg(NULL);goto done;}break;
		case't':type=optarg;break;
		case'v':verbose=true;break;
		case'w':if(append_mount_data(&command_options,"rw")<0){perror_msg(NULL);goto done;}break;
		case OPT_SOURCE:source=optarg;source_option=true;break;
		case OPT_TARGET:target=optarg;target_option=true;break;
		case OPT_TARGET_PREFIX:target_prefix=optarg;break;
		case OPT_ONLYONCE:onlyonce=true;break;
		case'B':if(append_mount_data(&command_options,"bind")<0){perror_msg(NULL);goto done;}break;
		case'R':if(append_mount_data(&command_options,"rbind")<0){perror_msg(NULL);goto done;}break;
		case'L':case'U':case'N':case'M':
		case OPT_MAP_GROUPS:case OPT_MAP_USERS:case OPT_OPTIONS_MODE:
		case OPT_OPTIONS_SOURCE:case OPT_OPTIONS_SOURCE_FORCE:
		case OPT_MAKE_SHARED:case OPT_MAKE_SLAVE:case OPT_MAKE_PRIVATE:
		case OPT_MAKE_UNBINDABLE:case OPT_MAKE_RSHARED:case OPT_MAKE_RSLAVE:
		case OPT_MAKE_RPRIVATE:case OPT_MAKE_RUNBINDABLE:
			unsupported_operation=true;break;
		case'h':status=toolbox_print_help("mount")<0?1:0;goto done;
		case'V':status=toolbox_print_version("mount")<0?1:0;goto done;
		default:goto done;
	}
	if(unsupported_operation){status=unsupported("requested mount operation");goto done;}
	if(show_labels){status=unsupported("filesystem labels");goto done;}
	while(optind<argc){
		if(!source)source=argv[optind++];
		else if(!target)target=argv[optind++];
		else{error_msg("too many arguments");goto done;}
	}
	if(all){
		fstab_entry*entries=NULL;
		pid_t*pids=NULL;
		size_t count=0,launched=0;
		status=0;
		if(source||target){error_msg("-a may not be used with an operand");status=1;goto done;}
		if(read_fstab(fstab_path,&entries,&count)<0){perror_msg(fstab_path);status=1;goto done;}
		if(fork_mounts&&count&&!(pids=calloc(count,sizeof(*pids)))){
			perror_msg(NULL);free_fstab(entries,count);status=1;goto done;
		}
		for(size_t i=0;i<count;i++){
			const char*entry_type=entries[i].type;
			if(option_list_has(entries[i].options,"noauto"))continue;
			if(!strcmp(entry_type,"swap"))continue;
			if(!strcmp(entry_type,"auto")&&!option_list_has(entries[i].options,"bind")&&
			   !option_list_has(entries[i].options,"rbind")){
				entry_type=probe_filesystem_type(entries[i].source);
				if(!entry_type){
					if(!option_list_has(entries[i].options,"nofail")){
						perror_msg(entries[i].source);status=1;
					}
					continue;
				}
			}
			if(type&&!type_list_selected(type,entry_type))continue;
			if(!fstab_test_options(entries[i].options,test_options))continue;
			if(fork_mounts){
				pid_t pid=fork();
				if(pid<0){perror_msg("fork");status=1;continue;}
				if(pid==0){
					int child_status=perform_mount(
						entries[i].source,entries[i].target,entry_type,
						entries[i].options,command_options,target_prefix,
						make_directory,mkdir_mode,true,dry_run,verbose
					);
					exit(child_status&&
						!option_list_has(entries[i].options,"nofail")?1:0);
				}
				pids[launched++]=pid;
			}else if(perform_mount(entries[i].source,entries[i].target,entry_type,
			   entries[i].options,command_options,target_prefix,make_directory,
			   mkdir_mode,true,dry_run,verbose)!=0&&
			   !option_list_has(entries[i].options,"nofail"))status=1;
		}
		for(size_t i=0;i<launched;i++){
			int child_status=0;
			if(waitpid(pids[i],&child_status,0)!=pids[i]||
			   !WIFEXITED(child_status)||WEXITSTATUS(child_status)!=0)status=1;
		}
		free(pids);
		free_fstab(entries,count);
		goto done;
	}
	if(!source&&!target){status=list_mounts(NULL,NULL,type);goto done;}
	if(!source||!target){
		fstab_entry*entries=NULL;
		size_t count=0;
		const char*operand=source?:target;
		if((source_option&&source&&!target)||(target_option&&target&&!source)){
			status=list_mounts(source,target,type);goto done;
		}
		if(read_fstab(fstab_path,&entries,&count)<0){perror_msg(fstab_path);goto done;}
		for(size_t i=0;i<count;i++)if(!strcmp(operand,entries[i].source)||
		   !strcmp(operand,entries[i].target)){
			status=perform_mount(entries[i].source,entries[i].target,
				type?:entries[i].type,entries[i].options,command_options,
				target_prefix,make_directory,mkdir_mode,onlyonce,dry_run,verbose);
			free_fstab(entries,count);
			goto done;
		}
		free_fstab(entries,count);
		errno=ENOENT;perror_msg(operand);goto done;
	}
	status=perform_mount(source,target,type,NULL,command_options,target_prefix,
		make_directory,mkdir_mode,onlyonce,dry_run,verbose);
done:
	free(command_options);
	free(mkdir_mode);
	return status;
}

static int add_unmount_target(char***targets,size_t*count,const char*target){
	char**next;
	for(size_t i=0;i<*count;i++)if(!strcmp((*targets)[i],target))return 0;
	if(*count==SIZE_MAX/sizeof(**targets)){errno=EOVERFLOW;return -1;}
	if(!(next=realloc(*targets,(*count+1)*sizeof(**targets))))return -1;
	*targets=next;
	if(!(next[*count]=strdup(target)))return -1;
	(*count)++;
	return 0;
}

static void free_unmount_targets(char**targets,size_t count){
	for(size_t i=0;i<count;i++)free(targets[i]);
	free(targets);
}

static const char*resolved_operand(const char*operand,bool canonicalize,char**allocated){
	size_t length;
	*allocated=NULL;
	if(!canonicalize)return operand;
	if(canonicalize_existing_path(operand,allocated,&length)<0)return operand;
	return *allocated;
}

static bool umount_all_default_excluded(const char*type){
	static const char*const excluded[]={
		"devfs","devpts","nfsd","proc","rpc_pipefs","sysfs",
	};
	for(size_t i=0;i<ARRAY_SIZE(excluded);i++)
		if(!strcmp(type,excluded[i]))return true;
	return false;
}

int umount_main(int argc,char**argv){
	static const struct option long_options[]={
		{"all",no_argument,NULL,'a'},{"all-targets",no_argument,NULL,'A'},
		{"no-canonicalize",no_argument,NULL,'c'},{"detach-loop",no_argument,NULL,'d'},
		{"fake",no_argument,NULL,OPT_FAKE},{"force",no_argument,NULL,'f'},
		{"internal-only",no_argument,NULL,'i'},{"no-mtab",no_argument,NULL,'n'},
		{"lazy",no_argument,NULL,'l'},{"test-opts",required_argument,NULL,'O'},
		{"recursive",no_argument,NULL,'R'},{"read-only",no_argument,NULL,'r'},
		{"types",required_argument,NULL,'t'},{"verbose",no_argument,NULL,'v'},
		{"quiet",no_argument,NULL,'q'},{"namespace",required_argument,NULL,'N'},
		{"help",no_argument,NULL,'h'},{"version",no_argument,NULL,'V'},
		{NULL,0,NULL,0},
	};
	struct toolbox_mount_info*entries=NULL;
	char**targets=NULL;
	size_t entry_count=0,target_count=0;
	const char*types=NULL,*test_options=NULL;
	bool all=false,all_targets=false,canonicalize=true,dry_run=false;
	bool recursive=false,quiet=false,verbose=false,unsupported_option=false;
	int flags=0,option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"aAcdfilnO:Rrt:vqN:hV",long_options,NULL))!=-1)
		switch(option){
			case'a':all=true;break;
			case'A':all_targets=true;break;
			case'c':canonicalize=false;break;
			case'f':flags|=MNT_FORCE;break;
			case'i':case'n':break;
			case'l':flags|=MNT_DETACH;break;
			case'R':recursive=true;break;
			case't':types=optarg;break;
			case'v':verbose=true;break;
			case'q':quiet=true;break;
			case OPT_FAKE:dry_run=true;break;
			case'O':test_options=optarg;break;
			case'd':case'r':case'N':unsupported_option=true;break;
			case'h':return toolbox_print_help("umount")<0?1:0;
			case'V':return toolbox_print_version("umount")<0?1:0;
			default:return 1;
		}
	if(unsupported_option)return unsupported("requested unmount operation");
	if(all_targets&&all){error_msg("options --all and --all-targets are mutually exclusive");return 1;}
	if(!all&&optind==argc){error_msg("missing operand");return 1;}
	if(mount_table_snapshot(&entries,&entry_count)<0){perror_msg(NULL);return 1;}
	if(all){
		for(size_t i=0;i<entry_count;i++){
			if(!strcmp(entries[i].target,"/"))continue;
			if(!types&&umount_all_default_excluded(entries[i].filesystemtype))continue;
			if(types&&!type_list_selected(types,entries[i].filesystemtype))continue;
			if(!mount_test_options(&entries[i],test_options))continue;
			if(add_unmount_target(&targets,&target_count,entries[i].target)<0)goto memory_error;
		}
	}else for(;optind<argc;optind++){
		char*allocated=NULL;
		const char*operand=resolved_operand(argv[optind],canonicalize,&allocated);
		bool matched=false;
		for(size_t i=0;i<entry_count;i++){
			bool target_match=!strcmp(entries[i].target,operand);
			bool source_match=!strcmp(entries[i].source,operand)||!strcmp(entries[i].source,argv[optind]);
				if(types&&!type_list_selected(types,entries[i].filesystemtype))continue;
				if(!mount_test_options(&entries[i],test_options))continue;
			if(recursive&&mount_path_contains(operand,entries[i].target))target_match=true;
			if((target_match||source_match)&&(!all_targets||source_match)){
				if(add_unmount_target(&targets,&target_count,entries[i].target)<0){
					free(allocated);goto memory_error;
				}
				matched=true;
				if(!recursive&&!all_targets)break;
			}
		}
		if(!matched){
			if(!quiet){errno=EINVAL;perror_msg(argv[optind]);}
			status=1;
		}
		free(allocated);
	}
	/* Always process children first; this also makes -a deterministic. */
	for(size_t done=0;done<target_count;done++){
		size_t best=done;
		for(size_t i=done+1;i<target_count;i++)
			if(strlen(targets[i])>strlen(targets[best]))best=i;
		if(best!=done){char*swap=targets[done];targets[done]=targets[best];targets[best]=swap;}
		if(!dry_run&&umount2(targets[done],flags)<0){
			if(!quiet)perror_msg(targets[done]);
			status=1;
			continue;
		}
		if(verbose&&printf("umount: %s unmounted\n",targets[done])<0){
			perror_msg("standard output");status=1;break;
		}
	}
	free(entries);
	free_unmount_targets(targets,target_count);
	return status;
memory_error:
	perror_msg(NULL);
	free(entries);
	free_unmount_targets(targets,target_count);
	return 1;
}

static int lexical_absolute(const char*path,char**result){
	char*work=NULL,*output=NULL,*save=NULL,*component;
	size_t capacity=4096,used=1;
	if(!(output=malloc(capacity))||!(work=malloc(capacity))){free(output);free(work);return -1;}
	if(path[0]=='/')strlcpy(work,path,capacity);
	else{
		if(!getcwd(work,capacity)){free(output);free(work);return -1;}
		if(strlen(work)+strlen(path)+2>capacity){free(output);free(work);errno=ENAMETOOLONG;return -1;}
		if(strcmp(work,"/"))strlcat(work,"/",capacity);
		strlcat(work,path,capacity);
	}
	output[0]='/',output[1]=0;
	for(component=strtok_r(work,"/",&save);component;
	    component=strtok_r(NULL,"/",&save)){
		if(!strcmp(component,"."))continue;
		if(!strcmp(component,"..")){
			while(used>1&&output[used-1]=='/')output[--used]=0;
			while(used>1&&output[used-1]!='/')output[--used]=0;
			while(used>1&&output[used-1]=='/')output[--used]=0;
			continue;
		}
		if(used>1)output[used++]='/';
		if(used+strlen(component)>=capacity){free(output);free(work);errno=ENAMETOOLONG;return -1;}
		strcpy(output+used,component);used+=strlen(component);
	}
	free(work);
	*result=output;
	return 0;
}

int mountpoint_main(int argc,char**argv){
	static const struct option long_options[]={
		{"quiet",no_argument,NULL,'q'},{"nofollow",no_argument,NULL,OPT_NOFOLLOW},
		{"fs-devno",no_argument,NULL,'d'},{"devno",no_argument,NULL,'x'},
		{"help",no_argument,NULL,'h'},{"version",no_argument,NULL,'V'},
		{NULL,0,NULL,0},
	};
	struct toolbox_mount_info*entries=NULL;
	struct stat st,parent;
	char*resolved=NULL,*parent_path=NULL;
	size_t count=0,length;
	bool quiet=false,nofollow=false,fs_devno=false,devno=false,mounted=false;
	int option;
	optind=0;
	while((option=getopt_long(argc,argv,"qdxhV",long_options,NULL))!=-1)switch(option){
		case'q':quiet=true;break;
		case OPT_NOFOLLOW:nofollow=true;break;
		case'd':fs_devno=true,devno=false;break;
		case'x':devno=true,fs_devno=false;break;
		case'h':return toolbox_print_help("mountpoint")<0?1:0;
		case'V':return toolbox_print_version("mountpoint")<0?1:0;
		default:return 1;
	}
	if(argc-optind!=1){error_msg(argc==optind?"missing operand":"too many arguments");return 1;}
	if((nofollow?lstat(argv[optind],&st):stat(argv[optind],&st))<0){
		if(!quiet)perror_msg(argv[optind]);
		return 1;
	}
	if(devno){
		if(!S_ISBLK(st.st_mode)){
			if(!quiet)error_msg("%s: not a block device",argv[optind]);
			return 32;
		}
		if(printf("%u:%u\n",major(st.st_rdev),minor(st.st_rdev))<0){
			perror_msg("standard output");return 1;
		}
		return 0;
	}
	if(fs_devno){
		if(printf("%u:%u\n",major(st.st_dev),minor(st.st_dev))<0){
			perror_msg("standard output");return 1;
		}
		return 0;
	}
	if(nofollow){
		if(lexical_absolute(argv[optind],&resolved)<0){if(!quiet)perror_msg(argv[optind]);return 1;}
	}else if(canonicalize_existing_path(argv[optind],&resolved,&length)<0){
		if(!quiet)perror_msg(argv[optind]);
		return 1;
	}
	if(mount_table_snapshot(&entries,&count)==0){
		for(size_t i=0;i<count;i++)if(!strcmp(entries[i].target,resolved)){
			mounted=true;break;
		}
	}else{
		/* Portable fallback for kernels without a readable mount table. */
		if(asprintf(&parent_path,"%s/..",resolved)>=0&&stat(parent_path,&parent)==0)
			mounted=st.st_dev!=parent.st_dev||
				(st.st_dev==parent.st_dev&&st.st_ino==parent.st_ino);
	}
	free(entries);free(parent_path);free(resolved);
	if(!quiet&&printf("%s is %sa mountpoint\n",argv[optind],mounted?"":"not ")<0){
		perror_msg("standard output");return 1;
	}
	return mounted?0:32;
}
