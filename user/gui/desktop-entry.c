/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/desktop-entry.h>
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<aux/efi.h>
#include<aux/permissions.h>
#include<pkgd/builtin.h>
#include<sys/capability.h>
#include<sys/stat.h>
#include<unistd.h>

static bool desktop_space(char c){return c==' '||c=='\t';}

static bool utf8_valid(const char*text,size_t length){
	for(size_t at=0;at<length;){
		unsigned char c=(unsigned char)text[at++];
		uint32_t code;
		size_t need;
		if(!c)return false;
		if(c<0x80)continue;
		if(c>=0xc2&&c<=0xdf)code=c&0x1fU,need=1;
		else if(c>=0xe0&&c<=0xef)code=c&0x0fU,need=2;
		else if(c>=0xf0&&c<=0xf4)code=c&0x07U,need=3;
		else return false;
		if(at+need>length)return false;
		for(size_t i=0;i<need;i++){
			unsigned char next=(unsigned char)text[at++];
			if((next&0xc0U)!=0x80U)return false;
			code=(code<<6)|(next&0x3fU);
		}
		if((need==2&&code<0x800U)||(need==3&&code<0x10000U)||
		   (code>=0xd800U&&code<=0xdfffU)||code>0x10ffffU)return false;
	}
	return true;
}

static bool locale_valid(const char*text){
	size_t length=strlen(text);
	if(!length||length>=GUI_DESKTOP_ENTRY_LOCALE_MAX)return false;
	for(size_t i=0;i<length;i++){
		char c=text[i];
		if(isalnum((unsigned char)c)||c=='_'||c=='-'||c=='@'||c=='.')continue;
		return false;
	}
	return true;
}

static bool id_valid(const char*text){
	size_t length=strlen(text);
	if(!length||length>=GUI_DESKTOP_ENTRY_ID_MAX)return false;
	if(!((text[0]>='a'&&text[0]<='z')||(text[0]>='A'&&text[0]<='Z')||
	   (text[0]>='0'&&text[0]<='9')))return false;
	for(size_t i=1;i<length;i++){
		char c=text[i];
		if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||
		   c=='.'||c=='_'||c=='-')continue;
		return false;
	}
	return true;
}

static int copy_text(char*out,size_t size,const char*value,size_t length){
	if(!length||length>=size||!utf8_valid(value,length)){errno=EINVAL;return -1;}
	memcpy(out,value,length);out[length]=0;return 0;
}

static int unescape_name(char*out,size_t size,const char*value,size_t length){
	size_t used=0;
	for(size_t at=0;at<length;at++){
		char c=value[at];
		if(c=='\\'&&at+1U<length){
			c=value[++at];
			if(c=='s')c=' ';
			else if(c=='n')c='\n';
			else if(c=='t')c='\t';
			else if(c=='r')c='\r';
			else if(c!='\\'){errno=EINVAL;return -1;}
		}
		if(used+1U>=size){errno=E2BIG;return -1;}
		out[used++]=c;
	}
	out[used]=0;
	if(!used||!utf8_valid(out,used)){errno=EINVAL;return -1;}
	return 0;
}

static char locale_fold(char c){return (char)tolower((unsigned char)(c=='-'?'_':c));}

static bool locale_equal(const char*left,const char*right){
	while(*left&&*right){
		if(locale_fold(*left++)!=locale_fold(*right++))return false;
	}
	return !*left&&!*right;
}

static int add_name(gui_desktop_entry*entry,const char*locale,const char*value,size_t length){
	gui_desktop_entry_name*item;
	if(!locale_valid(locale)){errno=EINVAL;return -1;}
	for(size_t i=0;i<entry->localized_count;i++)
		if(locale_equal(entry->localized[i].locale,locale)){errno=EEXIST;return -1;}
	if(entry->localized_count>=GUI_DESKTOP_ENTRY_NAMES_MAX){errno=E2BIG;return -1;}
	item=&entry->localized[entry->localized_count];
	strcpy(item->locale,locale);
	if(unescape_name(item->name,sizeof(item->name),value,length)<0)return -1;
	entry->localized_count++;return 0;
}

/* Only capabilities an app may be given by name; anything else is rejected. */
static const struct{const char*name;unsigned bit;}desktop_capabilities[]={
	{"net_admin",CAP_NET_ADMIN},
	{"ipc_owner",CAP_IPC_OWNER},
	{"dac_read_search",CAP_DAC_READ_SEARCH},
	{"sys_admin",CAP_SYS_ADMIN},
	{"syslog",CAP_SYSLOG},
	{"sys_boot",CAP_SYS_BOOT},
};

