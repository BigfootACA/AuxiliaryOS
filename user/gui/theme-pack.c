/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"css-private.h"
#include<conf.h>
#include<gui/lvgl-material.h>
#include<gui/theme-pack.h>
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<lvgl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

#define THEME_CONF_MAX 16384U
#define THEME_SYSTEM_ROOT "/usr/share/lvgl/themes"
#define THEME_USER_ROOT "/.local/share/lvgl/themes"
#define THEME_BUILTIN_COUNT 3U
#define THEME_DIRECTORY_BUFFER 4096U

typedef struct theme_dirent64{
	uint64_t inode;
	int64_t offset;
	uint16_t record_length;
	uint8_t type;
	char name[];
}theme_dirent64;

struct aux_theme_pack{
	char id[AUX_THEME_PACK_ID_MAX];
	char name[AUX_THEME_PACK_NAME_MAX];
	char path[AUX_THEME_PACK_PATH_MAX];
	char icon_theme[AUX_THEME_PACK_ICON_MAX];
	shell_prefs_theme appearance;
	lv_color_t accent;
	uint32_t small_font_px,normal_font_px,large_font_px;
	bool mono,builtin,user,icons;
	aux_css_sheet*sheet;
	unsigned refs;
	struct aux_theme_pack*next;
};

static aux_theme_pack*theme_cache;

static const struct{
	const char*id,*name;
	shell_prefs_theme appearance;
	uint32_t accent;
}builtin_themes[THEME_BUILTIN_COUNT]={
	{"material3-dark","Material 3 Dark",SHELL_PREFS_THEME_DARK,0x4da6ff},
	{"material3-light","Material 3 Light",SHELL_PREFS_THEME_LIGHT,0x1976d2},
	{"material3-high-contrast","Material 3 High Contrast",SHELL_PREFS_THEME_HIGH_CONTRAST,0x00e0ff},
};

bool aux_theme_pack_id_valid(const char*id){
	size_t length;
	if(!id)return false;
	length=strlen(id);
	if(!length||length>=AUX_THEME_PACK_ID_MAX)return false;
	if(!((id[0]>='a'&&id[0]<='z')||(id[0]>='0'&&id[0]<='9')))return false;
	for(size_t index=1;index<length;index++){
		char c=id[index];
		if(!((c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='.'||c=='_'||c=='-'))return false;
	}
	return true;
}

static bool theme_builtin_id(const char*id){
	return !strncmp(id,"material3-",10);
}

static int theme_builtin_index(const char*id){
	for(unsigned index=0;index<THEME_BUILTIN_COUNT;index++)
		if(!strcmp(id,builtin_themes[index].id))return (int)index;
	return -1;
}

static const char*theme_user_root(char*path,size_t size){
	const char*home=getenv("HOME");
	int length;
	if(!home||!home[0])return NULL;
	length=snprintf(path,size,"%s%s",home,THEME_USER_ROOT);
	if(length<0||(size_t)length>=size){errno=EOVERFLOW;return NULL;}
	return path;
}

static lv_color_t theme_color(uint32_t rgb){
	return lv_color_make(rgb>>16,(rgb>>8)&0xff,rgb&0xff);
}

static int theme_read_at(int dir,const char*name,size_t maximum,char**text,size_t*length){
	struct stat st;
	char*buffer;
	size_t used=0;
	int fd;
	if((fd=openat(dir,name,O_RDONLY|O_CLOEXEC|O_NOFOLLOW))<0)return -1;
	if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)){close(fd);errno=EINVAL;return -1;}
	if(st.st_size<0||(uint64_t)st.st_size>maximum){close(fd);errno=E2BIG;return -1;}
	if(!(buffer=malloc((size_t)st.st_size+1U))){close(fd);return -1;}
	while(used<(size_t)st.st_size){
		ssize_t got=read(fd,buffer+used,(size_t)st.st_size-used);
		if(got<0){
			if(errno==EINTR)continue;
			int saved=errno;free(buffer);close(fd);errno=saved;return -1;
		}
		if(!got)break;
		used+=(size_t)got;
	}
	if(close(fd)<0){int saved=errno;free(buffer);errno=saved;return -1;}
	buffer[used]=0;
	*text=buffer;
	if(length)*length=used;
	return 0;
}

