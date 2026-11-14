/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../model.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<sys/wait.h>
#include<unistd.h>

static unsigned failures;
static const char*const secret_directory="/run/confmgr-selftest";
static const char*const secret_file="/run/confmgr-selftest/store";
static const char*const secret_key="/run/confmgr-selftest/key";
static const char*const secret_key_away="/run/confmgr-selftest/key.away";
static const char*const secret_path="/confmgr-selftest/token";
static const char*const secret_user_path="/confmgr-selftest/user-token";
static const char*const secret_canary="confmgr-secret-canary";
static bool secret_available;

static int fixture_data(const char*path,const void*data,size_t length){
	int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
	const char*next=data;
	size_t offset=0;
	if(fd<0)return -1;
	while(offset<length){
		ssize_t written=write(fd,next+offset,length-offset);
		if(written<=0){int saved=errno?:EIO;close(fd);errno=saved;return -1;}
		offset+=(size_t)written;
	}
	if(close(fd)<0)return -1;
	return open(path,O_RDONLY|O_CLOEXEC);
}

static int fixture(const char*path,const char*text){
	return fixture_data(path,text,strlen(text));
}

#define TEST_NESTED_DEPTH 33U

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static void test_paths(void){
	char path[CONF_PATH_MAX];
	check(confmgr_name_valid("theme")&&confmgr_name_valid("wifi.psk")&&
		confmgr_name_valid("a-b_c"),"configuration names accept safe path components");
	check(!confmgr_name_valid("")&&!confmgr_name_valid(". ")&&!confmgr_name_valid("..")&&
		!confmgr_name_valid("a/b")&&!confmgr_name_valid("space key"),
		"configuration names reject empty, traversal and separator components");
	check(confmgr_join_path(path,sizeof(path),"/","theme")==0&&!strcmp(path,"/theme"),
		"a root child path has one separator");
	check(confmgr_join_path(path,sizeof(path),"/desktop/shell","theme")==0&&
		!strcmp(path,"/desktop/shell/theme"),"nested paths keep their parent");
	check(confmgr_join_path(path,sizeof(path),"/desktop","a/b")<0&&errno==EINVAL,
		"path joining rejects separators inside a name");
	check(confmgr_parent_path(path,sizeof(path),"/desktop/shell/theme")==0&&
		!strcmp(path,"/desktop/shell"),"a leaf parent is its containing path");
	check(confmgr_parent_path(path,sizeof(path),"/theme")==0&&!strcmp(path,"/"),
		"a top-level parent is the root");
}

static void test_values(void){
	ipcbus_value*value=NULL;
	char*json=NULL;
	int64_t integer;
	double number;
	bool boolean;
	size_t length;
	const char*string;
	check(confmgr_value_from_text(CONFMGR_BOOL,"true",&value)==0&&
		ipcbus_value_as_bool(value,&boolean)&&boolean,"boolean values parse strictly");
	ipcbus_value_free(value);value=NULL;
	check(confmgr_value_from_text(CONFMGR_BOOL,"yes",&value)<0&&errno==EINVAL&&!value,
		"unknown boolean spellings are rejected");
	check(confmgr_value_from_text(CONFMGR_INTEGER,"-42",&value)==0&&
		ipcbus_value_as_int(value,&integer)&&integer==-42,"integer values parse in base ten");
	ipcbus_value_free(value);value=NULL;
	check(confmgr_value_from_text(CONFMGR_INTEGER,"1x",&value)<0&&errno==EINVAL,
		"trailing integer text is rejected");
	check(confmgr_value_from_text(CONFMGR_NUMBER,"1.25e2",&value)==0&&
		ipcbus_value_as_number(value,&number)&&number==125.0,"number values parse and validate");
	ipcbus_value_free(value);value=NULL;
	check(confmgr_value_from_text(CONFMGR_NUMBER,"inf",&value)<0&&errno==EINVAL,
		"non-finite numbers are rejected");
	check(confmgr_value_from_text(CONFMGR_STRING,"hello",&value)==0&&
		(string=ipcbus_value_as_string(value,&length))&&length==5U&&!memcmp(string,"hello",5),
		"string values keep their exact text");
	ipcbus_value_free(value);
	value=ipcbus_value_array();
	(void)ipcbus_value_append(value,ipcbus_value_int(-7));
	(void)ipcbus_value_append(value,ipcbus_value_string("a\"b\n"));
	(void)ipcbus_value_append(value,ipcbus_value_bool(true));
	(void)ipcbus_value_append(value,ipcbus_value_null());
	check(confmgr_value_json(value,&json)==0&&
		!strcmp(json,"[-7,\"a\\\"b\\n\",true,null]"),
		"list values serialise as editable plain JSON");
	free(json);json=NULL;ipcbus_value_free(value);
}

