/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The file manager copying, moving and deleting trees that change under it. */
#include"tree-race.h"
#include"../file-manager/posix-tree.h"
#include<gui/file-manager.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>
#include<sys/resource.h>
#include<sys/stat.h>

typedef enum job_kind{JOB_COPY,JOB_MOVE,JOB_DELETE}job_kind;
typedef struct job{
	job_kind kind;
	const char*folder,*name,*destination;
}job;

static gui_file_manager manager;
/* As the packaged file manager copies and moves: cancelled when asked for the count-th time. */
static bool packaged;
static unsigned cancel_count;
/* Others put a file into every folder there is by then. */
static bool intruded;

static bool cancelled(void*opaque){
	(void)opaque;
	if(!cancel_count||--cancel_count)return false;
	if(intruded&&!absent(OUT "/tree"))fill(OUT "/tree/foreign","foreign");
	if(intruded&&!absent(OUT "/tree/sub"))fill(OUT "/tree/sub/foreign","foreign");
	return true;
}

static int packaged_copy(void*opaque,const char*source,const char*destination,gui_file_manager_entry_type type){
	(void)opaque,(void)type;
	return file_manager_posix_tree_copy_cancelable(source,destination,cancelled,NULL);
}

static int packaged_move(void*opaque,const char*source,const char*destination,gui_file_manager_entry_type type){
	(void)opaque,(void)type;
	return file_manager_posix_tree_move_cancelable(source,destination,cancelled,NULL);
}

static const gui_file_manager_backend_ops*backend(void){
	static gui_file_manager_backend_ops operations;
	if(!packaged)return gui_file_manager_posix_backend();
	operations=*gui_file_manager_posix_backend();
	operations.copy_path=packaged_copy;
	operations.move_path=packaged_move;
	return &operations;
}

static bool pick(const char*name){
	for(size_t i=0;i<manager.model.count;i++)
		if(!strcmp(manager.model.entries[i].name,name))
			return gui_file_manager_model_select(&manager.model,i,GUI_FILE_MANAGER_SELECT_REPLACE)>=0;
	return false;
}

/* Do to one entry of a folder what the window does: 0, or the error it would show. */
static int work(void*arg){
	const job*job=arg;
	int result=-1,code;
	mkdir(OUT,0755);
	if(gui_file_manager_init(&manager,backend(),NULL)<0)return -1;
	if(gui_file_manager_open_directory(&manager,job->folder,true)<0||!pick(job->name))
		check(false,"select the entry to work on");
	else switch(job->kind){
		case JOB_COPY:result=gui_file_manager_copy_selection(&manager,job->destination);break;
		case JOB_MOVE:result=gui_file_manager_move_selection(&manager,job->destination);break;
		case JOB_DELETE:
			if(gui_file_manager_request_delete(&manager)>0)
				result=gui_file_manager_confirm_delete(&manager,manager.confirmation.token);
			break;
	}
	code=result<0?(manager.error.visible&&manager.error.code?manager.error.code:-1):0;
	(void)gui_file_manager_destroy(&manager);
	return code;
}
#define WORK(kind,folder,name,destination) work(&(job){kind,folder,name,destination})
#define PLAY(scene,arm,looks,count,kind,folder,name,destination) \
	race_play(scene,arm,looks,work,&(job){kind,folder,name,destination},count)

static void test_delete(void){
	counts count;
	int code;
	for(unsigned looks=1;looks<=2;looks++){
		code=PLAY(SWAP_LOOKED,0,looks,&count,JOB_DELETE,MOUNT,"top",NULL);
		check(holds(VICTIM "/keep","victim"),"deleting does not follow a directory replaced by a link");
		check(code,"deleting reports the link in place of the directory");
		code=PLAY(OTHER_LOOKED,0,looks,&count,JOB_DELETE,MOUNT,"top",NULL);
		check(!count.others&&code,"deleting leaves and reports a directory that took the place of one looked at");
	}
	code=PLAY(SWAP_OPENED,0,1,&count,JOB_DELETE,MOUNT,"top",NULL);
	check(holds(VICTIM "/keep","victim"),"deleting does not follow a link put in place of an open directory");
	check(code&&count.unlinks==1,"deleting empties the directory it opened and reports the link");
	code=PLAY(EMPTIED_OTHER,0,1,&count,JOB_DELETE,MOUNT,"top",NULL);
	check(code&&!count.rmdirs,"deleting leaves another directory that took the name of the one it emptied");
	code=PLAY(RECREATED,0,1,&count,JOB_DELETE,MOUNT,"top",NULL);
	check(code==ENOTEMPTY&&count.unlinks<10,"deleting gives up on a name that keeps coming back");
}

