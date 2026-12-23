/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/app-registry.h>
#include<gui/app-launcher.h>
#include<gui/i18n.h>
#include<errno.h>
#include<fcntl.h>
#include<ipcbus.h>
#include<limits.h>
#include<poll.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>
#include<sys/capability.h>

typedef struct registry_server registry_server;
typedef struct registry_method registry_method;
typedef struct registry_dirent64 registry_dirent64;

#define APP_REGISTRY_DIRECTORY_BUFFER 4096U
#define APP_REGISTRY_PACKAGE_PROGRAM "/bin/pkgd"

struct registry_dirent64{
	uint64_t inode;
	int64_t offset;
	uint16_t record_length;
	uint8_t type;
	char name[];
};

struct registry_server{
	gui_app_registry*registry;
	int property,changed;
};

struct registry_method{
	registry_server*server;
	const char*name;
};

static void registry_entry_clear_types(gui_app_registry_entry*entry);

static int registry_reserve(gui_app_registry*registry,size_t required){
	gui_app_registry_entry*items;
	size_t capacity=registry->capacity?:16U;
	if(required>GUI_APP_REGISTRY_LIMIT){errno=E2BIG;return -1;}
	if(required<=registry->capacity)return 0;
	while(capacity<required){
		if(capacity>GUI_APP_REGISTRY_LIMIT/2U){capacity=GUI_APP_REGISTRY_LIMIT;break;}
		capacity*=2U;
	}
	if(capacity>SIZE_MAX/sizeof(*items)){errno=EOVERFLOW;return -1;}
	if(!(items=calloc(capacity,sizeof(*items))))return -1;
	if(registry->count)memcpy(items,registry->items,registry->count*sizeof(*items));
	free(registry->items);registry->items=items;registry->capacity=capacity;
	return 0;
}

bool gui_app_registry_id_valid(const char*id){
	if(!id||!id[0]||strnlen(id,GUI_APP_REGISTRY_ID_MAX)>=GUI_APP_REGISTRY_ID_MAX||
		!((*id>='a'&&*id<='z')||(*id>='0'&&*id<='9')))return false;
	for(const char*p=id+1;*p;p++)if(!((*p>='a'&&*p<='z')||
		(*p>='0'&&*p<='9')||*p=='.'||*p=='_'||*p=='-'))return false;
	return true;
}

void gui_app_registry_entry_clear(gui_app_registry_entry*entry){
	if(!entry)return;
	free(entry->id);free(entry->name);free(entry->program);free(entry->icon);
	free(entry->activity);free(entry->localized_names);
	for(size_t index=0;index<entry->media_type_count;index++)free(entry->media_types[index]);
	free(entry->media_types);*entry=(gui_app_registry_entry){0};
}

const char*gui_app_registry_entry_title(
	const gui_app_registry_entry*entry,const char*locale
){
	const char*title;
	if(!entry)return "";
	title=gui_desktop_entry_name_list(entry->name,entry->localized_names,
		entry->localized_name_count,locale);
	return title?title:"";
}

void gui_app_registry_clear(gui_app_registry*registry){
	if(!registry)return;
	for(size_t index=0;index<registry->count;index++)
		gui_app_registry_entry_clear(&registry->items[index]);
	free(registry->items);*registry=(gui_app_registry){0};
}

static int registry_entry_add_type(gui_app_registry_entry*entry,const char*type){
	char**types;
	if(!gui_mime_type_valid(type)){errno=EINVAL;return -1;}
	for(size_t index=0;index<entry->media_type_count;index++)
		if(!strcmp(entry->media_types[index],type)){errno=EEXIST;return -1;}
	if(entry->media_type_count==entry->media_type_capacity){
		size_t capacity=entry->media_type_capacity?:4U;
		if(capacity>SIZE_MAX/2U||capacity*2U>SIZE_MAX/sizeof(*types)){
			errno=EOVERFLOW;return -1;
		}
		capacity*=2U;
		if(!(types=realloc(entry->media_types,capacity*sizeof(*types))))return -1;
		entry->media_types=types;entry->media_type_capacity=capacity;
	}
	types=entry->media_types;
	if(!(types[entry->media_type_count]=strdup(type)))return -1;
	entry->media_type_count++;
	return 0;
}

