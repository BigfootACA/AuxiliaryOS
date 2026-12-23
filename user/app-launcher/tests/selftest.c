/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<gui/app-launcher.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/window.h>
#include<unistd.h>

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

static void test_mime_database(void){
	gui_mime_database database={0};
	gui_mime_database invalid={0};
	static const uint8_t png[]={0x89,'P','N','G','\r','\n',0x1a,'\n'};
	static const uint8_t jpeg[]={0xff,0xd8,0xff,0xe0};
	static const uint8_t bmp[]={'B','M',0x34,0x12};
	static const uint8_t zip[]={'P','K',0x03,0x04};
	static const uint8_t pdf[]={'%','P','D','F','-',0};
	check(gui_mime_database_load(&database,GUI_MIME_DATABASE_PATH)==0,
		"shared MIME subset parses from its installed XML data file");
	if(!database.count)return;
	check(!strcmp(gui_mime_canonical_type(&database,"application/x-pdf"),"application/pdf"),
		"MIME aliases resolve to their canonical type");
	check(!strcmp(gui_mime_detect(&database,"/tmp/image.bin",png,sizeof(png)),"image/png")&&
		!strcmp(gui_mime_detect(&database,"/tmp/file.pdf",jpeg,sizeof(jpeg)),"image/jpeg"),
		"magic signatures take precedence over filename globs");
	check(!strcmp(gui_mime_detect(&database,"/tmp/capture.BMP",bmp,sizeof(bmp)),"image/bmp")&&
		!strcmp(gui_mime_detect(&database,"/tmp/archive.bin",zip,sizeof(zip)),"application/zip"),
		"escaped byte values and optional masks match bounded samples");
	check(!strcmp(gui_mime_detect(&database,"/tmp/report.pdf",pdf,sizeof(pdf)),"application/pdf")&&
		!strcmp(gui_mime_detect(&database,"/tmp/readme.TXT","text",4),"text/plain"),
		"offset-range magic and case-insensitive weighted globs resolve types");
	check(!strcmp(gui_mime_detect(&database,"/tmp/unknown",NULL,0),"application/octet-stream"),
		"unmatched files fall back to application/octet-stream");
	errno=0;
	check(!gui_mime_detect(&invalid,"/tmp/unknown",NULL,0)&&errno==EINVAL,
		"an invalid MIME database is reported instead of appearing unknown");
	errno=0;
	check(!gui_mime_detect(&database,"",NULL,0)&&errno==EINVAL,
		"an empty path is rejected as malformed input");
	errno=0;
	check(!gui_mime_detect(&database,"/tmp/unknown",NULL,1)&&errno==EINVAL,
		"a nonzero sample size requires sample data");
	errno=0;
	check(!gui_mime_detect(&database,"/tmp/unknown",png,GUI_MIME_SAMPLE_MAX+1U)&&errno==E2BIG,
		"oversized samples preserve the size error");
	gui_mime_database_clear(&database);
}

