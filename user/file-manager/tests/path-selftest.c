/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"test.h"
#include<gui/file-manager.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>

#define FILE_MANAGER_HISTORY_STRESS_COUNT 160U

static char path_buffer[GUI_FILE_MANAGER_PATH_MAX];
static char label_buffer[GUI_FILE_MANAGER_NAME_MAX];
static char target_buffer[GUI_FILE_MANAGER_PATH_MAX];
static char long_path[GUI_FILE_MANAGER_PATH_MAX+1];
static gui_file_manager_history history;

static void test_normalize_and_join(void){
	file_manager_test_check(gui_file_manager_path_normalize(
		"//home///user/./docs/../notes",path_buffer,sizeof(path_buffer)
	)==0&&!strcmp(path_buffer,"/home/user/notes"),
		"normalize collapses separators, dot and parent components");
	file_manager_test_check(gui_file_manager_path_normalize(
		"../../one/../two",path_buffer,sizeof(path_buffer)
	)==0&&!strcmp(path_buffer,"../../two"),
		"normalize preserves leading parents in relative paths");
	file_manager_test_check(gui_file_manager_path_normalize(
		"/../../",path_buffer,sizeof(path_buffer)
	)==0&&!strcmp(path_buffer,"/"),
		"normalize clamps absolute parent traversal at root");
	file_manager_test_check(gui_file_manager_path_join(
		"/home/user/","../tmp",path_buffer,sizeof(path_buffer)
	)==0&&!strcmp(path_buffer,"/home/tmp"),
		"join normalizes the combined path");
	file_manager_test_check(gui_file_manager_path_parent(
		"/home/user",path_buffer,sizeof(path_buffer)
	)==0&&!strcmp(path_buffer,"/home"),"parent removes one path component");
	file_manager_test_check(gui_file_manager_path_parent(
		"/",path_buffer,sizeof(path_buffer)
	)==0&&!strcmp(path_buffer,"/"),"root is its own parent");
}

static void test_breadcrumbs(void){
	file_manager_test_check(gui_file_manager_breadcrumb_count("/home/user/docs")==4,
		"absolute breadcrumb count includes root");
	file_manager_test_check(gui_file_manager_breadcrumb(
		"/home/user/docs",0,label_buffer,sizeof(label_buffer),
		target_buffer,sizeof(target_buffer)
	)==0&&!strcmp(label_buffer,"/")&&!strcmp(target_buffer,"/"),
		"root breadcrumb resolves to root");
	file_manager_test_check(gui_file_manager_breadcrumb(
		"/home/user/docs",2,label_buffer,sizeof(label_buffer),
		target_buffer,sizeof(target_buffer)
	)==0&&!strcmp(label_buffer,"user")&&!strcmp(target_buffer,"/home/user"),
		"breadcrumb exposes label and navigation target");
	errno=0;
	file_manager_test_check(gui_file_manager_breadcrumb(
		"/home",4,label_buffer,sizeof(label_buffer),target_buffer,
		sizeof(target_buffer)
	)<0&&errno==ERANGE,"breadcrumb rejects an out-of-range index");
}

static void test_history(void){
	gui_file_manager_history_init(&history);
	file_manager_test_check(gui_file_manager_history_push(&history,"/one")==1&&
		gui_file_manager_history_push(&history,"/two")==1&&
		gui_file_manager_history_push(&history,"/three")==1,
		"history accepts navigation entries");
	file_manager_test_check(!strcmp(gui_file_manager_history_back(&history),"/two")&&
		!strcmp(gui_file_manager_history_back(&history),"/one")&&
		gui_file_manager_history_back(&history)==NULL,
		"history stops at its oldest entry");
	file_manager_test_check(!strcmp(gui_file_manager_history_forward(&history),"/two"),
		"history moves forward");
	file_manager_test_check(gui_file_manager_history_push(&history,"/branch")==1&&
		gui_file_manager_history_forward(&history)==NULL&&history.count==3,
		"new navigation truncates the forward branch");
	for(unsigned index=0;index<FILE_MANAGER_HISTORY_STRESS_COUNT;index++){
		char item[32];
		snprintf(item,sizeof(item),"/item-%u",index);
		file_manager_test_check(gui_file_manager_history_push(&history,item)>=0,
			"dynamic history accepts another entry");
	}
	file_manager_test_check(history.count==FILE_MANAGER_HISTORY_STRESS_COUNT+3&&
		history.capacity>=history.count&&!strcmp(history.paths[0],"/one")&&
		!strcmp(gui_file_manager_history_current(&history),"/item-159"),
		"history retains entries beyond its former fixed capacity");
	gui_file_manager_history_destroy(&history);
	file_manager_test_check(!history.paths&&!history.count&&!history.current&&
		!history.capacity,"history destruction releases all owned storage");
}

static void test_path_limits(void){
	memset(long_path,'a',sizeof(long_path));
	long_path[sizeof(long_path)-1]='\0';
	errno=0;
	file_manager_test_check(gui_file_manager_path_normalize(
		long_path,path_buffer,sizeof(path_buffer)
	)<0&&errno==ENAMETOOLONG,"normalize rejects paths beyond its ABI limit");
	errno=0;
	file_manager_test_check(gui_file_manager_path_join(
		"/one","two",path_buffer,4
	)<0&&errno==ENAMETOOLONG,"join detects a short destination buffer");
}

void file_manager_path_selftest(void){
	test_normalize_and_join();
	test_breadcrumbs();
	test_history();
	test_path_limits();
}
