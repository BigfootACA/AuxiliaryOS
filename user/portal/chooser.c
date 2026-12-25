/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"portal.h"
#include<gui/i18n.h>
#include<gui/lvgl-dialog.h>
#include<gui/lvgl-material.h>
#include<gui/lvgl-fonts.h>
#include<gui/shell-prefs.h>
#include<gui/utf8.h>
#include<gui/wm-client.h>
#include<errno.h>
#include<fcntl.h>
#include<linux/input-event-codes.h>
#include<regex.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>
#include<sys/stat.h>
#include<unistd.h>

#define PORTAL_CHOOSER_ENTRIES 256U
#define PORTAL_CHOOSER_BUFFER 4096U
#define PORTAL_CHOOSER_VOLUMES 16U
#define PORTAL_CHOOSER_RECENT_USERS 8U
/* Characters kept of the start and the end of a long directory. */
#define PORTAL_LABEL_HEAD 24U
#define PORTAL_LABEL_TAIL 40U

/* Controls, line breaks, and what cannot be seen or reorders the text around it. */
static bool portal_label_hidden(uint32_t code){
	return code<0x20U||(code>=0x7fU&&code<=0x9fU)||code==0xadU||code==0x61cU||code==0x180eU||
		(code>=0x200bU&&code<=0x200fU)||(code>=0x2028U&&code<=0x202eU)||
		(code>=0x2060U&&code<=0x206fU)||code==0xfeffU||(code>=0xfff9U&&code<=0xfffbU)||
		(code>=0xe0000U&&code<=0xe007fU);
}

/* The first character of text as it is shown; returns the bytes it takes there. */
static size_t portal_label_next(const char*text,size_t length,char shown[16]){
	uint32_t code;
	size_t used;
	if(gui_utf8_decode(text,length,&used,&code)<0){
		snprintf(shown,16,"\\x%02X",(unsigned char)text[0]);
		return 1;
	}
	if(portal_label_hidden(code))snprintf(shown,16,"\\u%04X",(unsigned)code);
	else memcpy(shown,text,used),shown[used]=0;
	return used;
}

void portal_path_label(const char*directory,const char*name,char label[PORTAL_PATH_LABEL_MAX]){
	size_t length=directory?strlen(directory):0,count=0,index=0;
	char shown[16];
	label[0]=0;
	for(size_t at=0;at<length;count++)at+=portal_label_next(directory+at,length-at,shown);
	for(size_t at=0;at<length;index++){
		at+=portal_label_next(directory+at,length-at,shown);
		if(count>PORTAL_LABEL_HEAD+PORTAL_LABEL_TAIL&&index>=PORTAL_LABEL_HEAD&&
			index<count-PORTAL_LABEL_TAIL){
			if(index==PORTAL_LABEL_HEAD)strlcat(label,"...",PORTAL_PATH_LABEL_MAX);
			continue;
		}
		strlcat(label,shown,PORTAL_PATH_LABEL_MAX);
	}
	if(!name)return;
	if(length&&directory[length-1U]!='/')strlcat(label,"/",PORTAL_PATH_LABEL_MAX);
	length=strlen(name);
	for(size_t at=0;at<length;){
		at+=portal_label_next(name+at,length-at,shown);
		strlcat(label,shown,PORTAL_PATH_LABEL_MAX);
	}
}

static void portal_chooser_filter_label(
	const char*filter,char*label
){
	size_t length=0;
	for(const unsigned char*at=(const unsigned char*)filter;*at;at++){
		if(*at=='\n'||*at=='\r'){
			label[length++]='\\';
			label[length++]=*at=='\n'?'n':'r';
		}else label[length++]=(char)*at;
	}
	label[length]=0;
}

int portal_filter_preflight(const char*text){
	regex_t expression;
	if(!text||!*text||strnlen(text,GUI_FILE_CHOOSER_FILTER_NAME_MAX)>=
		GUI_FILE_CHOOSER_FILTER_NAME_MAX||strchr(text,'{')||
		regcomp(&expression,text,REG_ICASE|REG_NOSUB|REG_EXTENDED)!=0){
		errno=EINVAL;
		return -1;
	}
	regfree(&expression);
	return 0;
}

typedef struct portal_chooser_entry{
	char name[GUI_FILE_MANAGER_NAME_MAX];
	bool directory,selected;
}portal_chooser_entry;
typedef struct portal_chooser_recent{
	uid_t uid;
	bool used;
	size_t count;
	char paths[16][GUI_FILE_CHOOSER_PATH_MAX];
}portal_chooser_recent;
typedef struct portal_chooser_selection{
	int dirfd;
	char directory[GUI_FILE_CHOOSER_PATH_MAX];
	char name[GUI_FILE_MANAGER_NAME_MAX];
	char path[GUI_FILE_CHOOSER_PATH_MAX];
}portal_chooser_selection;

static portal_chooser_recent portal_recents[PORTAL_CHOOSER_RECENT_USERS];
static size_t portal_recent_next;

typedef struct portal_chooser{
	portal*service;
	aux_lv_window*window;
	lv_obj_t*list,*path,*filename,*hidden_button;
	lv_obj_t*filter;
	lv_obj_t*places,*selection_label,*view_button,*sort_button;
	lv_obj_t*keyboard;
	/* The last press came from a mouse: whoever has one has a keyboard to type with. */
	bool mouse;
	portal_chooser_entry entries[PORTAL_CHOOSER_ENTRIES];
	size_t count;
	portal_chooser_selection selected[GUI_FILE_CHOOSER_FILES_MAX];
	size_t selected_count;
	char current[GUI_FILE_CHOOSER_PATH_MAX];
	char listed[GUI_FILE_CHOOSER_PATH_MAX];
	int dir_fd,error;
	bool show_hidden;
	bool grid_view,sort_descending;
	size_t selected_filter;
	regex_t filter_expression;
	bool filter_compiled;
	char recent[16][GUI_FILE_CHOOSER_PATH_MAX];
	size_t recent_count;
	char volumes[PORTAL_CHOOSER_VOLUMES][GUI_FILE_CHOOSER_PATH_MAX];
	size_t volume_count;
	char overwrite_path[GUI_FILE_CHOOSER_PATH_MAX];
	char overwrite_name[GUI_FILE_CHOOSER_NAME_MAX];
	char path_buffer[GUI_FILE_CHOOSER_PATH_MAX];
	char label[PORTAL_PATH_LABEL_MAX],message[PORTAL_PATH_LABEL_MAX+256U];
	char mount_line[16384];
	char mount_source[GUI_FILE_CHOOSER_PATH_MAX];
	char mount_target[GUI_FILE_CHOOSER_PATH_MAX];
	uint8_t directory_buffer[PORTAL_CHOOSER_BUFFER];
	size_t selected_indices[GUI_FILE_CHOOSER_FILES_MAX];
	int overwrite_fd;
	/* The file to change that the user is asked about, or -1. */
	int write_fd;
	/* It was made for the question, as overwrite_name in overwrite_fd. */
	bool created;
}portal_chooser;