static void test_registered_associations(void){
	static const char*const image_types[]={"image/bmp","image/gif","image/jpeg","image/png","image/x-portable-anymap"};
	static const char*const text_types[]={"text/plain","text/html","text/markdown","text/css","application/json","application/xml"};
	gui_app_registry registry={0};
	gui_app_registry_entry image={
		.id="image-viewer",.name="Image Viewer",.program="/kifs/bin/desktopd",
		.media_types=(char**)image_types,.media_type_count=5,
	};
	gui_app_registry_entry text={
		.id="text-editor",.name="Text Editor",.program="/kifs/bin/desktopd",
		.media_types=(char**)text_types,.media_type_count=6,
	};
	gui_app_launcher_options options={
		.registry=&registry,.default_app_id="image-viewer",
		.display=WINDOW_OUTPUT_INDEX_MAX,.pass_display=true,
	};
	launcher_mock mock;
	static const uint8_t bmp[]={'B','M',0,0};
	static const uint8_t png[]={0x89,'P','N','G','\r','\n',0x1a,'\n',0,0};
	static const uint8_t binary[]={0,1,2,3};
	if(gui_app_registry_add(&registry,&image)<0||gui_app_registry_add(&registry,&text)<0){
		check(false,"application registry owns validated capability records");
		gui_app_registry_clear(&registry);return;
	}
	check(true,"application registry owns validated capability records");
	launch(&mock,"/pictures/-cover.unknown",S_IFREG|0644,bmp,sizeof(bmp),NULL,&options);
	check(!strcmp(mock.request.app_id,"image-viewer")&&
		!strcmp(mock.request.program,"/kifs/bin/desktopd")&&
		!strcmp(mock.request.media_type,"image/bmp"),"BMP magic selects a capable registered app");
	check(mock.request.argument_count==5&&!strcmp(mock.arguments[1],"--display")&&
		!strcmp(mock.arguments[2],"4294967294")&&!strcmp(mock.arguments[3],"--")&&
		!strcmp(mock.arguments[4],"/pictures/-cover.unknown"),
		"graphical requests preserve output and file as separate arguments");
	launch(&mock,"/pictures/-capture.unknown",S_IFREG|0644,png,sizeof(png),NULL,&options);
	check(!strcmp(mock.request.media_type,"image/png")&&
		!strcmp(mock.arguments[2],"4294967294"),"PNG bytes resolve through the MIME database");
	options.default_app_id="text-editor";
	launch(&mock,"/notes/data.TXT",S_IFREG|0644,binary,sizeof(binary),NULL,&options);
	check(!strcmp(mock.request.app_id,"text-editor")&&
		!strcmp(mock.request.media_type,"text/plain"),
		"a registered app handles a weighted filename glob");
	options.default_app_id="image-viewer";
	check(gui_app_launcher_resolve("/notes/data.txt",
		&(gui_app_launcher_file_info){.mode=S_IFREG|0644},&options,&mock.request)<0&&errno==ENOENT,
		"an app without the detected capability cannot be used as its default");
	options.default_app_id=NULL;
	check(gui_app_launcher_resolve("/pictures/cover.png",
		&(gui_app_launcher_file_info){.mode=S_IFREG|0644},&options,&mock.request)<0&&errno==ENOENT,
		"missing defaults request an interactive app choice");
	gui_app_registry_clear(&registry);
}

static void test_package_associations(void){
	static const char*const types[]={"text/plain"};
	gui_app_registry registry={0};
	gui_app_registry_entry editor={
		.id="org.example.editor",.name="Editor",.program="/bin/pkgd",
		.activity="org.example.editor.Main",
		.media_types=(char**)types,.media_type_count=1,
	};
	gui_app_launcher_options options={
		.registry=&registry,.default_app_id="org.example.editor",.display=2,.pass_display=true,
	};
	launcher_mock mock;
	check(gui_app_registry_add(&registry,&editor)==0,"the registry takes a package");
	launch(&mock,"/notes/-a file.txt",S_IFREG|0644,"text",4,NULL,&options);
	check(!strcmp(mock.request.program,"/bin/pkgd")&&mock.request.argument_count==6&&
		!strcmp(mock.arguments[1],"pkg")&&!strcmp(mock.arguments[2],"launch")&&
		!strcmp(mock.arguments[3],"org.example.editor")&&
		!strcmp(mock.arguments[4],"org.example.editor.Main")&&
		!strcmp(mock.arguments[5],"/notes/-a file.txt"),
		"pkgd launches the package with the path as its argument");
	errno=0;
	check(gui_app_launcher_resolve("notes/a.txt",
		&(gui_app_launcher_file_info){.mode=S_IFREG|0644},&options,&mock.request)<0&&errno==EINVAL,
		"a relative path means nothing to a package");
	editor.program="/kifs/bin/desktopd";errno=0;
	check(gui_app_registry_add(&registry,&editor)<0&&errno==EINVAL,
		"nothing but pkgd launches a package");
	gui_app_registry_clear(&registry);
}

static void test_special_file_types(void){
	gui_app_launcher_options options={.display=2,.pass_display=true};
	launcher_mock mock;
	launch(&mock,"/home/root",S_IFDIR|0755,NULL,0,NULL,&options);
	check(!strcmp(mock.request.program,"/bin/file-manager")&&
		!strcmp(mock.request.app_id,"file-manager")&&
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
	static const gui_app_association association={
		.media_type="application/octet-stream",.handler="/bin/handler",
	};
	gui_app_launcher_file_info info={.mode=S_IFREG|0644};
	gui_app_launcher_request request;
	gui_app_launcher_options options={.association_count=1};
	gui_app_launcher_options launch_options={.associations=&association,.association_count=1};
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
		"/file",&launch_options,&mock_backend,&mock
	)<0&&errno==ENOMEM&&mock.execute_count==1,"execution errors propagate unchanged");
}

