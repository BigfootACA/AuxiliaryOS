/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"launcher-apps.h"
#include<gui/i18n.h>
#include<ipcbus.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdio.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

#define DESKTOP_SHELL_LAUNCHER_INITIAL_APPS 16U
#define DESKTOP_SHELL_LAUNCHER_DIRECTORY_BUFFER 4096U
#define DESKTOP_SHELL_LAUNCHER_PATH_MAX 512U

typedef struct desktop_shell_launcher_dirent64{
	uint64_t inode;
	int64_t offset;
	uint16_t record_length;
	uint8_t type;
	char name[];
}desktop_shell_launcher_dirent64;

static int desktop_shell_launcher_apps_reserve(
	desktop_shell_launcher_apps*apps,size_t required
){
	desktop_shell_launcher_app*items;
	size_t*filtered;
	size_t capacity;
	if(required<=apps->capacity)return 0;
	capacity=apps->capacity?:DESKTOP_SHELL_LAUNCHER_INITIAL_APPS;
	while(capacity<required){
		if(capacity>SIZE_MAX/2U){capacity=required;break;}
		capacity*=2U;
	}
	if(capacity>SIZE_MAX/sizeof(*items)||capacity>SIZE_MAX/sizeof(*filtered)){
		errno=EOVERFLOW;
		return -1;
	}
	if(!(items=calloc(capacity,sizeof(*items))))return -1;
	if(!(filtered=calloc(capacity,sizeof(*filtered)))){
		free(items);
		return -1;
	}
	if(apps->count)memcpy(items,apps->items,apps->count*sizeof(*items));
	if(apps->filtered_count)
		memcpy(filtered,apps->filtered,apps->filtered_count*sizeof(*filtered));
	free(apps->items);
	free(apps->filtered);
	apps->items=items,apps->filtered=filtered,apps->capacity=capacity;
	return 0;
}

static void desktop_shell_launcher_app_free(desktop_shell_launcher_app*app){
	free(app->id);
	free(app->name);
	free(app->program);
	free(app->label);
	free(app->icon);
	free(app->program_args);
	free(app->localized_names);
	for(size_t index=0;index<app->mime_type_count;index++)free(app->mime_types[index]);
	free(app->mime_types);
	*app=(desktop_shell_launcher_app){0};
}

/* A copy of entry with strings of its own; false and errno on failure. */
static bool desktop_shell_launcher_app_copy(desktop_shell_launcher_app*copy,const desktop_shell_launcher_app*entry){
	*copy=(desktop_shell_launcher_app){0};
	if((entry->id&&!(copy->id=strdup(entry->id)))||
		(entry->name&&!(copy->name=strdup(entry->name)))||
		!(copy->program=strdup(entry->program))||
		(entry->label&&!(copy->label=strdup(entry->label)))||
	(entry->icon&&!(copy->icon=strdup(entry->icon)))||
	(entry->program_args&&!(copy->program_args=strdup(entry->program_args)))){
		desktop_shell_launcher_app_free(copy);
		errno=ENOMEM;
		return false;
	}
	copy->capabilities=entry->capabilities;
	copy->groups=entry->groups;
	copy->system=entry->system;
	if(entry->mime_type_count){
		if(entry->mime_type_count>SIZE_MAX/sizeof(*copy->mime_types)){
			desktop_shell_launcher_app_free(copy);errno=EOVERFLOW;return false;
		}
		if(!(copy->mime_types=calloc(entry->mime_type_count,sizeof(*copy->mime_types))))goto fail;
		for(copy->mime_type_count=0;copy->mime_type_count<entry->mime_type_count;copy->mime_type_count++)
			if(!(copy->mime_types[copy->mime_type_count]=strdup(entry->mime_types[copy->mime_type_count])))goto fail;
	}
	if(entry->localized_name_count){
		if(entry->localized_name_count>SIZE_MAX/sizeof(*copy->localized_names))goto fail;
		if(!(copy->localized_names=calloc(entry->localized_name_count,
			sizeof(*copy->localized_names))))goto fail;
		memcpy(copy->localized_names,entry->localized_names,
			entry->localized_name_count*sizeof(*copy->localized_names));
		copy->localized_name_count=entry->localized_name_count;
	}
	return true;
fail:
	desktop_shell_launcher_app_free(copy);
	errno=ENOMEM;
	return false;
}