static int registry_program_validate(const char*program){
	char*component;
	const char*part;
	struct stat status;
	size_t length,used=1;
	int result=-1,saved;
	if(!program||program[0]!='/'||
		(length=strnlen(program,GUI_APP_LAUNCHER_PATH_MAX))==0||
		length>=GUI_APP_LAUNCHER_PATH_MAX){errno=EINVAL;return -1;}
	if(!(component=malloc(GUI_APP_LAUNCHER_PATH_MAX)))return -1;
	component[0]='/';component[1]=0;part=program+1;
	for(const char*end=part;;end++)if(*end=='/'||!*end){
		size_t count=(size_t)(end-part);
		if(!count||(count==1&&part[0]=='.')||
			(count==2&&part[0]=='.'&&part[1]=='.')){errno=EINVAL;break;}
		if(used>1){
			if(used+1U+count>=GUI_APP_LAUNCHER_PATH_MAX){errno=ENAMETOOLONG;break;}
			component[used++]='/';
		}else if(used+count>=GUI_APP_LAUNCHER_PATH_MAX){errno=ENAMETOOLONG;break;}
		memcpy(component+used,part,count);used+=count;component[used]=0;
		if(lstat(component,&status)<0)break;
		if(!*end){
			if(!S_ISREG(status.st_mode)||status.st_uid!=0||
				!(status.st_mode&(S_IXUSR|S_IXGRP|S_IXOTH))){errno=EACCES;break;}
			result=0;break;
		}
		if(!S_ISDIR(status.st_mode)){errno=EACCES;break;}
		part=end+1;
		if(!*part){errno=EINVAL;break;}
	}
	saved=errno;free(component);errno=saved;return result;
}

int gui_app_registry_entry_copy(
	gui_app_registry_entry*copy,const gui_app_registry_entry*entry
){
	if(!copy||!entry){errno=EINVAL;return -1;}
	if(!gui_app_registry_id_valid(entry->id)||!entry->name||!entry->name[0]||
		(entry->icon&&(!entry->icon[0]||
			strnlen(entry->icon,GUI_APP_REGISTRY_ID_MAX)>=GUI_APP_REGISTRY_ID_MAX))||
		entry->media_type_count>64U||entry->localized_name_count>GUI_DESKTOP_ENTRY_NAMES_MAX||
		(entry->media_type_count&&!entry->media_types)){errno=EINVAL;return -1;}
	if(entry->activity){
		if(!entry->activity[0]||!entry->program||strcmp(entry->program,APP_REGISTRY_PACKAGE_PROGRAM)){
			errno=EINVAL;return -1;
		}
	}else if(registry_program_validate(entry->program)<0)return -1;
	*copy=(gui_app_registry_entry){0};
	if(!(copy->id=strdup(entry->id))||!(copy->name=strdup(entry->name))||
		!(copy->program=strdup(entry->program))||
		(entry->activity&&!(copy->activity=strdup(entry->activity)))||
		(entry->icon&&!(copy->icon=strdup(entry->icon))))goto fail;
	if(entry->localized_name_count){
		if(!(copy->localized_names=calloc(entry->localized_name_count,
			sizeof(*copy->localized_names))))goto fail;
		memcpy(copy->localized_names,entry->localized_names,
			entry->localized_name_count*sizeof(*copy->localized_names));
		copy->localized_name_count=entry->localized_name_count;
	}
	for(size_t index=0;index<entry->media_type_count;index++)
		if(registry_entry_add_type(copy,entry->media_types[index])<0)goto fail;
	return 0;
fail:
	gui_app_registry_entry_clear(copy);errno=errno?:ENOMEM;return -1;
}

