/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/app-launcher.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/window.h>

#define LAUNCHER_TEST_ARGUMENT_MAX 128U
#define LAUNCHER_MANY_ASSOCIATIONS 80U
#define LAUNCHER_MANY_EXTENSIONS 40U

typedef struct launcher_mock launcher_mock;

struct launcher_mock{
	gui_app_launcher_file_info info;
	gui_app_launcher_request request;
	char arguments[GUI_APP_LAUNCHER_ARGUMENT_MAX][LAUNCHER_TEST_ARGUMENT_MAX];
	int inspect_error;
	int execute_error;
	unsigned inspect_count;
	unsigned execute_count;
};

static unsigned failures;
static gui_app_association many_associations[LAUNCHER_MANY_ASSOCIATIONS];
static const char*many_extensions[LAUNCHER_MANY_EXTENSIONS];

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static int mock_inspect(
	void*opaque,const char*path,gui_app_launcher_file_info*info
){
	launcher_mock*mock=opaque;
	(void)path;
	mock->inspect_count++;
	if(mock->inspect_error){errno=mock->inspect_error;return -1;}
	*info=mock->info;
	return 0;
}

static int mock_execute(void*opaque,const gui_app_launcher_request*request){
	launcher_mock*mock=opaque;
	mock->execute_count++;
	if(mock->execute_error){errno=mock->execute_error;return -1;}
	mock->request=*request;
	for(size_t index=0;index<request->argument_count;index++){
		if(strnlen(request->arguments[index],LAUNCHER_TEST_ARGUMENT_MAX)>=
			LAUNCHER_TEST_ARGUMENT_MAX){errno=EOVERFLOW;return -1;}
		strlcpy(mock->arguments[index],request->arguments[index],sizeof(mock->arguments[index]));
		mock->request.arguments[index]=mock->arguments[index];
	}
	mock->request.arguments[request->argument_count]=NULL;
	return 0;
}

static const gui_app_launcher_backend mock_backend={
	.inspect=mock_inspect,
	.execute=mock_execute,
};

static void launch(
	launcher_mock*mock,
	const char*path,uint32_t mode,const void*sample,size_t sample_size,
	const char*media_type,const gui_app_launcher_options*options
){
	*mock=(launcher_mock){
		.info={
			.mode=mode,
			.media_type=media_type,
			.sample_size=sample_size,
		},
	};
	if(sample_size)memcpy(mock->info.sample,sample,sample_size);
	check(gui_app_launcher_open_with_backend(
		path,options,&mock_backend,mock
	)==0,"mock launch succeeds");
	check(mock->inspect_count==1&&mock->execute_count==1,
		"launch inspects and executes exactly once");
}

static void test_builtin_associations(void){
	gui_app_launcher_options options={.display=WINDOW_OUTPUT_INDEX_MAX,.pass_display=true};
	launcher_mock mock;
	static const uint8_t bmp[]={0x42,0x4d,0,0};
	static const uint8_t png[]={0x89,'P','N','G','\r','\n',0x1a,'\n',0,0};
	static const uint8_t binary[]={0,1,2,3};
	launch(&mock,"/pictures/-cover.unknown",S_IFREG|0644,bmp,sizeof(bmp),NULL,&options);
	check(!strcmp(mock.request.program,"/bin/image-viewer")&&
		!strcmp(mock.request.media_type,"image/bmp"),"BMP magic selects image viewer");
	check(mock.request.argument_count==5&&!strcmp(mock.arguments[1],"--display")&&
		!strcmp(mock.arguments[2],"4294967294")&&!strcmp(mock.arguments[3],"--")&&
		!strcmp(mock.arguments[4],"/pictures/-cover.unknown"),
		"graphical request preserves display and path as separate argv entries");
	launch(&mock,"/pictures/PHOTO.PPM",S_IFREG|0644,binary,sizeof(binary),NULL,NULL);
	check(!strcmp(mock.request.program,"/bin/image-viewer")&&
		!strcmp(mock.request.media_type,"image/x-portable-anymap"),
		"case-insensitive PNM extension selects image viewer");
	launch(&mock,"/pictures/-capture.unknown",S_IFREG|0644,png,sizeof(png),NULL,&options);
	check(!strcmp(mock.request.program,"/bin/image-viewer")&&
		!strcmp(mock.request.media_type,"image/png")&&
		!strcmp(mock.arguments[2],"4294967294")&&
		!strcmp(mock.arguments[4],"/pictures/-capture.unknown"),
		"PNG magic selects the output-bound image viewer");
	launch(&mock,"/pictures/PORTRAIT.JPEG",S_IFREG|0644,binary,sizeof(binary),NULL,NULL);
	check(!strcmp(mock.request.program,"/bin/image-viewer")&&
		!strcmp(mock.request.media_type,"image/jpeg"),
		"case-insensitive JPEG extension selects image viewer");
	launch(&mock,"/pictures/photo.bin",S_IFREG|0644,(uint8_t[]){0xff,0xd8,0xff},3,NULL,NULL);
	check(!strcmp(mock.request.program,"/bin/image-viewer")&&
		!strcmp(mock.request.media_type,"image/jpeg"),
		"JPEG magic selects image viewer without a filename extension");
	launch(&mock,"/notes/README",S_IFREG|0644,"hello\n",6,NULL,NULL);
	check(!strcmp(mock.request.program,"/bin/text-editor")&&
		!strcmp(mock.request.media_type,"text/plain"),
		"bounded content sniffing selects text editor without an extension");
	launch(&mock,"/notes/data.TXT",S_IFREG|0644,binary,sizeof(binary),NULL,NULL);
	check(!strcmp(mock.request.program,"/bin/text-editor"),
		"text extension provides a deterministic binary-content fallback");
}