static int portal_chooser_compile_filter(portal_chooser*c){
	portal_item*item=&c->service->items[0];
	if(c->filter_compiled){regfree(&c->filter_expression);c->filter_compiled=false;}
	if(!item->filter_count)return 0;
	if(c->selected_filter>=item->filter_count){errno=EINVAL;return -1;}
	if(regcomp(&c->filter_expression,item->filters[c->selected_filter],
		REG_ICASE|REG_NOSUB|REG_EXTENDED)!=0){errno=EINVAL;return -1;}
	c->filter_compiled=true;
	return 0;
}

static int portal_chooser_render(portal_chooser*c);

typedef struct portal_chooser_crumb{
	portal_chooser*chooser;
	char path[GUI_FILE_CHOOSER_PATH_MAX];
}portal_chooser_crumb;

static lv_obj_t*portal_chooser_button(
	lv_obj_t*parent,const char*text,lv_event_cb_t callback,void*opaque
);

static bool portal_chooser_selected_path(portal_chooser*c,const char*path){
	for(size_t i=0;i<c->selected_count;i++)
		if(!strcmp(c->selected[i].path,path))return true;
	return false;
}

static portal_chooser_recent*portal_chooser_recent_user(uid_t uid,bool create){
	for(size_t i=0;i<PORTAL_CHOOSER_RECENT_USERS;i++)
		if(portal_recents[i].used&&portal_recents[i].uid==uid)return &portal_recents[i];
	if(!create)return NULL;
	portal_chooser_recent*recent=&portal_recents[portal_recent_next++%PORTAL_CHOOSER_RECENT_USERS];
	*recent=(portal_chooser_recent){.uid=uid,.used=true};
	return recent;
}

static void portal_chooser_recent_add(portal_chooser*c,const char*path){
	portal_item*item=&c->service->items[0];
	portal_chooser_recent*recent=portal_chooser_recent_user(item->uid,true);
	size_t found=recent->count;
	for(size_t i=0;i<recent->count;i++)if(!strcmp(recent->paths[i],path)){found=i;break;}
	if(found<recent->count){
		memmove(&recent->paths[found],&recent->paths[found+1],
			(recent->count-found-1U)*sizeof(recent->paths[0]));recent->count--;
	}
	if(recent->count==sizeof(recent->paths)/sizeof(recent->paths[0])){
		memmove(recent->paths,recent->paths+1,(recent->count-1U)*sizeof(recent->paths[0]));
		recent->count--;
	}
	strlcpy(recent->paths[recent->count++],path,sizeof(recent->paths[0]));
	c->recent_count=recent->count;
	memcpy(c->recent,recent->paths,recent->count*sizeof(recent->paths[0]));
}

static void portal_chooser_clear_selection(portal_chooser*c){
	for(size_t i=0;i<c->selected_count;i++)close(c->selected[i].dirfd);
	c->selected_count=0;
}

static void portal_chooser_clear_directory_selection(portal_chooser*c,const char*directory){
	for(size_t i=0;i<c->selected_count;){
		if(strcmp(c->selected[i].directory,directory)){i++;continue;}
		close(c->selected[i].dirfd);
		memmove(&c->selected[i],&c->selected[i+1],
			(c->selected_count-i-1U)*sizeof(c->selected[0]));
		c->selected_count--;
	}
}

static int portal_chooser_add_selection(
	portal_chooser*c,int dirfd,const char*directory,const char*name,const char*path
){
	portal_chooser_selection*selected;
	int copy;
	if(c->selected_count==GUI_FILE_CHOOSER_FILES_MAX){errno=ENOSPC;return -1;}
	if((copy=fcntl(dirfd,F_DUPFD_CLOEXEC,3))<0)return -1;
	selected=&c->selected[c->selected_count++];
	selected->dirfd=copy;
	strlcpy(selected->directory,directory,sizeof(selected->directory));
	strlcpy(selected->name,name,sizeof(selected->name));
	strlcpy(selected->path,path,sizeof(selected->path));
	return 0;
}

static void portal_chooser_remember_selection(portal_chooser*c){
	if(c->dir_fd<0||!c->listed[0])return;
	portal_chooser_clear_directory_selection(c,c->listed);
	for(size_t i=0;i<c->count;i++)if(c->entries[i].selected){
		if(gui_file_manager_path_join(c->listed,c->entries[i].name,c->path_buffer,
			sizeof(c->path_buffer))<0)continue;
		(void)portal_chooser_add_selection(c,c->dir_fd,c->listed,c->entries[i].name,
			c->path_buffer);
	}
}

static void portal_chooser_crumb_free(lv_event_t*event){
	free(lv_event_get_user_data(event));
}

static void portal_chooser_crumb_clicked(lv_event_t*event){
	portal_chooser_crumb*crumb=lv_event_get_user_data(event);
	strcpy(crumb->chooser->current,crumb->path);
	portal_chooser_render(crumb->chooser);
}

static void portal_chooser_add_crumb(portal_chooser*c,const char*name,const char*path){
	portal_chooser_crumb*crumb=malloc(sizeof(*crumb));
	lv_obj_t*button;
	if(!crumb)return;
	crumb->chooser=c,strlcpy(crumb->path,path,sizeof(crumb->path));
	button=portal_chooser_button(c->path,name,portal_chooser_crumb_clicked,crumb);
	if(!button){free(crumb);return;}
	lv_obj_add_event_cb(button,portal_chooser_crumb_free,LV_EVENT_DELETE,crumb);
}