static int add_capabilities(gui_desktop_entry*entry,const char*value,size_t length){
	size_t at=0;
	while(at<length){
		size_t end=at;
		size_t index;
		while(end<length&&value[end]!=';')
			end++;
		for(index=0;end>at&&index<sizeof(desktop_capabilities)/sizeof(desktop_capabilities[0]);index++)
			if(strlen(desktop_capabilities[index].name)==end-at&&
			   !memcmp(desktop_capabilities[index].name,value+at,end-at))
				break;
		if(end>at){
			if(index==sizeof(desktop_capabilities)/sizeof(desktop_capabilities[0])){
				errno=EINVAL;
				return -1;
			}
			entry->capabilities|=UINT64_C(1)<<desktop_capabilities[index].bit;
		}
		at=end+(end<length);
	}
	return 0;
}

static const struct{const char*name;uint32_t gid;}desktop_groups[]={
	{"boot",AUX_EFI_BOOT_GID},
	{"dvfs",AUX_DVFS_GID},
	{"backlight",AUX_BACKLIGHT_GID},
	{"acpi",AUX_ACPI_GID},
	{"mount",AUX_MOUNT_GID},
	{"input-control",AUX_INPUT_GID},
	{"settings",AUX_SETTINGS_GID},
	{"syslog",AUX_SYSLOG_GID},
	{"syslog-control",AUX_SYSLOG_CONTROL_GID},
	{"efi-exec",AUX_EFI_EXEC_GID},
	{"config-read",AUX_CONFIG_READ_GID},
	{"bus-control",AUX_BUS_CONTROL_GID},
	{"clipboard-config",AUX_CLIPBOARD_CONFIG_GID},
	{"log-viewer-config",AUX_LOG_VIEWER_CONFIG_GID},
	{"terminal-config",AUX_TERMINAL_CONFIG_GID},
	{"kexec",AUX_KEXEC_GID},
	{"haptics",AUX_HAPTICS_GID},
	{"bluetooth",PKGD_BLUETOOTH_GID},
	{"audio_capture",AUX_AUDIO_CAPTURE_GID},
};

_Static_assert(sizeof(desktop_groups)/sizeof(desktop_groups[0])<=GUI_DESKTOP_ENTRY_GROUPS_MAX,
	"every grantable group has a bit");

static int add_groups(gui_desktop_entry*entry,const char*value,size_t length){
	size_t at=0;
	while(at<length){
		size_t end=at;
		size_t index;
		while(end<length&&value[end]!=';')
			end++;
		for(index=0;end>at&&index<sizeof(desktop_groups)/sizeof(desktop_groups[0]);index++)
			if(strlen(desktop_groups[index].name)==end-at&&
			   !memcmp(desktop_groups[index].name,value+at,end-at))
				break;
		if(end>at){
			if(index==sizeof(desktop_groups)/sizeof(desktop_groups[0])){
				errno=EINVAL;
				return -1;
			}
			entry->groups|=UINT32_C(1)<<index;
		}
		at=end+(end<length);
	}
	return 0;
}

size_t gui_desktop_entry_group_ids(uint32_t groups,uint32_t*ids,size_t capacity){
	size_t count=0;
	for(size_t index=0;index<sizeof(desktop_groups)/sizeof(desktop_groups[0]);index++)
		if(groups>>index&1U){
			if(ids&&count<capacity)ids[count]=desktop_groups[index].gid;
			count++;
		}
	return count;
}

static int add_mime(gui_desktop_entry*entry,const char*value,size_t length){
	size_t at=0;
	while(at<length){
		size_t end=at;
		while(end<length&&value[end]!=';')end++;
		if(end>at){
			if(end-at>=sizeof(entry->mime_types[0])||
			   entry->mime_type_count>=GUI_DESKTOP_ENTRY_MIME_MAX){errno=E2BIG;return -1;}
			for(size_t i=at;i<end;i++){
				char c=value[i];
				if(isalnum((unsigned char)c)||c=='/'||c=='+'||c=='.'||c=='-')continue;
				errno=EINVAL;return -1;
			}
			for(size_t i=0;i<entry->mime_type_count;i++)
				if(strlen(entry->mime_types[i])==end-at&&
				   !memcmp(entry->mime_types[i],value+at,end-at)){errno=EEXIST;return -1;}
			memcpy(entry->mime_types[entry->mime_type_count],value+at,end-at);
			entry->mime_types[entry->mime_type_count][end-at]=0;
			entry->mime_type_count++;
		}
		at=end+(end<length);
	}
	return 0;
}

static int exec_program(gui_desktop_entry*entry){
	const char*at=entry->exec;
	bool quoted=false;
	size_t used=0;
	while(desktop_space(*at))at++;
	if(*at=='"'){quoted=true;at++;}
	while(*at){
		char c=*at++;
		if(quoted&&c=='"')break;
		if(!quoted&&desktop_space(c))break;
		if(c=='\\'&&*at)c=*at++;
		if(used+1U>=sizeof(entry->program)){errno=E2BIG;return -1;}
		entry->program[used++]=c;
	}
	entry->program[used]=0;
	if((quoted&&*at&&*at!='"')||!used||entry->program[0]!='/'){errno=EINVAL;return -1;}
	return 0;
}

