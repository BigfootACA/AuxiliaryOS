/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../confd.h"
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

#define VALUE_STORE "/tmp/confd-values.json"
#define VALUE_ROOT "/apps/1001/values"

static bool same(const ipcbus_value*a,const ipcbus_value*b){
	ipcbus_type type=ipcbus_value_type(a);
	ipcbus_writer x,y;
	bool equal;
	if(!a||!b||type!=ipcbus_value_type(b))return false;
	if(type==IPCBUS_TYPE_MAP||type==IPCBUS_TYPE_ARRAY){
		if(ipcbus_value_count(a)!=ipcbus_value_count(b))return false;
		for(size_t i=0;i<ipcbus_value_count(a);i++){
			const char*key=type==IPCBUS_TYPE_MAP?ipcbus_value_key_at(a,i):NULL;
			if(!same(key?ipcbus_value_get(a,key):ipcbus_value_at(a,i),
				key?ipcbus_value_get(b,key):ipcbus_value_at(b,i)))return false;
		}
		return true;
	}
	ipcbus_writer_init(&x,NULL,0);ipcbus_writer_init(&y,NULL,0);
	equal=!ipcbus_value_write(a,&x)&&!ipcbus_value_write(b,&y)&&x.len==y.len&&!memcmp(x.buf,y.buf,x.len);
	ipcbus_writer_fini(&x);ipcbus_writer_fini(&y);
	return equal;
}

static int test_put(confd_store*store,const char*path,const ipcbus_value*value){
	ipcbus_writer writer;
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	r=confd_result(ipcbus_value_write(value,&writer));
	if(!r)r=confd_set(store,path,ipcbus_view_root(writer.buf,writer.len,NULL),false);
	ipcbus_writer_fini(&writer);
	return r;
}

static ipcbus_value*number(uint64_t bits){
	double value;
	memcpy(&value,&bits,sizeof(value));
	return ipcbus_value_number(value);
}

static void roundtrip(int bus,const char*name,ipcbus_value*value,void(*check)(bool,const char*)){
	confd_store store={0},loaded={0};
	ipcbus_value*copy=NULL,*text=NULL;
	char label[128],path[CONF_PATH_MAX];
	bool ok;
	snprintf(path,sizeof(path),VALUE_ROOT "/%s",name);
	const char*stores[]={"json","yaml","conf"};
	for(size_t i=0;i<3;i++){
		confd_clear(&loaded);
		ok=value&&test_put(&store,path,value)==0&&confd_save(&store,VALUE_STORE,stores[i])==0&&
			confd_load(&loaded,VALUE_STORE,stores[i],false,false)==0;
		if(ok)copy=confd_get(&loaded,path,false);
		snprintf(label,sizeof(label),"%s: exact %s store round trip",name,stores[i]);
		check(ok&&same(value,copy),label);
		ipcbus_value_free(copy);copy=NULL;
	}
	ok=conf_set(bus,CONF_NAMESPACE_SYSTEM,path,value)==0&&conf_get(bus,CONF_NAMESPACE_SYSTEM,path,&copy)==0&&same(value,copy);
	snprintf(label,sizeof(label),"%s: Set/Get preserves type and bytes",name);
	check(ok,label);
	ipcbus_value_free(copy);copy=NULL;
	const char*formats[]={"json","yaml"};
	for(size_t i=0;i<2;i++){
		ok=conf_export(bus,CONF_NAMESPACE_SYSTEM,path,formats[i],&text)==0&&
			conf_import(bus,CONF_NAMESPACE_SYSTEM,VALUE_ROOT "/copy",formats[i],ipcbus_value_as_string(text,NULL))==0&&
			conf_get(bus,CONF_NAMESPACE_SYSTEM,VALUE_ROOT "/copy",&copy)==0&&same(value,copy);
		snprintf(label,sizeof(label),"%s: exact %s export/import round trip",name,formats[i]);
		check(ok,label);
		if(!ok)printf("confd selftest: format errno %d\n",errno);
		ipcbus_value_free(text);text=NULL;ipcbus_value_free(copy);copy=NULL;
	}
	confd_clear(&store);confd_clear(&loaded);
	ipcbus_value_free(value);
	unlink(VALUE_STORE);
}