int gui_app_registry_add(
	gui_app_registry*registry,const gui_app_registry_entry*entry
){
	gui_app_registry_entry copy;
	if(!registry||gui_app_registry_entry_copy(&copy,entry)<0)return -1;
	for(size_t index=0;index<registry->count;index++)if(
		!strcmp(registry->items[index].id,entry->id)){
		gui_app_registry_entry_clear(&registry->items[index]);
		registry->items[index]=copy;return 0;
	}
	if(registry_reserve(registry,registry->count+1U)<0){
		gui_app_registry_entry_clear(&copy);return -1;
	}
	registry->items[registry->count++]=copy;
	return 0;
}

int gui_app_registry_remove(gui_app_registry*registry,const char*id){
	if(!registry||!gui_app_registry_id_valid(id)){errno=EINVAL;return -1;}
	for(size_t index=0;index<registry->count;index++)if(!strcmp(registry->items[index].id,id)){
		gui_app_registry_entry_clear(&registry->items[index]);
		memmove(registry->items+index,registry->items+index+1U,
			(registry->count-index-1U)*sizeof(*registry->items));
		registry->count--;return 0;
	}
	errno=ENOENT;return -1;
}

const gui_app_registry_entry*gui_app_registry_find(
	const gui_app_registry*registry,const char*id
){
	if(!registry||!id)return NULL;
	for(size_t index=0;index<registry->count;index++)
		if(!strcmp(registry->items[index].id,id))return &registry->items[index];
	return NULL;
}

bool gui_app_registry_handles(
	const gui_app_registry_entry*entry,const char*media_type
){
	if(!entry||!media_type)return false;
	for(size_t index=0;index<entry->media_type_count;index++)
		if(!strcmp(entry->media_types[index],media_type))return true;
	return false;
}

/* The desktop file at path; that of a package is launched as activity of id, whatever its Exec says. */
static int registry_entry_read(
	gui_app_registry_entry*entry,const char*path,const char*id,const char*activity
){
	gui_desktop_entry*parsed_entry;
	gui_app_registry_entry parsed={0};
	int saved,result;
	if(!entry||!path){errno=EINVAL;return -1;}
	if(!(parsed_entry=calloc(1,sizeof(*parsed_entry))))return -1;
	if(gui_desktop_entry_load(parsed_entry,path)<0)goto fail_entry;
	if(!parsed_entry->name[0]){errno=EINVAL;goto fail_entry;}
	parsed=(gui_app_registry_entry){
		.id=parsed_entry->id,.name=parsed_entry->name,.program=parsed_entry->program,
		.icon=parsed_entry->icon[0]?parsed_entry->icon:NULL,
		.localized_names=parsed_entry->localized,
		.localized_name_count=parsed_entry->localized_count,
	};
	if(activity)parsed.id=(char*)id,parsed.activity=(char*)activity,
		parsed.program=APP_REGISTRY_PACKAGE_PROGRAM;
	if(parsed_entry->mime_type_count){
		if(!(parsed.media_types=calloc(parsed_entry->mime_type_count,
			sizeof(*parsed.media_types))))goto fail_entry;
		parsed.media_type_capacity=parsed_entry->mime_type_count;
		for(size_t index=0;index<parsed_entry->mime_type_count;index++){
			if(!(parsed.media_types[index]=strdup(parsed_entry->mime_types[index])))goto fail;
			parsed.media_type_count++;
		}
	}
	result=gui_app_registry_entry_copy(entry,&parsed);
	saved=errno;registry_entry_clear_types(&parsed);free(parsed_entry);errno=saved;
	return result;
fail:
	registry_entry_clear_types(&parsed);
fail_entry:
	saved=errno?:EINVAL;free(parsed_entry);errno=saved;return -1;
}

int gui_app_registry_entry_load(gui_app_registry_entry*entry,const char*path){
	return registry_entry_read(entry,path,NULL,NULL);
}

static int entry_id_order(const void*left,const void*right){
	const gui_app_registry_entry*a=left,*b=right;
	return strcmp(a->id,b->id);
}

