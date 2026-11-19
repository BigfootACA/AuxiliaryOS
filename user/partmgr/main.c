/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<inttypes.h>
#include<limits.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<gpt.h>
#include<manager.h>

static void usage(const char*name){
	fprintf(stderr,"usage: %s DEVICE [--json] [--degraded] [--repair=primary|backup]\n"
		"       [--create GUID [--replace-mbr]] [--new INDEX FIRST LAST TYPE GUID NAME]\n"
		"       [--delete INDEX] [--set-name INDEX NAME] [--set-type INDEX GUID]\n"
		"       [--set-guid INDEX GUID] [--resize INDEX LAST] [--move INDEX FIRST]\n"
		"       [--alignment BYTES] [--set-attributes INDEX ATTRIBUTES]\n"
		"       [--mbr] [--mbr-new INDEX START COUNT TYPE]\n"
		"       [--mbr-delete INDEX] [--mbr-extended INDEX START COUNT TYPE]\n"
		"       [--block-path OBJECT] [--dry-run]\n",name);
}

static int number(const char*text,uint64_t*value){
	char*end;
	unsigned long long parsed;
	if(!text||*text<'0'||*text>'9')return EINVAL;
	errno=0,parsed=strtoull(text,&end,0);
	if(errno||*end||parsed>UINT64_MAX)return EINVAL;
	*value=parsed;
	return 0;
}

static int guid(const char*text,uint8_t out[16]){
	return install_protected_partition_guid_parse(text,out)?0:EINVAL;
}

static void json_string(const char*text){
	putchar('"');
	for(const unsigned char*at=(const unsigned char*)text;*at;at++){
		if(*at=='"'||*at=='\\')printf("\\%c",*at);
		else if(*at<0x20)printf("\\u%04x",*at);
		else putchar(*at);
	}
	putchar('"');
}

static void print_table(gpt*table,bool json){
	gpt_entry entry;
	bool first=true;
	if(json)printf("[\n");
	for(size_t index=0;index<gpt_count(table);index++){
		if(gpt_get(table,index,&entry))continue;
		if(json){
			char type[INSTALL_PARTITION_GUID_TEXT_SIZE],unique[INSTALL_PARTITION_GUID_TEXT_SIZE];
			install_protected_partition_guid_format(entry.type,type);
			install_protected_partition_guid_format(entry.guid,unique);
			if(!first)printf(",\n");
			printf("  {\"index\":%zu,\"first_lba\":%"PRIu64
				",\"last_lba\":%"PRIu64",\"attributes\":%"PRIu64
				",\"type_guid\":\"%s\",\"unique_guid\":\"%s\",\"name\":",
				index,entry.first_lba,entry.last_lba,entry.attributes,type,unique);
			json_string(entry.name);
			printf("}\n");
		}else printf("%zu %"PRIu64" %"PRIu64" %"PRIu64" %s\n",
			index,entry.first_lba,entry.last_lba,entry.attributes,entry.name);
		first=false;
	}
	if(json)printf("]\n");
}

static int edit_entry(gpt*table,size_t index,int(*edit)(gpt_entry*,const char*),const char*value){
	gpt_entry entry;
	if(gpt_get(table,index,&entry))return errno;
	if(edit(&entry,value))return EINVAL;
	return gpt_set_entry(table,index,&entry)?errno:0;
}

static int set_name(gpt_entry*entry,const char*value){
	if(!value||strlen(value)>=sizeof(entry->name))return EINVAL;
	memset(entry->name,0,sizeof(entry->name));
	memcpy(entry->name,value,strlen(value));
	return 0;
}
static int set_type(gpt_entry*entry,const char*value){return guid(value,entry->type);}
static int set_guid(gpt_entry*entry,const char*value){return guid(value,entry->guid);}
static int set_attributes(gpt_entry*entry,const char*value){
	return number(value,&entry->attributes);
}
static int set_last(gpt_entry*entry,const char*value){return number(value,&entry->last_lba);}
static int set_first(gpt_entry*entry,const char*value){return number(value,&entry->first_lba);}

enum command_type {
	COMMAND_NEW,COMMAND_DELETE,COMMAND_SET_NAME,COMMAND_SET_TYPE,
	COMMAND_SET_GUID,COMMAND_SET_ATTRIBUTES,COMMAND_RESIZE,COMMAND_MOVE,
	COMMAND_ALIGNMENT,COMMAND_MBR_NEW,COMMAND_MBR_DELETE,COMMAND_MBR_EXTENDED,
};

