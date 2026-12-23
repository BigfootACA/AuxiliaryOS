/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<bcdedit.h>
#include<ctype.h>
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>

typedef enum bcd_operation{
	OP_NONE,OP_ENUM,OP_CREATE,OP_COPY,OP_DELETE,OP_SET,OP_DELETE_VALUE,
	OP_DEFAULT,OP_DISPLAY_ORDER,OP_TIMEOUT,OP_BOOT_SEQUENCE,
}bcd_operation;

static void usage(const char*name){
	printf(
		"Usage: %s [/store FILE] [/dry-run] OPERATION [ARGUMENT]...\n"
		"Edit a Windows Boot Configuration Data store.\n\n"
		"  /enum [all|TYPE]              list boot entries\n"
		"  /create [GUID] [/d TEXT] [/application TYPE]\n"
		"  /copy ID [/d TEXT]\n"
		"  /delete ID [/f]\n"
		"  /set ID ELEMENT VALUE\n"
		"  /deletevalue ID ELEMENT\n"
		"  /default ID\n"
		"  /displayorder ID... [/addfirst|/addlast|/remove]\n"
		"  /timeout SECONDS\n"
		"  /bootsequence ID...\n\n"
		"ID is a GUID, {bootmgr}, {default} or another well-known alias.\n"
		"The default store is /boot/BCD.\n",name
	);
}

static char*join_arguments(char*const*arguments,size_t count){
	size_t length=1;
	char*text,*out;
	for(size_t i=0;i<count;i++)length+=strlen(arguments[i])+1;
	if(!(text=malloc(length)))return NULL;
	out=text;
	for(size_t i=0;i<count;i++){
		if(i)*out++=' ';
		size_t part=strlen(arguments[i]);
		memcpy(out,arguments[i],part),out+=part;
	}
	*out=0;
	return text;
}

static int parse_unsigned(const char*text,unsigned base,uint64_t*value){
	char*end;
	unsigned long long parsed;
	if(!text||!isdigit((unsigned char)*text))return -(errno=EINVAL);
	errno=0,parsed=strtoull(text,&end,base);
	if(errno||end==text||*end)return -(errno=EINVAL);
	*value=parsed;
	return 0;
}

static int parse_boolean(const char*text,bool*value){
	uint64_t number;
	if(!strcasecmp(text,"on")||!strcasecmp(text,"yes")||!strcasecmp(text,"true")){
		*value=true;
		return 0;
	}
	if(!strcasecmp(text,"off")||!strcasecmp(text,"no")||!strcasecmp(text,"false")){
		*value=false;
		return 0;
	}
	if(parse_unsigned(text,0,&number)<0)return -1;
	*value=number!=0;
	return 0;
}

static const char*object_heading(bcd_object*object){
	const char*name=bcd_object_type_name(object);
	uint32_t type=bcd_object_type(object);
	if(type==0x10100002)return "Windows Boot Manager";
	if(type==0x10100001)return "Windows Boot Manager (firmware)";
	if(type==0x10200003)return "Windows Boot Loader";
	if(type==0x10200004)return "Windows Resume Loader";
	if(type==0x10200005)return "Windows Memory Diagnostic";
	return name?name:"Boot Configuration Entry";
}