static void portal_chooser_breadcrumbs(portal_chooser*c){
	char*path=strdup(c->current);
	size_t used=1;
	if(!path)return;
	lv_obj_clean(c->path);
	c->path_buffer[0]='/';c->path_buffer[1]=0;
	portal_chooser_add_crumb(c,"/",c->path_buffer);
	for(char*part=path;*part;){
		while(*part=='/')part++;
		if(!*part)break;
		size_t length=strcspn(part,"/");
		if(used>1&&used+1U<sizeof(c->path_buffer))c->path_buffer[used++]='/';
		if(length>=sizeof(c->path_buffer)-used)break;
		memcpy(c->path_buffer+used,part,length),used+=length;
		c->path_buffer[used]=0;
		char separator=part[length];part[length]=0;
		portal_chooser_add_crumb(c,part,c->path_buffer);
		part+=length;
		if(separator)part++;
	}
	free(path);
}

static void portal_chooser_place(lv_event_t*event){
	portal_chooser*c=lv_event_get_user_data(event);
	const char*place=lv_obj_get_user_data(lv_event_get_target(event));
	portal_item*item=&c->service->items[0];
	if(!strcmp(place,"home"))strlcpy(c->current,item->credential.home,sizeof(c->current));
	else if(!strcmp(place,"volumes"))strlcpy(c->current,"/mnt",sizeof(c->current));
	else if(!strcmp(place,"root"))strlcpy(c->current,"/",sizeof(c->current));
	else if(place[0]=='/')strlcpy(c->current,place,sizeof(c->current));
	else if(!strcmp(place,"recent")&&c->recent_count){
		const char*recent=c->recent[c->recent_count-1U];
		char*slash=strrchr(recent,'/');
		if(slash){size_t length=(size_t)(slash-recent);if(!length)length=1;
			memcpy(c->current,recent,length);c->current[length]=0;}
	}
	portal_chooser_render(c);
}

static void portal_chooser_sort(lv_event_t*event){
	portal_chooser*c=lv_event_get_user_data(event);
	(void)event;c->sort_descending=!c->sort_descending;portal_chooser_render(c);
}

static void portal_chooser_view(lv_event_t*event){
	portal_chooser*c=lv_event_get_user_data(event);
	(void)event;c->grid_view=!c->grid_view;portal_chooser_render(c);
}

typedef struct portal_dirent64{
	uint64_t inode;
	int64_t offset;
	uint16_t record_length;
	uint8_t type;
	char name[];
}portal_dirent64;
#define PORTAL_DIRENT_DIRECTORY 4U

static bool portal_chooser_matches(portal_chooser*c,const char*name);

static int portal_chooser_read(portal_chooser*c){
	portal_item*item=&c->service->items[0];
	int fd=-1,result=-1,saved;
	portal_chooser_remember_selection(c);
	c->count=0;
	if(c->dir_fd>=0)close(c->dir_fd);
	c->dir_fd=-1;
	strlcpy(c->listed,c->current,sizeof(c->listed));
	fd=portal_credential_open(&item->credential,c->current,O_RDONLY|O_DIRECTORY,0);
	if(fd<0)goto out;
	c->dir_fd=fd;
	for(;;){
		ssize_t length=getdents64(fd,c->directory_buffer,sizeof(c->directory_buffer));
		if(length<0){if(errno==EINTR)continue;goto out;}
		if(!length)break;
		for(size_t at=0;at<(size_t)length;){
			portal_dirent64*entry=(void*)(c->directory_buffer+at);
			size_t remaining=(size_t)length-at,name_space,name_length;
			char*end;
			if(remaining<offsetof(portal_dirent64,name)+1||
				entry->record_length<offsetof(portal_dirent64,name)+1||
				entry->record_length>remaining){errno=EIO;goto out;}
			at+=entry->record_length;
			name_space=entry->record_length - offsetof(portal_dirent64,name);
			if(!(end=memchr(entry->name,0,name_space))){errno=EIO;goto out;}
			name_length=(size_t)(end-entry->name);
			if(!name_length||name_length>=GUI_FILE_MANAGER_NAME_MAX){
				if(!name_length){errno=EIO;goto out;}
				continue;
			}
			if(!strcmp(entry->name,".")||!strcmp(entry->name,"..")||
				(!c->show_hidden&&entry->name[0]=='.')||
				(entry->type!=PORTAL_DIRENT_DIRECTORY&&
					!portal_chooser_matches(c,entry->name))||c->count==PORTAL_CHOOSER_ENTRIES)continue;
			if(gui_file_manager_path_join(c->listed,entry->name,c->path_buffer,
				sizeof(c->path_buffer))<0)continue;
			portal_chooser_entry*out=&c->entries[c->count++];
			memcpy(out->name,entry->name,name_length+1);
			out->directory=entry->type==PORTAL_DIRENT_DIRECTORY;
			if(gui_file_manager_path_join(c->listed,out->name,c->path_buffer,
				sizeof(c->path_buffer))==0)
				out->selected=portal_chooser_selected_path(c,c->path_buffer);
		}
	}
	fd=-1;
	result=0;
out:
	saved=errno;
	if(fd>=0)close(fd),c->dir_fd=-1;
	errno=saved;
	return result;
}

static int portal_chooser_order(const portal_chooser_entry*a,const portal_chooser_entry*b){
	if(a->directory!=b->directory)return a->directory?-1:1;
	return strcasecmp(a->name,b->name);
}

static bool portal_chooser_matches(portal_chooser*c,const char*name){
	if(!c->filter_compiled)return true;
	return regexec(&c->filter_expression,name,0,NULL,0)==0;
}

static void portal_chooser_filter_changed(lv_event_t*event){
	portal_chooser*c=lv_event_get_user_data(event);
	c->selected_filter=lv_dropdown_get_selected(c->filter);
	if(portal_chooser_compile_filter(c)<0){
		c->error=errno,c->service->choice=0,c->service->answer=true;
		return;
	}
	portal_chooser_render(c);
}

static void portal_chooser_observe(void*opaque,aux_lv_window*window,const struct window_event*event){
	portal_chooser*c=opaque;
	(void)window;
	if(event->type==WINDOW_EVENT_POINTER_BUTTON)c->mouse=true;
	else if(event->type==WINDOW_EVENT_TOUCH_DOWN||event->type==WINDOW_EVENT_STYLUS_DOWN||
		event->type==WINDOW_EVENT_KEYBOARD_KEY||event->type==WINDOW_EVENT_GAMEPAD)c->mouse=false;
	if(event->type==WINDOW_EVENT_KEYBOARD_FOCUS_OUT)c->service->raise=true;
	if(event->type==WINDOW_EVENT_KEYBOARD_KEY&&event->input.input_value&&
		(event->input.input_code==KEY_ESC||event->input.input_code==KEY_BACK)){
		c->service->choice=0,c->service->answer=true;
	}
}