static int exec_validate(const char*text){
	for(size_t i=0;text[i];i++)if(text[i]=='%'){
		char code=text[++i];
		if(!code||!strchr("fFuUdDnNickvm%",code)){errno=EINVAL;return -1;}
	}
	return 0;
}

int gui_desktop_entry_parse(
	gui_desktop_entry*entry,const char*data,size_t length,const char*id
){
	bool in_entry=false,seen_entry=false,seen_type=false,seen_exec=false;
	bool seen_icon=false,seen_mime=false,hidden=false;
	if(!entry||(!data&&length)||!id||!id_valid(id)){errno=EINVAL;return -1;}
	if(!utf8_valid(data,length)){errno=EINVAL;return -1;}
	memset(entry,0,sizeof(*entry));strcpy(entry->id,id);
	for(size_t at=0;at<length;){
		const char*line=data+at;
		const char*end=memchr(line,'\n',length-at);
		size_t line_length=end?(size_t)(end-line):length-at;
		const char*equal;
		at+=line_length+(end!=NULL);
		if(line_length&&line[line_length-1]=='\r')line_length--;
		while(line_length&&desktop_space(*line))line++,line_length--;
		if(!line_length||line[0]=='#')continue;
		if(line[0]=='['){
			if(line_length<3U||line[line_length-1]!=']'){errno=EINVAL;return -1;}
			in_entry=line_length==15U&&!memcmp(line,"[Desktop Entry]",15U);
			if(in_entry){
				if(seen_entry){errno=EEXIST;return -1;}
				seen_entry=true;
			}
			continue;
		}
		if(!in_entry||!(equal=memchr(line,'=',line_length)))continue;
		const char*key=line,*value=equal+1;
		size_t key_length=(size_t)(equal-line),value_length=line_length-key_length-1U;
		while(key_length&&desktop_space(key[key_length-1]))key_length--;
		while(value_length&&desktop_space(*value))value++,value_length--;
		while(value_length&&desktop_space(value[value_length-1]))value_length--;
		if(!key_length||!value_length)continue;
		if(key_length==4U&&!memcmp(key,"Type",4U)){
			if(seen_type){errno=EEXIST;return -1;}
			if(value_length!=11U||memcmp(value,"Application",11U)){errno=EINVAL;return -1;}
			seen_type=true;
		}else if(key_length==4U&&!memcmp(key,"Exec",4U)){
			if(seen_exec||copy_text(entry->exec,sizeof(entry->exec),value,value_length)<0||
			   exec_validate(entry->exec)<0||exec_program(entry)<0)return -1;
			seen_exec=true;
		}else if(key_length==4U&&!memcmp(key,"Name",4U)){
			if(entry->name[0]||unescape_name(entry->name,sizeof(entry->name),value,value_length)<0)return -1;
		}else if(key_length>6U&&!memcmp(key,"Name[",5U)&&key[key_length-1]==']'){
			char locale[GUI_DESKTOP_ENTRY_LOCALE_MAX];
			size_t locale_length=key_length-6U;
			if(locale_length>=sizeof(locale)){errno=E2BIG;return -1;}
			memcpy(locale,key+5,locale_length);locale[locale_length]=0;
			if(add_name(entry,locale,value,value_length)<0)return -1;
		}else if(key_length==4U&&!memcmp(key,"Icon",4U)){
			if(seen_icon||copy_text(entry->icon,sizeof(entry->icon),value,value_length)<0)return -1;
			seen_icon=true;
		}else if(key_length==8U&&!memcmp(key,"MimeType",8U)){
			if(seen_mime||add_mime(entry,value,value_length)<0)return -1;
			seen_mime=true;
		}else if(key_length==26U&&!memcmp(key,"X-AuxiliaryOS-Capabilities",26U)){
			if(entry->capabilities||add_capabilities(entry,value,value_length)<0)
				return -1;
		}else if(key_length==20U&&!memcmp(key,"X-AuxiliaryOS-Groups",20U)){
			if(entry->groups||add_groups(entry,value,value_length)<0)
				return -1;
		}else if(key_length==22U&&!memcmp(key,"X-AuxiliaryOS-Identity",22U)){
			if(entry->session_identity){errno=EEXIST;return -1;}
			if(value_length!=7U||memcmp(value,"session",7U)){errno=EINVAL;return -1;}
			entry->session_identity=true;
		}else if((key_length==6U&&!memcmp(key,"Hidden",6U))||
			(key_length==9U&&!memcmp(key,"NoDisplay",9U))){
			if(value_length==4U&&!memcmp(value,"true",4U))hidden=true;
			else if(value_length!=5U||memcmp(value,"false",5U)){errno=EINVAL;return -1;}
		}
	}
	if(!seen_entry||!seen_type||!seen_exec){errno=EINVAL;return -1;}
	if(hidden){errno=ENOMSG;return -1;}
	return 0;
}

