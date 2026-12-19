/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"bootmenu-private.h"
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>
#include<unistd.h>

/* Room for a large DOS stub ahead of the PE headers and section table. */
#define BOOTMENU_PE_HEADERS 65536U
#define BOOTMENU_OSREL_LIMIT 16384U

typedef struct bootmenu_bls_scan{
	const bootmenu_volume*volume;
	bootmenu_list*list;
	char directory[AUX_EFI_PATH_MAX];
}bootmenu_bls_scan;

int bootmenu_bls_entry_id(char*out,size_t size,const char*device,const char*kind,
	const char*name,size_t suffix){
	size_t length;
	if(!out||!size||!device||!kind||!name||(length=strlen(name))<suffix){errno=EINVAL;return -1;}
	length-=suffix;
	if(snprintf(out,size,"%s:%s:%.*s",device,kind,(int)length,name)>=(int)size){
		errno=ENAMETOOLONG;
		return -1;
	}
	return 0;
}

static void bootmenu_copy_range(char*out,size_t size,const char*text,size_t length){
	if(!size)return;
	if(length>=size)length=size-1U;
	memcpy(out,text,length);
	out[length]=0;
}

static bool bootmenu_key_is(const char*key,size_t length,const char*name){
	return strlen(name)==length&&!memcmp(key,name,length);
}

static int bootmenu_bls_append(char*out,size_t size,const char*value){
	size_t used=strlen(out),length=strlen(value);
	if(!length)return 0;
	if(used+(used?1U:0U)+length>=size){errno=E2BIG;return -1;}
	if(used)out[used++]=' ';
	memcpy(out+used,value,length+1U);
	return 0;
}

/* One "key value" per line; # starts a comment, unknown keys are ignored. */
int bootmenu_bls_parse_conf(const char*text,size_t length,bootmenu_bls_conf*conf){
	const char*end;
	if(!text||!conf){errno=EINVAL;return -1;}
	memset(conf,0,sizeof(*conf));
	end=text+length;
	if(length>=3U&&!memcmp(text,"\xef\xbb\xbf",3))text+=3;
	while(text<end){
		const char*line_end=memchr(text,'\n',(size_t)(end-text));
		const char*key,*value,*value_end;
		size_t key_length;
		char buffer[1024];
		if(!line_end)line_end=end;
		key=text,text=line_end<end?line_end+1:end;
		while(key<line_end&&isspace((unsigned char)*key))key++;
		if(key==line_end||*key=='#')continue;
		for(value=key;value<line_end&&!isspace((unsigned char)*value);value++);
		key_length=(size_t)(value-key);
		while(value<line_end&&isspace((unsigned char)*value))value++;
		for(value_end=line_end;value_end>value&&isspace((unsigned char)value_end[-1]);value_end--);
		bootmenu_copy_range(buffer,sizeof(buffer),value,(size_t)(value_end-value));
		if(bootmenu_key_is(key,key_length,"title"))
			strlcpy(conf->title,buffer,sizeof(conf->title));
		else if(bootmenu_key_is(key,key_length,"version"))
			strlcpy(conf->version,buffer,sizeof(conf->version));
		else if(bootmenu_key_is(key,key_length,"machine-id"))
			strlcpy(conf->machine_id,buffer,sizeof(conf->machine_id));
		else if(bootmenu_key_is(key,key_length,"sort-key"))
			strlcpy(conf->sort_key,buffer,sizeof(conf->sort_key));
		else if(bootmenu_key_is(key,key_length,"architecture"))
			strlcpy(conf->architecture,buffer,sizeof(conf->architecture));
		else if(bootmenu_key_is(key,key_length,"linux"))
			strlcpy(conf->linux_path,buffer,sizeof(conf->linux_path));
		else if(bootmenu_key_is(key,key_length,"efi")||bootmenu_key_is(key,key_length,"uki"))
			strlcpy(conf->efi_path,buffer,sizeof(conf->efi_path));
		else if(bootmenu_key_is(key,key_length,"initrd")){
			if(conf->initrd_count>=sizeof(conf->initrd)/sizeof(conf->initrd[0])){errno=E2BIG;return -1;}
			strlcpy(conf->initrd[conf->initrd_count++],buffer,sizeof(conf->initrd[0]));
		}else if(bootmenu_key_is(key,key_length,"options")){
			if(bootmenu_bls_append(conf->options,sizeof(conf->options),buffer)<0)return -1;
		}else if(bootmenu_key_is(key,key_length,"devicetree")||
			bootmenu_key_is(key,key_length,"devicetree-overlay"))conf->devicetree=true;
	}
	return 0;
}