static void test_special_file_types(void){
	gui_app_launcher_options options={.display=2,.pass_display=true};
	launcher_mock mock;
	launch(&mock,"/home/root",S_IFDIR|0755,NULL,0,NULL,&options);
	check(!strcmp(mock.request.program,"/bin/file-manager")&&
		!strcmp(mock.request.media_type,"inode/directory")&&
		!strcmp(mock.arguments[4],"/home/root"),"directories open through file-manager");
	launch(&mock,"/bin/task;touch-bad",S_IFREG|0755,"text",4,"text/plain",&options);
	check(!strcmp(mock.request.program,"/bin/task;touch-bad")&&
		mock.request.argument_count==1&&!strcmp(mock.arguments[0],"/bin/task;touch-bad")&&
		!mock.request.arguments[1]&&!mock.request.graphical,
		"executable paths run directly with an explicitly terminated argv");
}

static void test_custom_associations(void){
	static const char*const first_extensions[]={"asset"};
	static const char*const second_extensions[]={"asset"};
	static const gui_app_association associations[]={
		{
			.media_type="application/x-project",
			.extensions=first_extensions,
			.extension_count=1,
			.handler="/bin/first-handler",
		},
		{
			.media_type="application/x-project",
			.extensions=second_extensions,
			.extension_count=1,
			.handler="/bin/second-handler",
		},
	};
	gui_app_launcher_options options={
		.associations=associations,
		.association_count=sizeof(associations)/sizeof(associations[0]),
	};
	launcher_mock mock;
	launch(&mock,"/work/file.bin",S_IFREG|0644,"data",4,"application/x-project",&options);
	check(!strcmp(mock.request.program,"/bin/first-handler"),
		"first MIME association wins deterministically");
	launch(&mock,"/work/file.AsSeT",S_IFREG|0644,(uint8_t[]){0},1,NULL,&options);
	check(!strcmp(mock.request.program,"/bin/first-handler"),
		"first extension association wins deterministically");
	for(size_t index=0;index<LAUNCHER_MANY_ASSOCIATIONS;index++)
		many_associations[index]=(gui_app_association){.handler="/bin/unmatched"};
	for(size_t index=0;index<LAUNCHER_MANY_EXTENSIONS;index++)
		many_extensions[index]="unused";
	many_extensions[LAUNCHER_MANY_EXTENSIONS-1]="asset";
	many_associations[LAUNCHER_MANY_ASSOCIATIONS-1]=(gui_app_association){
		.extensions=many_extensions,
		.extension_count=LAUNCHER_MANY_EXTENSIONS,
		.handler="/bin/scalable-handler",
	};
	options=(gui_app_launcher_options){
		.associations=many_associations,
		.association_count=LAUNCHER_MANY_ASSOCIATIONS,
	};
	launch(&mock,"/work/file.asset",S_IFREG|0644,(uint8_t[]){0},1,NULL,&options);
	check(!strcmp(mock.request.program,"/bin/scalable-handler"),
		"association matching reaches extensions beyond both former fixed limits");
}

static void test_validation_and_errors(void){
	gui_app_launcher_file_info info={.mode=S_IFREG|0644};
	gui_app_launcher_request request;
	gui_app_launcher_options options={.association_count=1};
	launcher_mock mock={.info={.mode=S_IFREG|0644},.inspect_error=EACCES};
	errno=0;
	check(gui_app_launcher_resolve(
		"/dev/node",&(gui_app_launcher_file_info){.mode=S_IFCHR|0600},
		NULL,&request
	)<0&&errno==EOPNOTSUPP,"unsupported special files are rejected");
	errno=0;
	info.sample_size=GUI_APP_LAUNCHER_SAMPLE_MAX+1;
	check(gui_app_launcher_resolve("/file",&info,NULL,&request)<0&&errno==EINVAL,
		"oversized inspection samples are rejected");
	errno=0;
	info.sample_size=0;
	check(gui_app_launcher_resolve("/file",&info,&options,&request)<0&&errno==EINVAL,
		"association options reject a count without an array");
	errno=0;
	check(gui_app_launcher_open_with_backend(
		"/secret",NULL,&mock_backend,&mock
	)<0&&errno==EACCES&&mock.execute_count==0,
		"inspection errors propagate without executing a handler");
	mock=(launcher_mock){
		.info={.mode=S_IFREG|0644,.sample_size=1,.sample={'x'}},
		.execute_error=ENOMEM,
	};
	errno=0;
	check(gui_app_launcher_open_with_backend(
		"/file",NULL,&mock_backend,&mock
	)<0&&errno==ENOMEM&&mock.execute_count==1,"execution errors propagate unchanged");
}

int main(void){
	test_builtin_associations();
	test_special_file_types();
	test_custom_associations();
	test_validation_and_errors();
	if(failures){printf("Application launcher selftest: %u failure(s)\n",failures);return 1;}
	puts("Application launcher selftest: all checks passed");
	return 0;
}
