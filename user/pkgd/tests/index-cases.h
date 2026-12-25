/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* What an install accepts has to read back from the index, and one bad record stays one. */
#define INDEX_PACKAGE "/tmp/index-case.zip"
#define INDEX_MANIFEST(id,code,version) \
	"{\"schema\":1,\"id\":\"" id "\",\"version\":{\"code\":" code ",\"name\":\"" version "\"}}"
#define INDEX_WINDOW_MANIFEST \
	"{\"schema\":1,\"id\":\"demo.wide\",\"version\":{\"code\":1,\"name\":\"1\"}," \
	"\"label\":{\"default\":\"Wide\"},\"activities\":[{" \
	"\"id\":\"demo.wide.main\",\"exported\":true,\"entry\":{\"view\":\"/view.xml\"}," \
	"\"window\":{\"resizable\":true,\"minimumDp\":{\"width\":999999.9999999999,\"height\":240}}}]}"
#define INDEX_APP(code) \
	"{\"schema\":1,\"id\":\"demo.back\",\"version\":{\"code\":" code ",\"name\":\"" code "\"}," \
	"\"label\":{\"default\":\"Back\"},\"activities\":[{" \
	"\"id\":\"demo.back.main\",\"exported\":true,\"entry\":{\"view\":\"/view.xml\"}}]}"
#define INDEX_ICONS(id,name) \
	"<?xml version=\"1.0\" encoding=\"UTF-8\"?><SimpleInitIconTheme compatible=\"2\">" \
	"<Id>" id "</Id><Name>" name "</Name></SimpleInitIconTheme>"
#define INDEX_LONG_ID "theme-with-an-identifier-longer-than-a-namespace-can-hold-x"

static void index_put(uint8_t**at,uint32_t value,unsigned bytes){
	while(bytes--)*(*at)++=(uint8_t)value,value>>=8;
}

static uint32_t index_crc(const char*text){
	uint32_t crc=UINT32_MAX;
	for(;*text;text++){
		crc^=(uint8_t)*text;
		for(unsigned bit=0;bit<8;bit++)crc=crc>>1^(crc&1U?0xedb88320U:0);
	}
	return ~crc;
}

static void index_copy(uint8_t**at,const char*text){
	memcpy(*at,text,strlen(text));*at+=strlen(text);
}

/* The image's libzip only reads, so the two stored entries are written out here. */
static int index_package(const char*name,const char*text){
	static uint8_t data[4096];
	const char*names[]={name,"view.xml"},*texts[]={text,"<view/>"};
	uint32_t offsets[2],central;uint8_t*at=data;int fd;
	if(strlen(text)+strlen(name)*2U>sizeof(data)-512U)return -1;
	for(unsigned i=0;i<2;i++){
		offsets[i]=(uint32_t)(at-data);
		index_put(&at,0x04034b50,4);index_put(&at,20,2);index_put(&at,0,6);index_put(&at,0x21,2);
		index_put(&at,index_crc(texts[i]),4);index_put(&at,strlen(texts[i]),4);
		index_put(&at,strlen(texts[i]),4);index_put(&at,strlen(names[i]),2);index_put(&at,0,2);
		index_copy(&at,names[i]);index_copy(&at,texts[i]);
	}
	central=(uint32_t)(at-data);
	for(unsigned i=0;i<2;i++){
		index_put(&at,0x02014b50,4);index_put(&at,0x0314,2);index_put(&at,20,2);
		index_put(&at,0,6);index_put(&at,0x21,2);
		index_put(&at,index_crc(texts[i]),4);index_put(&at,strlen(texts[i]),4);
		index_put(&at,strlen(texts[i]),4);index_put(&at,strlen(names[i]),2);index_put(&at,0,8);
		index_put(&at,0100644U<<16,4);index_put(&at,offsets[i],4);
		index_copy(&at,names[i]);
	}
	uint32_t length=(uint32_t)(at-data)-central;
	index_put(&at,0x06054b50,4);index_put(&at,0,4);index_put(&at,2,2);index_put(&at,2,2);
	index_put(&at,length,4);index_put(&at,central,4);index_put(&at,0,2);
	if((fd=open(INDEX_PACKAGE,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600))<0)return -1;
	ssize_t written=write(fd,data,(size_t)(at-data));
	return close(fd)<0||written!=at-data?-1:0;
}

static int index_install(const char*name,const char*text){
	int made=index_package(name,text);
	check(!made,"write the package of an index case");
	return made<0?-1:install_file(INDEX_PACKAGE,0);
}

static bool index_listed(void){
	return !package_list_status(PKGD_PATH,"List")&&!package_list_status(PKGD_APPS_PATH,"Enumerate");
}