static int read_entry(const char*path,char*buffer,size_t capacity,size_t*length){
	struct stat st;
	size_t used=0;
	int fd=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
	if(fd<0)return -1;
	if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)||(uint64_t)st.st_size>=capacity){
		close(fd);errno=EINVAL;return -1;
	}
	while(used<capacity){
		ssize_t got=read(fd,buffer+used,capacity-used);
		if(got<0&&errno==EINTR)continue;
		if(got<0){int saved=errno;close(fd);errno=saved;return -1;}
		if(!got)break;
		used+=(size_t)got;
	}
	if(used>=capacity){close(fd);errno=E2BIG;return -1;}
	if(close(fd)<0)return -1;
	*length=used;return 0;
}

int gui_desktop_entry_id_from_path(char*id,size_t size,const char*path){
	const char*base=path?strrchr(path,'/'):NULL;
	size_t length;
	base=base?base+1:path;
	if(!base){errno=EINVAL;return -1;}
	length=strlen(base);
	if(length<=8U||strcmp(base+length-8U,".desktop")){errno=ENOENT;return -1;}
	length-=8U;
	if(length>=size||length>=GUI_DESKTOP_ENTRY_ID_MAX){errno=ENAMETOOLONG;return -1;}
	memcpy(id,base,length);id[length]=0;
	if(!id_valid(id)){errno=EINVAL;return -1;}
	return 0;
}

int gui_desktop_entry_load(gui_desktop_entry*entry,const char*path){
	char id[GUI_DESKTOP_ENTRY_ID_MAX],*buffer;
	size_t length;
	int result;
	if(!entry||!path||gui_desktop_entry_id_from_path(id,sizeof(id),path)<0)return -1;
	if(!(buffer=malloc(GUI_DESKTOP_ENTRY_FILE_MAX)))return -1;
	if(read_entry(path,buffer,GUI_DESKTOP_ENTRY_FILE_MAX,&length)<0){
		int saved=errno;free(buffer);errno=saved;return -1;
	}
	result=gui_desktop_entry_parse(entry,buffer,length,id);
	free(buffer);return result;
}

static bool locale_match(const char*entry,const char*locale){
	return locale_equal(entry,locale);
}

const char*gui_desktop_entry_name_list(
	const char*default_name,const gui_desktop_entry_name*names,size_t count,
	const char*locale
){
	char base[GUI_DESKTOP_ENTRY_LOCALE_MAX],modifier[GUI_DESKTOP_ENTRY_LOCALE_MAX];
	char candidates[4][GUI_DESKTOP_ENTRY_LOCALE_MAX];
	char*at,*country;
	size_t candidate_count=0,used=0;
	if(!locale||!*locale||!strcmp(locale,"C")||!strcmp(locale,"POSIX"))
		return default_name&&default_name[0]?default_name:NULL;
	modifier[0]=0;
	if((at=strchr(locale,'@'))){
		if(strlen(at+1)>=sizeof(modifier))return default_name&&default_name[0]?default_name:NULL;
		strcpy(modifier,at+1);
	}
	for(;*locale&&*locale!='@'&&used+1U<sizeof(base);locale++)
		if(*locale!='.')base[used++]=*locale;
		else while(locale[1]&&locale[1]!='@')locale++;
	base[used]=0;
	if(!used)return default_name&&default_name[0]?default_name:NULL;
	country=strchr(base,'_');
	if(modifier[0]){
		if(strlen(base)+strlen(modifier)+2U>sizeof(candidates[0]))return default_name&&default_name[0]?default_name:NULL;
		snprintf(candidates[candidate_count++],sizeof(candidates[0]),"%s@%s",base,modifier);
	}
	if(strlen(base)>=sizeof(candidates[0]))return default_name&&default_name[0]?default_name:NULL;
	strcpy(candidates[candidate_count++],base);
	if(country&&modifier[0]){
		*country=0;
		snprintf(candidates[candidate_count++],sizeof(candidates[0]),"%s@%s",base,modifier);
	}
	if(country)*country=0;
	strcpy(candidates[candidate_count++],base);
	for(size_t candidate=0;candidate<candidate_count;candidate++)
		for(size_t i=0;i<count;i++)
			if(locale_match(names[i].locale,candidates[candidate]))return names[i].name;
	return default_name&&default_name[0]?default_name:NULL;
}

const char*gui_desktop_entry_resolve_name(
	const gui_desktop_entry*entry,const char*locale
){
	if(!entry)return NULL;
	return gui_desktop_entry_name_list(entry->name,entry->localized,
		entry->localized_count,locale);
}