static const char*theme_field(const conf_flat_field*fields,size_t count,const char*key){
	for(size_t index=0;index<count;index++)
		if(!strcmp(fields[index].key,key))return fields[index].value;
	return NULL;
}

static int theme_uint(const char*text,uint32_t minimum,uint32_t maximum,uint32_t*value){
	char*end;
	unsigned long number;
	if(!text||!text[0]){errno=EINVAL;return -1;}
	errno=0;number=strtoul(text,&end,10);
	if(errno||end==text||*end||number<minimum||number>maximum){errno=EINVAL;return -1;}
	*value=(uint32_t)number;
	return 0;
}

static int theme_metadata(aux_theme_pack*pack,const char*text,size_t length){
	conf_flat_field*fields;
	size_t count=0;
	uint32_t number;
	const char*version,*name,*appearance,*accent,*icon,*font;
	int result=-1;
	if(!(fields=malloc(sizeof(*fields)*32U)))return -1;
	if(conf_parse_flat(text,length,fields,32U,&count)<0)goto done;
	version=theme_field(fields,count,"version");
	name=theme_field(fields,count,"name");
	appearance=theme_field(fields,count,"appearance");
	if(!version||theme_uint(version,1,1,&number)<0||!name||!name[0]||
		strlen(name)>=sizeof(pack->name)||!appearance||
		shell_prefs_parse_theme(appearance,&pack->appearance)<0){
		errno=EINVAL;goto done;
	}
	memcpy(pack->name,name,strlen(name)+1);
	pack->small_font_px=14,pack->normal_font_px=16,pack->large_font_px=20;
	font=theme_field(fields,count,"font");
	if(font){
		if(!strcmp(font,"sans")||!strcmp(font,"sans-serif"))pack->mono=false;
		else if(!strcmp(font,"mono")||!strcmp(font,"monospace"))pack->mono=true;
		else{errno=EINVAL;goto done;}
	}
	icon=theme_field(fields,count,"icon-theme");
	if(icon){
		if(!icon[0]||strlen(icon)>=sizeof(pack->icon_theme)){errno=EINVAL;goto done;}
		for(size_t index=0;icon[index];index++)
			if(!isalnum((unsigned char)icon[index])&&icon[index]!='.'&&
				icon[index]!='_'&&icon[index]!='-'){errno=EINVAL;goto done;}
		memcpy(pack->icon_theme,icon,strlen(icon)+1);
	}else memcpy(pack->icon_theme,"auxiliaryos",12);
	if(theme_field(fields,count,"small-font-px")&&
		theme_uint(theme_field(fields,count,"small-font-px"),6,96,&pack->small_font_px)<0)goto done;
	if(theme_field(fields,count,"normal-font-px")&&
		theme_uint(theme_field(fields,count,"normal-font-px"),6,96,&pack->normal_font_px)<0)goto done;
	if(theme_field(fields,count,"large-font-px")&&
		theme_uint(theme_field(fields,count,"large-font-px"),6,96,&pack->large_font_px)<0)goto done;
	if(pack->small_font_px>pack->normal_font_px||pack->normal_font_px>pack->large_font_px){
		errno=EINVAL;goto done;
	}
	accent=theme_field(fields,count,"accent");
	if(accent){
		css_value color;
		if(css_value_color(accent,strlen(accent),&color)<0)goto done;
		pack->accent=lv_color_make(color.red,color.green,color.blue);
	}else pack->accent=theme_color(builtin_themes[pack->appearance==SHELL_PREFS_THEME_LIGHT?1:
		(pack->appearance==SHELL_PREFS_THEME_HIGH_CONTRAST?2:0)].accent);
	result=0;
done:
	free(fields);
	return result;
}

static void theme_token_add(
	char*text,size_t size,size_t*used,const char*name,lv_color_t color
){
	int added=snprintf(
		text+*used,size-*used,"--md-sys-color-%s: #%02x%02x%02x;\n",
		name,color.red,color.green,color.blue
	);
	if(added<0||(size_t)added>=size-*used){errno=EOVERFLOW;return;}
	*used+=(size_t)added;
}