static void portal_chooser_enter(lv_event_t*event){
	portal_chooser*c=lv_event_get_user_data(event);
	const char*name=lv_obj_get_user_data(lv_event_get_target(event));
	for(size_t i=0;i<c->count;i++)if(!strcmp(c->entries[i].name,name)){
		if(c->entries[i].directory){
			if(gui_file_manager_path_join(c->current,name,c->path_buffer,sizeof(c->path_buffer))<0)return;
			strcpy(c->current,c->path_buffer);portal_chooser_render(c);return;
		}
		if(c->service->items[0].multiple){
			c->entries[i].selected=!c->entries[i].selected;
			portal_chooser_render(c);
		}else{
			lv_textarea_set_text(c->filename,name);
			for(size_t at=0;at<c->count;at++)c->entries[at].selected=at==i;
			portal_chooser_render(c);
		}
		return;
	}
}

static int portal_chooser_selected(portal_chooser*c,size_t*selected,size_t cap){
	size_t count=0;
	for(size_t i=0;i<c->count;i++)if(c->entries[i].selected){
		if(count<cap)selected[count]=i;
		count++;
	}
	return (int)count;
}

static int portal_chooser_open_file(portal_item*item,int dirfd,const char*name,int flags){
	struct stat status;
	int fd=portal_credential_openat(&item->credential,dirfd,name,flags|O_NONBLOCK,0600);
	if(fd<0)return -1;
	if(fstat(fd,&status)<0){int saved=errno;close(fd);errno=saved;return -1;}
	if(!S_ISREG(status.st_mode)){close(fd);errno=EINVAL;return -1;}
	(void)fcntl(fd,F_SETFL,0);
	return fd;
}

/* Without a yes. What somebody else put under the name, or into the file, stays. */
static void portal_chooser_drop_write(portal_chooser*c){
	if(c->write_fd<0)return;
	if(c->created)(void)portal_credential_remove_unused(&c->service->items[0].credential,
		c->overwrite_fd,c->overwrite_name,c->write_fd);
	close(c->write_fd);
	c->write_fd=-1;c->created=false;
}

static void portal_chooser_done(void*opaque,aux_lv_dialog_response response,const char*text){
	portal_chooser*c=opaque;
	struct stat status;
	int result;
	(void)text;
	if(response==AUX_LV_DIALOG_ACCEPT&&c->write_fd>=0){
		c->service->choice=1,c->service->answer=true;
		return;
	}
	portal_chooser_drop_write(c);
	if(c->service->items[0].chooser_mode==GUI_FILE_CHOOSER_OPEN){
		portal_chooser_clear_selection(c);
		return;
	}
	if(response==AUX_LV_DIALOG_ACCEPT&&c->overwrite_fd>=0&&c->overwrite_name[0]){
		result=fstatat(c->dir_fd,c->overwrite_name,&status,AT_SYMLINK_NOFOLLOW);
		if(result<0&&errno!=ENOENT)c->error=errno;
		else if(!result&&!S_ISREG(status.st_mode))
			c->error=S_ISLNK(status.st_mode)?ELOOP:EINVAL;
		if(c->error){
			c->service->choice=1,c->service->answer=true;
			return;
		}
		c->service->choice=1,c->service->answer=true;return;
	}
	if(c->overwrite_fd>=0)close(c->overwrite_fd);
	c->overwrite_fd=-1;
	c->overwrite_name[0]=0;
}

/* The yes to a file that may be changed comes from the user, not from a program's input. */
static void portal_chooser_confirm(portal_chooser*c,const char*name,bool replace){
	portal_item*item=&c->service->items[0];
	struct aux_lv_dialog_options options={
		.kind=AUX_LV_DIALOG_CONFIRM,
		.title=replace?_("Replace existing file?"):_("Let the application change this file?"),
		.message=c->label,.accept_label=replace?_("Replace"):_("Allow"),.cancel_label=_("Cancel"),
		.cancellable=true,.secure_input=true,
	};
	portal_path_label(c->listed,name,c->label);
	if(item->writable){
		snprintf(c->message,sizeof(c->message),"%s\n%s",c->label,_("The application can change this file."));
		options.message=c->message;
	}
	if(!aux_lv_dialog_show(c->window,&options,portal_chooser_done,c))
		portal_chooser_done(c,AUX_LV_DIALOG_CANCEL,NULL);
}

/*
 * The file is open before the question, so the yes is for this one, whatever the
 * name leads to by then. Nothing is cut: a file the user replaces stays whole until
 * the caller writes.
 */
static void portal_chooser_confirm_write(portal_chooser*c,int dirfd,const char*name,bool create,bool replace){
	portal_chooser_drop_write(c);
	c->write_fd=portal_chooser_open_file(&c->service->items[0],dirfd,name,O_RDWR|(create?O_CREAT|O_EXCL:0));
	if(c->write_fd<0){
		c->error=errno,c->service->choice=1,c->service->answer=true;
		return;
	}
	c->created=create;
	portal_chooser_confirm(c,name,replace);
}

/* Only where the user's files are; /proc and /sys have regular files as well. */
static bool portal_chooser_may_write(portal_chooser*c){
	struct aux_lv_dialog_options options={
		.kind=AUX_LV_DIALOG_ERROR,.title=_("Files here cannot be changed"),
		.message=c->label,.cancellable=true,
	};
	if(!c->service->items[0].writable||portal_path_allowed(c->listed,strlen(c->listed)))return true;
	portal_path_label(c->listed,NULL,c->label);
	(void)aux_lv_dialog_show(c->window,&options,NULL,NULL);
	return false;
}