int desktop_shell_launcher_apps_add_entry(
	desktop_shell_launcher_apps*apps,const desktop_shell_launcher_app*entry
){
	desktop_shell_launcher_app copy;
	if(!apps||!entry||!entry->program||!entry->program[0]||
	   !((entry->name&&entry->name[0])||(entry->label&&entry->label[0]))){
		errno=EINVAL;
		return -1;
	}
	if(!desktop_shell_launcher_app_copy(&copy,entry))return -1;
	for(size_t index=0;index<apps->count;index++)if(!strcmp(apps->items[index].program,entry->program)){
		if(apps->items[index].system&&!entry->system){
			desktop_shell_launcher_app_free(&copy);
			return 0;
		}
		desktop_shell_launcher_app_free(&apps->items[index]);
		apps->items[index]=copy;
		return 0;
	}
	if(apps->count==SIZE_MAX||desktop_shell_launcher_apps_reserve(apps,apps->count+1U)<0){
		if(apps->count==SIZE_MAX)errno=EOVERFLOW;
		desktop_shell_launcher_app_free(&copy);
		return -1;
	}
	apps->items[apps->count++]=copy;
	return 0;
}

int desktop_shell_launcher_apps_add(
	desktop_shell_launcher_apps*apps,const char*name,const char*program
){
	char*program_copy;
	if(!apps||!name||!name[0]||!program||!program[0]){errno=EINVAL;return -1;}
	/* An application named again runs the new program, keeping its place. */
	for(size_t index=0;index<apps->count;index++)if(
		(apps->items[index].name&&!strcmp(apps->items[index].name,name))||
		(apps->items[index].label&&!strcmp(apps->items[index].label,name))){
		/* A system entry keeps its program and grant. */
		if(apps->items[index].system){
			errno=EPERM;
			return -1;
		}
		if(!(program_copy=strdup(program)))return -1;
		free(apps->items[index].program);
		apps->items[index].program=program_copy;
		return 0;
	}
	return desktop_shell_launcher_apps_add_entry(apps,&(desktop_shell_launcher_app){
		.label=(char*)name,
		.program=(char*)program,
	});
}

int desktop_shell_launcher_apps_add_spec(
	desktop_shell_launcher_apps*apps,const char*spec
){
	const char*separator;
	char*name;
	size_t length;
	int result;
	if(!apps||!spec||!(separator=strchr(spec,'='))||separator==spec||!separator[1]){
		errno=EINVAL;
		return -1;
	}
	length=(size_t)(separator-spec);
	if(!(name=malloc(length+1U)))return -1;
	memcpy(name,spec,length),name[length]=0;
	result=desktop_shell_launcher_apps_add(apps,name,separator+1);
	free(name);
	return result;
}

/* Only an entry the system image ships directly in its applications directory. */
static bool desktop_shell_launcher_system_entry(const char*path){
	static const char prefix[]=DESKTOP_SHELL_APPLICATIONS_DIR "/";
	const char*name;
	if(strncmp(path,prefix,sizeof(prefix)-1U))
		return false;
	name=path+sizeof(prefix)-1U;
	return name[0]&&name[0]!='.'&&!strchr(name,'/');
}

int desktop_shell_launcher_apps_load(desktop_shell_launcher_apps*apps,const char*path){
	gui_desktop_entry*parsed;
	char*mime_types[GUI_DESKTOP_ENTRY_MIME_MAX];
	const char*label=NULL;
	int result,saved;
	if(!apps||!path){errno=EINVAL;return -1;}
	bool system=desktop_shell_launcher_system_entry(path);
	if(!(parsed=calloc(1,sizeof(*parsed))))return -1;
	if(gui_desktop_entry_load(parsed,path)<0){saved=errno;free(parsed);errno=saved;return -1;}
	for(size_t index=0;index<parsed->mime_type_count;index++)
		mime_types[index]=parsed->mime_types[index];
	for(size_t index=0;index<apps->count;index++)
		if(!strcmp(apps->items[index].program,parsed->program)){
			label=apps->items[index].label;break;
		}
	result=desktop_shell_launcher_apps_add_entry(apps,&(desktop_shell_launcher_app){
		.id=parsed->id,.name=parsed->name[0]?parsed->name:NULL,
		.program=parsed->program,.label=(char*)label,.icon=parsed->icon[0]?parsed->icon:NULL,
		.localized_names=parsed->localized,.localized_name_count=parsed->localized_count,
		.mime_types=mime_types,.mime_type_count=parsed->mime_type_count,
		.capabilities=system?parsed->capabilities:0,
		.groups=system?parsed->groups:0,
		.system=system,
	});
	saved=errno;free(parsed);errno=saved;
	return result;
}

static int desktop_shell_launcher_name_order(const void*left,const void*right){
	return strcmp(*(char*const*)left,*(char*const*)right);
}

static bool desktop_shell_launcher_is_entry(const char*name){
	size_t length=strlen(name);
	return name[0]!='.'&&length>8&&!strcmp(name+length-8,".desktop");
}