static aux_css_sheet*theme_builtin_css(aux_theme_pack*pack){
	aux_m3_scheme scheme;
	aux_css_diag diag;
	char text[2048],path[AUX_CSS_PATH_MAX];
	size_t used=0;
	errno=0;
	aux_m3_scheme_from(&scheme,pack->appearance,pack->accent);
	int start=snprintf(text,sizeof(text),":root {\n");
	if(start<0||(size_t)start>=sizeof(text)){errno=EOVERFLOW;return NULL;}
	used=(size_t)start;
	theme_token_add(text,sizeof(text),&used,"primary",scheme.primary);
	theme_token_add(text,sizeof(text),&used,"on-primary",scheme.on_primary);
	theme_token_add(text,sizeof(text),&used,"primary-container",scheme.primary_container);
	theme_token_add(text,sizeof(text),&used,"on-primary-container",scheme.on_primary_container);
	theme_token_add(text,sizeof(text),&used,"secondary",scheme.secondary);
	theme_token_add(text,sizeof(text),&used,"secondary-container",scheme.secondary_container);
	theme_token_add(text,sizeof(text),&used,"on-secondary-container",scheme.on_secondary_container);
	theme_token_add(text,sizeof(text),&used,"tertiary-container",scheme.tertiary_container);
	theme_token_add(text,sizeof(text),&used,"on-tertiary-container",scheme.on_tertiary_container);
	theme_token_add(text,sizeof(text),&used,"error",scheme.error);
	theme_token_add(text,sizeof(text),&used,"on-error",scheme.on_error);
	theme_token_add(text,sizeof(text),&used,"error-container",scheme.error_container);
	theme_token_add(text,sizeof(text),&used,"on-error-container",scheme.on_error_container);
	theme_token_add(text,sizeof(text),&used,"surface",scheme.surface);
	theme_token_add(text,sizeof(text),&used,"on-surface",scheme.on_surface);
	theme_token_add(text,sizeof(text),&used,"on-surface-variant",scheme.on_surface_variant);
	theme_token_add(text,sizeof(text),&used,"surface-container-lowest",scheme.surface_container_lowest);
	theme_token_add(text,sizeof(text),&used,"surface-container-low",scheme.surface_container_low);
	theme_token_add(text,sizeof(text),&used,"surface-container",scheme.surface_container);
	theme_token_add(text,sizeof(text),&used,"surface-container-high",scheme.surface_container_high);
	theme_token_add(text,sizeof(text),&used,"surface-container-highest",scheme.surface_container_highest);
	theme_token_add(text,sizeof(text),&used,"inverse-surface",scheme.inverse_surface);
	theme_token_add(text,sizeof(text),&used,"inverse-on-surface",scheme.inverse_on_surface);
	theme_token_add(text,sizeof(text),&used,"outline",scheme.outline);
	theme_token_add(text,sizeof(text),&used,"outline-variant",scheme.outline_variant);
	theme_token_add(text,sizeof(text),&used,"scrim",scheme.scrim);
	theme_token_add(text,sizeof(text),&used,"background",scheme.surface);
	theme_token_add(text,sizeof(text),&used,"on-background",scheme.on_surface);
	theme_token_add(text,sizeof(text),&used,"surface-variant",scheme.surface_container_high);
	if(errno==EOVERFLOW)return NULL;
	int end=snprintf(text+used,sizeof(text)-used,"}\n");
	if(end<0||(size_t)end>=sizeof(text)-used){errno=EOVERFLOW;return NULL;}
	used+=(size_t)end;
	snprintf(path,sizeof(path),"<builtin:%s>",pack->id);
	aux_css_sheet*sheet=aux_css_parse(text,used,path,&diag);
	if(!sheet)fprintf(stderr,"css: %s:%u:%u: %s\n",path,diag.line,diag.column,diag.message);
	return sheet;
}

static aux_theme_pack*theme_pack_alloc(const char*id){
	aux_theme_pack*pack;
	if(!(pack=calloc(1,sizeof(*pack))))return NULL;
	snprintf(pack->id,sizeof(pack->id),"%s",id);
	pack->small_font_px=14,pack->normal_font_px=16,pack->large_font_px=20;
	memcpy(pack->icon_theme,"auxiliaryos",12);
	pack->refs=1;
	return pack;
}