int gui_app_registry_load_dir(gui_app_registry*registry,const char*path){
	uint8_t*buffer;
	char*filename;
	ssize_t length;
	size_t offset,name_capacity,name_length;
	int fd,result=0,saved;
	if(!registry||!path){errno=EINVAL;return -1;}
	/* An image without the directory installs no applications there. */
	if((fd=open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0)return errno==ENOENT?0:-1;
	if(!(buffer=malloc(APP_REGISTRY_DIRECTORY_BUFFER))){close(fd);return -1;}
	if(!(filename=malloc(GUI_APP_LAUNCHER_PATH_MAX))){
		free(buffer);close(fd);return -1;
	}
	for(;;){
		length=getdents64(fd,buffer,APP_REGISTRY_DIRECTORY_BUFFER);
		if(length<0){result=-1;break;}
		if(!length)break;
		for(offset=0;offset+offsetof(registry_dirent64,name)<(size_t)length;){
			registry_dirent64*item=(registry_dirent64*)(buffer+offset);
			gui_app_registry_entry entry={0};
			if(item->record_length<offsetof(registry_dirent64,name)||
				offset+item->record_length>(size_t)length){
				errno=EPROTO;result=-1;break;
			}
			offset+=item->record_length;
			name_capacity=item->record_length-(size_t)offsetof(registry_dirent64,name);
			name_length=strnlen(item->name,name_capacity);
			if(!name_length||name_length==name_capacity||item->name[0]=='.'||
				name_length<9U||strcmp(item->name+name_length-8U,".desktop"))continue;
			if(snprintf(filename,GUI_APP_LAUNCHER_PATH_MAX,"%s/%s",path,item->name)>=
				(int)GUI_APP_LAUNCHER_PATH_MAX){result=-1,errno=ENAMETOOLONG;break;}
			if(gui_app_registry_entry_load(&entry,filename)<0){
				saved=errno;
				if(saved==ENOMSG)continue;
				fprintf(stderr,"app-registry: %s: %s\n",filename,strerror(saved));
				/* One rejected entry must not hide the others. */
				if(saved!=ENOMEM)continue;
				errno=saved;result=-1;break;
			}
			if(gui_app_registry_add(registry,&entry)<0){
				gui_app_registry_entry_clear(&entry);result=-1;break;
			}
			gui_app_registry_entry_clear(&entry);
		}
		if(result<0)break;
	}
	saved=errno;free(filename);free(buffer);close(fd);errno=saved;
	if(!result)qsort(registry->items,registry->count,sizeof(*registry->items),entry_id_order);
	return result;
}

static int write_entry(ipcbus_writer*writer,const gui_app_registry_entry*entry){
	int result=ipcbus_write_map_begin(writer);
#define ENTRY_WRITE_STRING(key,value) do{ \
	if(!result)result=ipcbus_write_key(writer,key); \
	if(!result&&value)result=ipcbus_write_string(writer,value); \
	if(!result&&!value)result=ipcbus_write_null(writer); \
}while(0)
	ENTRY_WRITE_STRING("id",entry->id);
	ENTRY_WRITE_STRING("name",entry->name);
	ENTRY_WRITE_STRING("exec",entry->program);
	ENTRY_WRITE_STRING("icon",entry->icon);
	if(!result)result=ipcbus_write_key(writer,"localizedNames");
	if(!result)result=ipcbus_write_array_begin(writer);
	for(size_t index=0;!result&&index<entry->localized_name_count;index++){
		if(!result)result=ipcbus_write_map_begin(writer);
		if(!result)result=ipcbus_write_key(writer,"locale");
		if(!result)result=ipcbus_write_string(writer,entry->localized_names[index].locale);
		if(!result)result=ipcbus_write_key(writer,"name");
		if(!result)result=ipcbus_write_string(writer,entry->localized_names[index].name);
		if(!result)result=ipcbus_write_map_end(writer);
	}
	if(!result)result=ipcbus_write_array_end(writer);
	if(!result)result=ipcbus_write_key(writer,"mimeTypes");
	if(!result)result=ipcbus_write_array_begin(writer);
	for(size_t index=0;!result&&index<entry->media_type_count;index++)
		result=ipcbus_write_string(writer,entry->media_types[index]);
	if(!result)result=ipcbus_write_array_end(writer);
	if(!result)result=ipcbus_write_map_end(writer);
#undef ENTRY_WRITE_STRING
	return result;
}