static void test_registry_validation(void){
	static char*types[]={"application/json"};
	static char*duplicates[]={"application/json","application/json"};
	gui_app_registry_entry entry={
		.id="path-validation",.name="Path validation",
		.program="/kifs/bin/desktopd",
		.media_types=types,.media_type_count=1,
	};
	gui_app_registry_entry copy={0};
	char untrusted[]="/tmp/app-registry-path-XXXXXX";
	int fd;
	check(gui_app_registry_entry_copy(&copy,&entry)==0,
		"root-owned canonical executable paths pass registry validation");
	gui_app_registry_entry_clear(&copy);
	entry.program="kifs/bin/open";errno=0;
	check(gui_app_registry_entry_copy(&copy,&entry)<0&&errno==EINVAL,
		"relative executable paths are rejected");
	entry.program="/kifs/bin/../bin/open";errno=0;
	check(gui_app_registry_entry_copy(&copy,&entry)<0&&errno==EINVAL,
		"noncanonical executable paths are rejected");
	entry.program="/kifs/bin/no-such-registered-program";errno=0;
	check(gui_app_registry_entry_copy(&copy,&entry)<0&&errno==ENOENT,
		"missing executable paths are rejected");
	entry.program="/kifs/bin/desktopd";entry.icon="";errno=0;
	check(gui_app_registry_entry_copy(&copy,&entry)<0&&errno==EINVAL,
		"empty optional display metadata is rejected");
	entry.icon=NULL;
	entry.media_types=duplicates;entry.media_type_count=2;errno=0;
	check(gui_app_registry_entry_copy(&copy,&entry)<0&&errno==EEXIST,
		"duplicate MIME declarations are rejected consistently");
	entry.media_types=types;entry.media_type_count=1;
	if((fd=mkstemp(untrusted))>=0){
		int owned=fchmod(fd,0700)==0&&fchown(fd,1001,1001)==0;
		close(fd);entry.program=untrusted;errno=0;
		check(owned&&gui_app_registry_entry_copy(&copy,&entry)<0&&errno==EACCES,
			"non-root-owned executable paths are rejected");
		unlink(untrusted);
	}else check(false,"create a non-root-owned executable-path fixture");
}

static bool write_entry_file(const char*path,const char*contents){
	FILE*file=fopen(path,"w");
	if(!file)return false;
	bool ok=fputs(contents,file)>=0;
	if(fclose(file)<0)ok=false;
	return ok;
}

