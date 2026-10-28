/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"launcher-apps.h"
#include<ipcbus.h>
#include<libintl.h>
#include<mxml.h>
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
	free(app->name);
	free(app->program);
	free(app->domain);
	free(app->icon);
	free(app->program_args);
	for(size_t index=0;index<app->mime_type_count;index++)free(app->mime_types[index]);
	free(app->mime_types);
	*app=(desktop_shell_launcher_app){0};
}

/* A copy of entry with strings of its own; false and errno on failure. */
static bool desktop_shell_launcher_app_copy(desktop_shell_launcher_app*copy,const desktop_shell_launcher_app*entry){
	*copy=(desktop_shell_launcher_app){0};
	if(!(copy->name=strdup(entry->name))||!(copy->program=strdup(entry->program))||
		(entry->domain&&!(copy->domain=strdup(entry->domain)))||
	(entry->icon&&!(copy->icon=strdup(entry->icon)))||
	(entry->program_args&&!(copy->program_args=strdup(entry->program_args)))){
		desktop_shell_launcher_app_free(copy);
		errno=ENOMEM;
		return false;
	}
	if(entry->mime_type_count){
		if(!(copy->mime_types=calloc(entry->mime_type_count,sizeof(*copy->mime_types))))goto fail;
		for(copy->mime_type_count=0;copy->mime_type_count<entry->mime_type_count;copy->mime_type_count++)
			if(!(copy->mime_types[copy->mime_type_count]=strdup(entry->mime_types[copy->mime_type_count])))goto fail;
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
	if(!apps||!entry||!entry->name||!entry->name[0]||!entry->program||!entry->program[0]){
		errno=EINVAL;
		return -1;
	}
	if(!desktop_shell_launcher_app_copy(&copy,entry))return -1;
	for(size_t index=0;index<apps->count;index++)if(!strcmp(apps->items[index].program,entry->program)){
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
	for(size_t index=0;index<apps->count;index++)if(!strcmp(apps->items[index].name,name)){
		if(!(program_copy=strdup(program)))return -1;
		free(apps->items[index].program);
		apps->items[index].program=program_copy;
		return 0;
	}
	return desktop_shell_launcher_apps_add_entry(apps,&(desktop_shell_launcher_app){
		.name=(char*)name,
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

/* The text of the first <tag> under element, or NULL. */
static const char*desktop_shell_launcher_xml_text(mxml_node_t*element,const char*tag){
	mxml_node_t*node=mxmlFindElement(element,element,tag,NULL,NULL,MXML_DESCEND_FIRST);
	const char*text=node?mxmlGetOpaque(node):NULL;
	return text&&text[0]?text:NULL;
}

int desktop_shell_launcher_apps_load(desktop_shell_launcher_apps*apps,const char*path){
	desktop_shell_launcher_app entry;
	mxml_node_t*tree,*root,*node;
	int fd,status,result=-1;
	if(!apps||!path){errno=EINVAL;return -1;}
	fd=open(path,O_RDONLY|O_CLOEXEC);
	if(fd<0)return -1;
	tree=mxmlLoadFdStatus(NULL,fd,MXML_OPAQUE_CALLBACK,&status);
	close(fd);
	if(!tree||status!=1){
		if(tree)mxmlDelete(tree);
		errno=EINVAL;
		return -1;
	}
	root=mxmlGetElement(tree)&&!strcmp(mxmlGetElement(tree),"application")?tree:
		mxmlFindElement(tree,tree,"application",NULL,NULL,MXML_DESCEND_FIRST);
	entry=(desktop_shell_launcher_app){
		.name=root?(char*)desktop_shell_launcher_xml_text(root,"name"):NULL,
		.program=root?(char*)desktop_shell_launcher_xml_text(root,"exec"):NULL,
		.domain=root?(char*)mxmlElementGetAttr(root,"domain"):NULL,
		.icon=root?(char*)desktop_shell_launcher_xml_text(root,"icon"):NULL,
	};
	if(root&&entry.program&&!strncmp(entry.program,"pkgd:",5)){
		char command[DESKTOP_SHELL_LAUNCHER_PATH_MAX];int length;
		length=snprintf(command,sizeof(command),"%s",entry.program);
		if(length<0||(size_t)length>=sizeof(command)){errno=EOVERFLOW;result=-1;goto free_entry;}
		entry.program=command;
	}
	if(root)for(node=mxmlFindElement(root,root,"mimetype",NULL,NULL,MXML_DESCEND_FIRST);node;
		node=mxmlFindElement(node,root,"mimetype",NULL,NULL,MXML_NO_DESCEND)){
		const char*type=mxmlGetOpaque(node);char**grown;
		if(!type||!type[0])continue;
		grown=realloc(entry.mime_types,(entry.mime_type_count+1U)*sizeof(*entry.mime_types));
		if(!grown){errno=ENOMEM;result=-1;break;}
		entry.mime_types=grown;
		if(!(entry.mime_types[entry.mime_type_count++]=strdup(type))){errno=ENOMEM;result=-1;break;}
	}
free_entry:
	/* Only a program named by its whole path is run. */
	if(!entry.name||!entry.program||entry.program[0]!='/')errno=EINVAL;
	else result=desktop_shell_launcher_apps_add_entry(apps,&entry);
	for(size_t index=0;index<entry.mime_type_count;index++)free(entry.mime_types[index]);
	free(entry.mime_types);
	mxmlDelete(tree);
	return result;
}

static int desktop_shell_launcher_name_order(const void*left,const void*right){
	return strcmp(*(char*const*)left,*(char*const*)right);
}

static bool desktop_shell_launcher_is_entry(const char*name){
	size_t length=strlen(name);
	return name[0]!='.'&&length>4&&!strcmp(name+length-4,".xml");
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
			if(desktop_shell_launcher_apps_load(apps,path)<0)
				fprintf(stderr,"desktop-shell: %s: %s\n",path,strerror(errno));
		}
	}
	done:
	for(size_t index=0;index<count;index++)free(names[index]);
	free(names);
	free(buffer);
	close(fd);
	return result;
}

static int registry_add(desktop_shell_launcher_apps*apps,ipcbus_view item){
	char*name_copy=NULL,*exec_copy=NULL,*icon_copy=NULL;int result=-1;
	size_t name_length,exec_length,icon_length;
	const char*name=ipcbus_view_string(ipcbus_view_get(item,"name"),&name_length);
	const char*exec=ipcbus_view_string(ipcbus_view_get(item,"exec"),&exec_length);
	const char*icon=ipcbus_view_string(ipcbus_view_get(item,"icon"),&icon_length);
	if(!name||!exec||strncmp(exec,"/bin/pkg ",9)){errno=EINVAL;return -1;}
	if(!(name_copy=strndup(name,name_length))||!(exec_copy=strndup(exec,exec_length)))goto done;
	if(icon&&!(icon_copy=strndup(icon,icon_length)))goto done;
	desktop_shell_launcher_app entry={.name=name_copy,.program=exec_copy,.icon=icon_copy};
	result=desktop_shell_launcher_apps_add_entry(apps,&entry);
done:
	free(name_copy);free(exec_copy);free(icon_copy);return result;
}

int desktop_shell_launcher_apps_load_registry(desktop_shell_launcher_apps*apps){
	int bus;ipcbus_result reply={0};int result=-1;
	if(!apps){errno=EINVAL;return -1;}
	if((bus=ipcbus_create())<0)return -1;
	if(ipcbus_call_method(bus,"/system/apps","Enumerate",NULL,&reply)<0||reply.status<0)goto done;
	for(size_t i=0;i<ipcbus_view_count(reply.value);i++)
		if(registry_add(apps,ipcbus_view_at(reply.value,i))<0)goto done;
	result=0;
done:
	ipcbus_result_release(bus,&reply);ipcbus_destroy(bus);return result;
}

const char*desktop_shell_launcher_app_title(const desktop_shell_launcher_app*app){
	if(!app||!app->name)return "";
	return app->domain?dgettext(app->domain,app->name):app->name;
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
	for(size_t index=0;index<apps->count;index++)
		if(desktop_shell_launcher_matches(desktop_shell_launcher_app_title(&apps->items[index]),query)||
			desktop_shell_launcher_matches(apps->items[index].name,query))
			apps->filtered[apps->filtered_count++]=index;
}

void desktop_shell_launcher_apps_clear(desktop_shell_launcher_apps*apps){
	if(!apps)return;
	for(size_t index=0;index<apps->count;index++)desktop_shell_launcher_app_free(&apps->items[index]);
	free(apps->items);
	free(apps->filtered);
	*apps=(desktop_shell_launcher_apps){0};
}