static void portal_chooser_accept(lv_event_t*event){
	portal_chooser*c=lv_event_get_user_data(event);
	portal_item*item=&c->service->items[0];
	int count=portal_chooser_selected(c,c->selected_indices,GUI_FILE_CHOOSER_FILES_MAX);
	if(item->chooser_mode==GUI_FILE_CHOOSER_FOLDER){
		if(c->dir_fd<0)return;
		strcpy(c->overwrite_path,c->listed);
		c->overwrite_name[0]=0;
		c->overwrite_fd=fcntl(c->dir_fd,F_DUPFD_CLOEXEC,3);
		if(c->overwrite_fd>=0)c->service->choice=1,c->service->answer=true;
		return;
	}
	if(item->chooser_mode==GUI_FILE_CHOOSER_OPEN&&
		(count>0||(item->multiple&&c->selected_count))){
		if(item->multiple){
			portal_chooser_remember_selection(c);
			count=(int)c->selected_count;
		}else{
			if(c->dir_fd<0)return;
			if((size_t)count>GUI_FILE_CHOOSER_FILES_MAX)count=GUI_FILE_CHOOSER_FILES_MAX;
			portal_chooser_clear_selection(c);
			for(int i=0;i<count;i++){
				portal_chooser_entry*entry=&c->entries[c->selected_indices[i]];
				if(gui_file_manager_path_join(c->listed,entry->name,
					c->path_buffer,sizeof(c->path_buffer))<0)return;
				if(portal_chooser_add_selection(c,c->dir_fd,c->listed,entry->name,
					c->path_buffer)<0)return;
			}
		}
		if(!count||!portal_chooser_may_write(c))return;
		if(item->writable)portal_chooser_confirm_write(c,c->selected[0].dirfd,c->selected[0].name,false,false);
		else c->service->choice=1,c->service->answer=true;
		return;
	}
	/* A package gets only what its user picked from the list. */
	if(item->confined&&item->chooser_mode==GUI_FILE_CHOOSER_OPEN)return;
	const char*name=lv_textarea_get_text(c->filename);
	if(!name||!name[0]||strchr(name,'/')||strlen(name)>=GUI_FILE_MANAGER_NAME_MAX||
		c->dir_fd<0)return;
	if(gui_file_manager_path_join(c->current,name,c->path_buffer,sizeof(c->path_buffer))<0)return;
	if(!portal_chooser_may_write(c))return;
	if(item->chooser_mode==GUI_FILE_CHOOSER_OPEN){
		portal_chooser_clear_selection(c);
		if(portal_chooser_add_selection(c,c->dir_fd,c->listed,name,c->path_buffer)<0)return;
		if(item->writable)portal_chooser_confirm_write(c,c->selected[0].dirfd,c->selected[0].name,false,false);
		else c->service->choice=1,c->service->answer=true;
		return;
	}
	struct stat status;
	portal_chooser_drop_write(c);
	if(c->overwrite_fd>=0)close(c->overwrite_fd),c->overwrite_fd=-1;
	c->overwrite_name[0]=0;
	strcpy(c->overwrite_path,c->path_buffer);
	if(fstatat(c->dir_fd,name,&status,AT_SYMLINK_NOFOLLOW)<0){
		if(errno!=ENOENT){
			c->error=errno,c->service->choice=1,c->service->answer=true;
			return;
		}
		c->overwrite_fd=fcntl(c->dir_fd,F_DUPFD_CLOEXEC,3);
		if(c->overwrite_fd<0){
			c->error=errno,c->service->choice=1,c->service->answer=true;
			return;
		}
		strlcpy(c->overwrite_name,name,sizeof(c->overwrite_name));
		if(item->writable)portal_chooser_confirm_write(c,c->overwrite_fd,c->overwrite_name,true,false);
		else c->service->choice=1,c->service->answer=true;
		return;
	}
	if(!S_ISREG(status.st_mode)){
		c->error=S_ISLNK(status.st_mode)?ELOOP:EINVAL;
		c->service->choice=1,c->service->answer=true;
		return;
	}
	c->overwrite_fd=fcntl(c->dir_fd,F_DUPFD_CLOEXEC,3);
	if(c->overwrite_fd<0){
		c->error=errno,c->service->choice=1,c->service->answer=true;
		return;
	}
	strlcpy(c->overwrite_name,name,sizeof(c->overwrite_name));
	if(item->writable)portal_chooser_confirm_write(c,c->overwrite_fd,c->overwrite_name,false,true);
	else portal_chooser_confirm(c,c->overwrite_name,true);
	(void)event;
}

static void portal_chooser_cancel(lv_event_t*event){
	portal_chooser*c=lv_event_get_user_data(event);
	c->service->choice=0,c->service->answer=true;
}

static void portal_chooser_up(lv_event_t*event){
	portal_chooser*c=lv_event_get_user_data(event);
	if(gui_file_manager_path_parent(c->current,c->path_buffer,sizeof(c->path_buffer))==0&&
		strcmp(c->path_buffer,c->current)){
		strcpy(c->current,c->path_buffer);portal_chooser_render(c);
	}
}

static void portal_chooser_hidden(lv_event_t*event){
	portal_chooser*c=lv_event_get_user_data(event);
	c->show_hidden=!c->show_hidden;portal_chooser_render(c);
}

static void portal_chooser_type(lv_event_t*event){
	portal_chooser*c=lv_event_get_user_data(event);
	if(lv_event_get_code(event)==LV_EVENT_CLICKED){
		if(!c->mouse)lv_obj_remove_flag(c->keyboard,LV_OBJ_FLAG_HIDDEN);
		return;
	}
	/* Hidden with the focus on it, LVGL would pass that to whatever comes next. */
	if(lv_group_get_focused(lv_obj_get_group(c->keyboard))==c->keyboard)lv_group_focus_obj(c->filename);
	lv_obj_add_flag(c->keyboard,LV_OBJ_FLAG_HIDDEN);
}

/* Up and down never leave a list, and LVGL makes one of each of these: as groups they lead on to the name. */
static void portal_chooser_open_scopes(portal_chooser*c){
	lv_obj_t*parts[]={
		lv_obj_get_parent(c->path),c->path,lv_obj_get_parent(c->hidden_button),lv_obj_get_parent(c->list),
		c->places,c->list,lv_obj_get_parent(c->selection_label),
	};
	for(size_t i=0;i<sizeof(parts)/sizeof(parts[0]);i++)
		if(lv_obj_get_child_count(parts[i]))(void)aux_lv_set_accessible_role(parts[i],GUI_ACCESSIBILITY_ROLE_GROUP);
}

static lv_obj_t*portal_chooser_button(lv_obj_t*parent,const char*text,lv_event_cb_t callback,void*opaque){
	lv_obj_t*button=aux_m3_button(parent,AUX_M3_BUTTON_TEXT,NULL,text);
	if(button)lv_obj_add_event_cb(button,callback,LV_EVENT_CLICKED,opaque);
	return button;
}

static lv_obj_t*portal_chooser_place_button(
	lv_obj_t*parent,const char*label,const char*place,portal_chooser*c
){
	lv_obj_t*button=portal_chooser_button(parent,label,portal_chooser_place,c);
	if(button)lv_obj_set_user_data(button,(void*)place);
	return button;
}