static void test_copy(void){
	counts count;
	int code;
	for(unsigned looks=1;looks<=3;looks++){
		code=PLAY(SWAP_LOOKED,0,looks,&count,JOB_COPY,MOUNT,"top",OUT);
		check(!holds(OUT "/top/mid/keep","victim"),"copying does not read through a directory replaced by a link");
		check(code?absent(OUT "/top"):holds(OUT "/top/mid/keep","inside"),"such a copy is whole or not there");
		code=PLAY(FILE_LOOKED,0,looks,&count,JOB_COPY,MOUNT,"top",OUT);
		check(!holds(OUT "/top/mid","victim"),"copying does not read through a file replaced by a link");
		check(code?absent(OUT "/top"):holds(OUT "/top/mid","inside"),"such a copy is whole or not there");
	}
	code=PLAY(SWAP_OPENED,0,1,&count,JOB_COPY,MOUNT,"top",OUT);
	check(!code&&holds(OUT "/top/mid/keep","inside"),"copying takes the directory it opened, not the link in its place");
	code=PLAY(MADE_SWAPPED,0,1,&count,JOB_COPY,SOURCE "/fresh","mid",TOP);
	check(code&&absent(VICTIM "/added")&&holds(VICTIM "/keep","victim"),"copying does not write through a link in place of the new directory");
	code=PLAY(MADE_OTHER,0,1,&count,JOB_COPY,SOURCE "/fresh","mid",TOP);
	check(code&&!count.unlinks&&!count.written,"copying leaves another directory in place of the new one alone");
}

static void test_move(void){
	counts count;
	int code;
	for(unsigned looks=0;looks<=2;looks++){
		code=PLAY(SWAP_LOOKED,2,looks,&count,JOB_MOVE,MOUNT,"top",OUT);
		check(holds(VICTIM "/keep","victim"),"moving does not remove through a link in place of a directory it copied");
		check(code&&holds(OUT "/top/mid/keep","inside"),"moving reports the link and keeps the whole copy");
	}
	code=PLAY(OTHER_LOOKED,2,0,&count,JOB_MOVE,MOUNT,"top",OUT);
	check(code&&!count.unlinks&&!count.others&&!count.rmdirs,"moving removes nothing from another directory in place of one it copied");
	code=PLAY(SWAP_OPENED,2,1,&count,JOB_MOVE,MOUNT,"top",OUT);
	check(holds(VICTIM "/keep","victim")&&code&&count.unlinks==1,"moving empties only the directory it opened");
	code=PLAY(TOP_OTHER,0,1,&count,JOB_MOVE,MOUNT,"top",OUT);
	check(!count.others&&!count.rmdirs,"moving does not remove another tree that took the name of its source");
	check(code&&holds(OUT "/top/mid/keep","inside"),"moving reports that tree and keeps its copy");
	code=PLAY(GROWN,2,1,&count,JOB_MOVE,MOUNT,"top",OUT);
	check(!count.added,"moving does not remove a source file it did not copy");
	check(code==ENOTEMPTY&&count.unlinks==1&&!count.rmdirs,"moving removes what it copied and reports the folder it keeps");
	code=PLAY(CHANGED,2,1,&count,JOB_MOVE,MOUNT,"top",OUT);
	check(code==ESTALE&&!count.unlinks,"moving keeps and reports a source file written to since it was copied");
	code=PLAY(CHANGED,9,1,&count,JOB_MOVE,MOUNT,"top",OUT);
	check(!code&&count.unlinks==1&&count.rmdirs==2&&holds(OUT "/top/mid/keep","inside"),"moving a tree that does not change removes all of it");
}

static void test_rollback(void){
	counts count;
	int code;
	for(job_kind kind=JOB_COPY;kind<=JOB_MOVE;kind++){
		code=PLAY(READ_FAILS,0,0,&count,kind,MOUNT,"top",OUT);
		check(code==EIO&&!count.unlinks&&!count.rmdirs,"a copy that cannot read all of the source leaves it and says so");
		check(holds(OUT "/top/foreign","foreign")&&holds(OUT "/top/mid/foreign","foreign"),
			"such a copy leaves what others put into its new directories");
		check(absent(OUT "/top/mid/keep")&&absent(OUT "/top/mid/added"),"and removes the files it made itself");
	}
}

