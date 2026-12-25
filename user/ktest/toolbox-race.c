/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* rm, cp and mv over trees that change under them, at points the test picks. */
#include"tree-race.h"
#include"../file-tree.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<string.h>
#include<unistd.h>
#include<sys/resource.h>
#include<sys/stat.h>
#include<sys/wait.h>

static int run_command(void*argv){return race_run(argv,NULL,NULL);}
#define PLAY_AT(scene,arm,looks,count,...) race_play(scene,arm,looks,run_command,(char*[]){__VA_ARGS__,NULL},count)
#define PLAY(scene,arm,count,...) PLAY_AT(scene,arm,1,count,__VA_ARGS__)

static void test_swaps(void){
	counts count;
	int status;
	status=PLAY(SWAP_LOOKED,0,&count,"/bin/rm","-r",TOP);
	check(holds(VICTIM "/keep","victim"),"rm -r does not follow a directory replaced by a link before it is opened");
	check(status==1&&!count.unlinks,"rm -r reports the directory it could not enter");
	status=PLAY(SWAP_OPENED,0,&count,"/bin/rm","-r",TOP);
	check(holds(VICTIM "/keep","victim"),"rm -r does not follow a directory replaced by a link after it is opened");
	check(status==1&&count.unlinks==1,"rm -r empties the directory it opened and reports the link in its place");
	status=PLAY(EMPTIED_OTHER,0,&count,"/bin/rm","-r",TOP);
	check(!count.rmdirs,"rm -r does not remove another directory that took the name of the one it emptied");
	check(status==1&&count.unlinks==1,"rm -r reports the directory that took the name");

	status=PLAY(SWAP_LOOKED,0,&count,"/bin/cp","-r",TOP,OUT);
	check(status==1&&!holds(OUT "/mid/keep","victim"),"cp -r does not read through a source directory replaced before it is opened");
	status=PLAY(SWAP_OPENED,0,&count,"/bin/cp","-r",TOP,OUT);
	check(status==0&&holds(OUT "/mid/keep","inside"),"cp -r copies the source directory it opened, not the link in its place");
	status=PLAY(FILE_LOOKED,0,&count,"/bin/cp","-r",TOP,OUT);
	check(status==1&&!holds(OUT "/mid","victim"),"cp -r does not read through a source file replaced by a link");
	status=PLAY(MADE_SWAPPED,0,&count,"/bin/cp","-r",FRESH,TOP);
	check(status==1&&absent(VICTIM "/added"),"cp -r does not write through a new directory replaced by a link");
	status=PLAY(MADE_OTHER,0,&count,"/bin/cp","-r",SOURCE "/mid",TOP);
	check(!count.written,"cp -r does not write in a directory that took the place of the new one");
	check(status==1,"cp -r reports the directory that took the place of the new one");
	status=PLAY(ABSENT_SWAPPED,0,&count,"/bin/cp",SOURCE "/mid/keep",TOP);
	check(status==1&&holds(VICTIM "/keep","victim"),"cp does not write through a link that appears where nothing was");
}

static void test_moves(void){
	counts count;
	int status;
	status=PLAY(SWAP_LOOKED,2,&count,"/bin/mv",TOP,OUT);
	check(holds(OUT "/mid/keep","inside"),"mv to another filesystem copies the tree before the swap");
	check(holds(VICTIM "/keep","victim"),"mv does not remove through a source directory replaced before it is opened");
	check(status==1&&!count.unlinks,"mv reports the source directory it could not enter");
	status=PLAY(SWAP_OPENED,2,&count,"/bin/mv",TOP,OUT);
	check(holds(VICTIM "/keep","victim"),"mv does not remove through a source directory replaced after it is opened");
	check(status==1&&count.unlinks==1,"mv empties the source directory it opened and reports the link in its place");
	status=PLAY(TOP_OTHER,0,&count,"/bin/mv",TOP,OUT);
	check(!count.others&&!count.rmdirs,"mv does not remove another tree that took the name of its source");
	check(status==1&&holds(OUT "/mid/keep","inside"),"mv reports the tree that took the name and keeps its copy");
	status=PLAY(GROWN,2,&count,"/bin/mv",TOP,OUT);
	check(!count.added,"mv does not remove a source file it did not copy");
	check(status==1&&count.unlinks==1&&!count.rmdirs,"mv removes what it copied and reports the directory it keeps");
	status=PLAY(CHANGED,2,&count,"/bin/mv",TOP,OUT);
	check(status==1&&!count.unlinks,"mv keeps and reports a source file written to since it was copied");
}