static void test_registry_desktop_filter(void){
	static const char valid[]=
		"[Desktop Entry]\nType=Application\nName=Registry test\n"
		"Name[zh_CN]=注册表测试\nExec=/kifs/bin/desktopd\n";
	static const char unknown[]=
		"<mime-info><application id=\"nested\"><name>Nested</name>"
		"<exec>/kifs/bin/desktopd</exec></application></mime-info>";
	static const char malformed[]=
		"[Desktop Entry]\nType=Application\nName=Broken\nExec=relative\n";
	static const char missing[]=
		"[Desktop Entry]\nType=Application\nName=Missing\nExec=/kifs/bin/no-such-program\n";
	const char*directory="/tmp/app-registry-selftest";
	gui_app_registry registry={0};
	gui_app_registry_entry entry={0};
	char valid_path[128],unknown_path[128],bad_path[128],missing_path[128],link_path[128];
	check(mkdir(directory,0700)==0,"create an application registry fixture directory");
	snprintf(valid_path,sizeof(valid_path),"%s/registry-test.desktop",directory);
	snprintf(unknown_path,sizeof(unknown_path),"%s/20-unknown.xml",directory);
	snprintf(bad_path,sizeof(bad_path),"%s/30-malformed.desktop",directory);
	snprintf(missing_path,sizeof(missing_path),"%s/40-missing.desktop",directory);
	snprintf(link_path,sizeof(link_path),"%s/15-symlink.desktop",directory);
	check(write_entry_file(valid_path,valid)&&write_entry_file(unknown_path,unknown),
		"write application and unrelated fixtures");
	errno=0;
	check(symlink(valid_path,link_path)==0&&
		gui_app_registry_entry_load(&entry,link_path)<0&&errno==ELOOP,
		"application registry descriptors are not followed through symlinks");
	gui_app_registry_entry_clear(&entry);unlink(link_path);
	check(gui_app_registry_load_dir(&registry,directory)==0&&registry.count==1&&
		!strcmp(registry.items[0].id,"registry-test")&&
		!strcmp(gui_app_registry_entry_title(&registry.items[0],"zh-CN"),"注册表测试"),
		"the registry reads supplied localized names and ignores unrelated files");
	gui_app_registry_clear(&registry);
	errno=0;
	check(write_entry_file(bad_path,malformed)&&
		gui_app_registry_entry_load(&entry,bad_path)<0&&errno==EINVAL,
		"malformed desktop entries are rejected");
	gui_app_registry_entry_clear(&entry);
	errno=0;
	check(write_entry_file(missing_path,missing)&&
		gui_app_registry_entry_load(&entry,missing_path)<0&&errno==ENOENT,
		"desktop entries without their program are rejected");
	gui_app_registry_entry_clear(&entry);
	check(gui_app_registry_load_dir(&registry,directory)==0&&registry.count==1&&
		!strcmp(registry.items[0].id,"registry-test"),
		"rejected desktop entries leave the other applications registered");
	gui_app_registry_clear(&registry);
	unlink(valid_path);unlink(unknown_path);unlink(bad_path);unlink(missing_path);
	unlink(link_path);rmdir(directory);
	check(gui_app_registry_load_dir(&registry,directory)==0&&!registry.count,
		"a missing applications directory is an empty registry");
	gui_app_registry_clear(&registry);
}

static void test_registry_ipc(void){
	static char*types[]={"application/json"};
	static const char id[]="app-launcher-selftest";
	gui_app_registry_entry entry={
		.id=(char*)id,.name="Launcher test",.program="/kifs/bin/desktopd",
		.media_types=types,.media_type_count=1,
	};
	gui_app_registry registry={0};
	char saved[GUI_APP_REGISTRY_ID_MAX];
	(void)gui_app_registry_unregister(id);
	check(gui_app_registry_query(&registry)==0,"application registry property is readable");
	check(gui_app_registry_register(&entry)==0&&
		gui_app_registry_query(&registry)==0&&
		gui_app_registry_handles(gui_app_registry_find(&registry,id),"application/json"),
		"privileged registration publishes an installed MIME capability");
	check(gui_app_registry_set_default(&registry,"application/json",id)==0&&
		gui_app_registry_get_default(&registry,"application/json",saved,sizeof(saved))==0&&
		!strcmp(saved,id),"confd stores and validates a per-user default app ID");
	if(geteuid()==0){
		bool private_default,denied;
		if(seteuid(1001)<0)check(false,"drop credentials for the IPCBus caller test");
		else{
			errno=0;
			private_default=gui_app_registry_get_default(
				&registry,"application/json",saved,sizeof(saved)
			)<0&&errno==ENOENT;
			errno=0;denied=gui_app_registry_register(&entry)<0&&errno==EACCES;
			if(seteuid(0)<0)_exit(1);
			check(private_default,"MIME defaults are scoped to the IPCBus caller UID");
			check(denied,"unprivileged IPCBus peers cannot mutate the global registry");
		}
	}
	check(gui_app_registry_delete_default("application/json")==0&&
		gui_app_registry_unregister(id)==0&&gui_app_registry_query(&registry)==0&&
		!gui_app_registry_find(&registry,id),
		"default removal and app unregistration update their registries");
	gui_app_registry_clear(&registry);
}

int main(void){
	test_mime_database();
	test_registered_associations();
	test_package_associations();
	test_special_file_types();
	test_custom_associations();
	test_validation_and_errors();
	test_registry_validation();
	test_registry_desktop_filter();
	test_registry_ipc();
	if(failures){printf("Application launcher selftest: %u failure(s)\n",failures);return 1;}
	puts("Application launcher selftest: all checks passed");
	return 0;
}