static aux_theme_pack*theme_pack_builtin(const char*id){
	int index=theme_builtin_index(id);
	aux_theme_pack*pack;
	if(index<0){errno=ENOENT;return NULL;}
	if(!(pack=theme_pack_alloc(id)))return NULL;
	pack->name[0]=0;
	snprintf(pack->name,sizeof(pack->name),"%s",builtin_themes[index].name);
	snprintf(pack->path,sizeof(pack->path),"<built-in>");
	pack->appearance=builtin_themes[index].appearance;
	pack->accent=theme_color(builtin_themes[index].accent);
	pack->builtin=true;
	if(!(pack->sheet=theme_builtin_css(pack))){free(pack);return NULL;}
	return pack;
}

static void theme_pack_free(aux_theme_pack*pack){
	if(!pack)return;
	aux_css_free(pack->sheet);
	free(pack);
}

static aux_theme_pack*theme_pack_open(const char*root,const char*id,bool user){
	aux_theme_pack*pack=NULL;
	char*metadata=NULL,*css=NULL;
	struct stat st;
	size_t metadata_length,css_length;
	aux_css_diag diag;
	int root_fd=-1,pack_fd=-1,saved,result=-1;
	if((root_fd=open(root,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return NULL;
	if((pack_fd=openat(root_fd,id,O_RDONLY|O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW))<0)goto done;
	if(theme_read_at(pack_fd,"theme.conf",THEME_CONF_MAX,&metadata,&metadata_length)<0){
		if(errno==ENOENT)errno=EINVAL;
		goto done;
	}
	if(!(pack=theme_pack_alloc(id)))goto done;
	pack->user=user;
	int length=snprintf(pack->path,sizeof(pack->path),"%s/%s",root,id);
	if(length<0||(size_t)length>=sizeof(pack->path)){errno=EOVERFLOW;goto done;}
	if(theme_metadata(pack,metadata,metadata_length)<0)goto done;
	if(theme_read_at(pack_fd,"theme.css",AUX_CSS_SOURCE_MAX,&css,&css_length)<0){
		if(errno==ENOENT)errno=EINVAL;
		goto done;
	}
	if(!(pack->sheet=aux_css_parse(css,css_length,pack->path,&diag))){
		fprintf(stderr,"css: %s:%u:%u: %s\n",pack->path,diag.line,diag.column,diag.message);
		goto done;
	}
	if(!fstatat(pack_fd,"icons",&st,AT_SYMLINK_NOFOLLOW)&&S_ISDIR(st.st_mode))pack->icons=true;
	result=0;
done:
	saved=errno;
	free(metadata);free(css);
	if(pack_fd>=0)close(pack_fd);
	if(root_fd>=0)close(root_fd);
	if(result<0){
		theme_pack_free(pack);
		pack=NULL;
		errno=saved;
	}
	return pack;
}

static aux_theme_pack*theme_cache_find(const char*id,const char*path){
	for(aux_theme_pack*pack=theme_cache;pack;pack=pack->next)
		if(!strcmp(pack->id,id)&&!strcmp(pack->path,path))return pack;
	return NULL;
}

static void theme_cache_add(aux_theme_pack*pack){
	pack->refs++;
	pack->next=theme_cache;
	theme_cache=pack;
}

static void theme_cache_remove(aux_theme_pack*pack){
	aux_theme_pack**link=&theme_cache;
	while(*link&&*link!=pack)link=&(*link)->next;
	if(*link)*link=pack->next;
}

aux_theme_pack*aux_theme_pack_retain(aux_theme_pack*pack){
	if(pack)pack->refs++;
	return pack;
}

void aux_theme_pack_release(aux_theme_pack*pack){
	if(!pack||!pack->refs)return;
	if(--pack->refs)return;
	theme_cache_remove(pack);
	theme_pack_free(pack);
}

aux_theme_pack*aux_theme_pack_load_roots(
	const char*id,const char*system_root,const char*user_root
){
	aux_theme_pack*pack,*cached;
	char builtin_path[]="<built-in>";
	if(!aux_theme_pack_id_valid(id)||(theme_builtin_id(id)&&theme_builtin_index(id)<0)){
		errno=EINVAL;return NULL;
	}
	if(theme_builtin_index(id)>=0){
		if((cached=theme_cache_find(id,builtin_path)))
			return aux_theme_pack_retain(cached);
		if(!(pack=theme_pack_builtin(id)))return NULL;
		theme_cache_add(pack);
		return pack;
	}
	if(user_root&&user_root[0]){
		pack=theme_pack_open(user_root,id,true);
		if(!pack&&errno!=ENOENT)return NULL;
	}else pack=NULL;
	if(!pack){
		if(!system_root||!system_root[0]){errno=ENOENT;return NULL;}
		pack=theme_pack_open(system_root,id,false);
	}
	if(!pack)return NULL;
	if((cached=theme_cache_find(id,pack->path))){
		theme_pack_free(pack);
		return aux_theme_pack_retain(cached);
	}
	theme_cache_add(pack);
	return pack;
}

aux_theme_pack*aux_theme_pack_load(const char*id){
	char home[512];
	const char*user=theme_user_root(home,sizeof(home));
	return aux_theme_pack_load_roots(id,THEME_SYSTEM_ROOT,user);
}

static void theme_info_fill(aux_theme_pack_info*info,const aux_theme_pack*pack){
	memset(info,0,sizeof(*info));
	snprintf(info->id,sizeof(info->id),"%s",pack->id);
	snprintf(info->name,sizeof(info->name),"%s",pack->name);
	snprintf(info->path,sizeof(info->path),"%s",pack->path);
	snprintf(info->icon_theme,sizeof(info->icon_theme),"%s",pack->icon_theme);
	info->appearance=pack->appearance;
	info->small_font_px=pack->small_font_px;
	info->normal_font_px=pack->normal_font_px;
	info->large_font_px=pack->large_font_px;
	info->builtin=pack->builtin;
	info->user=pack->user;
	info->icons=pack->icons;
}

static int theme_info_compare(const void*first,const void*second){
	const aux_theme_pack_info*a=first,*b=second;
	return strcmp(a->id,b->id);
}

static int theme_info_find(aux_theme_pack_info*list,size_t count,const char*id){
	for(size_t index=0;index<count;index++)
		if(!strcmp(list[index].id,id))return (int)index;
	return -1;
}

static int theme_scan_root(
	aux_theme_pack_info*list,size_t*count,const char*root,bool user
){
	uint8_t*buffer;
	ssize_t length;
	int fd,result=0;
	if(!root||!root[0])return 0;
	if((fd=open(root,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0){
		if(errno==ENOENT||errno==ENOTDIR)return 0;
		return -1;
	}
	if(!(buffer=malloc(THEME_DIRECTORY_BUFFER))){close(fd);return -1;}
	while((length=getdents64(fd,buffer,THEME_DIRECTORY_BUFFER))>0){
		for(size_t offset=0;offset+offsetof(theme_dirent64,name)<(size_t)length;){
			theme_dirent64*entry=(theme_dirent64*)(buffer+offset);
			aux_theme_pack*pack;
			aux_theme_pack_info info;
			int found;
			if(!entry->record_length||offset+entry->record_length>(size_t)length)break;
			offset+=entry->record_length;
			if(!aux_theme_pack_id_valid(entry->name)||theme_builtin_id(entry->name))continue;
			if(!(pack=theme_pack_open(root,entry->name,user)))continue;
			theme_info_fill(&info,pack);
			theme_pack_free(pack);
			found=theme_info_find(list,*count,entry->name);
			if(found<0){
				if(*count>=AUX_THEME_PACK_MAX){errno=E2BIG;result=-1;break;}
				list[(*count)++]=info;
			}else if(user||!list[found].user)list[found]=info;
		}
		if(result<0)break;
	}
	if(length<0)result=-1;
	free(buffer);
	close(fd);
	return result;
}

int aux_theme_pack_list_roots(
	const char*system_root,const char*user_root,
	aux_theme_pack_info*packs,size_t capacity,size_t*count
){
	aux_theme_pack_info*list;
	size_t used=0;
	int result=-1;
	if(!packs||!count){errno=EINVAL;return -1;}
	if(!(list=malloc(sizeof(*list)*AUX_THEME_PACK_MAX)))return -1;
	for(unsigned index=0;index<THEME_BUILTIN_COUNT;index++){
		aux_theme_pack*pack=theme_pack_builtin(builtin_themes[index].id);
		if(!pack)goto done;
		theme_info_fill(&list[used++],pack);
		theme_pack_free(pack);
	}
	if(theme_scan_root(list,&used,system_root,false)<0||
		theme_scan_root(list,&used,user_root,true)<0)goto done;
	qsort(list,used,sizeof(list[0]),theme_info_compare);
	if(used>capacity){errno=E2BIG;goto done;}
	memcpy(packs,list,used*sizeof(*packs));
	*count=used;
	result=0;
done:
	free(list);
	return result;
}

int aux_theme_pack_list(aux_theme_pack_info*packs,size_t capacity,size_t*count){
	char home[512];
	const char*user=theme_user_root(home,sizeof(home));
	return aux_theme_pack_list_roots(THEME_SYSTEM_ROOT,user,packs,capacity,count);
}

const char*aux_theme_pack_id(const aux_theme_pack*pack){
	return pack?pack->id:"";
}

const char*aux_theme_pack_name(const aux_theme_pack*pack){
	return pack?pack->name:"";
}

const char*aux_theme_pack_path(const aux_theme_pack*pack){
	return pack?pack->path:"";
}

shell_prefs_theme aux_theme_pack_appearance(const aux_theme_pack*pack){
	return pack?pack->appearance:SHELL_PREFS_THEME_DARK;
}

lv_color_t aux_theme_pack_accent(const aux_theme_pack*pack){
	return pack?pack->accent:lv_color_black();
}

bool aux_theme_pack_mono(const aux_theme_pack*pack){
	return pack&&pack->mono;
}

uint32_t aux_theme_pack_font_px(const aux_theme_pack*pack,int size){
	if(!pack)return 16;
	if(size<0)size=0;
	if(size>2)size=2;
	return size==0?pack->small_font_px:(size==1?pack->normal_font_px:pack->large_font_px);
}

const aux_css_sheet*aux_theme_pack_sheet(const aux_theme_pack*pack){
	return pack?pack->sheet:NULL;
}

const char*aux_theme_pack_token(const aux_theme_pack*pack,const char*name){
	return pack&&pack->sheet?aux_css_token(pack->sheet,name):NULL;
}

int aux_theme_pack_color(const aux_theme_pack*pack,const char*name,lv_color_t*color){
	const char*text=aux_theme_pack_token(pack,name);
	css_value value;
	if(!text||!color){errno=ENOENT;return -1;}
	if(css_value_color(text,strlen(text),&value)<0)return -1;
	*color=lv_color_make(value.red,value.green,value.blue);
	return 0;
}

static void theme_gui_color(
	const aux_theme_pack*pack,const char*name,gui_color*color
){
	lv_color_t value;
	if(aux_theme_pack_color(pack,name,&value)==0)
		*color=GUI_COLOR(value.red,value.green,value.blue,255);
}

int aux_theme_pack_gui_theme(const aux_theme_pack*pack,gui_theme*theme){
	char surface[64];
	if(!pack||!theme){errno=EINVAL;return -1;}
	gui_theme_select(theme,pack->appearance);
	snprintf(surface,sizeof(surface),"md-sys-color-surface");
	theme_gui_color(pack,"md-sys-color-background",&theme->background);
	theme_gui_color(pack,surface,&theme->surface);
	theme_gui_color(pack,"md-sys-color-surface-container-high",&theme->surface_alt);
	theme_gui_color(pack,"md-sys-color-on-surface",&theme->foreground);
	theme_gui_color(pack,"md-sys-color-on-surface-variant",&theme->muted);
	theme_gui_color(pack,"md-sys-color-primary",&theme->accent);
	theme_gui_color(pack,"md-sys-color-on-primary",&theme->accent_text);
	theme_gui_color(pack,"md-sys-color-outline",&theme->border);
	theme_gui_color(pack,"md-sys-color-tertiary",&theme->focus);
	theme->kind=pack->appearance;
	theme->high_contrast=pack->appearance==SHELL_PREFS_THEME_HIGH_CONTRAST;
	snprintf(theme->pack,sizeof(theme->pack),"%s",pack->id);
	return 0;
}