static void invalid(int bus,const char*format,const char*text,int error,void(*check)(bool,const char*),const char*name){
	ipcbus_value*before=NULL,*after=NULL;
	bool ok=conf_get(bus,CONF_NAMESPACE_SYSTEM,VALUE_ROOT,&before)==0&&
		conf_import(bus,CONF_NAMESPACE_SYSTEM,VALUE_ROOT,format,text)<0&&errno==error&&
		conf_get(bus,CONF_NAMESPACE_SYSTEM,VALUE_ROOT,&after)==0&&same(before,after);
	check(ok,name);
	ipcbus_value_free(before);ipcbus_value_free(after);
}

static bool write_file(const char*path,const char*text){
	FILE*file=fopen(path,"w");
	if(!file)return false;
	bool ok=fputs(text,file)>=0;
	return fclose(file)==0&&ok;
}

static void mime_defaults(void(*check)(bool,const char*));

void confd_test_values(int bus,void(*check)(bool,const char*)){
	ipcbus_value*value,*map,*copy=NULL;
	confd_store store={0},loaded={0};
	char bytes[]={0,1,2,(char)0xff};
	roundtrip(bus,"null",ipcbus_value_null(),check);
	roundtrip(bus,"bool",ipcbus_value_bool(false),check);
	roundtrip(bus,"minimum",ipcbus_value_int(INT64_MIN),check);
	roundtrip(bus,"maximum",ipcbus_value_int(INT64_MAX),check);
	roundtrip(bus,"double",ipcbus_value_number(0.1),check);
	roundtrip(bus,"negative-zero",number(UINT64_C(0x8000000000000000)),check);
	roundtrip(bus,"subnormal",number(1),check);
	roundtrip(bus,"nan",number(UINT64_C(0x7ff8000000001234)),check);
	roundtrip(bus,"infinity",number(UINT64_C(0x7ff0000000000000)),check);
	roundtrip(bus,"string",ipcbus_value_string("hello\n配置\"\\"),check);
	roundtrip(bus,"empty-string",ipcbus_value_string(""),check);
	roundtrip(bus,"blob",ipcbus_value_blob(bytes,sizeof(bytes)),check);
	roundtrip(bus,"empty-blob",ipcbus_value_blob("",0),check);
	roundtrip(bus,"empty-array",ipcbus_value_array(),check);
	roundtrip(bus,"empty-map",ipcbus_value_map(),check);
	value=ipcbus_value_array();map=ipcbus_value_map();
	ipcbus_value_append(value,ipcbus_value_null());
	ipcbus_value_append(value,ipcbus_value_blob(bytes,sizeof(bytes)));
	ipcbus_value_set(map,"key/with spaces",ipcbus_value_int(INT64_MAX));
	ipcbus_value_set(map,"",ipcbus_value_map());
	ipcbus_value_set(map,"<<",ipcbus_value_bool(true));
	ipcbus_value_append(value,map);
	roundtrip(bus,"nested-array",value,check);
	value=ipcbus_value_map();
	ipcbus_value_set(value,"$ipcbus",ipcbus_value_string("literal"));
	ipcbus_value_set(value,"key/with spaces",ipcbus_value_array());
	ipcbus_value_set(value,"",ipcbus_value_null());
	roundtrip(bus,"map",value,check);
	// keys go out as they are: each of these reads back wrong or not at all as YAML
	static const char*const keys[]={"\x7f","\xc2\x80","\xc2\x85","a \xe2\x80\xa8 b","\xef\xbb\xbf","\xef\xbf\xbf","\\u0000","\x01\t\n"};
	char lengthy[2048];
	value=ipcbus_value_map();
	for(size_t i=0;i<sizeof(keys)/sizeof(*keys);i++)ipcbus_value_set(value,keys[i],ipcbus_value_int((int64_t)i));
	roundtrip(bus,"unusual-keys",value,check);
	memset(lengthy,'k',sizeof(lengthy)-1);lengthy[sizeof(lengthy)-1]=0;
	value=ipcbus_value_map();
	ipcbus_value_set(value,lengthy,ipcbus_value_null());
	roundtrip(bus,"long-key",value,check);
	check(conf_import(bus,CONF_NAMESPACE_SYSTEM,VALUE_ROOT "/native","json",
		"{\"i\":9223372036854775807,\"d\":1.0,\"a\":[true,null,\"text\"]}")==0&&
		conf_get(bus,CONF_NAMESPACE_SYSTEM,VALUE_ROOT "/native",&copy)==0,"plain JSON imports int64 without a double conversion");
	int64_t integer=0;
	check(ipcbus_value_as_int(ipcbus_value_get(copy,"i"),&integer)&&integer==INT64_MAX,"plain JSON int64 precision");
	ipcbus_value_free(copy);copy=NULL;
	check(conf_import(bus,CONF_NAMESPACE_SYSTEM,VALUE_ROOT "/native","yaml",
		"i: -9223372036854775808\nd: 1.0\na: [true, null, 'text']\n")==0&&
		conf_get(bus,CONF_NAMESPACE_SYSTEM,VALUE_ROOT "/native",&copy)==0,"plain YAML imports native maps and arrays");
	check(ipcbus_value_as_int(ipcbus_value_get(copy,"i"),&integer)&&integer==INT64_MIN,"plain YAML int64 precision");
	ipcbus_value_free(copy);copy=NULL;
	invalid(bus,"json","18446744073709551615",ERANGE,check,"uint64 overflow is rejected without rounding or mutation");
	invalid(bus,"yaml","-9223372036854775809",ERANGE,check,"signed overflow is rejected atomically");
	invalid(bus,"json","1e9999",ERANGE,check,"floating overflow is rejected atomically");
	invalid(bus,"json","9007199254740993.0",ERANGE,check,"unsafe floating integer precision is rejected");
	invalid(bus,"json","1e-9999",ERANGE,check,"floating underflow is rejected atomically");
	invalid(bus,"yaml","[1, 2",EINVAL,check,"malformed YAML is rejected atomically");
	invalid(bus,"json","{\"a\":1,\"a\":2}",EINVAL,check,"duplicate JSON keys are rejected");
	invalid(bus,"yaml","a: 1\na: 2\n",EINVAL,check,"duplicate YAML keys are rejected");
	invalid(bus,"yaml","&cycle [*cycle]",EOPNOTSUPP,check,"YAML aliases and anchors are rejected");
	invalid(bus,"yaml","!!timestamp 2026-10-24",EOPNOTSUPP,check,"unsupported YAML tags are rejected");
	invalid(bus,"yaml","1\n---\n2\n",EINVAL,check,"multiple YAML documents are rejected");
	invalid(bus,"json","1 trailing",EINVAL,check,"trailing JSON input is rejected");
	invalid(bus,"json","\"a\\u0000b\"",EINVAL,check,"embedded NUL strings forbidden by ipcbus are rejected");
	invalid(bus,"json","{\"$ipcbus\":[\"blob\",\"AB==\"]}",EINVAL,check,"noncanonical base64 is rejected");
	invalid(bus,"json","{\"$ipcbus\":[\"string\",\"YQBi\"]}",EINVAL,check,"tagged strings cannot bypass NUL validation");
	invalid(bus,"json","{\"$ipcbus\":[\"map\",{\"a\\u0000b\":[\"null\",null]}]}",EINVAL,check,"nor can tagged keys");
	invalid(bus,"json","{\"$ipcbus\":[\"map\",{\"a\":[\"null\",null],\"a\":[\"null\",null]}]}",EINVAL,check,"duplicate tagged keys are rejected");
	invalid(bus,"json","{\"$ipcbus\":[\"null\",null]} x",EINVAL,check,"trailing input after a tagged value is rejected");
	invalid(bus,"json","{\"$ipcbus\":[\"uint64\",\"18446744073709551615\"]}",EINVAL,check,"unknown tagged types are rejected");
	value=ipcbus_value_int(1);
	check(conf_set(bus,CONF_NAMESPACE_SYSTEM,"/desktop/shell/theme",value)<0&&errno==EINVAL,"declared default types constrain Set");
	ipcbus_value_free(value);
	check(conf_import(bus,CONF_NAMESPACE_SYSTEM,"/desktop/shell","json","{\"theme\":false}")<0&&errno==EINVAL,
		"ancestor Import cannot bypass schema checks");
	check(conf_delete(bus,CONF_NAMESPACE_SYSTEM,"/desktop/shell/dpi")==0&&
		conf_import(bus,CONF_NAMESPACE_SYSTEM,"/desktop/shell/dpi","json","\"wrong\"")<0&&errno==EINVAL,
		"schema survives deletion of its value");
	check(conf_import(bus,CONF_NAMESPACE_SYSTEM,"/desktop/shell/dpi","json","0")==0,"restore deleted default with its declared type");
	char*large=calloc(1,CONFD_MAX_VALUE+1);
	if(large)memset(large,'x',CONFD_MAX_VALUE);
	value=large?ipcbus_value_string(large):NULL;
	check(value&&conf_set(bus,CONF_NAMESPACE_SYSTEM,VALUE_ROOT "/large",value)<0&&errno==E2BIG,"value size limit remains enforced");
	free(large);ipcbus_value_free(value);
	value=ipcbus_value_shm(0,0,4096,false);
	check(test_put(&store,"/shm",value)<0&&errno==EOPNOTSUPP,"live SHM handles cannot enter the persistent tree");
	ipcbus_value_free(value);
	check(mkdir("/tmp/confd-defaults",0700)==0&&
		write_file("/tmp/confd-defaults/10.json","{\"defaults\":{\"i\":9223372036854775807,\"null\":null}}")&&
		write_file("/tmp/confd-defaults/20.yaml","defaults:\n  a: [true, 'text']\n  empty: {}\n")&&
		confd_load(&store,"/tmp/confd-defaults",NULL,true,false)==0,"JSON and YAML defaults load in sorted order");
	check(symlink("/tmp/confd-defaults/10.json","/tmp/confd-follow.json")==0&&
		confd_load(&store,"/tmp/confd-follow.json",NULL,true,false)<0&&errno==ELOOP,
		"configuration files are opened without following symlinks");
	check(symlink("/tmp/confd-defaults","/tmp/confd-follow-dir")==0&&
		confd_load(&store,"/tmp/confd-follow-dir",NULL,true,false)<0,
		"configuration directories are opened without following symlinks");
	value=ipcbus_value_string("wrong");
	check(test_put(&store,"/defaults/i",value)<0&&errno==EINVAL,"JSON defaults declare types");
	check(test_put(&store,"/defaults/a",value)<0&&errno==EINVAL,"YAML defaults declare types");
	ipcbus_value_free(value);value=ipcbus_value_null();
	check(test_put(&store,"/user-null",value)==0&&confd_delete(&store,"/defaults/null")==0&&
		confd_save(&store,VALUE_STORE,NULL)==0&&confd_load(&loaded,"/tmp/confd-defaults",NULL,true,false)==0&&
		confd_load(&loaded,VALUE_STORE,NULL,false,false)==0,"store overlays both formats of defaults");
	copy=confd_get(&loaded,"/user-null",false);
	check(same(value,copy),"null value survives store reload");
	ipcbus_value_free(value);ipcbus_value_free(copy);
	copy=confd_get(&loaded,"/defaults/null",false);
	check(!copy&&errno==ENOENT,"deleted null default stays deleted");
	ipcbus_value_free(copy);
	check(confd_save(&store,VALUE_STORE,NULL)==0&&write_file("/tmp/confd-defaults/30.json","{\"defaults\":{\"i\":false}}")&&
		confd_load(&store,"/tmp/confd-defaults",NULL,true,false)<0&&errno==EINVAL,"conflicting default declarations fail clearly");
	errno=0;
	check(write_file("/tmp/confd-encoding.json","{\"$ipcbus\":[\"string\",\"\xff\"]}")&&
		confd_load(&store,"/tmp/confd-encoding.json","json",false,false)<0&&errno==EINVAL,
		"a tagged string that is not UTF-8 is refused with a reason");
	unlink("/tmp/confd-encoding.json");
	mime_defaults(check);
	confd_clear(&store);confd_clear(&loaded);
	unlink("/tmp/confd-defaults/10.json");unlink("/tmp/confd-defaults/20.yaml");
	unlink("/tmp/confd-defaults/30.json");
	rmdir("/tmp/confd-defaults");unlink("/tmp/confd-follow.json");
	unlink("/tmp/confd-follow-dir");unlink(VALUE_STORE);
}