static void portal_chooser_unescape(char*text){
	char*read=text,*write=text;
	while(*read){
		if(read[0]=='\\'&&read[1]&&read[2]&&read[3]){
			if(!memcmp(read,"\\040",4))*write++=' ';
			else if(!memcmp(read,"\\011",4))*write++='\t';
			else if(!memcmp(read,"\\012",4))*write++='\n';
			else if(!memcmp(read,"\\134",4))*write++='\\';
			else *write++=*read;
			read+=4;
		}else *write++=*read++;
	}
	*write=0;
}

static void portal_chooser_find_volumes(portal_chooser*c){
	FILE*file=fopen("/proc/self/mounts","r");
	if(!file)return;
	while(c->volume_count<PORTAL_CHOOSER_VOLUMES&&
		fgets(c->mount_line,sizeof(c->mount_line),file)){
		char*cursor=c->mount_line,*source_field=strsep(&cursor," \t\n");
		char*target_field=strsep(&cursor," \t\n");
		if(!source_field||!target_field||strlen(source_field)>=sizeof(c->mount_source)||
			strlen(target_field)>=sizeof(c->mount_target))continue;
		strcpy(c->mount_source,source_field),strcpy(c->mount_target,target_field);
		portal_chooser_unescape(c->mount_source),portal_chooser_unescape(c->mount_target);
		if(strncmp(c->mount_source,"/dev/",5)||strncmp(c->mount_target,"/mnt/",5))continue;
		int fd=portal_credential_open(&c->service->items[0].credential,
			c->mount_target,O_RDONLY|O_DIRECTORY,0);
		if(fd<0)continue;
		close(fd);
		bool duplicate=false;
		for(size_t i=0;i<c->volume_count;i++)if(!strcmp(c->volumes[i],c->mount_target))duplicate=true;
		if(!duplicate)strlcpy(c->volumes[c->volume_count++],c->mount_target,sizeof(c->volumes[0]));
	}
	fclose(file);
}

static int portal_chooser_render(portal_chooser*c){
	if(portal_chooser_read(c)<0){
		c->error=errno,c->service->choice=0,c->service->answer=true;return -1;
	}
	c->error=0;
	aux_lv_window_become_default(c->window);
	for(size_t i=1;i<c->count;i++){
		portal_chooser_entry entry=c->entries[i];size_t at=i;
		while(at){
			int order=portal_chooser_order(&entry,&c->entries[at-1]);
			if(c->sort_descending)order=-order;
			if(order>=0)break;
			c->entries[at]=c->entries[at-1];at--;
		}
		c->entries[at]=entry;
	}
	lv_obj_clean(c->list);
	portal_chooser_breadcrumbs(c);
	lv_obj_set_flex_flow(c->list,c->grid_view?LV_FLEX_FLOW_ROW_WRAP:LV_FLEX_FLOW_COLUMN);
	lv_obj_set_scroll_dir(c->list,LV_DIR_VER);
	for(size_t i=0;i<c->count;i++){
		portal_path_label(NULL,c->entries[i].name,c->label);
		snprintf(c->message,sizeof(c->message),"%s %s%s",c->entries[i].directory?
			LV_SYMBOL_DIRECTORY:LV_SYMBOL_FILE,c->label,
			c->entries[i].selected?"  *":"");
		lv_obj_t*button=portal_chooser_button(c->list,c->message,portal_chooser_enter,c);
		if(button)lv_obj_set_width(button,c->grid_view?LV_PCT(46):LV_PCT(100)),
			lv_obj_set_user_data(button,c->entries[i].name);
	}
	if(c->selection_label){
		char selected[48];
		snprintf(selected,sizeof(selected),_("%zu selected"),c->selected_count);
		lv_label_set_text(c->selection_label,selected);
	}
	if(c->view_button){lv_obj_t*label=lv_obj_get_child(c->view_button,0);if(label)lv_label_set_text(label,c->grid_view?_("Grid"):_("List"));}
	if(c->sort_button){lv_obj_t*label=lv_obj_get_child(c->sort_button,0);if(label)lv_label_set_text(label,c->sort_descending?_("Name Z-A"):_("Name A-Z"));}
	portal_chooser_open_scopes(c);
	lv_obj_update_layout(lv_display_get_screen_active(aux_lv_window_display(c->window)));
	return 0;
}