static void bootmenu_os_release_value(const char*value,size_t length,char*out,size_t size){
	size_t used=0;
	char quote=0;
	if(length&&(value[0]=='"'||value[0]=='\'')){
		quote=value[0],value++,length--;
		if(length&&value[length-1U]==quote)length--;
	}
	for(size_t index=0;index<length&&used+1U<size;index++){
		if(quote=='"'&&value[index]=='\\'&&index+1U<length)index++;
		out[used++]=value[index];
	}
	if(size)out[used]=0;
}

int bootmenu_os_release_parse(const char*text,size_t length,bootmenu_os_release*release){
	static const struct{const char*key;size_t offset;size_t size;}fields[]={
		{"PRETTY_NAME",offsetof(bootmenu_os_release,pretty_name),sizeof(((bootmenu_os_release*)0)->pretty_name)},
		{"NAME",offsetof(bootmenu_os_release,name),sizeof(((bootmenu_os_release*)0)->name)},
		{"ID",offsetof(bootmenu_os_release,id),sizeof(((bootmenu_os_release*)0)->id)},
		{"VERSION_ID",offsetof(bootmenu_os_release,version_id),sizeof(((bootmenu_os_release*)0)->version_id)},
		{"IMAGE_ID",offsetof(bootmenu_os_release,image_id),sizeof(((bootmenu_os_release*)0)->image_id)},
		{"IMAGE_VERSION",offsetof(bootmenu_os_release,image_version),sizeof(((bootmenu_os_release*)0)->image_version)},
	};
	const char*end;
	if(!text||!release){errno=EINVAL;return -1;}
	memset(release,0,sizeof(*release));
	end=text+length;
	while(text<end){
		const char*line_end=memchr(text,'\n',(size_t)(end-text));
		const char*line=text,*equal,*value_end;
		if(!line_end)line_end=end;
		text=line_end<end?line_end+1:end;
		while(line<line_end&&isspace((unsigned char)*line))line++;
		if(line==line_end||*line=='#'||!(equal=memchr(line,'=',(size_t)(line_end-line))))continue;
		for(value_end=line_end;value_end>equal+1&&isspace((unsigned char)value_end[-1]);value_end--);
		for(size_t index=0;index<sizeof(fields)/sizeof(fields[0]);index++)
			if(bootmenu_key_is(line,(size_t)(equal-line),fields[index].key))
				bootmenu_os_release_value(
					equal+1,(size_t)(value_end-equal-1),
					(char*)release+fields[index].offset,fields[index].size
				);
	}
	return 0;
}

static uint16_t bootmenu_le16(const uint8_t*bytes){
	return (uint16_t)(bytes[0]|bytes[1]<<8);
}

static uint32_t bootmenu_le32(const uint8_t*bytes){
	return (uint32_t)bytes[0]|(uint32_t)bytes[1]<<8|(uint32_t)bytes[2]<<16|(uint32_t)bytes[3]<<24;
}

int bootmenu_pe_section(
	const uint8_t*headers,size_t size,const char*name,size_t*offset,size_t*length
){
	size_t pe,table,name_length;
	uint16_t sections;
	if(!headers||!name||!offset||!length||(name_length=strlen(name))>8U){errno=EINVAL;return -1;}
	if(size<0x40U||headers[0]!='M'||headers[1]!='Z'){errno=ENOEXEC;return -1;}
	pe=bootmenu_le32(headers+0x3c);
	if(pe>size||size-pe<24U||memcmp(headers+pe,"PE\0\0",4)){errno=ENOEXEC;return -1;}
	sections=bootmenu_le16(headers+pe+6U);
	table=pe+24U+bootmenu_le16(headers+pe+20U);
	for(uint16_t index=0;index<sections;index++){
		const uint8_t*section;
		uint32_t virtual_size,raw_size;
		if(table>size||(size-table)/40U<=index){errno=ENOEXEC;return -1;}
		section=headers+table+(size_t)index*40U;
		if(memcmp(section,name,name_length)||(name_length<8U&&section[name_length]))continue;
		virtual_size=bootmenu_le32(section+8),raw_size=bootmenu_le32(section+16);
		*offset=bootmenu_le32(section+20);
		*length=virtual_size&&virtual_size<raw_size?virtual_size:raw_size;
		return 0;
	}
	errno=ENOENT;
	return -1;
}

static int bootmenu_read_range(const char*path,size_t offset,void*buffer,size_t size,size_t*done){
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	*done=0;
	if(fd<0)return -1;
	if(offset>(size_t)LLONG_MAX||lseek(fd,(off_t)offset,SEEK_SET)<0){
		close(fd);
		return -1;
	}
	while(*done<size){
		ssize_t r=read(fd,(uint8_t*)buffer+*done,size-*done);
		if(r<0){
			if(errno==EINTR)continue;
			close(fd);
			return -1;
		}
		if(!r)break;
		*done+=(size_t)r;
	}
	close(fd);
	return 0;
}