static int registry_value_write(const gui_app_registry*registry,ipcbus_writer*writer){
	int result=ipcbus_write_array_begin(writer);
	for(size_t index=0;!result&&index<registry->count;index++)
		result=write_entry(writer,&registry->items[index]);
	if(!result)result=ipcbus_write_array_end(writer);
	return result;
}

static const char*view_string(ipcbus_view view){
	size_t length;
	const char*value=ipcbus_view_string(view,&length);
	return value&&!memchr(value,0,length)?value:NULL;
}

static void registry_entry_clear_types(gui_app_registry_entry*entry){
	for(size_t index=0;index<entry->media_type_count;index++)free(entry->media_types[index]);
	free(entry->media_types);
}

static int view_entry(gui_app_registry_entry*entry,ipcbus_view view){
	const char*id=view_string(ipcbus_view_get(view,"id"));
	const char*name=view_string(ipcbus_view_get(view,"name"));
	const char*program=view_string(ipcbus_view_get(view,"exec"));
	const char*icon=view_string(ipcbus_view_get(view,"icon"));
	ipcbus_view types=ipcbus_view_get(view,"mimeTypes");
	ipcbus_view names=ipcbus_view_get(view,"localizedNames");
	int saved;
	gui_app_registry_entry parsed={.id=(char*)id,.name=(char*)name,
		.program=(char*)program,.icon=(char*)icon};
	if(!id||!name||!program||ipcbus_view_type(types)!=IPCBUS_TYPE_ARRAY||
		ipcbus_view_count(types)>64U||ipcbus_view_type(names)!=IPCBUS_TYPE_ARRAY||
		ipcbus_view_count(names)>GUI_DESKTOP_ENTRY_NAMES_MAX){errno=EINVAL;return -1;}
	if(ipcbus_view_count(names)){
		if(!(parsed.localized_names=calloc(ipcbus_view_count(names),
			sizeof(*parsed.localized_names))))goto fail;
		parsed.localized_name_count=ipcbus_view_count(names);
		for(size_t index=0;index<parsed.localized_name_count;index++){
			ipcbus_view item=ipcbus_view_at(names,index);
			const char*locale=view_string(ipcbus_view_get(item,"locale"));
			const char*localized=view_string(ipcbus_view_get(item,"name"));
			if(!locale||!localized||strlen(locale)>=GUI_DESKTOP_ENTRY_LOCALE_MAX||
			   strlen(localized)>=GUI_DESKTOP_ENTRY_NAME_MAX){errno=EINVAL;goto fail;}
			strcpy(parsed.localized_names[index].locale,locale);
			strcpy(parsed.localized_names[index].name,localized);
		}
	}
	for(size_t index=0;index<ipcbus_view_count(types);index++){
		const char*type=view_string(ipcbus_view_at(types,index));
		if(registry_entry_add_type(&parsed,type)<0)goto fail;
	}
	if(gui_app_registry_entry_copy(entry,&parsed)<0)goto fail;
	registry_entry_clear_types(&parsed);free(parsed.localized_names);return 0;
fail:
	saved=errno;registry_entry_clear_types(&parsed);free(parsed.localized_names);errno=saved;return -1;
}

static int registry_value_read(gui_app_registry*registry,ipcbus_view view){
	gui_app_registry parsed={0};
	if(ipcbus_view_type(view)!=IPCBUS_TYPE_ARRAY||
		ipcbus_view_count(view)>GUI_APP_REGISTRY_LIMIT){errno=EPROTO;return -1;}
	for(size_t index=0;index<ipcbus_view_count(view);index++){
		gui_app_registry_entry entry={0};
		if(view_entry(&entry,ipcbus_view_at(view,index))<0||
			gui_app_registry_add(&parsed,&entry)<0){
			gui_app_registry_entry_clear(&entry);goto fail;
		}
		gui_app_registry_entry_clear(&entry);
	}
	qsort(parsed.items,parsed.count,sizeof(*parsed.items),entry_id_order);
	gui_app_registry_clear(registry);*registry=parsed;return 0;
fail:
	gui_app_registry_clear(&parsed);return -1;
}