static int print_element(bcd_element*element){
	const char*name=bcd_element_name(element);
	char label[80],*text=NULL;
	uint8_t*data;
	size_t length;
	bcd_format format=bcd_element_format(element);
	if(!(data=bcd_element_data(element,&length)))return -1;
	if(name){
		if(!strcmp(name,"ApplicationDevice"))name="device";
		else if(!strcmp(name,"ApplicationPath"))name="path";
		else if(!strcmp(name,"DefaultObject"))name="default";
		snprintf(label,sizeof(label),"%s",name);
		for(char*cursor=label;*cursor;cursor++)*cursor=tolower((unsigned char)*cursor);
	}else snprintf(label,sizeof(label),"0x%08x",bcd_element_type(element));
	printf("%-23s ",label);
	if(!name)goto raw;
	switch(format){
	case BCD_FORMAT_DEVICE:{
		bcd_device*device=bcd_element_device(element);
		if(device)text=bcd_device_text(device);
		bcd_device_free(device);
		if(!text)goto raw;
		printf("%s",text),free(text);
	}break;
	case BCD_FORMAT_STRING:
	case BCD_FORMAT_OBJECT:
		if(!(text=bcd_element_string(element)))goto raw;
		printf("%s",text),free(text);
	break;
	case BCD_FORMAT_OBJECT_LIST:{
		char**strings=bcd_element_strings(element);
		if(!strings)goto raw;
		for(size_t index=0;strings[index];index++){
			printf("%s%s",index?" ":"",strings[index]);
			free(strings[index]);
		}
		free(strings);
	}break;
	case BCD_FORMAT_INTEGER:
		if(length!=8&&length!=4)goto raw;
		printf("%llu",(unsigned long long)bcd_element_number(element,0));
	break;
	case BCD_FORMAT_BOOLEAN:
		if(length!=1)goto raw;
		printf("%s",data[0]?"Yes":"No");
	break;
	case BCD_FORMAT_INTEGER_LIST:
		if(length%8)goto raw;
		for(size_t offset=0;offset<length;offset+=8){
			uint64_t number=0;
			for(size_t byte=0;byte<8;byte++)number|=(uint64_t)data[offset+byte]<<(byte*8);
			printf("%s0x%llx",offset?" ":"",(unsigned long long)number);
		}
	break;
	default:goto raw;
	}
	goto done;
	raw:
	printf("hex:");
	for(size_t index=0;index<length;index++)printf("%s%02x",index?",":"",data[index]);
	done:
	putchar('\n'),free(data);
	return 0;
}

static int print_object(bcd_object*object){
	char key[40];
	bcd_element**elements=bcd_object_elements(object);
	if(!elements)return -1;
	printf("\n%s\n",object_heading(object));
	printf("--------------------\n");
	printf("%-23s %s\n","identifier",bcd_guid_format(
		bcd_object_guid(object),key,sizeof(key)
	));
	for(size_t index=0;elements[index];index++)
		if(print_element(elements[index])<0){free(elements);return -1;}
	free(elements);
	return 0;
}

static bool object_matches_type(bcd_object*object,const char*type){
	const char*name;
	uint64_t number;
	if(!type)return true;
	{
		uint32_t parsed;
		if(bcd_object_type_parse(type,&parsed))return parsed==bcd_object_type(object);
	}
	if((name=bcd_object_type_name(object))&&!strcasecmp(name,type))return true;
	if(parse_unsigned(type,0,&number)==0&&number==bcd_object_type(object))return true;
	return false;
}

static int operation_enum(bcd_store*store,char*const*arguments,size_t count){
	bcd_object**objects;
	if(count>1)return -(errno=EINVAL);
	if(count&&!strcasecmp(arguments[0],"all"))
		objects=bcd_store_objects(store);
	else if(count){
		objects=bcd_store_objects(store);
	}else{
		bcd_object*manager=bcd_store_object(store,"{bootmgr}");
		bcd_object**order=bcd_store_display_order(store);
		if(manager&&print_object(manager)<0){free(order);return -1;}
		if(order){
			for(size_t i=0;order[i];i++)
				if(print_object(order[i])<0){free(order);return -1;}
			free(order);
		}
		return manager?0:-(errno=ENOENT);
	}
	if(!objects)return -1;
	for(size_t i=0;objects[i];i++){
		if(count&&strcasecmp(arguments[0],"all")&&
			!object_matches_type(objects[i],arguments[0]))continue;
		if(print_object(objects[i])<0){free(objects);return -1;}
	}
	free(objects);
	return 0;
}

static int operation_create(
	bcd_store*store,char*const*arguments,size_t count
){
	bcd_guid guid,*guid_pointer=NULL;
	const char*description=NULL,*application="OSLOADER";
	uint32_t type;
	bcd_object*object;
	char key[40];
	size_t index=0;
	if(count&&arguments[0][0]=='{'&&bcd_guid_parse(arguments[0],&guid))
		guid_pointer=&guid,index++;
	for(;index<count;index++){
		if(!strcasecmp(arguments[index],"/d")&&index+1<count)
			description=arguments[++index];
		else if(!strcasecmp(arguments[index],"/application")&&index+1<count)
			application=arguments[++index];
		else return -(errno=EINVAL);
	}
	if(!bcd_object_type_parse(application,&type))return -(errno=EINVAL);
	if(!(object=bcd_store_create_object(
		store,guid_pointer,type,description
	)))return -1;
	printf("The entry %s was successfully created.\n",bcd_guid_format(
		bcd_object_guid(object),key,sizeof(key)
	));
	return 0;
}