/*
 * The link is moved after every number of times it can have been read. One of these is
 * between looking at where it leads and going there, which has to be refused.
 */
static void test_link_moved(void){
	counts count;
	bool refused=false,followed=false;
	for(unsigned looks=1;looks<=24&&!followed;looks++){
		int status=PLAY_AT(LINK_MOVED,0,looks,&count,"/bin/cp","-r","--keep-directory-symlink",FRESH,TOP);
		bool nowhere=absent(INSIDE "/added")&&absent(VICTIM "/added");
		if(status==1&&nowhere)refused=true;
		followed=status==0&&!absent(INSIDE "/added");
	}
	check(followed,"cp -r --keep-directory-symlink copies to where the link leads");
	check(refused,"cp -r --keep-directory-symlink refuses a link moved since it was looked at");
}

static void test_recreated(void){
	counts count;
	int status=PLAY(RECREATED,0,&count,"/bin/rm","-r",TOP);
	check(status==1&&count.unlinks<10,"rm -r gives up on a name that keeps coming back");
	status=PLAY(RENEWED,0,&count,"/bin/rm","-r",TOP);
	check(status==1&&count.unlinks<10,"rm -r gives up on a directory that keeps filling");
	status=PLAY(RECREATED,0,&count,"/bin/mv",TOP,OUT);
	check(status==1&&count.unlinks<10&&holds(OUT "/mid/keep","inside"),"mv keeps its copy and gives up on a source that keeps coming back");
}

/* rm -ri asks between looking at a directory and opening it, which is time enough to replace it. */
static void test_prompt_swap(bool link){
	char*argv[]={"/bin/rm","-ri",BASE "/ask",NULL};
	char prompt[256];
	size_t length=0;
	int input,errors,status=0,pid;
	bool swapped=false;
	(void)RUN("/bin/rm","-rf",BASE "/ask",BASE "/other");
	mkdir(BASE "/ask",0755);mkdir(BASE "/ask/mid",0755);fill(BASE "/ask/mid/keep","inside");
	mkdir(BASE "/other",0755);fill(BASE "/other/keep","victim");
	if(link){
		check(rename(BASE "/other",BASE "/linked")==0&&symlink(BASE "/linked",BASE "/other")==0,"make a link to swap in");
	}
	pid=race_run(argv,&input,&errors);
	while(pid>0){
		char c;
		if(read(errors,&c,1)!=1)break;
		if(length<sizeof(prompt)-1)prompt[length++]=c;
		if(c!='?')continue;
		prompt[length]=0;length=0;
		if(!swapped&&strstr(prompt,"/mid'"))
			swapped=renameat2(AT_FDCWD,BASE "/ask/mid",AT_FDCWD,BASE "/other",RENAME_EXCHANGE)==0;
		(void)write(input,"y\n",2);
	}
	close(input);close(errors);
	check(pid>0&&waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==1,"rm -ri reports the replaced directory");
	check(swapped,"replace the directory while rm -ri asks about it");
	if(link){
		check(holds(BASE "/linked/keep","victim"),"rm -ri does not follow the link put in place of the directory");
		(void)RUN("/bin/rm","-rf",BASE "/linked");
	}else check(holds(BASE "/ask/mid/keep","victim"),"rm -ri does not empty another directory than the one it asked about");
	check(holds(BASE "/other/keep","inside"),"the directory moved away is left alone");
	(void)RUN("/bin/rm","-rf",BASE "/ask",BASE "/other");
}

/* What is taken for a directory just made: the commands leave no point to change its owner at. */
static void test_enter_made(void){
	tree_dir dir;
	int at=open(BASE,O_RDONLY|O_DIRECTORY);
	check(at>=0&&mkdirat(at,"made",0755)==0&&tree_enter_made(at,"made",&dir)==0,"enter a new directory");
	tree_leave(&dir);
	fill(BASE "/made/file","data");
	check(tree_enter_made(at,"made",&dir)<0&&errno==ESTALE,"a directory with something in it is not a new one");
	check(unlink(BASE "/made/file")==0&&chown(BASE "/made",1000,1000)==0&&
		tree_enter_made(at,"made",&dir)<0&&errno==ESTALE,"an empty directory of someone else is not a new one");
	check(rmdir(BASE "/made")==0&&symlink(VICTIM,BASE "/made")==0&&tree_enter_made(at,"made",&dir)<0,"a link is not a new directory");
	unlink(BASE "/made");
	if(at>=0)close(at);
}