typedef struct partmgr_command {
	enum command_type type;
	uint64_t value[3];
	const char*text[3];
} partmgr_command;

typedef struct partmgr_options {
	bool json,degraded,dry,replace_mbr,mbr;
	bool have_repair,have_create,have_block_path,have_alignment;
	unsigned repair;
	const char*create_guid;
	const char*block_path;
} partmgr_options;

static int command_add(partmgr_command*commands,size_t*count,size_t capacity,
	enum command_type type,partmgr_command**out){
	if(*count>=capacity)return E2BIG;
	*out=&commands[(*count)++];
	memset(*out,0,sizeof(**out));
	(*out)->type=type;
	return 0;
}

static int parse_args(int argc,char**argv,partmgr_options*options,
	partmgr_command*commands,size_t*command_count){
	size_t count=0;
	memset(options,0,sizeof(*options));
	options->repair=UINT_MAX;
	for(int i=2;i<argc;i++){
		const char*arg=argv[i];
		partmgr_command*command;
		uint64_t parsed[3];
		uint8_t parsed_guid[16];
		if(!strcmp(arg,"--json")){
			if(options->json)return EINVAL;
			options->json=true;
		}else if(!strcmp(arg,"--degraded")){
			if(options->degraded)return EINVAL;
			options->degraded=true;
		}else if(!strcmp(arg,"--dry-run")){
			if(options->dry)return EINVAL;
			options->dry=true;
		}else if(!strcmp(arg,"--replace-mbr")){
			if(options->replace_mbr)return EINVAL;
			options->replace_mbr=true;
		}else if(!strcmp(arg,"--mbr")){
			if(options->mbr)return EINVAL;
			options->mbr=true;
		}else if(!strncmp(arg,"--repair=",9)){
			if(options->have_repair)return EINVAL;
			if(!strcmp(arg+9,"primary"))options->repair=GPT_COPY_PRIMARY;
			else if(!strcmp(arg+9,"backup"))options->repair=GPT_COPY_BACKUP;
			else return EINVAL;
			options->have_repair=true;
			options->degraded=true;
		}else if(!strcmp(arg,"--block-path")){
			if(options->have_block_path||++i>=argc||argv[i][0]=='-')return EINVAL;
			options->have_block_path=true;
			options->block_path=argv[i];
		}else if(!strcmp(arg,"--create")){
			if(options->have_create||++i>=argc||guid(argv[i],parsed_guid))return EINVAL;
			options->have_create=true;
			options->create_guid=argv[i];
		}else if(!strcmp(arg,"--new")){
			if(i+6>=argc||number(argv[++i],&parsed[0])||
				number(argv[++i],&parsed[1])||number(argv[++i],&parsed[2])||
				guid(argv[++i],parsed_guid)||guid(argv[++i],parsed_guid))return EINVAL;
			if(command_add(commands,&count,(size_t)argc,COMMAND_NEW,&command))return E2BIG;
			command->value[0]=parsed[0];command->value[1]=parsed[1];command->value[2]=parsed[2];
			command->text[0]=argv[i-1];command->text[1]=argv[i];command->text[2]=argv[++i];
		}else if(!strcmp(arg,"--delete")){
			if(i+1>=argc||number(argv[++i],&parsed[0]))return EINVAL;
			if(command_add(commands,&count,(size_t)argc,COMMAND_DELETE,&command))return E2BIG;
			command->value[0]=parsed[0];
		}else if(!strcmp(arg,"--set-name")||!strcmp(arg,"--set-type")||
			!strcmp(arg,"--set-guid")||!strcmp(arg,"--set-attributes")||
			!strcmp(arg,"--resize")||!strcmp(arg,"--move")){
			enum command_type type=!strcmp(arg,"--set-name")?COMMAND_SET_NAME:
				!strcmp(arg,"--set-type")?COMMAND_SET_TYPE:
				!strcmp(arg,"--set-guid")?COMMAND_SET_GUID:
				!strcmp(arg,"--set-attributes")?COMMAND_SET_ATTRIBUTES:
				!strcmp(arg,"--resize")?COMMAND_RESIZE:COMMAND_MOVE;
			if(i+2>=argc||number(argv[++i],&parsed[0]))return EINVAL;
			if(type==COMMAND_SET_TYPE||type==COMMAND_SET_GUID){
				if(guid(argv[++i],parsed_guid))return EINVAL;
			}else i++;
			if(command_add(commands,&count,(size_t)argc,type,&command))return E2BIG;
			command->value[0]=parsed[0];command->text[0]=argv[i];
		}else if(!strcmp(arg,"--alignment")){
			if(options->have_alignment||i+1>=argc||number(argv[++i],&parsed[0]))return EINVAL;
			options->have_alignment=true;
			if(command_add(commands,&count,(size_t)argc,COMMAND_ALIGNMENT,&command))return E2BIG;
			command->value[0]=parsed[0];
		}else if(!strcmp(arg,"--mbr-new")){
			uint64_t type;
			if(i+4>=argc||number(argv[++i],&parsed[0])||number(argv[++i],&parsed[1])||
				number(argv[++i],&parsed[2])||number(argv[++i],&type)||
				parsed[0]>UINT_MAX||type>255)return EINVAL;
			if(command_add(commands,&count,(size_t)argc,COMMAND_MBR_NEW,&command))return E2BIG;
			command->value[0]=parsed[0];command->value[1]=parsed[1];command->value[2]=parsed[2];
			command->text[0]=argv[i];
		}else if(!strcmp(arg,"--mbr-delete")){
			if(i+1>=argc||number(argv[++i],&parsed[0])||parsed[0]>UINT_MAX)return EINVAL;
			if(command_add(commands,&count,(size_t)argc,COMMAND_MBR_DELETE,&command))return E2BIG;
			command->value[0]=parsed[0];
		}else if(!strcmp(arg,"--mbr-extended")){
			uint64_t type;
			if(i+4>=argc||number(argv[++i],&parsed[0])||number(argv[++i],&parsed[1])||
				number(argv[++i],&parsed[2])||number(argv[++i],&type)||
				parsed[0]>UINT_MAX||type>255)return EINVAL;
			if(command_add(commands,&count,(size_t)argc,COMMAND_MBR_EXTENDED,&command))return E2BIG;
			command->value[0]=parsed[0];command->value[1]=parsed[1];command->value[2]=parsed[2];
			command->text[0]=argv[i];
		}else return EINVAL;
	}
	for(size_t i=0;i<count;i++){
		bool mbr_command=commands[i].type>=COMMAND_MBR_NEW;
		if(mbr_command!=options->mbr)return EINVAL;
	}
	if(options->mbr&&(options->have_create||options->have_repair||options->degraded||options->replace_mbr))return EINVAL;
	if(options->replace_mbr&&!options->have_create)return EINVAL;
	*command_count=count;
	return 0;
}