static bool bootmenu_has_suffix(const char*name,const char*suffix){
	size_t length=strlen(name),suffix_length=strlen(suffix);
	return length>suffix_length&&!strcasecmp(name+length-suffix_length,suffix);
}

/* BLS paths are relative to the partition root and written with slashes. */
static int bootmenu_bls_initrd_argument(bootmenu_entry*entry,const char*path){
	char argument[300];
	while(*path=='/'||*path=='\\')path++;
	if(snprintf(argument,sizeof(argument),"initrd=/%s",path)>=(int)sizeof(argument)){
		errno=ENAMETOOLONG;
		return -1;
	}
	return bootmenu_entry_add_argument(entry,argument);
}

/*
 * The distribution's logo, known by its os-release ID or else a word of its
 * title; Tux for any other Linux.
 */
static const char*bootmenu_bls_icon(const char*id,const char*title){
	static const struct{
		const char*word;
		const char*icon;
	}logos[]={
		{"arch","distributor-logo-archlinux"},
		{"ubuntu","distributor-logo-ubuntu"},
		{"debian","distributor-logo-debian"},
		{"fedora","distributor-logo-fedora"},
		{"opensuse","distributor-logo-opensuse"},
		{"alpine","distributor-logo-alpine"},
		{"manjaro","distributor-logo-manjaro"},
		{"linuxmint","distributor-logo-linux-mint"},
		{"mint","distributor-logo-linux-mint"},
		{"nixos","distributor-logo-nixos"},
		{"void","distributor-logo-void"},
		{"android","distributor-logo-android"},
	};
	for(size_t index=0;index<sizeof(logos)/sizeof(*logos);index++){
		size_t length=strlen(logos[index].word);
		if((id&&!strncasecmp(id,logos[index].word,length))||(title&&strcasestr(title,logos[index].word)))
			return logos[index].icon;
	}
	return "linux";
}

static void bootmenu_bls_detail(bootmenu_entry*entry,const bootmenu_volume*volume,const char*file){
	if(entry->version[0])snprintf(
		entry->detail,sizeof(entry->detail),"%s · %s %s",entry->version,volume->device,file
	);
	else snprintf(entry->detail,sizeof(entry->detail),"%s %s",volume->device,file);
}

static int bootmenu_bls_type1_entry(
	bootmenu_bls_scan*scan,const char*name,const bootmenu_bls_conf*conf
){
	bootmenu_entry*entry;
	const char*image;
	if(conf->architecture[0]&&strcasecmp(conf->architecture,BOOTMENU_EFI_ARCH))return 0;
	image=conf->efi_path[0]?conf->efi_path:conf->linux_path;
	if(!image[0])return 0;
	if(!(entry=bootmenu_list_add(scan->list)))return errno==E2BIG?0:-1;
	strlcpy(entry->backend,bootmenu_backend_bls.name,sizeof(entry->backend));
	entry->action=BOOTMENU_ACTION_EFI;
	if(bootmenu_bls_entry_id(entry->id,sizeof(entry->id),scan->volume->device,"bls",name,5U)<0)
		goto drop;
	bootmenu_strip_boot_counter(entry->id,&entry->bad);
	strlcpy(entry->title,conf->title[0]?conf->title:entry->id,sizeof(entry->title));
	strlcpy(entry->version,conf->version,sizeof(entry->version));
	strlcpy(entry->machine_id,conf->machine_id,sizeof(entry->machine_id));
	strlcpy(entry->sort_key,conf->sort_key,sizeof(entry->sort_key));
	strlcpy(entry->icon,bootmenu_bls_icon(conf->sort_key,entry->title),sizeof(entry->icon));
	bootmenu_bls_detail(entry,scan->volume,name);
	if(bootmenu_volume_path(scan->volume,image,entry->path,sizeof(entry->path))<0)goto drop;
	if(!conf->efi_path[0])
		for(size_t index=0;index<conf->initrd_count;index++)
			if(bootmenu_bls_initrd_argument(entry,conf->initrd[index])<0)goto drop;
	if(bootmenu_entry_add_words(entry,conf->options)<0)goto drop;
	return 0;
drop:
	scan->list->count--;
	return 0;
}