static void test_deep(void){
	struct rlimit old,few;
	check(getrlimit(RLIMIT_NOFILE,&old)==0,"read the descriptor limit");
	few=old;few.rlim_cur=64;
	(void)RUN("/bin/rm","-rf",OUT,"/dev/tree-race");
	mkdir("/dev/tree-race",0755);
	check(race_deep_make("deep"),"make a tree deeper than the descriptor limit");
	check(setrlimit(RLIMIT_NOFILE,&few)==0,"lower the descriptor limit");
	check(!WORK(JOB_COPY,BASE,"deep",OUT)&&race_deep_full(OUT "/deep"),"copy a tree deeper than the descriptors");
	check(!WORK(JOB_DELETE,OUT,"deep",NULL)&&absent(OUT "/deep"),"delete a tree deeper than the descriptors");
	check(!WORK(JOB_MOVE,BASE,"deep","/dev/tree-race")&&absent(BASE "/deep")&&race_deep_full("/dev/tree-race/deep"),
		"move a tree deeper than the descriptors to another filesystem");
	check(setrlimit(RLIMIT_NOFILE,&old)==0,"restore the descriptor limit");
	(void)RUN("/bin/rm","-rf",OUT,BASE "/deep","/dev/tree-race");
}

static void test_shapes(void){
	struct stat st;
	char path[96];
	(void)RUN("/bin/rm","-rf",OUT);
	race_many_make();
	check(!WORK(JOB_COPY,BASE,"many",OUT),"copy a folder of many files");
	snprintf(path,sizeof(path),OUT "/many/a-file-with-a-longer-name-%d",MANY_FILES-1);
	check(!absent(path),"the last of many files is copied");
	check(!WORK(JOB_DELETE,BASE,"many",NULL)&&absent(BASE "/many"),"delete a folder of many files");

	fill(VICTIM "/keep","victim");
	mkdir(BASE "/links",0755);
	check(symlink(VICTIM,BASE "/links/inner")==0,"make a link to copy and delete");
	check(!WORK(JOB_COPY,BASE,"links",OUT)&&lstat(OUT "/links/inner",&st)==0&&S_ISLNK(st.st_mode),"a link in the tree is copied as a link");
	check(!WORK(JOB_DELETE,BASE,"links",NULL)&&absent(BASE "/links")&&holds(VICTIM "/keep","victim"),"deleting a link leaves what it names");

	mkdir(BASE "/self",0755);mkdir(BASE "/self/tree",0755);mkdir(BASE "/self/tree/sub",0755);
	check(symlink(BASE "/self/tree/sub",BASE "/around")==0,"make a link back into the tree to copy");
	check(WORK(JOB_COPY,BASE "/self","tree",BASE "/around")==EINVAL,"copying a folder into itself by way of a link is refused");
	check(absent(BASE "/self/tree/sub/tree"),"and leaves nothing of it");
	(void)RUN("/bin/rm","-rf",OUT,BASE "/self",BASE "/around");
}

/* A tree on another filesystem than OUT, cancelled at every step in turn. */
static void test_cancel(bool others){
	unsigned steps=0,kept=0;
	int code=0;
	bool clean=true;
	intruded=others;
	(void)RUN("/bin/rm","-rf",OUT,"/dev/tree-race");
	mkdir("/dev/tree-race",0755);mkdir("/dev/tree-race/tree",0755);mkdir("/dev/tree-race/tree/sub",0755);
	fill("/dev/tree-race/tree/one","one");
	fill("/dev/tree-race/tree/sub/two","two");
	do{
		cancel_count=++steps;
		code=WORK(steps&1U?JOB_MOVE:JOB_COPY,"/dev/tree-race","tree",OUT);
		if(cancel_count)break;
		clean&=code==ECANCELED&&holds("/dev/tree-race/tree/one","one")&&holds("/dev/tree-race/tree/sub/two","two");
		clean&=absent(OUT "/tree/one")&&absent(OUT "/tree/sub/two");
		if(!others||absent(OUT "/tree/foreign"))clean&=absent(OUT "/tree");
		else clean&=holds(OUT "/tree/foreign","foreign");
		if(!holds(OUT "/tree/sub/foreign","foreign"))clean&=absent(OUT "/tree/sub");
		else kept++;
		(void)RUN("/bin/rm","-rf",OUT);
	}while(steps<100U);
	cancel_count=0;
	check(clean&&steps>5U&&steps<100U,others?"a cancelled copy or move leaves what others put into its new folders":
		"a cancelled copy or move leaves the source and nothing else");
	check(others?kept>0:!kept,"files of others were there in one of the runs only");
	check(!code&&holds(OUT "/tree/one","one")&&holds(OUT "/tree/sub/two","two"),"the next one is whole");
	(void)RUN("/bin/rm","-rf",OUT,"/dev/tree-race");
}

void test_file_manager_race(void){
	race_setup();
	test_delete();
	for(unsigned i=0;i<2;i++){
		packaged=i;
		test_copy();
		test_move();
		test_rollback();
		test_deep();
	}
	test_cancel(false);
	test_cancel(true);
	packaged=false;
	test_shapes();
	(void)RUN("/bin/rm","-rf",BASE);
}