static void test_text(void){
	confmgr_node node={0};
	char text[64];
	node.kind=CONFMGR_SECRET;node.secret=true;
	check(confmgr_node_text(&node,text,sizeof(text))>0&&strstr(text,"\342\200\242")&&
		!strstr(text,"canary"),"secret values are always masked");
	node.kind=CONFMGR_BOOL;node.value=ipcbus_value_bool(true);
	check(confmgr_node_text(&node,text,sizeof(text))>0&&!strcmp(text,"true"),
		"boolean values use canonical text");
	ipcbus_value_free(node.value);node.value=ipcbus_value_int(-7);node.kind=CONFMGR_INTEGER;
	check(confmgr_node_text(&node,text,sizeof(text))>0&&!strcmp(text,"-7"),
		"integer values use decimal text");
	ipcbus_value_free(node.value);node.value=ipcbus_value_array();
	(void)ipcbus_value_append(node.value,ipcbus_value_int(1));
	node.kind=CONFMGR_LIST;
	check(confmgr_node_text(&node,text,sizeof(text))>0&&!strcmp(text,"[1]"),
		"list values show their item count");
	ipcbus_value_free(node.value);
}

static confmgr_node*make_node(const char*name,const char*path,confmgr_kind kind){
	confmgr_node*node=calloc(1,sizeof(*node));
	if(!node||!(node->name=strdup(name))||!(node->path=strdup(path))){
		free(node?node->name:NULL);free(node);return NULL;
	}
	node->kind=kind;
	return node;
}