static int apply_mbr_command(struct partmgr_mbr*table,const partmgr_command*command){
	uint64_t type;
	if(command->type==COMMAND_MBR_NEW||command->type==COMMAND_MBR_EXTENDED){
		if(number(command->text[0],&type))return EINVAL;
		if(command->type==COMMAND_MBR_NEW)return partmgr_mbr_set(table,
			(unsigned)command->value[0],command->value[1],command->value[2],(uint8_t)type);
		return partmgr_mbr_set_extended(table,(unsigned)command->value[0],
			command->value[1],command->value[2],(uint8_t)type);
	}
	return partmgr_mbr_delete(table,(unsigned)command->value[0]);
}

static void print_mbr(struct partmgr_mbr*table,bool json){
	if(json)printf("{\"format\":\"mbr\",\"partitions\":[");
	for(size_t i=0;i<table->count;i++){
		struct partmgr_mbr_partition*entry=&table->partitions[i];
		if(json)printf("%s{\"index\":%u,\"start\":%"PRIu64",\"count\":%"PRIu64",\"type\":%u}",
			i?",":"",entry->number,entry->start,entry->count,entry->type);
		else printf("%u %"PRIu64" %"PRIu64" %u\n",entry->number,entry->start,entry->count,entry->type);
	}
	if(json)printf("]}\n");
	if(table->hybrid)fprintf(stderr,"partmgr: hybrid MBR is read-only\n");
}