static void mime_defaults(void(*check)(bool,const char*)){
	confd_store store={0};
	confd_node*users,*user,*mime,*leaf;
	ipcbus_value*value=NULL;
	const char*app_id;
	char path[CONF_PATH_MAX];
	size_t length;
	store.uid=1001;store.gid=1001;
	check(confd_mime_default_set(&store,"image/jpeg","image-viewer")==0&&
		(value=confd_mime_default_get(&store,"image/jpeg"))&&
		(app_id=ipcbus_value_as_string(value,&length))&&length==12&&
		!memcmp(app_id,"image-viewer",length),
		"MIME defaults store an app ID in the caller UID namespace");
	ipcbus_value_free(value);
	(void)confd_mime_default_path(store.uid,"image/jpeg",path,sizeof(path));
	users=confd_child(store.root,"users");
	user=confd_child(users,"1001");
	mime=confd_child(user,"mime-defaults");
	leaf=confd_child(mime,strrchr(path,'/')+1);
	check(users&&users->uid==0&&users->gid==0&&users->mode==0755&&
		user&&user->uid==1001&&user->gid==1001&&user->mode==0700&&
		mime&&mime->uid==1001&&mime->gid==1001&&mime->mode==0700&&
		leaf&&!leaf->directory&&leaf->uid==1001&&leaf->gid==1001&&leaf->mode==0600,
		"MIME default nodes have private directory and value permissions");
	store.uid=1002;store.gid=1002;
	value=confd_mime_default_get(&store,"image/jpeg");
	check(!value&&errno==ENOENT,
		"another UID has no default at the same media type");
	check(confd_mime_default_path(1001,"image/jpeg",path,sizeof(path))==0&&
		!confd_get(&store,path,false)&&errno==EACCES,
		"default paths stay private to their owning UID");
	store.uid=1001;store.gid=1001;
	if(mime){
		mime->mode=0770;errno=0;
		check(confd_mime_default_set(&store,"image/png","image-viewer")<0&&errno==EACCES,
			"group-writable MIME directories are rejected");
		mime->mode=0700;
	}
	if(user){
		user->gid=1002;errno=0;
		check(confd_mime_default_set(&store,"image/png","image-viewer")<0&&errno==EACCES,
			"MIME directories with a mismatched owner group are rejected");
		user->gid=1001;
	}
	if(leaf){
		leaf->mode=0660;errno=0;
		check(!confd_mime_default_get(&store,"image/jpeg")&&errno==EACCES,
			"non-private MIME default values are rejected");
		leaf->mode=0600;
	}
	check(confd_mime_default_set(&store,"image/jpeg","../image-viewer")<0&&
		errno==EINVAL&&confd_mime_default_delete(&store,"image/jpeg")==0,
		"app IDs reject path syntax and defaults can be removed");
	confd_clear(&store);
}