static void test_policy(void){
	confmgr_model model={0};
	confmgr_node*root=make_node("","/",CONFMGR_DIRECTORY);
	confmgr_node*secret=make_node("token","/token",CONFMGR_SECRET);
	confmgr_node*map=make_node("map","/map",CONFMGR_MAP);
	confmgr_node*missing=make_node("missing","/missing",CONFMGR_BOOL);
	confmgr_node*toggle=make_node("enabled","/enabled",CONFMGR_BOOL);
	char*text=NULL,value[16];
	check(root&&secret&&map&&missing&&toggle,"allocate policy nodes");
	if(!root||!secret||!map||!missing||!toggle)goto done;
	{
		int fd=open("/",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
		check(fd>=0&&confmgr_model_load_file(&model,-1,fd,"/")<0&&
			errno==EINVAL,"file loading accepts only regular files");
		if(fd>=0)close(fd);
	}
	secret->secret=true;missing->unavailable=true;
	root->children=calloc(4,sizeof(*root->children));
	if(!root->children){
		failures++;
		free(secret->name);free(secret->path);free(secret);
		free(map->name);free(map->path);free(map);
		free(missing->name);free(missing->path);free(missing);
		free(toggle->name);free(toggle->path);free(toggle);
		secret=map=missing=toggle=NULL;goto done;
	}
	root->count=4;root->capacity=4;
	root->children[0]=secret;root->children[1]=map;root->children[2]=missing;
	root->children[3]=toggle;
	model.root=root;
	check(!confmgr_node_editable(secret)&&!confmgr_node_editable(map)&&
		!confmgr_node_editable(missing)&&confmgr_node_editable(toggle),
		"only available typed values are editable");
	check(confmgr_model_set_value(&model,-1,"/token",CONFMGR_SECRET,"x")<0&&
		errno==EACCES,"secret values cannot be edited through the model");
	check(confmgr_model_delete(&model,-1,"/token")<0&&errno==EACCES,
		"secret values cannot be deleted through the model");
	check(confmgr_model_export(&model,-1,"/token","json",&text)<0&&
		errno==EACCES&&!text,"secret values are refused by export");
	check(confmgr_node_text(secret,value,sizeof(value))>0&&!strstr(value,"token"),
		"secret nodes never render their value");
done:
	model.root=root;
	confmgr_model_destroy(&model);
}

static bool set_mode(int bus,const char*path,mode_t mode){
	ipcbus_value*args=ipcbus_value_map();
	bool ok=args&&ipcbus_value_set(args,"path",ipcbus_value_string(path))==0&&
		ipcbus_value_set(args,"value",ipcbus_value_int(mode))==0&&
		conf_request(bus,"SetMode",args,CONF_NAMESPACE_SYSTEM,NULL)==0;
	ipcbus_value_free(args);
	return ok;
}

static void test_secret(int bus){
	confmgr_model model;
	confmgr_node*node;
	ipcbus_value*exported=NULL;
	const char*json;
	char text[32],*own=NULL;
	bool available=true;
	(void)mkdir(secret_directory,0700);
	(void)unlink(secret_file);
	(void)unlink(secret_key);
	if(conf_secret_open(bus,secret_file,secret_key,true)<0){
		int error=errno;
		if(error!=EEXIST||conf_secret_open(bus,secret_file,secret_key,false)<0){
			printf("SKIP: secret store unavailable: %s (%d)\n",strerror(error),error);
			available=false;
		}
	}
	secret_available=available;
	if(!available)return;
	check(conf_secret_set(bus,secret_path,CONF_SECRET_OPAQUE,secret_canary,
		strlen(secret_canary))==0,
		"seed an opaque secret");
	check(conf_secret_set(bus,secret_user_path,CONF_SECRET_OPAQUE,secret_canary,
		strlen(secret_canary))==0&&
		conf_secret_access(bus,secret_user_path,1001,1001,0600,NULL,0)==0,
		"seed a secret owned by the non-root test account");
	check(conf_set(bus,CONF_NAMESPACE_SYSTEM,"/confmgr-selftest/message",ipcbus_value_string("visible"))==0,
		"seed ordinary configuration beside secrets");
	check(set_mode(bus,"/confmgr-selftest",0755)&&
		set_mode(bus,"/confmgr-selftest/message",0644),
		"make the ordinary tree readable by the non-root test account");
	confmgr_model_init(&model);
	check(confmgr_model_load(&model,bus)==0,"load the tree with a secret");
	node=confmgr_model_node(&model,secret_path);
	check(node&&node->secret&&confmgr_node_text(node,text,sizeof(text))>0&&
		!strstr(text,secret_canary),"loaded secrets are marked and masked");
	check(confmgr_model_search(&model,secret_canary)==0&&model.row_count==0,
		"a secret value never matches search results");
	check(confmgr_model_search(&model,"")==0,"clear the secret search");
	check(confmgr_model_set_value(&model,bus,secret_path,CONFMGR_STRING,secret_canary)<0&&
		errno==EACCES&&!strstr(strerror(errno),secret_canary),
		"the loaded secret cannot be edited and its error has no value");
	check(confmgr_model_export(&model,bus,secret_path,"json",&own)<0&&errno==EACCES&&!own,
		"a secret path cannot be exported");
	check(confmgr_model_import(&model,bus,secret_path,"json","{}")<0&&errno==EACCES,
		"a secret path cannot be an import destination");
	{
		static const char*const file="/run/confmgr-selftest-load.json";
		int fd=fixture(file,"{\"replacement\":true}");
		check(fd>=0&&confmgr_model_load_file(&model,bus,fd,secret_path)<0&&
			errno==EACCES,"file loading cannot target a secret node");
		if(fd>=0)close(fd);
		(void)unlink(file);
	}
	check(confmgr_model_import(&model,bus,"/confmgr-selftest/token/child","json","{}")<0&&
		errno==EACCES,"a path below a secret cannot be an import destination");
	check(conf_export(bus,CONF_NAMESPACE_SYSTEM,"/","json",&exported)==0,"export the whole configuration");
	json=ipcbus_value_as_string(exported,NULL);
	check(json&&!strstr(json,secret_canary),"whole-tree export contains no secret value");
	ipcbus_value_free(exported);
	confmgr_model_destroy(&model);
}

static void test_secret_acl(void){
	pid_t child;
	int status=0;
	if(!secret_available)return;
	child=fork();
	if(!child){
		confmgr_model model;
		confmgr_node*node;
		char text[32];
		bool own=false,root_hidden=false,ordinary=false,status_ok=false,ok=false;
		int bus;
		if(setgroups(0,NULL)<0||setgid(1001)<0||setuid(1001)<0||
			(bus=ipcbus_create())<0)_exit(1);
		confmgr_model_init(&model);
		ok=confmgr_model_load(&model,bus)==0;
		status_ok=model.secret_error==0;
		node=confmgr_model_node(&model,secret_user_path);
		own=node&&node->secret&&confmgr_node_text(node,text,sizeof(text))>0&&
			!strstr(text,secret_canary);
		root_hidden=!confmgr_model_node(&model,secret_path);
		node=confmgr_model_node(&model,"/confmgr-selftest/message");
		ordinary=node&&confmgr_node_text(node,text,sizeof(text))>0&&!strcmp(text,"visible");
		if(!(ok&&status_ok&&own&&root_hidden&&ordinary))
			printf("confmgr selftest: secret ACL load=%d error=%d own=%d root_hidden=%d ordinary=%d\n",
				ok,model.secret_error,own,root_hidden,ordinary);
		confmgr_model_destroy(&model);
		ipcbus_destroy(bus);
		_exit(ok?status_ok?own?root_hidden?ordinary?0:6:5:4:3:2);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status),
		"a non-root peer lists only its permitted secret and keeps the ordinary tree");
	if(child>0&&WIFEXITED(status)&&WEXITSTATUS(status))
		printf("confmgr selftest: secret ACL child status %d\n",WEXITSTATUS(status));
}