static int bootmenu_bls_type1(const char*name,void*opaque){
	bootmenu_bls_scan*scan=opaque;
	bootmenu_bls_conf*conf;
	char path[AUX_EFI_PATH_MAX],*text;
	size_t length;
	int r;
	if(name[0]=='.'||!bootmenu_has_suffix(name,".conf"))return 0;
	if(snprintf(path,sizeof(path),"%s/%s",scan->directory,name)>=(int)sizeof(path))return 0;
	if(bootmenu_read_file(path,&text,&length)<0)return 0;
	if(!(conf=malloc(sizeof(*conf)))){
		free(text);
		return -1;
	}
	r=bootmenu_bls_parse_conf(text,length,conf);
	free(text);
	r=r<0?0:bootmenu_bls_type1_entry(scan,name,conf);
	free(conf);
	return r;
}

static int bootmenu_bls_type2(const char*name,void*opaque){
	bootmenu_bls_scan*scan=opaque;
	bootmenu_os_release release;
	bootmenu_entry*entry;
	uint8_t*headers;
	char path[AUX_EFI_PATH_MAX],*text;
	size_t offset=0,length=0,done;
	int r;
	if(name[0]=='.'||!bootmenu_has_suffix(name,".efi"))return 0;
	if(snprintf(path,sizeof(path),"%s/%s",scan->directory,name)>=(int)sizeof(path))return 0;
	if(!(headers=malloc(BOOTMENU_PE_HEADERS)))return -1;
	r=bootmenu_read_range(path,0,headers,BOOTMENU_PE_HEADERS,&done);
	/* A unified kernel image carries a kernel and an os-release. */
	if(!r)r=bootmenu_pe_section(headers,done,".linux",&offset,&length);
	if(!r)r=bootmenu_pe_section(headers,done,".osrel",&offset,&length);
	free(headers);
	if(r<0||!length||length>BOOTMENU_OSREL_LIMIT||!(text=malloc(length)))return 0;
	r=bootmenu_read_range(path,offset,text,length,&done);
	if(!r)r=bootmenu_os_release_parse(text,done,&release);
	free(text);
	if(r<0)return 0;
	if(!(entry=bootmenu_list_add(scan->list)))return errno==E2BIG?0:-1;
	strlcpy(entry->backend,bootmenu_backend_bls.name,sizeof(entry->backend));
	entry->action=BOOTMENU_ACTION_EFI;
	if(bootmenu_bls_entry_id(entry->id,sizeof(entry->id),scan->volume->device,"uki",name,4U)<0){
		scan->list->count--;
		return 0;
	}
	bootmenu_strip_boot_counter(entry->id,&entry->bad);
	strlcpy(
		entry->title,release.pretty_name[0]?release.pretty_name:
		release.name[0]?release.name:entry->id,sizeof(entry->title)
	);
	strlcpy(
		entry->version,release.image_version[0]?release.image_version:release.version_id,
		sizeof(entry->version)
	);
	strlcpy(entry->sort_key,release.image_id[0]?release.image_id:release.id,sizeof(entry->sort_key));
	strlcpy(entry->icon,bootmenu_bls_icon(release.id,entry->title),sizeof(entry->icon));
	bootmenu_bls_detail(entry,scan->volume,name);
	if(snprintf(entry->path,sizeof(entry->path),"%s",path)>=(int)sizeof(entry->path))
		scan->list->count--;
	return 0;
}

/*
 * The UAPI Boot Loader Specification: Type #1 entries in /loader/entries and
 * Type #2 unified kernel images in /EFI/Linux, on ESPs and XBOOTLDR partitions.
 */
static int bootmenu_bls_scan_volumes(const bootmenu_volume*volumes,size_t count,bootmenu_list*list){
	size_t first=list->count;
	for(size_t index=0;index<count;index++){
		bootmenu_bls_scan scan={.volume=&volumes[index],.list=list};
		if(volumes[index].role!=BOOTMENU_VOLUME_ESP&&volumes[index].role!=BOOTMENU_VOLUME_XBOOTLDR)
			continue;
		if(bootmenu_volume_path(scan.volume,"/loader/entries",scan.directory,sizeof(scan.directory))==0&&
			bootmenu_list_directory(scan.directory,bootmenu_bls_type1,&scan)<0&&errno==ENOMEM)return -1;
		if(bootmenu_volume_path(scan.volume,"/EFI/Linux",scan.directory,sizeof(scan.directory))==0&&
			bootmenu_list_directory(scan.directory,bootmenu_bls_type2,&scan)<0&&errno==ENOMEM)return -1;
	}
	bootmenu_sort_bls(list->entries+first,list->count-first);
	return 0;
}

const bootmenu_backend bootmenu_backend_bls={
	.name="BLS",
	.order=10,
	.scan=bootmenu_bls_scan_volumes,
};

static void __attribute__((constructor)) bootmenu_bls_register(void){
	bootmenu_backend_register(&bootmenu_backend_bls);
}