int gui_app_registry_query(gui_app_registry*registry){
	ipcbus_result result={0};
	int bus,saved;
	if(!registry){errno=EINVAL;return -1;}
	if((bus=ipcbus_create())<0)return -1;
	if(ipcbus_read_property(bus,GUI_APP_REGISTRY_PATH,"Applications",&result)<0){
		saved=errno;ipcbus_destroy(bus);errno=saved;return -1;
	}
	if(result.status<0){saved=-result.status;ipcbus_result_release(bus,&result);
		ipcbus_destroy(bus);errno=saved;return -1;}
	if(registry_value_read(registry,result.value)<0){saved=errno;
		ipcbus_result_release(bus,&result);ipcbus_destroy(bus);errno=saved;return -1;}
	ipcbus_result_release(bus,&result);ipcbus_destroy(bus);return 0;
}

int gui_app_registry_add_packages(gui_app_registry*registry){
	ipcbus_result result={0};
	int bus,saved,status=0;
	if(!registry){errno=EINVAL;return -1;}
	if((bus=ipcbus_create())<0)return -1;
	/* pkgd lists what the caller may launch, and nothing else. */
	if(ipcbus_call_method(bus,"/system/apps","Enumerate",NULL,&result)<0){
		saved=errno;ipcbus_destroy(bus);errno=saved;return saved==ENOENT?0:-1;
	}
	if(result.status<0)errno=-result.status,status=-1;
	for(size_t index=0;!status&&index<ipcbus_view_count(result.value);index++){
		ipcbus_view item=ipcbus_view_at(result.value,index);
		const char*id=view_string(ipcbus_view_get(item,"id"));
		const char*activity=view_string(ipcbus_view_get(item,"activity"));
		const char*descriptor=view_string(ipcbus_view_get(item,"descriptor"));
		gui_app_registry_entry entry={0};
		if(!activity||!descriptor||!gui_app_registry_id_valid(id)||
			gui_app_registry_find(registry,id))continue;
		/* One package with a bad description does not hide the others. */
		if(registry_entry_read(&entry,descriptor,id,activity)<0)continue;
		status=gui_app_registry_add(registry,&entry);
		gui_app_registry_entry_clear(&entry);
	}
	saved=errno;ipcbus_result_release(bus,&result);ipcbus_destroy(bus);errno=saved;
	return status;
}

static int registry_call(ipcbus_writer*writer,const char*name){
	ipcbus_result result={0};
	int bus,saved,result_code=-1;
	if(writer->error){errno=writer->error;return -1;}
	if((bus=ipcbus_create())<0)return -1;
	if(ipcbus_call_method_writer(bus,GUI_APP_REGISTRY_PATH,name,writer,&result)<0){
		saved=errno;ipcbus_destroy(bus);errno=saved;return -1;
	}
	if(result.status<0)errno=-result.status;
	else result_code=0;
	saved=errno;ipcbus_result_release(bus,&result);ipcbus_destroy(bus);errno=saved;
	return result_code;
}