static void test_secret_error(int bus){
	confmgr_model model;
	confmgr_node*node;
	int prior;
	if(!secret_available)return;
	check(rename(secret_key,secret_key_away)==0,"hide the secret store key");
	confmgr_model_init(&model);
	check(confmgr_model_load(&model,bus)==0&&model.secret_error==ENOENT,
		"a failed secret listing is reported while the ordinary tree loads");
	node=confmgr_model_node(&model,"/confmgr-selftest/message");
	check(node&&!confmgr_model_node(&model,secret_path),
		"ordinary keys survive an unavailable secret listing");
	prior=model.secret_error;
	check(confmgr_model_load(&model,-1)<0&&model.secret_error==prior,
		"a failed refresh preserves the previous secret-list status");
	check(rename(secret_key_away,secret_key)==0,"restore the secret store key");
	check(confmgr_model_load(&model,bus)==0&&model.secret_error==0&&
		confmgr_model_node(&model,secret_path),
		"a later successful refresh restores secret rows and clears the status");
	confmgr_model_destroy(&model);
}

static void test_import_acl(int bus){
	static const char*const file="/run/confmgr-selftest-acl.json";
	static const char*const target="/confmgr-selftest/message";
	ipcbus_value*value=NULL;
	const char*text=NULL;
	pid_t child;
	int fd,status=0;
	check(conf_set(bus,CONF_NAMESPACE_SYSTEM,target,ipcbus_value_string("visible"))==0,
		"seed an ordinary value for import ACL checks");
	check(set_mode(bus,"/confmgr-selftest",0755)&&set_mode(bus,target,0644),
		"make the ordinary value readable but not writable by the test account");
	fd=fixture(file,"{\"replacement\":true}");
	check(fd>=0,"create the import ACL fixture");
	if(fd<0)return;
	child=fork();
	if(!child){
		confmgr_model model;
		confmgr_node*node;
		char text[32];
		bool intact=false;
		int bus_fd=-1,error=0;
		if(setgroups(0,NULL)<0||setgid(1001)<0||setuid(1001)<0||
			(bus_fd=ipcbus_create())<0)_exit(1);
		confmgr_model_init(&model);
		if(confmgr_model_load(&model,bus_fd)<0)error=2;
		else if(confmgr_model_import(&model,bus_fd,target,"json",
			"{\"replacement\":true}")>=0||errno!=EACCES)error=3;
		else if(confmgr_model_load_file(&model,bus_fd,fd,target)>=0||errno!=EACCES)error=4;
		else if(confmgr_model_import(&model,bus_fd,"/","json","{}")>=0||errno!=EACCES)error=5;
		else if(!(node=confmgr_model_node(&model,target))||
			confmgr_node_text(node,text,sizeof(text))<=0||strcmp(text,"visible"))error=6;
		else intact=true;
		if(!intact)printf("confmgr selftest: import ACL error=%d\n",error);
		confmgr_model_destroy(&model);
		ipcbus_destroy(bus_fd);
		_exit(intact?0:error?:7);
	}
	check(child>0&&waitpid(child,&status,0)==child&&WIFEXITED(status)&&
		!WEXITSTATUS(status),
		"a non-root peer cannot import into a root-owned node");
	if(child>0&&WIFEXITED(status)&&WEXITSTATUS(status))
		printf("confmgr selftest: import ACL child status %d\n",WEXITSTATUS(status));
	close(fd);
	text=ipcbus_value_as_string(conf_get(bus,CONF_NAMESPACE_SYSTEM,target,&value)==0?
		value:NULL,NULL);
	check(text&&!strcmp(text,"visible"),"the denied import leaves the existing value intact");
	ipcbus_value_free(value);
	(void)unlink(file);
	(void)conf_delete(bus,CONF_NAMESPACE_SYSTEM,"/confmgr-selftest");
}