static int operation_copy(
	bcd_store*store,char*const*arguments,size_t count
){
	bcd_object*source,*copy;
	const char*description=NULL;
	char key[40];
	if(!count)return -(errno=EINVAL);
	if(!(source=bcd_store_object(store,arguments[0])))return -1;
	for(size_t index=1;index<count;index++)
		if(!strcasecmp(arguments[index],"/d")&&index+1<count)
			description=arguments[++index];
		else return -(errno=EINVAL);
	if(!(copy=bcd_store_copy_object(store,source,NULL,description)))return -1;
	printf("The entry %s was successfully copied from %s.\n",
		bcd_guid_format(bcd_object_guid(copy),key,sizeof(key)),
		bcd_object_key(source));
	return 0;
}

static int operation_delete(
	bcd_store*store,char*const*arguments,size_t count
){
	bcd_object*object;
	if(!count)return -(errno=EINVAL);
	if(!(object=bcd_store_object(store,arguments[0])))return -1;
	if(bcd_store_delete_object(store,object)<0)return -1;
	printf("The boot configuration data store entry was deleted.\n");
	return 0;
}

static int operation_set(
	bcd_store*store,char*const*arguments,size_t count
){
	bcd_object*object;
	bcd_element*element;
	bcd_format format;
	uint32_t type;
	char*value;
	int result=-1;
	if(count<3)return -(errno=EINVAL);
	if(!(object=bcd_store_object(store,arguments[0])))return -1;
	element=bcd_object_element(object,arguments[1]);
	if(!element){
		uint64_t numeric;
		if(!bcd_object_element_type_parse(object,arguments[1],&type)){
			if(parse_unsigned(arguments[1],16,&numeric)!=0||numeric>UINT32_MAX)
				return -1;
			type=(uint32_t)numeric;
		}
	}else type=bcd_element_type(element);
	format=(bcd_format)((type>>24)&15);
	if(format==BCD_FORMAT_OBJECT_LIST||format==BCD_FORMAT_INTEGER_LIST){
		size_t items=count-2;
		bcd_guid*guids=NULL;
		uint8_t*data=NULL;
		if(items>SIZE_MAX/sizeof(*guids)||items>SIZE_MAX/8)return -(errno=EOVERFLOW);
		if(format==BCD_FORMAT_OBJECT_LIST){
			if(!(guids=calloc(items,sizeof(*guids))))return -1;
		}else if(!(data=malloc(items*8)))return -1;
		for(size_t index=0;index<items;index++){
			if(guids){
				if(!bcd_guid_parse(arguments[index+2],guids+index)){
					bcd_object*target=bcd_store_object(store,arguments[index+2]);
					if(!target)goto list_done;
					guids[index]=*bcd_object_guid(target);
				}
			}else{
				uint64_t number;
				if(parse_unsigned(arguments[index+2],0,&number)<0)goto list_done;
				for(size_t byte=0;byte<8;byte++)data[index*8+byte]=(uint8_t)(number>>(byte*8));
			}
		}
		if(guids)result=bcd_object_set_guid_list(object,type,guids,items);
		else{
			if(!element&&!(element=bcd_object_create_element(object,type)))goto list_done;
			result=bcd_element_set_binary(element,data,items*8);
		}
		list_done:
		free(guids),free(data);
		return result;
	}
	if(!(value=join_arguments(arguments+2,count-2)))return -1;
	if(format==BCD_FORMAT_DEVICE||format==BCD_FORMAT_STRING||format==BCD_FORMAT_OBJECT){
		if(format==BCD_FORMAT_DEVICE)result=bcd_object_set_device_text(object,type,value);
		else if(format==BCD_FORMAT_STRING)result=bcd_object_set_string(object,type,value);
		else{
			bcd_object*target=bcd_store_object(store,value);
			char guid[40];
			if(target&&bcd_guid_format(bcd_object_guid(target),guid,sizeof(guid)))
				result=bcd_object_set_string(object,type,guid);
		}
		free(value);
		return result;
	}
	if(!element&&!(element=bcd_object_create_element(object,type))){free(value);return -1;}
	switch(format){
	case BCD_FORMAT_INTEGER:
	case BCD_FORMAT_BOOLEAN:{
		if(format==BCD_FORMAT_BOOLEAN){
			bool boolean;
			result=parse_boolean(value,&boolean)<0?-1:
				bcd_element_set_number(element,boolean);
		}else{
			uint64_t number;
			result=parse_unsigned(value,0,&number)<0?-1:
				bcd_element_set_number(element,number);
		}
	}break;
	default:result=-(errno=EINVAL);
	}
	free(value);
	return result;
}