int gui_app_registry_register(const gui_app_registry_entry*entry){
	ipcbus_writer writer;
	int result;
	if(!entry){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	result=write_entry(&writer,entry);
	if(!result)result=registry_call(&writer,"Register");
	if(result)errno=writer.error?:errno;
	ipcbus_writer_fini(&writer);return result?-1:0;
}

int gui_app_registry_unregister(const char*id){
	ipcbus_writer writer;
	int result;
	if(!gui_app_registry_id_valid(id)){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	result=ipcbus_write_map_begin(&writer);
	if(!result)result=ipcbus_write_key(&writer,"id");
	if(!result)result=ipcbus_write_string(&writer,id);
	if(!result)result=ipcbus_write_map_end(&writer);
	if(!result)result=registry_call(&writer,"Unregister");
	if(result)errno=writer.error?:errno;
	ipcbus_writer_fini(&writer);return result?-1:0;
}

static int config_call(const char*name,const char*media_type,const char*app_id,char*output,size_t capacity){
	ipcbus_writer writer;
	ipcbus_result result={0};
	int bus,saved,r=-1;
	if(!gui_mime_type_valid(media_type)){errno=EINVAL;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	if(ipcbus_write_map_begin(&writer)<0||ipcbus_write_key(&writer,"mediaType")<0||
		ipcbus_write_string(&writer,media_type)<0||
		(app_id&&(ipcbus_write_key(&writer,"appId")<0||ipcbus_write_string(&writer,app_id)<0))||
		ipcbus_write_map_end(&writer)<0)goto done;
	if((bus=ipcbus_create())<0)goto done;
	if(ipcbus_call_method_writer(bus,"/system/config",name,&writer,&result)<0){
		saved=errno;ipcbus_destroy(bus);errno=saved;goto done;
	}
	if(result.status<0)errno=-result.status;
	else if(output){
		const char*value=view_string(result.value);
		if(!value||strnlen(value,capacity)>=capacity)errno=EPROTO;
		else strlcpy(output,value,capacity),r=0;
	}else r=0;
	saved=errno;ipcbus_result_release(bus,&result);ipcbus_destroy(bus);errno=saved;
done:
	saved=errno;ipcbus_writer_fini(&writer);errno=saved;
	return r;
}

int gui_app_registry_get_default(
	const gui_app_registry*registry,const char*media_type,char*id,size_t capacity
){
	char stored[GUI_APP_REGISTRY_ID_MAX];
	const gui_app_registry_entry*entry;
	if(!registry||!id||!capacity||!gui_mime_type_valid(media_type)){
		errno=EINVAL;return -1;
	}
	if(config_call("GetMimeDefault",media_type,NULL,stored,sizeof(stored))<0)return -1;
	if(!gui_app_registry_id_valid(stored)||
		!(entry=gui_app_registry_find(registry,stored))||
		!gui_app_registry_handles(entry,media_type)){errno=ENOENT;return -1;}
	if(strlcpy(id,stored,capacity)>=capacity){errno=ENAMETOOLONG;return -1;}
	return 0;
}

int gui_app_registry_set_default(
	const gui_app_registry*registry,const char*media_type,const char*id
){
	const gui_app_registry_entry*entry;
	if(!registry||!gui_mime_type_valid(media_type)||!gui_app_registry_id_valid(id)||
		!(entry=gui_app_registry_find(registry,id))||
		!gui_app_registry_handles(entry,media_type)){errno=EINVAL;return -1;}
	return config_call("SetMimeDefault",media_type,id,NULL,0);
}

int gui_app_registry_delete_default(const char*media_type){
	return config_call("DeleteMimeDefault",media_type,NULL,NULL,0);
}

static int32_t registry_reply(ipcbus_call*call,int32_t status){
	if(ipcbus_reply(call,status,NULL)<0)return -errno;
	return 0;
}

static bool registry_peer_is_system(const ipcbus_message*message){
	return ipcbus_peer_capable(message,CAP_SYS_ADMIN);
}

static void registry_changed(registry_server*server,const char*operation,const char*id){
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	if(ipcbus_write_map_begin(&writer)==0&&ipcbus_write_key(&writer,"operation")==0&&
		ipcbus_write_string(&writer,operation)==0&&ipcbus_write_key(&writer,"id")==0&&
		ipcbus_write_string(&writer,id)==0&&ipcbus_write_map_end(&writer)==0)
		(void)ipcbus_send_channel_writer(server->changed,&writer);
	ipcbus_writer_fini(&writer);
}

static int registry_publish(registry_server*server){
	ipcbus_writer writer;
	ipcbus_value*value;
	int result=-1,saved;
	ipcbus_writer_init(&writer,NULL,0);
	if(registry_value_write(server->registry,&writer)<0||writer.error){
		errno=writer.error?:EINVAL;goto done;
	}
	value=ipcbus_value_from_view(ipcbus_view_root(writer.buf,writer.len,NULL));
	if(!value)goto done;
	result=ipcbus_property_set(server->property,value);saved=errno;
	ipcbus_value_free(value);errno=saved;
done:
	saved=errno;ipcbus_writer_fini(&writer);errno=saved;return result;
}

static int32_t registry_dispatch(
	int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata
){
	registry_method*method=userdata;
	registry_server*server=method->server;
	int result=-1,saved;
	(void)bus;
	if(!registry_peer_is_system(message))return registry_reply(call,-EACCES);
	if(!strcmp(method->name,"Register")){
		gui_app_registry_entry entry={0};
		char id[GUI_APP_REGISTRY_ID_MAX];
		if(view_entry(&entry,message->value)<0)return registry_reply(call,-errno);
		strlcpy(id,entry.id,sizeof(id));
		result=gui_app_registry_add(server->registry,&entry);saved=errno;
		gui_app_registry_entry_clear(&entry);errno=saved;
		if(result<0)return registry_reply(call,-errno);
		if(registry_publish(server)<0)return registry_reply(call,-errno);
		registry_changed(server,"register",id);
	}else{
		const char*id=view_string(ipcbus_view_get(message->value,"id"));
		char saved_id[GUI_APP_REGISTRY_ID_MAX];
		if(!gui_app_registry_id_valid(id))return registry_reply(call,-EINVAL);
		strlcpy(saved_id,id,sizeof(saved_id));
		if(gui_app_registry_remove(server->registry,id)<0)return registry_reply(call,-errno);
		if(registry_publish(server)<0)return registry_reply(call,-errno);
		registry_changed(server,"unregister",saved_id);
	}
	return registry_reply(call,0);
}

int gui_app_registry_serve(gui_app_registry*registry,volatile sig_atomic_t*stop){
	static const char*const method_names[]={"Register","Unregister"};
	registry_server server={.registry=registry,.property=-1,.changed=-1};
	registry_method methods[sizeof(method_names)/sizeof(*method_names)];
	ipcbus_value*initial;
	const char*ready=getenv("ESYSMGR_STARTUP_FD");
	int bus,result=-1,saved;
	if(!registry||!stop){errno=EINVAL;return -1;}
	if((bus=ipcbus_create())<0)return -1;
	if(ipcbus_set_mode(bus,0444)<0||
		(server.changed=ipcbus_create_channel(bus,GUI_APP_REGISTRY_PATH,"Changed"))<0)
		goto done;
	{
		ipcbus_writer writer;
		ipcbus_writer_init(&writer,NULL,0);
		if(registry_value_write(registry,&writer)<0||writer.error){
			saved=writer.error?:EINVAL;ipcbus_writer_fini(&writer);errno=saved;goto done;
		}
		initial=ipcbus_value_from_view(ipcbus_view_root(writer.buf,writer.len,NULL));
		ipcbus_writer_fini(&writer);
	}
	if(!initial)goto done;
	server.property=ipcbus_create_property(
		bus,GUI_APP_REGISTRY_PATH,"Applications",IPCBUS_PROP_READONLY,
		initial,NULL,NULL
	);
	saved=errno;ipcbus_value_free(initial);errno=saved;
	if(server.property<0||ipcbus_chmod(server.property,0444)<0)goto done;
	for(size_t index=0;index<sizeof(method_names)/sizeof(*method_names);index++){
		int handle;
		methods[index]=(registry_method){.server=&server,.name=method_names[index]};
		if((handle=ipcbus_create_method(
			bus,GUI_APP_REGISTRY_PATH,method_names[index],registry_dispatch,&methods[index]
		))<0||ipcbus_chmod(handle,0500)<0)goto done;
	}
	if(ready){
		char*end;
		long fd=strtol(ready,&end,10);
		if(*ready&&!*end&&fd>=0&&fd<=INT32_MAX){
			if(write((int)fd,"OK\n",3)!=3)goto done;
			close((int)fd);
		}
	}
	result=0;
	while(!*stop){
		struct pollfd ready={.fd=bus,.events=POLLIN};
		if(poll(&ready,1,-1)<0){if(errno==EINTR)continue;result=-1;break;}
		if(ipcbus_poll(bus,0)<0&&errno!=EINTR){result=-1;break;}
	}
done:
	saved=errno;ipcbus_destroy(bus);errno=saved;return result;
}