static int apply_gpt_command(gpt*table,const partmgr_command*command){
	gpt_entry entry={0};
	if(command->type==COMMAND_NEW){
		if(command->value[0]>=gpt_count(table)||guid(command->text[0],entry.type)||
			guid(command->text[1],entry.guid)||set_name(&entry,command->text[2]))return EINVAL;
		entry.first_lba=command->value[1];entry.last_lba=command->value[2];
		return gpt_set_entry(table,command->value[0],&entry)?errno:0;
	}
	if(command->type==COMMAND_DELETE){
		if(command->value[0]>=gpt_count(table))return EINVAL;
		return gpt_delete_entry(table,command->value[0])?errno:0;
	}
	if(command->type==COMMAND_ALIGNMENT)
		return gpt_set_alignment(table,command->value[0])<0?errno:0;
	if(command->value[0]>=gpt_count(table))return EINVAL;
	if(command->type==COMMAND_SET_NAME)return edit_entry(table,command->value[0],set_name,command->text[0]);
	if(command->type==COMMAND_SET_TYPE)return edit_entry(table,command->value[0],set_type,command->text[0]);
	if(command->type==COMMAND_SET_GUID)return edit_entry(table,command->value[0],set_guid,command->text[0]);
	if(command->type==COMMAND_SET_ATTRIBUTES)return edit_entry(table,command->value[0],set_attributes,command->text[0]);
	if(command->type==COMMAND_RESIZE)return edit_entry(table,command->value[0],set_last,command->text[0]);
	return edit_entry(table,command->value[0],set_first,command->text[0]);
}

int main(int argc,char**argv){
	struct partmgr_manager*manager=NULL;
	partmgr_options options;
	partmgr_command*commands;
	gpt*table=NULL;
	uint8_t disk_guid[16];
	unsigned flags=0,status=0;
	bool mutated=false,creating=false;
	size_t command_count=0;
	int error=0;
	if(geteuid()!=0){fprintf(stderr,"partmgr: root privileges are required\n");return 1;}
	if(argc<2){usage(argv[0]);return 2;}
	commands=calloc((size_t)argc,sizeof(*commands));
	if(!commands){fprintf(stderr,"partmgr: %s\n",strerror(ENOMEM));return 1;}
	if(parse_args(argc,argv,&options,commands,&command_count)){
		usage(argv[0]);free(commands);return 2;
	}
	if(options.degraded)flags|=GPT_LOAD_DEGRADED;
	if((error=partmgr_manager_open(argv[1],options.block_path,&manager)))goto out;
	if(options.mbr){
		struct partmgr_mbr*table_mbr;
		error=partmgr_manager_load_mbr(manager,0);
		if(!error){
			table_mbr=partmgr_manager_mbr(manager);
			for(size_t i=0;!error&&i<command_count;i++){
				error=apply_mbr_command(table_mbr,&commands[i]);
				if(!error)mutated=true;
			}
		}
		if(!error&&mutated)error=options.dry?partmgr_manager_check(manager,NULL):partmgr_manager_commit(manager);
		if(!error&&partmgr_manager_mbr(manager))print_mbr(partmgr_manager_mbr(manager),options.json);
		goto out;
	}
	if(options.have_create){
		if(guid(options.create_guid,disk_guid))error=EINVAL;
		else if(!(error=partmgr_manager_create_gpt_ex(manager,disk_guid,
			options.replace_mbr?GPT_CREATE_REPLACE_MBR:0))){
			creating=true;mutated=true;
		}
	}else error=partmgr_manager_load_gpt(manager,flags,&status);
	if(!error&&!creating&&flags&&((status&~GPT_STATUS_HYBRID)!=
		(GPT_STATUS_PRIMARY_VALID|GPT_STATUS_BACKUP_VALID)))
		fprintf(stderr,"partmgr: GPT copies: primary=%s backup=%s%s\n",
			status&GPT_STATUS_PRIMARY_VALID?"valid":"bad",
			status&GPT_STATUS_BACKUP_VALID?"valid":"bad",
			status&GPT_STATUS_DIVERGED?" (diverged)":"");
	if(!error&&!creating&&(status&GPT_STATUS_HYBRID))
		fprintf(stderr,"partmgr: hybrid MBR is read-only\n");
	table=partmgr_manager_gpt(manager);
	if(!error&&options.have_repair){
		error=partmgr_manager_repair(manager,options.repair);
		if(!error)mutated=true;
	}
	for(size_t i=0;!error&&i<command_count;i++){
		error=apply_gpt_command(table,&commands[i]);
		if(!error)mutated=true;
	}
	if(!error&&mutated)error=options.dry?partmgr_manager_check(manager,NULL):partmgr_manager_commit(manager);
	if(!error&&partmgr_manager_gpt(manager))print_table(partmgr_manager_gpt(manager),options.json);
out:
	if(error)fprintf(stderr,"partmgr: %s\n",strerror(error));
	partmgr_manager_close(manager);
	free(commands);
	return error?1:0;
}