int portal_chooser_show(portal*s){
	portal_item*item=&s->items[0];
	portal_chooser*c=calloc(1,sizeof(*c));
	gui_window_client probe;gui_window_caps caps;
	if(!c)return -1;
	c->service=s;c->overwrite_fd=-1,c->write_fd=-1,c->dir_fd=-1;
	if(portal_chooser_compile_filter(c)<0)goto fail;
	const char*start=item->current_folder[0]?item->current_folder:item->credential.home;
	if(gui_file_manager_path_normalize(start,c->current,sizeof(c->current))<0)strcpy(c->current,"/");
	gui_window_client_init(&probe);
	if(s->ops&&gui_window_client_set_ops(&probe,s->ops,s->ops_opaque)<0)goto fail;
	if(gui_window_client_open(&probe,0)<0)goto fail;
	int result=gui_window_client_get_caps(&probe,&caps);
	(void)gui_window_client_close(&probe);
	if(result<0)goto fail;
	shell_prefs prefs;
	struct aux_lv_window_create create={
		.width=caps.width,.height=caps.height,.title="System request",
		.dpi=portal_ui_dpi(&caps,&prefs),
		.transparent=true,.partial_flush=true,.start_hidden=!s->ops,
		.ops=s->ops,.ops_opaque=s->ops_opaque,
		/* Choosing a file grants it: injected keys and touches cannot do it. */
		.secure_input=true,
		.event_observer=portal_chooser_observe,.event_opaque=c,
	};
	if(!(c->window=aux_lv_window_create(&create)))goto fail;
	aux_lv_window_become_default(c->window);
	portal_chooser_recent*recent=portal_chooser_recent_user(item->uid,false);
	if(recent){c->recent_count=recent->count;memcpy(c->recent,recent->paths,
		recent->count*sizeof(recent->paths[0]));}
	lv_obj_t*screen=aux_lv_window_screen(c->window);
	portal_ui_theme(screen,&prefs);
	lv_obj_t*panel=aux_m3_card(screen,AUX_M3_CARD_FILLED);
	int32_t margin=aux_m3_dp(24),width=(int32_t)caps.width;
	lv_obj_set_size(panel,width>aux_m3_dp(800)?aux_m3_dp(760):width-margin,
		(int32_t)caps.height-margin);
	lv_obj_center(panel);lv_obj_set_flex_flow(panel,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_all(panel,aux_m3_dp(16),0);
	lv_obj_set_style_pad_gap(panel,aux_m3_dp(8),0);
	aux_m3_text(panel,AUX_M3_TEXT_TITLE,item->request.title);
	if(item->confined)aux_m3_text(panel,AUX_M3_TEXT_BODY_SMALL,item->request.requester);
	if(item->writable)aux_m3_text(panel,AUX_M3_TEXT_BODY,_("The application can change the file you choose."));
	lv_obj_t*bar=lv_obj_create(panel);lv_obj_remove_style_all(bar);
	lv_obj_set_width(bar,LV_PCT(100));lv_obj_set_height(bar,LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(bar,LV_FLEX_FLOW_ROW);lv_obj_set_scroll_dir(bar,LV_DIR_HOR);
	c->path=lv_obj_create(bar);lv_obj_remove_style_all(c->path);
	lv_obj_set_height(c->path,LV_SIZE_CONTENT);lv_obj_set_flex_flow(c->path,LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_grow(c->path,1);
	portal_chooser_button(bar,_("Up"),portal_chooser_up,c);
	lv_obj_t*toolbar=lv_obj_create(panel);lv_obj_remove_style_all(toolbar);
	lv_obj_set_width(toolbar,LV_PCT(100));lv_obj_set_height(toolbar,LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(toolbar,LV_FLEX_FLOW_ROW_WRAP);
	c->hidden_button=portal_chooser_button(toolbar,_("Hidden files"),portal_chooser_hidden,c);
	c->view_button=portal_chooser_button(toolbar,_("List"),portal_chooser_view,c);
	c->sort_button=portal_chooser_button(toolbar,_("Name A-Z"),portal_chooser_sort,c);
	lv_obj_t*area=lv_obj_create(panel);lv_obj_remove_style_all(area);
	lv_obj_set_width(area,LV_PCT(100));lv_obj_set_flex_grow(area,1);
	lv_obj_set_flex_flow(area,LV_FLEX_FLOW_ROW);lv_obj_set_style_pad_column(area,aux_m3_dp(8),0);
	c->places=lv_obj_create(area);lv_obj_set_width(c->places,aux_m3_dp(112));
	lv_obj_set_height(c->places,LV_SIZE_CONTENT);lv_obj_set_flex_flow(c->places,LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_all(c->places,0,0);lv_obj_set_style_pad_row(c->places,aux_m3_dp(4),0);
	portal_chooser_place_button(c->places,_("Home"),"home",c);
	portal_chooser_place_button(c->places,_("Volumes"),"volumes",c);
	portal_chooser_place_button(c->places,_("Recent"),"recent",c);
	portal_chooser_place_button(c->places,_("Root"),"root",c);
	portal_chooser_find_volumes(c);
	for(size_t i=0;i<c->volume_count;i++){
		const char*name=strrchr(c->volumes[i],'/');
		portal_chooser_place_button(c->places,name&&name[1]?name+1:c->volumes[i],
			c->volumes[i],c);
	}
	c->list=lv_obj_create(area);lv_obj_set_flex_grow(c->list,1);
	lv_obj_set_height(c->list,LV_SIZE_CONTENT);lv_obj_set_style_pad_all(c->list,0,0);
	/* Closer together than to the name below, so that arrows walk every entry first. */
	lv_obj_set_style_pad_row(c->list,aux_m3_dp(4),0);
	if(item->chooser_mode!=GUI_FILE_CHOOSER_FOLDER){
		c->filename=lv_textarea_create(panel);lv_textarea_set_one_line(c->filename,true);
		lv_obj_set_width(c->filename,LV_PCT(100));lv_textarea_set_text(c->filename,item->current_name);
		if(item->confined&&item->chooser_mode==GUI_FILE_CHOOSER_OPEN)lv_obj_add_flag(c->filename,LV_OBJ_FLAG_HIDDEN);
	}
	if(item->filter_count){
		c->filter=lv_dropdown_create(panel);
		lv_dropdown_clear_options(c->filter);
		for(size_t i=0;i<item->filter_count;i++){
			char label[GUI_FILE_CHOOSER_FILTER_NAME_MAX*2U];
			portal_chooser_filter_label(item->filters[i],label);
			lv_dropdown_add_option(c->filter,label,LV_DROPDOWN_POS_LAST);
		}
		lv_dropdown_set_selected(c->filter,0);
		lv_obj_add_event_cb(c->filter,portal_chooser_filter_changed,LV_EVENT_VALUE_CHANGED,c);
	}
	lv_obj_t*footer=lv_obj_create(panel);lv_obj_remove_style_all(footer);
	lv_obj_set_width(footer,LV_PCT(100));lv_obj_set_flex_flow(footer,LV_FLEX_FLOW_ROW_WRAP);
	c->selection_label=aux_m3_text(footer,AUX_M3_TEXT_BODY_SMALL,"");
	portal_chooser_button(footer,_("Cancel"),portal_chooser_cancel,c);
	portal_chooser_button(footer,item->chooser_mode==GUI_FILE_CHOOSER_OPEN?_("Open"):
		item->chooser_mode==GUI_FILE_CHOOSER_SAVE?_("Save"):_("Select folder"),portal_chooser_accept,c);
	/* The shell's keyboard types injected keys, which this window refuses. */
	if(c->filename&&!(item->confined&&item->chooser_mode==GUI_FILE_CHOOSER_OPEN)&&
		(c->keyboard=lv_keyboard_create(panel))){
		lv_obj_set_size(c->keyboard,LV_PCT(100),aux_m3_dp(186));
		lv_obj_add_flag(c->keyboard,LV_OBJ_FLAG_HIDDEN);
		lv_keyboard_set_textarea(c->keyboard,c->filename);
		/* Set by the line above; hiding an object in this state moves the focus. */
		lv_obj_remove_state(c->keyboard,LV_STATE_FOCUSED);
		lv_obj_add_event_cb(c->filename,portal_chooser_type,LV_EVENT_CLICKED,c);
		lv_obj_add_event_cb(c->filename,portal_chooser_type,LV_EVENT_READY,c);
		lv_obj_add_event_cb(c->filename,portal_chooser_type,LV_EVENT_CANCEL,c);
		lv_obj_add_event_cb(c->keyboard,portal_chooser_type,LV_EVENT_CANCEL,c);
	}
	if(portal_chooser_render(c)<0)goto fail;
	if(aux_lv_window_present(c->window)<0)goto fail;
	if((s->ops?0:gui_wm_client_show_modal(NULL,aux_lv_window_id(c->window)))<0)goto fail;
	s->chooser=c;s->window=c->window;
	return 0;
fail:
	if(c->filter_compiled)regfree(&c->filter_expression);
	if(c->overwrite_fd>=0)close(c->overwrite_fd),c->overwrite_fd=-1;
	c->overwrite_name[0]=0;
	if(c->dir_fd>=0)close(c->dir_fd),c->dir_fd=-1;
	portal_chooser_clear_selection(c);
	if(c->window)aux_lv_window_destroy(c->window);
	free(c);return -1;
}

void portal_chooser_close(portal*s){
	portal_chooser*c=s?s->chooser:NULL;
	if(!c)return;
	s->chooser=NULL;
	if(c->filter_compiled)regfree(&c->filter_expression);
	portal_chooser_drop_write(c);
	if(c->overwrite_fd>=0)close(c->overwrite_fd),c->overwrite_fd=-1;
	c->overwrite_name[0]=0;
	if(c->dir_fd>=0)close(c->dir_fd),c->dir_fd=-1;
	portal_chooser_clear_selection(c);
	if(c->window&&aux_lv_window_alive(c->window))aux_lv_window_destroy(c->window);
	s->window=NULL;
	free(c);
}

static int chooser_reply(portal*s,portal_item*item,bool accepted){
	ipcbus_writer*writer;
	portal_chooser*c=s?s->chooser:NULL;
	int fds[GUI_FILE_CHOOSER_FILES_MAX];
	char(*uris)[GUI_FILE_CHOOSER_URI_MAX]=NULL;
	size_t count=0;
	if(item->chooser_error){errno=item->chooser_error;return -1;}
	if(c&&item==&s->items[0]&&c->error){errno=c->error;return -1;}
	if(accepted&&item->writable){
		if(!c||c->write_fd<0||(item->chooser_mode==GUI_FILE_CHOOSER_OPEN&&c->selected_count!=1)){
			errno=EACCES;return -1;
		}
		if((fds[0]=fcntl(c->write_fd,F_DUPFD_CLOEXEC,3))<0)return -1;
		count=1;
		/* What the user let this caller change is not passed on through a URI. */
		if(item->chooser_mode==GUI_FILE_CHOOSER_OPEN)portal_chooser_recent_add(c,c->selected[0].path);
	}else if(accepted){
		if(item->chooser_mode==GUI_FILE_CHOOSER_OPEN){
			if(!c||!c->selected_count||c->selected_count>GUI_FILE_CHOOSER_FILES_MAX){
				errno=EINVAL;return -1;
			}
			count=c->selected_count;
		}else{
			if(!c||c->overwrite_fd<0){errno=EACCES;return -1;}
			count=1;
			fds[0]=c->overwrite_fd,c->overwrite_fd=-1;
		}
		if(item->chooser_mode==GUI_FILE_CHOOSER_OPEN&&
			!(uris=calloc(count,sizeof(*uris)))){errno=ENOMEM;return -1;}
		if(item->chooser_mode==GUI_FILE_CHOOSER_OPEN)for(size_t i=0;i<count;i++){
			fds[i]=portal_chooser_open_file(item,c->selected[i].dirfd,c->selected[i].name,O_RDONLY);
			if(fds[i]<0){int saved=errno;count=i;errno=saved;goto fail_fds;}
			if(item->package[0]&&portal_uri_document_add(s,item->bus,item->uid,item->package,
				item->task,fds[i],uris[i],sizeof(uris[i]))<0){count=i+1;goto fail_fds;}
			portal_chooser_recent_add(c,c->selected[i].path);
		}
	}
	if(!(writer=malloc(sizeof(*writer)))){errno=ENOMEM;goto fail_fds;}
	ipcbus_writer_init(writer,NULL,0);
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"accepted");ipcbus_write_bool(writer,accepted);
	ipcbus_write_key(writer,"files");ipcbus_write_array_begin(writer);
	for(size_t i=0;i<count;i++){
		ipcbus_write_map_begin(writer);
		const char*path=item->chooser_mode==GUI_FILE_CHOOSER_OPEN?
			c->selected[i].path:c->overwrite_path;
		if(item->confined)path=item->chooser_mode==GUI_FILE_CHOOSER_OPEN?c->selected[i].name:c->overwrite_name;
		ipcbus_write_key(writer,"path");ipcbus_write_string(writer,path);
		if(uris){
			ipcbus_write_key(writer,"uri");ipcbus_write_string(writer,uris[i]);
		}
		if(item->chooser_mode==GUI_FILE_CHOOSER_SAVE&&!item->writable){
			ipcbus_write_key(writer,"dirfd");ipcbus_write_fd(writer,fds[i]);
			ipcbus_write_key(writer,"name");
			ipcbus_write_string(writer,c->overwrite_name);
		}else{
			ipcbus_write_key(writer,"fd");ipcbus_write_fd(writer,fds[i]);
		}
		ipcbus_write_map_end(writer);
	}
	ipcbus_write_array_end(writer);ipcbus_write_map_end(writer);
	int result=-1;
	if(!writer->error){
		result=ipcbus_reply_writer(item->call,0,writer);
		/* Sending ends a kept call, whether or not it got there. */
		item->call=NULL;
	}
	int saved=writer->error?:errno;
	ipcbus_writer_fini(writer);free(writer);
	errno=saved;
	if(result<0)goto fail_fds;
	/* The caller has the file now. */
	if(accepted&&item->writable)c->created=false;
	for(size_t i=0;i<count;i++)close(fds[i]);
	free(uris);
	return 0;

fail_fds:;
	int error=errno;
	for(size_t i=0;i<count;i++){
		if(uris&&uris[i][0])portal_uri_document_discard(s,uris[i]);
		close(fds[i]);
	}
	free(uris);
	errno=error;
	return -1;
}

int portal_chooser_reply(portal*s,portal_item*item,bool accepted){
	if(!chooser_reply(s,item,accepted))return 0;
	/* What went wrong would tell a package about files it may not see. */
	if(item->confined)errno=EACCES;
	return -1;
}
