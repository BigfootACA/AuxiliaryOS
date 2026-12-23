/* SPDX-License-Identifier: LGPL-3.0-or-later */

/*
 * The XML app's views: what is shown stays until the new folder is in. Part of
 * transfer-selftest.c, which has the app's native code.
 */
#define VIEW_WORKS 64U

static struct{
	aux_app_native_work_fn work;
	void*opaque;
}view_works[VIEW_WORKS];
static size_t view_work_count;
static bool view_submit_fails;
static char view_root[PATH_MAX/2];

static const char*view_path(const char*name){
	static char path[PATH_MAX];
	snprintf(path,sizeof(path),"%s/%s",view_root,name);
	return path;
}

/* The works run when the test says, as completions arrive later. */
static int view_submit(void*ctx,aux_app_native_work_fn work,void*opaque,const char*callback,uint64_t*id){
	(void)ctx,(void)callback;
	if(view_submit_fails||view_work_count>=VIEW_WORKS){
		errno=EPIPE;
		return -1;
	}
	view_works[view_work_count].work=work;
	view_works[view_work_count].opaque=opaque;
	*id=++view_work_count;
	return 0;
}

static void view_run(size_t index){
	char*text=NULL;
	size_t length=0;
	(void)view_works[index].work(view_works[index].opaque,&text,&length);
	free(text);
}

/* The number of the opened view, or the negative errno. */
static int64_t view_open(const char*name,bool keep){
	script_value result={0};
	int64_t id=0;
	if(fm_view_open(&fm_global,FM_VIEW_MAIN,view_path(name),NULL,0,keep,&result)<0)return -errno;
	(void)ipcbus_value_as_int(result.value,&id);
	ipcbus_value_free(result.value);
	return id;
}

/* 1 when the view is shown, -1 when it is dropped, 0 when it was replaced. */
static int view_take(int64_t id){
	script_value argument={.value=ipcbus_value_int(id)},result={0};
	bool failed=false;
	int taken=0;
	if(fm_view_take(NULL,&argument,1,&result)==0&&result.value&&
	   ipcbus_value_as_bool(ipcbus_value_get(result.value,"failed"),&failed))
		taken=failed?-1:1;
	ipcbus_value_free(result.value);
	ipcbus_value_free(argument.value);
	return taken;
}

static bool view_shows(int64_t id){
	const fm_view*view=fm_global.views[FM_VIEW_MAIN];
	return view&&view->id==(uint64_t)id&&view->listing.count==1&&view->listing.selected_count==1;
}

static void view_file(const char*name){
	int fd=open(view_path(name),O_WRONLY|O_CREAT|O_CLOEXEC,0600);
	if(fd>=0)close(fd);
}

void file_manager_view_selftest(void){
	static const aux_app_native_host host={.submit_work=view_submit};
	char current[PATH_MAX/4];
	int64_t shown,first,second;
	size_t refused=0;
	memset(&fm_global,0,sizeof(fm_global));
	fm_global.backend=gui_file_manager_posix_backend();
	fm_global.host=&host;
	view_work_count=0,view_submit_fails=false;
	if(!getcwd(current,sizeof(current)))current[0]=0;
	snprintf(view_root,sizeof(view_root),"%s/.file-manager-view-selftest-%ld",
		strcmp(current,"/")?current:"",(long)getpid());
	if(mkdir(view_root,0700)<0||mkdir(view_path("a"),0700)<0||
	   mkdir(view_path("b"),0700)<0||mkdir(view_path("c"),0700)<0){
		file_manager_test_check(false,"view fixture is created");
		return;
	}
	view_file("a/one");
	view_file("b/two");

	shown=view_open("a",false);
	file_manager_test_check(!fm_global.views[FM_VIEW_MAIN],"nothing is shown before the first batch");
	view_run(0);
	file_manager_test_check(view_take(shown)==1,"the first batch shows the folder");
	(void)file_manager_listing_select(fm_listing(&fm_global,FM_VIEW_MAIN),0,GUI_FILE_MANAGER_SELECT_REPLACE);

	view_work_count=0;
	first=view_open("missing",false);
	file_manager_test_check(view_shows(shown),"the shown folder stays while another opens");
	view_run(0);
	file_manager_test_check(view_take(first)==-1&&view_shows(shown),
		"a folder that cannot be opened changes nothing");

	view_work_count=0;
	view_submit_fails=true;
	file_manager_test_check(view_open("b",false)==-EPIPE&&view_shows(shown)&&
		!fm_global.pending[FM_VIEW_MAIN],"a refused work changes nothing");
	view_submit_fails=false;

	view_work_count=0;
	first=view_open("b",false);
	second=view_open("c",false);
	view_run(0);
	view_run(1);
	file_manager_test_check(view_take(first)==0&&view_shows(shown),"a replaced request is dropped");
	file_manager_test_check(view_take(second)==1&&fm_global.views[FM_VIEW_MAIN]->id==(uint64_t)second,
		"the latest request is shown");

	view_work_count=0;
	shown=view_open("a",false);
	view_run(0);
	(void)view_take(shown);
	(void)file_manager_listing_select(fm_listing(&fm_global,FM_VIEW_MAIN),0,GUI_FILE_MANAGER_SELECT_REPLACE);
	(void)unlink(view_path("a/one"));
	(void)rmdir(view_path("a"));
	view_work_count=0;
	first=view_open("a",true);
	view_run(0);
	file_manager_test_check(view_take(first)==-1&&view_shows(shown),
		"a failed refresh keeps the list and the selection");

	/* Works that never finish: opening is refused, and no view is lost. */
	view_work_count=0;
	for(unsigned index=0;index<FM_RETIRED+4U;index++)
		if(view_open("b",false)==-EBUSY)refused++;
	file_manager_test_check(refused==3&&view_shows(shown),"hung folders are bounded");
	for(size_t index=0;index<view_work_count;index++)view_run(index);
	file_manager_test_check(fm_view_reclaim(&fm_global)==0&&!fm_global.retired,
		"every replaced view is reclaimed");

	fm_view_retire(&fm_global,&fm_global.pending[FM_VIEW_MAIN]);
	fm_view_retire(&fm_global,&fm_global.views[FM_VIEW_MAIN]);
	fm_global.host=NULL;
	(void)fm_global.backend->remove_path(NULL,view_root,GUI_FILE_MANAGER_ENTRY_DIRECTORY);
}