static int operation_delete_value(
	bcd_store*store,char*const*arguments,size_t count
){
	bcd_object*object;
	bcd_element*element;
	if(count!=2)return -(errno=EINVAL);
	if(!(object=bcd_store_object(store,arguments[0])))return -1;
	if(!(element=bcd_object_element(object,arguments[1])))
		return -(errno=ENOENT);
	return bcd_object_delete_element(object,element);
}

static int operation_default(
	bcd_store*store,char*const*arguments,size_t count
){
	bcd_object*object;
	if(count!=1)return -(errno=EINVAL);
	if(!(object=bcd_store_object(store,arguments[0])))return -1;
	return bcd_store_set_default(store,object);
}

static int operation_timeout(
	bcd_store*store,char*const*arguments,size_t count
){
	uint64_t value;
	if(count!=1||parse_unsigned(arguments[0],10,&value)<0||value>UINT32_MAX)
		return -(errno=EINVAL);
	return bcd_store_set_timeout(store,(uint32_t)value);
}

static int object_in_list(bcd_object*object,bcd_object*const*objects,size_t count){
	for(size_t i=0;i<count;i++)
		if(bcd_guid_equal(bcd_object_guid(object),bcd_object_guid(objects[i])))
			return 1;
	return 0;
}

static int modify_order(
	bcd_store*store,char*const*arguments,size_t count,bool boot_sequence
){
	bcd_object**selected=NULL,**existing=NULL,**result=NULL;
	size_t selected_count=0,existing_count=0,result_count=0;
	enum{ORDER_REPLACE,ORDER_FIRST,ORDER_LAST,ORDER_REMOVE}mode=ORDER_REPLACE;
	int status=-1;
	if(!(selected=calloc(count+1,sizeof(*selected))))return -1;
	for(size_t i=0;i<count;i++){
		if(!strcasecmp(arguments[i],"/addfirst"))mode=ORDER_FIRST;
		else if(!strcasecmp(arguments[i],"/addlast"))mode=ORDER_LAST;
		else if(!strcasecmp(arguments[i],"/remove"))mode=ORDER_REMOVE;
		else{
			if(!(selected[selected_count]=bcd_store_object(store,arguments[i])))
				goto done;
			selected_count++;
		}
	}
	if(mode!=ORDER_REPLACE){
		errno=0;
		existing=boot_sequence?bcd_store_boot_sequence(store):bcd_store_display_order(store);
		if(!existing&&errno!=ENOENT)goto done;
	}
	while(existing&&existing[existing_count])existing_count++;
	if(!(result=calloc(selected_count+existing_count+1,sizeof(*result))))goto done;
	if(mode==ORDER_REPLACE){
		for(size_t i=0;i<selected_count;i++)result[result_count++]=selected[i];
	}else if(mode==ORDER_REMOVE){
		for(size_t i=0;i<existing_count;i++){
			if(mode==ORDER_REMOVE&&object_in_list(
				existing[i],selected,selected_count
			))continue;
			result[result_count++]=existing[i];
		}
	}else if(mode==ORDER_FIRST){
		for(size_t i=0;i<selected_count;i++)result[result_count++]=selected[i];
		for(size_t i=0;i<existing_count;i++)
			if(!object_in_list(existing[i],selected,selected_count))
				result[result_count++]=existing[i];
	}else{
		for(size_t i=0;i<existing_count;i++)
			if(!object_in_list(existing[i],selected,selected_count))
				result[result_count++]=existing[i];
		for(size_t i=0;i<selected_count;i++)result[result_count++]=selected[i];
	}
	status=boot_sequence?bcd_store_set_boot_sequence(
		store,result,result_count
	):bcd_store_set_display_order(store,result,result_count);
	done:
	free(selected),free(existing),free(result);
	return status;
}

