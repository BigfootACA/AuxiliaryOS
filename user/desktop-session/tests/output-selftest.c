/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../session.h"
#include<errno.h>
#include<stdio.h>
#include<string.h>

typedef struct session_directory_mock session_directory_mock;
typedef struct session_test_dirent64 session_test_dirent64;

struct session_test_dirent64{
	uint64_t inode;
	int64_t offset;
	uint16_t record_length;
	uint8_t type;
	char name[];
};

struct session_directory_mock{
	const char*const*names;
	size_t name_count;
	size_t position;
	unsigned open_count;
	unsigned read_count;
	unsigned close_count;
};

static unsigned output_failures;

static void output_check(bool condition,const char*message){
	if(condition)return;
	output_failures++;
	printf("FAIL: %s\n",message);
}

static int mock_directory_open(void*opaque,const char*path){
	session_directory_mock*directory=opaque;
	if(strcmp(path,"/dev")){errno=ENOENT;return -1;}
	directory->open_count++;
	return 19;
}

static ssize_t mock_directory_read(
	void*opaque,int fd,void*buffer,size_t length
){
	session_directory_mock*directory=opaque;
	size_t used=0;
	if(fd!=19){errno=EBADF;return -1;}
	directory->read_count++;
	while(directory->position<directory->name_count){
		const char*name=directory->names[directory->position];
		size_t record_length=offsetof(session_test_dirent64,name)+strlen(name)+1U;
		session_test_dirent64*entry;
		record_length=(record_length+7U)&~7U;
		if(record_length>length-used)break;
		entry=(void*)((uint8_t*)buffer+used);
		memset(entry,0,record_length);
		entry->inode=directory->position+1U;
		entry->offset=(int64_t)directory->position+1;
		entry->record_length=(uint16_t)record_length;
		memcpy(entry->name,name,strlen(name)+1U);
		used+=record_length;
		directory->position++;
	}
	return (ssize_t)used;
}

static int mock_directory_close(void*opaque,int fd){
	session_directory_mock*directory=opaque;
	if(fd!=19){errno=EBADF;return -1;}
	directory->close_count++;
	return 0;
}

static const desktop_session_directory_ops mock_directory={
	.open=mock_directory_open,
	.read=mock_directory_read,
	.close=mock_directory_close,
};

static void reset_options(desktop_session_options*options){
	desktop_session_options_destroy(options);
	desktop_session_options_init(options);
}

unsigned desktop_session_output_selftest(void){
	static const char*const sparse_names[]={
		"window49","event0","window2","window0007","window02",
		"window","window-1","window7x","window4294967295",
		"window4294967296","xwindow4",
	};
	static const char*const invalid_names[]={
		"window","window-1","window7x","window4294967295","event0",
	};
	desktop_session_options options={0};
	session_directory_mock directory={
		.names=sparse_names,
		.name_count=sizeof(sparse_names)/sizeof(sparse_names[0]),
	};
	unsigned display=0;
	output_failures=0;
	desktop_session_options_init(&options);
	output_check(desktop_session_display_name_parse("window49",&display)&&display==49&&
		desktop_session_display_name_parse("window0007",&display)&&display==7&&
		!desktop_session_display_name_parse("window",&display)&&
		!desktop_session_display_name_parse("window7x",&display)&&
		!desktop_session_display_name_parse("window4294967295",&display),
		"session discovery accepts only usable numeric window device names");
	output_check(desktop_session_discover_displays(
		&options,&mock_directory,&directory
	)==0&&options.display_count==3&&
		options.displays[0].id==2&&!strcmp(options.displays[0].text,"2")&&
		options.displays[1].id==7&&!strcmp(options.displays[1].text,"7")&&
		options.displays[2].id==49&&!strcmp(options.displays[2].text,"49")&&
		directory.open_count==1&&directory.read_count==2&&directory.close_count==1,
		"session discovery deduplicates and sorts sparse output devices");
	reset_options(&options);
	output_check(desktop_session_display_add(&options,"023",23)==0,
		"explicit discovery bypass fixture allocates its display");
	directory=(session_directory_mock){
		.names=invalid_names,
		.name_count=sizeof(invalid_names)/sizeof(invalid_names[0]),
	};
	output_check(desktop_session_discover_displays(
		&options,&mock_directory,&directory
	)==0&&options.display_count==1&&options.displays[0].id==23&&
		!strcmp(options.displays[0].text,"023")&&!directory.open_count,
		"explicit display selection bypasses automatic device discovery");
	reset_options(&options);
	directory=(session_directory_mock){
		.names=invalid_names,
		.name_count=sizeof(invalid_names)/sizeof(invalid_names[0]),
	};
	errno=0;
	output_check(desktop_session_discover_displays(
		&options,&mock_directory,&directory
	)<0&&errno==ENODEV&&!options.display_count&&
		directory.open_count==1&&directory.close_count==1,
		"session discovery reports an empty output set without inventing output zero");
	{
		char*bound[]={
			(char*)"desktop-session",(char*)"--input-display",
			(char*)"49:/dev/input/event1",NULL,
		};
		static const char*const matching_names[]={"window49"};
		reset_options(&options);
		output_check(desktop_session_options_parse(3,bound,&options)==0,
			"automatic output binding fixture parses");
		directory=(session_directory_mock){
			.names=matching_names,
			.name_count=sizeof(matching_names)/sizeof(matching_names[0]),
		};
		output_check(desktop_session_discover_displays(
			&options,&mock_directory,&directory
		)==0&&options.display_count==1&&options.displays[0].id==49,
			"automatic discovery accepts an input bound to a discovered output");
	}
	{
		char*bound[]={
			(char*)"desktop-session",(char*)"--input-display",
			(char*)"50:/dev/input/event1",NULL,
		};
		static const char*const mismatching_names[]={"window49"};
		reset_options(&options);
		output_check(desktop_session_options_parse(3,bound,&options)==0,
			"missing automatic output binding fixture parses");
		directory=(session_directory_mock){
			.names=mismatching_names,
			.name_count=sizeof(mismatching_names)/sizeof(mismatching_names[0]),
		};
		errno=0;
		output_check(desktop_session_discover_displays(
			&options,&mock_directory,&directory
		)<0&&errno==EINVAL&&!options.display_count,
			"automatic discovery rejects an input bound to an absent output");
	}
	desktop_session_options_destroy(&options);
	return output_failures;
}