int desktop_shell_launcher_apps_load_dir(desktop_shell_launcher_apps*apps,const char*dir){
	char**names=NULL,**grown,path[DESKTOP_SHELL_LAUNCHER_PATH_MAX];
	size_t count=0,capacity=0;
	uint8_t*buffer;
	ssize_t length;
	int fd,result=0;
	if(!apps||!dir){errno=EINVAL;return -1;}
	if((fd=open(dir,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return -1;
	if(!(buffer=malloc(DESKTOP_SHELL_LAUNCHER_DIRECTORY_BUFFER))){
		close(fd);
		return -1;
	}
	while((length=getdents64(fd,buffer,DESKTOP_SHELL_LAUNCHER_DIRECTORY_BUFFER))>0){
		for(size_t offset=0;offset+offsetof(desktop_shell_launcher_dirent64,name)<(size_t)length;){
			desktop_shell_launcher_dirent64*entry=(desktop_shell_launcher_dirent64*)(buffer+offset);
			if(!entry->record_length||offset+entry->record_length>(size_t)length)break;
			offset+=entry->record_length;
			if(!desktop_shell_launcher_is_entry(entry->name))continue;
			if(count==capacity){
				capacity=capacity?capacity*2U:16U;
				if(!(grown=realloc(names,capacity*sizeof(*names)))){result=-1;goto done;}
				names=grown;
			}
			if(!(names[count]=strdup(entry->name))){result=-1;goto done;}
			count++;
		}
	}
	if(length<0)result=-1;
	else{
		qsort(names,count,sizeof(*names),desktop_shell_launcher_name_order);
		for(size_t index=0;index<count;index++){
			if(snprintf(path,sizeof(path),"%s/%s",dir,names[index])>=(int)sizeof(path))continue;
			if(desktop_shell_launcher_apps_load(apps,path)<0){
				if(errno==ENOMSG)continue;
				fprintf(stderr,"desktop-shell: %s: %s\n",path,strerror(errno));
				result=-1;break;
			}
		}
	}
	done:
	for(size_t index=0;index<count;index++)free(names[index]);
	free(names);
	free(buffer);
	close(fd);
	return result;
}

int desktop_shell_launcher_apps_add_registry(
	desktop_shell_launcher_apps*apps,const char*id,const char*name,
	const char*exec,const char*icon,const char*descriptor
){
	int result=-1;
	if(!apps||!id||!id[0]||!name||!name[0]||!exec||
		strncmp(exec,"/bin/pkgd pkg ",14)){errno=EINVAL;return -1;}
	if(descriptor){
		gui_desktop_entry*parsed=calloc(1,sizeof(*parsed));
		char*mime_types[GUI_DESKTOP_ENTRY_MIME_MAX];
		if(!parsed||gui_desktop_entry_load(parsed,descriptor)<0){free(parsed);return -1;}
		for(size_t index=0;index<parsed->mime_type_count;index++)
			mime_types[index]=parsed->mime_types[index];
		result=desktop_shell_launcher_apps_add_entry(apps,&(desktop_shell_launcher_app){
			.id=(char*)id,.name=parsed->name[0]?parsed->name:NULL,.label=(char*)name,
			.program=(char*)exec,.icon=parsed->icon[0]?parsed->icon:(char*)icon,
			.localized_names=parsed->localized,.localized_name_count=parsed->localized_count,
			.mime_types=mime_types,.mime_type_count=parsed->mime_type_count,
		});
		free(parsed);
		return result;
	}
	return desktop_shell_launcher_apps_add_entry(apps,&(desktop_shell_launcher_app){
		.id=(char*)id,.label=(char*)name,.program=(char*)exec,.icon=(char*)icon,
	});
}

static int registry_add(desktop_shell_launcher_apps*apps,ipcbus_view item){
	char*id_copy=NULL,*name_copy=NULL,*exec_copy=NULL,*icon_copy=NULL,*descriptor_copy=NULL;int result=-1;
	size_t id_length;
	size_t name_length,exec_length,icon_length,descriptor_length;
	const char*id=ipcbus_view_string(ipcbus_view_get(item,"id"),&id_length);
	const char*name=ipcbus_view_string(ipcbus_view_get(item,"name"),&name_length);
	const char*exec=ipcbus_view_string(ipcbus_view_get(item,"exec"),&exec_length);
	const char*icon=ipcbus_view_string(ipcbus_view_get(item,"icon"),&icon_length);
	const char*descriptor=ipcbus_view_string(ipcbus_view_get(item,"descriptor"),&descriptor_length);
	if(!id||!id_length||memchr(id,0,id_length)){errno=EINVAL;return -1;}
	bool builtin=false;
	if(ipcbus_view_bool(ipcbus_view_get(item,"builtin"),&builtin)&&builtin){
		char path[DESKTOP_SHELL_LAUNCHER_PATH_MAX];
		if(id_length>=GUI_DESKTOP_ENTRY_ID_MAX||
		   strspn(id,"abcdefghijklmnopqrstuvwxyz0123456789-_")!=id_length||
		   snprintf(path,sizeof(path),"/kifs/share/auxiliaryos/apps/%s.desktop",id)>=
			(int)sizeof(path)){errno=EINVAL;return -1;}
		return desktop_shell_launcher_apps_load(apps,path);
	}
	if(!name||!exec||strncmp(exec,"/bin/pkgd pkg ",14)){errno=EINVAL;return -1;}
	if(!(id_copy=strndup(id,id_length))||
		!(name_copy=strndup(name,name_length))||!(exec_copy=strndup(exec,exec_length)))goto done;
	if(icon&&!(icon_copy=strndup(icon,icon_length)))goto done;
	if(descriptor&&(!(descriptor_copy=strndup(descriptor,descriptor_length))||
	   memchr(descriptor_copy,0,descriptor_length)))goto done;
	result=desktop_shell_launcher_apps_add_registry(
		apps,id_copy,name_copy,exec_copy,icon_copy,descriptor_copy
	);
done:
	free(id_copy);free(name_copy);free(exec_copy);free(icon_copy);free(descriptor_copy);return result;
}

int desktop_shell_launcher_apps_load_registry(desktop_shell_launcher_apps*apps){
	int bus,saved;ipcbus_result reply={0};int result=-1;
	if(!apps){errno=EINVAL;return -1;}
	if((bus=ipcbus_create())<0)return -1;
	if(ipcbus_call_method(bus,"/system/apps","Enumerate",NULL,&reply)<0){
		if(errno==ENOENT)result=0;
		goto done;
	}
	if(reply.status<0){errno=-reply.status;goto done;}
	for(size_t i=0;i<ipcbus_view_count(reply.value);i++)
		if(registry_add(apps,ipcbus_view_at(reply.value,i))<0)goto done;
	result=0;
done:
	saved=errno;ipcbus_result_release(bus,&reply);ipcbus_destroy(bus);errno=saved;return result;
}

const char*desktop_shell_launcher_app_title(const desktop_shell_launcher_app*app){
	const char*name;
	if(!app)return "";
	name=gui_desktop_entry_name_list(app->name,app->localized_names,
		app->localized_name_count,gui_i18n_get_locale());
	if(name)return name;
	return app->label?app->label:"";
}

static unsigned char desktop_shell_launcher_fold(unsigned char value){
	if(value>='A'&&value<='Z')return (unsigned char)(value-'A'+'a');
	return value;
}

static bool desktop_shell_launcher_matches(const char*name,const char*query){
	if(!query[0])return true;
	for(size_t start=0;name[start];start++){
		size_t offset=0;
		while(query[offset]&&name[start+offset]&&
			desktop_shell_launcher_fold((unsigned char)name[start+offset])==
			desktop_shell_launcher_fold((unsigned char)query[offset]))offset++;
		if(!query[offset])return true;
	}
	return false;
}

void desktop_shell_launcher_apps_filter(
	desktop_shell_launcher_apps*apps,const char*query
){
	if(!apps)return;
	if(!query)query="";
	apps->filtered_count=0;
	/* An application is found by the name it shows and by the name its entry gives. */
	for(size_t index=0;index<apps->count;index++){
		desktop_shell_launcher_app*app=&apps->items[index];
		bool match=desktop_shell_launcher_matches(desktop_shell_launcher_app_title(app),query)||
			(app->name&&desktop_shell_launcher_matches(app->name,query))||
			(app->label&&desktop_shell_launcher_matches(app->label,query));
		for(size_t name=0;!match&&name<app->localized_name_count;name++)
			match=desktop_shell_launcher_matches(app->localized_names[name].name,query);
		if(match)apps->filtered[apps->filtered_count++]=index;
	}
}

void desktop_shell_launcher_apps_clear(desktop_shell_launcher_apps*apps){
	if(!apps)return;
	for(size_t index=0;index<apps->count;index++)desktop_shell_launcher_app_free(&apps->items[index]);
	free(apps->items);
	free(apps->filtered);
	*apps=(desktop_shell_launcher_apps){0};
}

bool desktop_shell_program_is(const char*program,const char*path){
	static const char kifs[]="/kifs";
	if(!program||!path)
		return false;
	if(!strcmp(program,path))
		return true;
	return !strncmp(program,kifs,sizeof(kifs)-1U)&&!strcmp(program+sizeof(kifs)-1U,path);
}