static void test_deep(void){
	struct rlimit old,few;
	check(getrlimit(RLIMIT_NOFILE,&old)==0,"read the descriptor limit");
	few=old;few.rlim_cur=64;
	(void)RUN("/bin/rm","-rf","/dev/tree-race-deep");
	check(race_deep_make("deep"),"make a tree deeper than the descriptor limit");
	check(setrlimit(RLIMIT_NOFILE,&few)==0,"lower the descriptor limit");
	check(RUN("/bin/cp","-r",BASE "/deep",BASE "/deep-copy")==0&&race_deep_full(BASE "/deep-copy"),"cp -r copies a tree deeper than its descriptors");
	check(RUN("/bin/rm","-r",BASE "/deep-copy")==0&&absent(BASE "/deep-copy"),"rm -r removes a tree deeper than its descriptors");
	check(RUN("/bin/mv",BASE "/deep","/dev/tree-race-deep")==0&&absent(BASE "/deep")&&race_deep_full("/dev/tree-race-deep"),
		"mv moves a tree deeper than its descriptors to another filesystem");
	check(RUN("/bin/rm","-r","/dev/tree-race-deep")==0&&absent("/dev/tree-race-deep"),"rm -r removes the moved tree");
	check(setrlimit(RLIMIT_NOFILE,&old)==0,"restore the descriptor limit");
	(void)RUN("/bin/rm","-rf",BASE "/deep",BASE "/deep-copy","/dev/tree-race-deep");
}

static void test_many(void){
	char path[64];
	race_many_make();
	check(RUN("/bin/cp","-r",BASE "/many",BASE "/many-copy")==0,"cp -r copies a directory of many files");
	snprintf(path,sizeof(path),BASE "/many-copy/a-file-with-a-longer-name-%d",MANY_FILES-1);
	check(!absent(path),"the last of many files is copied");
	check(RUN("/bin/rm","-r",BASE "/many",BASE "/many-copy")==0&&absent(BASE "/many")&&absent(BASE "/many-copy"),
		"rm -r removes directories of many files");
}

/* What a link named as an operand, or found in the tree, means to each. */
static void test_links(void){
	struct stat st;
	(void)RUN("/bin/rm","-rf",OUT);
	fill(VICTIM "/keep","victim");
	mkdir(BASE "/links",0755);
	check(symlink(VICTIM,BASE "/links/inner")==0&&symlink(BASE "/links",BASE "/operand")==0,"make links to copy and remove");
	check(RUN("/bin/cp","-r",BASE "/operand",OUT)==0&&lstat(OUT,&st)==0&&S_ISLNK(st.st_mode),"cp -r copies a link operand as a link");
	check(RUN("/bin/rm","-r",OUT)==0&&absent(OUT)&&!absent(BASE "/links/inner"),"rm -r removes a link operand and not what it names");
	check(RUN("/bin/cp","-rH",BASE "/operand",OUT)==0&&lstat(OUT,&st)==0&&S_ISDIR(st.st_mode)&&
		lstat(OUT "/inner",&st)==0&&S_ISLNK(st.st_mode),"cp -rH follows a link operand and copies the links below it");
	check(RUN("/bin/rm","-r",OUT)==0&&holds(VICTIM "/keep","victim"),"rm -r removes links in the tree and not what they name");
	check(RUN("/bin/cp","-rL",BASE "/operand",OUT)==0&&lstat(OUT "/inner",&st)==0&&S_ISDIR(st.st_mode)&&
		holds(OUT "/inner/keep","victim"),"cp -rL follows every link");
	check(RUN("/bin/rm","-r",OUT)==0,"remove the followed copy");
	check(symlink("..",BASE "/links/up")==0&&RUN("/bin/cp","-rL",BASE "/links",OUT)==1,"cp -rL reports a link that leads back above the copy");
	check(holds(OUT "/inner/keep","victim"),"and copies the rest");
	(void)RUN("/bin/rm","-rf",OUT,BASE "/operand",BASE "/links");
}

void test_toolbox_race(void){
	race_setup();
	test_swaps();
	test_moves();
	test_link_moved();
	test_recreated();
	test_prompt_swap(true);
	test_prompt_swap(false);
	test_enter_made();
	test_deep();
	test_many();
	test_links();
	(void)RUN("/bin/rm","-rf",BASE);
}