static size_t index_text(char*out,size_t size){
	int fd=open(PKGD_INDEX,O_RDONLY|O_CLOEXEC);ssize_t length;
	if(fd<0)return 0;
	length=read(fd,out,size-1U);close(fd);
	if(length<0)return 0;
	out[length]=0;return (size_t)length;
}

static void index_refused_case(const char*file,const char*text,const char*id,const char*message){
	char label[160];
	int installed_case=index_install(file,text);
	snprintf(label,sizeof(label),"%s is refused",message);
	check(installed_case<0,label);
	snprintf(label,sizeof(label),"%s leaves the store usable",message);
	check(index_listed(),label);
	if(!installed_case)(void)pkgd_test_remove(id);
	/* A store that no longer reads must not hide the later cases. */
	if(!index_listed())(void)unlink(PKGD_INDEX);
}

static char index_buffer[65536];

static void index_damage(void){
	/* The name inside the manifest only: the record's own fields stay as they were. */
	char*text=index_buffer,*at=index_text(text,sizeof(index_buffer))?strstr(text,"\"name\":\"marker-bad\""):NULL;
	check(at!=NULL,"the stored manifest of one package is in the index");
	if(at){
		memcpy(at,"\"nome\"",6);
		check(!chmod(PKGD_INDEX,0600)&&!write_test_file(PKGD_INDEX,text)&&!chmod(PKGD_INDEX,0444),
			"damage one stored manifest");
	}
}

static bool index_kept_damaged(void){
	return index_text(index_buffer,sizeof(index_buffer))&&strstr(index_buffer,"\"nome\":\"marker-bad\"");
}

static void index_disabled_case(void){
	char hash[65];int64_t code=0;
	check(!index_install("manifest.json",INDEX_MANIFEST("demo.kept","1","1"))&&
		!index_install("manifest.json",INDEX_MANIFEST("demo.bad","1","marker-bad")),
		"install the two packages of the damaged record case");
	index_damage();
	check(service_reopens()&&index_listed(),"pkgd lists the store with one record it cannot read");
	check(!pkgd_test_entry("demo.kept",&code,hash)&&code==1,"the other package is still there");
	check(pkgd_test_entry("demo.bad",NULL,NULL)<0&&errno==EBADMSG,"the damaged package is disabled");
	check(!index_install("manifest.json",INDEX_MANIFEST("demo.kept","2","2"))&&index_kept_damaged(),
		"an upgrade of another package keeps the disabled record as it was written");
	check(!pkgd_test_remove("demo.bad")&&index_listed()&&!index_kept_damaged(),
		"the disabled package can be removed");
	check(!pkgd_test_remove("demo.kept"),"remove the package that stayed");
	if(!index_listed())(void)unlink(PKGD_INDEX);
}

static void index_readback_tests(void){
	ipcbus_value*allowed=ipcbus_value_bool(true),*denied=ipcbus_value_bool(false);
	int64_t code=0;char hash[65];
	check(allowed&&!security_set("/developer",allowed),"allow unsigned packages for the index cases");
	check(!index_install("manifest.json",INDEX_MANIFEST("demo.nul","1","\\u005cu0000"))&&
		index_listed()&&!pkgd_test_entry("demo.nul",&code,hash),
		"a version name spelling a NUL escape installs and reads back");
	(void)pkgd_test_remove("demo.nul");
	if(!index_listed())(void)unlink(PKGD_INDEX);
	index_refused_case("icon-theme.xml",INDEX_ICONS(INDEX_LONG_ID,"Long"),"legacy-" INDEX_LONG_ID,
		"an icon theme with an ID too long for a package");
	index_refused_case("icon-theme.xml",INDEX_ICONS("surrogate","&#xD800;"),"legacy-surrogate",
		"an icon theme with a name that is not UTF-8");
	index_refused_case("manifest.json",INDEX_WINDOW_MANIFEST,"demo.wide",
		"a window size that rounds to the limit");
	check(!index_install("manifest.json",INDEX_APP("1")),"install the application the read back case upgrades");
	pkgd_test_fail_readback();
	check(index_install("manifest.json",INDEX_APP("2"))<0&&index_listed()&&
		!pkgd_test_entry("demo.back",&code,hash)&&code==1,
		"a record that does not read back is not installed and the old one stays");
	check(!store_state(1),"the refused upgrade leaves nothing staged");
	(void)pkgd_test_remove("demo.back");
	index_disabled_case();
	check(denied&&!security_set("/developer",denied),"require signatures again");
	ipcbus_value_free(allowed);ipcbus_value_free(denied);
	(void)unlink(INDEX_PACKAGE);
}