static void test_load_paths(int bus){
	static const char*const directory="/run/confmgr-hy4-dir";
	static const char*const load_file="/run/confmgr-hy4-load.json";
	static const char*const load_link="/run/confmgr-hy4-load-link.json";
	static const char*const load_dotdot="/run/confmgr-hy4-dir/../confmgr-hy4-load.json";
	static const char*const system_load="/etc/confmgr-hy4-load.json";
	confmgr_model model;
	(void)mkdir(directory,0700);
	fixture(load_file,"{\"path\":true}");
	fixture(system_load,"{\"system\":true}");
	unlink(load_link);symlink(load_file,load_link);
	confmgr_model_init(&model);
	check(confmgr_model_load(&model,bus)==0,"load the tree for file path checks");
	check(confmgr_model_load_path(&model,bus,load_link,"/confmgr-hy4/path-link")<0&&
		errno==ELOOP,"typed file loading does not follow a final symlink");
	check(confmgr_model_load_path(&model,bus,load_dotdot,"/confmgr-hy4/path-dotdot")<0&&
		errno==EINVAL,"typed file loading rejects a parent traversal component");
	check(confmgr_model_load_path(&model,bus,system_load,"/confmgr-hy4/path-system")<0&&
		errno==EACCES,"typed file loading rejects a system path");
	confmgr_model_destroy(&model);
	unlink(load_file);unlink(load_link);unlink(system_load);
	rmdir(directory);
	(void)conf_delete(bus,CONF_NAMESPACE_SYSTEM,"/confmgr-hy4");
}