int bcdedit_main(int argc,char**argv){
	const char*store_path="/boot/BCD";
	bcd_operation operation=OP_NONE;
	bcd_store*store=NULL;
	char**arguments=NULL;
	size_t argument_count=0;
	bool dry_run=false;
	int index=1,result=0;
	while(index<argc){
		if(!strcasecmp(argv[index],"/store")){
			if(index+1>=argc){usage(argv[0]);return 2;}
			store_path=argv[index+1],index+=2;
		}else if(!strcasecmp(argv[index],"/dry-run")){
			dry_run=true,index++;
		}else if(!strcasecmp(argv[index],"/help")||!strcasecmp(argv[index],"/?")){
			usage(argv[0]);return 0;
		}else break;
	}
	if(index>=argc){usage(argv[0]);return 2;}
	if(!strcasecmp(argv[index],"/enum"))operation=OP_ENUM;
	else if(!strcasecmp(argv[index],"/create"))operation=OP_CREATE;
	else if(!strcasecmp(argv[index],"/copy"))operation=OP_COPY;
	else if(!strcasecmp(argv[index],"/delete"))operation=OP_DELETE;
	else if(!strcasecmp(argv[index],"/set"))operation=OP_SET;
	else if(!strcasecmp(argv[index],"/deletevalue"))operation=OP_DELETE_VALUE;
	else if(!strcasecmp(argv[index],"/default"))operation=OP_DEFAULT;
	else if(!strcasecmp(argv[index],"/displayorder"))operation=OP_DISPLAY_ORDER;
	else if(!strcasecmp(argv[index],"/timeout"))operation=OP_TIMEOUT;
	else if(!strcasecmp(argv[index],"/bootsequence"))operation=OP_BOOT_SEQUENCE;
	else{usage(argv[0]);return 2;}
	arguments=argv+index+1,argument_count=(size_t)(argc-index-1);
	store=bcd_store_open(store_path,operation!=OP_ENUM);
	if(!store){
		fprintf(stderr,"bcdedit: %s: %s\n",store_path,strerror(errno));
		return 1;
	}
	switch(operation){
	case OP_ENUM:result=operation_enum(store,arguments,argument_count);break;
	case OP_CREATE:result=operation_create(store,arguments,argument_count);break;
	case OP_COPY:result=operation_copy(store,arguments,argument_count);break;
	case OP_DELETE:result=operation_delete(store,arguments,argument_count);break;
	case OP_SET:result=operation_set(store,arguments,argument_count);break;
	case OP_DELETE_VALUE:result=operation_delete_value(store,arguments,argument_count);break;
	case OP_DEFAULT:result=operation_default(store,arguments,argument_count);break;
	case OP_DISPLAY_ORDER:result=modify_order(store,arguments,argument_count,false);break;
	case OP_TIMEOUT:result=operation_timeout(store,arguments,argument_count);break;
	case OP_BOOT_SEQUENCE:result=modify_order(store,arguments,argument_count,true);break;
	default:result=-(errno=EINVAL);
	}
	if(result<0)fprintf(stderr,"bcdedit: %s: %s\n",argv[index],strerror(errno));
	else if(bcd_store_dirty(store)){
		if(dry_run)fprintf(stderr,"bcdedit: dry run, store not replaced\n");
		else if(bcd_store_commit(store)<0){
			/* No longer pending: replaced, only the directory flush failed. */
			fprintf(stderr,bcd_store_dirty(store)?"bcdedit: commit %s: %s\n":
				"bcdedit: %s: written, but not yet safe on disk: %s\n",
				store_path,strerror(errno));
			result=-1;
		}
	}
	bcd_store_close(store);
	return result<0?1:0;
}