static void file_import_refreshes(int bus,confmgr_model*model){
	confmgr_node*node;
	static const char*const file="/run/confmgr-selftest-load.json";
	int fd=fixture(file,"{\"value\":\"fresh\",\"loaded\":true}");
	check(confmgr_model_import(model,bus,"/confmgr-selftest/refresh","json",
		"{\"stale\":true}")==0,"seed a child that the file import must replace");
	check(fd>=0&&confmgr_model_load_file(model,bus,fd,
		"/confmgr-selftest/refresh")==0,
		"file import refreshes the tree it changed");
	if(fd>=0)close(fd);
	node=confmgr_model_node(model,"/confmgr-selftest/refresh/value");
	check(node&&node->kind==CONFMGR_STRING&&!confmgr_model_node(
		model,"/confmgr-selftest/refresh/stale"),
		"the refreshed tree replaces the destination instead of merging stale children");
	unlink(file);
}

static void test_bus(int bus){
	confmgr_model model;
	confmgr_node*node;
	ipcbus_value*value;
	char text[64],nested[2U*TEST_NESTED_DEPTH+1U],deep[2U*TEST_NESTED_DEPTH+8U];
	char*unsupported=NULL;
	char*exported=NULL;
	size_t length;
	check(bus>=0,"connect to confd");
	if(bus<0)return;
	(void)conf_delete(bus,CONF_NAMESPACE_SYSTEM,"/confmgr-selftest");
	value=ipcbus_value_string("old");
	check(conf_set(bus,CONF_NAMESPACE_SYSTEM,"/confmgr-selftest/message",value)==0,"seed a string value");
	ipcbus_value_free(value);
	confmgr_model_init(&model);
	check(confmgr_model_load(&model,bus)==0,"load the configuration tree");
	node=confmgr_model_node(&model,"/confmgr-selftest/message");
	check(node&&confmgr_node_text(node,text,sizeof(text))>0&&!strcmp(text,"old"),
		"loaded values keep their text");
	check(confmgr_model_set_value(&model,bus,"/confmgr-selftest/message",
		CONFMGR_STRING,"updated")==0,"edit a value through the model");
	node=confmgr_model_node(&model,"/confmgr-selftest/message");
	check(node&&confmgr_node_text(node,text,sizeof(text))>0&&!strcmp(text,"updated"),
		"edits reload into the model");
	check(confmgr_model_add(&model,bus,"/confmgr-selftest","count",
		CONFMGR_INTEGER,"42")==0,"add a typed key through the model");
	node=confmgr_model_node(&model,"/confmgr-selftest/count");
	check(node&&confmgr_node_text(node,text,sizeof(text))>0&&!strcmp(text,"42"),
		"added integers keep their type");
	check(confmgr_model_add(&model,bus,"/confmgr-selftest","items",
		CONFMGR_LIST,"[1,2]")==0,"add a list value");
	node=confmgr_model_node(&model,"/confmgr-selftest/items");
	check(node&&node->kind==CONFMGR_LIST&&confmgr_node_text(node,text,sizeof(text))>0&&
		!strcmp(text,"[2]"),"list values keep their type");
	check(confmgr_model_set_value(&model,bus,"/confmgr-selftest/items",
		CONFMGR_LIST,"[3,4]")==0,"edit a list value");
	node=confmgr_model_node(&model,"/confmgr-selftest/items");
	check(node&&confmgr_node_text(node,text,sizeof(text))>0&&!strcmp(text,"[2]"),
		"list edits reload with the new item count");
	check(confmgr_model_set_value(&model,bus,"/confmgr-selftest/items",
		CONFMGR_LIST,"[1,")<0&&errno==EINVAL,"malformed list JSON is rejected before writing");
	check(confmgr_model_set_value(&model,bus,"/confmgr-selftest/items",
		CONFMGR_LIST,"{\"a\":1}")<0&&errno==EINVAL,
		"a non-array list edit is rejected before writing");
	check(confmgr_model_set_value(&model,bus,"/confmgr-selftest/items",
		CONFMGR_LIST,"[{\"a\":1,\"a\":2}]")<0&&errno==EINVAL,
		"duplicate list keys are rejected before writing");
	for(length=0;length<TEST_NESTED_DEPTH;length++)nested[length]='[';
	for(size_t i=0;i<TEST_NESTED_DEPTH;i++)nested[length++]=']';
	nested[length]=0;
	check(confmgr_model_set_value(&model,bus,"/confmgr-selftest/items",
		CONFMGR_LIST,nested)<0&&errno==E2BIG,"over-deep list JSON is rejected before writing");
	node=confmgr_model_node(&model,"/confmgr-selftest/items");
	check(node&&confmgr_node_text(node,text,sizeof(text))>0&&!strcmp(text,"[2]"),
		"failed list edits leave confd unchanged");
	check(confmgr_model_set_value(&model,bus,"/confmgr-selftest/items",
		CONFMGR_LIST,"[{\"nested\":[1,{\"two\":2}]}]")==0,
		"nested list JSON is accepted within the depth limit");
	node=confmgr_model_node(&model,"/confmgr-selftest/items");
	check(node&&confmgr_node_text(node,text,sizeof(text))>0&&!strcmp(text,"[1]"),
		"nested list edits reload as one item");
	check(confmgr_model_search(&model,"count")==0&&model.row_count>=2,
		"search includes matching descendants and their parent");
	check(confmgr_model_search(&model,"")==0,"clearing search restores the tree");
	check(confmgr_model_export(&model,bus,"/confmgr-selftest","json",&exported)==0,
		"export the current subtree");
	check(confmgr_model_export(&model,bus,"/confmgr-selftest","yaml",&unsupported)<0&&
		errno==EINVAL&&!unsupported,"export accepts only the JSON editor format");
	check(confmgr_model_import(&model,bus,"/confmgr-selftest/copy","json",
		exported)==0,"import the typed export");
	node=confmgr_model_node(&model,"/confmgr-selftest/copy/message");
	check(node&&confmgr_node_text(node,text,sizeof(text))>0&&!strcmp(text,"updated"),
		"export/import preserves string values");
	node=confmgr_model_node(&model,"/confmgr-selftest/copy/count");
	check(node&&confmgr_node_text(node,text,sizeof(text))>0&&!strcmp(text,"42"),
		"export/import preserves integer types");
	free(exported);exported=NULL;
	check(confmgr_model_import(&model,bus,"/confmgr-selftest/imported","json",
		"{\"value\":\"imported\"}")==0,"import a JSON subtree");
	file_import_refreshes(bus,&model);
	node=confmgr_model_node(&model,"/confmgr-selftest/imported/value");
	check(node&&confmgr_node_text(node,text,sizeof(text))>0&&!strcmp(text,"imported"),
		"imported values reload into the model");
	check(confmgr_model_import(&model,bus,"/confmgr-selftest/imported","json",
		"{\"value\":")<0&&errno==EINVAL,"malformed tree JSON is rejected before writing");
	check(confmgr_model_import(&model,bus,"/confmgr-selftest/imported","json",
		"{\"a\":1,\"a\":2}")<0&&errno==EINVAL,
		"duplicate tree keys are rejected before writing");
	check(confmgr_model_import(&model,bus,"/confmgr-selftest/imported","json",
		"[1,2]")<0&&errno==EINVAL,"a non-object tree import is rejected before writing");
	check(confmgr_model_import(&model,bus,"/confmgr-selftest/imported","yaml",
		"value: 1\n")<0&&errno==EINVAL,"import accepts only JSON");
	memset(deep,0,sizeof(deep));memcpy(deep,"{\"x\":",5);
	length=5;
	for(size_t i=0;i<TEST_NESTED_DEPTH;i++)deep[length++]='[';
	for(size_t i=0;i<TEST_NESTED_DEPTH;i++)deep[length++]=']';
	deep[length++]='}';deep[length]=0;
	check(confmgr_model_import(&model,bus,"/confmgr-selftest/imported","json",deep)<0&&
		errno==E2BIG,"over-deep tree JSON is rejected before writing");
	node=confmgr_model_node(&model,"/confmgr-selftest/imported/value");
	check(node&&confmgr_node_text(node,text,sizeof(text))>0&&!strcmp(text,"imported"),
		"failed tree imports leave confd unchanged");
	check(confmgr_model_import(&model,bus,"/confmgr-selftest/nested","json",
		"{\"value\":{\"items\":[1,{\"two\":2}]}}")==0,
		"nested tree JSON is accepted within the depth limit");
	{
		static const char*const file="/run/confmgr-selftest-load.json";
		int fd=fixture(file,"{\"value\":12}");
		check(fd>=0&&confmgr_model_load_file(&model,bus,fd,
			"/confmgr-selftest/file-import")==0,"load a JSON file into a selected confd node");
		if(fd>=0)close(fd);
		node=confmgr_model_node(&model,"/confmgr-selftest/file-import/value");
		check(node&&confmgr_node_text(node,text,sizeof(text))>0&&!strcmp(text,"12"),
			"file import preserves integer values below its destination");
		fd=fixture(file,"{\"value\":");
		check(fd>=0&&confmgr_model_load_file(&model,bus,fd,
			"/confmgr-selftest/file-import")<0&&errno==EINVAL,"malformed file JSON is rejected");
		if(fd>=0)close(fd);
		{
			static const char embedded[]="{\"value\":true}\0trailing";
			fd=fixture_data(file,embedded,sizeof(embedded)-1U);
			check(fd>=0&&confmgr_model_load_file(&model,bus,fd,
				"/confmgr-selftest/file-import")<0&&errno==EINVAL,
				"file JSON rejects data after an embedded NUL");
			if(fd>=0)close(fd);
		}
		check(confmgr_model_node(&model,"/confmgr-selftest/file-import/value")!=NULL,
			"failed file loading leaves existing values intact");
		fd=open(file,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC,0600);
		check(fd>=0&&ftruncate(fd,1024*1024+1)==0,
			"create a file beyond the one MiB loading bound");
		if(fd>=0)close(fd);
		fd=open(file,O_RDONLY|O_CLOEXEC);
		check(fd>=0&&confmgr_model_load_file(&model,bus,fd,"/confmgr-selftest")<0&&
			errno==EFBIG,"file loading enforces its one MiB bound");
		if(fd>=0)close(fd);
		unlink(file);
	}
	check(confmgr_model_delete(&model,bus,"/confmgr-selftest/count")==0&&
		!confmgr_model_node(&model,"/confmgr-selftest/count"),"delete a key through the model");
	check(confmgr_model_load(&model,-1)<0,"a missing bus fails the refresh");
	node=confmgr_model_node(&model,"/confmgr-selftest/message");
	check(node&&confmgr_node_text(node,text,sizeof(text))>0&&!strcmp(text,"updated"),
		"a failed refresh preserves the loaded tree");
	check(confmgr_model_delete(&model,bus,"/confmgr-selftest")==0,"delete the test subtree");
	confmgr_model_destroy(&model);
}

int main(int argc,char**argv){
	test_paths();
	test_values();
	test_text();
	test_policy();
	if(argc>1&&!strcmp(argv[1],"--bus")){
		int bus=ipcbus_create();
		if(bus<0)failures++,printf("FAIL: connect for secret test\n");
		else{
			test_bus(bus);
			test_import_acl(bus);
			test_load_paths(bus);
			test_secret(bus);
			test_secret_acl();
			test_secret_error(bus);
			ipcbus_destroy(bus);
		}
	}
	if(failures)printf("confmgr selftest: %u failed\n",failures);
	else printf("confmgr selftest: all checks passed\n");
	return failures?1:0;
}
