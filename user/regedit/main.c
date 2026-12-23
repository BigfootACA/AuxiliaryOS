/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"regedit.h"
#include<errno.h>
#include<getopt.h>
#include<stdlib.h>
#include<string.h>

static void usage(const char*name){
	printf(
		"Usage: %s [OPTION] HIVE COMMAND [ARGUMENT]...\n"
		"Read and edit a Windows registry hive.\n\n"
		"  -n, --dry-run        apply changes in memory but do not replace HIVE\n"
		"  -h, --help           display this help and exit\n\n"
		"  --prefix HKEY\\PATH  mount prefix for .reg import and export\n"
		"Commands:\n"
		"  list [KEY]           show subkeys and values below KEY\n"
		"  dump [KEY]           recursively print KEY and its values\n"
		"  print KEY [VALUE]    print one value, or every value in KEY\n"
		"  mkdir KEY            create KEY and missing parents\n"
		"  set KEY NAME TYPE DATA\n"
		"                       set TYPE to DATA (strings: UTF-8; binary: hex)\n"
		"  delete-key KEY       delete KEY and its children\n"
		"  delete-value KEY NAME\n"
		"                       delete NAME from KEY\n"
		"  export [KEY] FILE    write a Windows Registry Editor 5.00 file\n"
		"  import FILE [KEY]    import a .reg file below KEY\n\n"
		"NAME is @ for the default value. TYPE is REG_SZ, REG_EXPAND_SZ,\n"
		"REG_MULTI_SZ (one quoted string per line), REG_BINARY, REG_DWORD or REG_QWORD.\n"
		"Keys are hive-relative paths separated by backslashes; / is a literal name character.\n",
		name
	);
}

static char*join_arguments(int count,char**arguments){
	size_t length=0;
	char*result,*output;
	for(int index=0;index<count;index++)length+=strlen(arguments[index])+1;
	if(!(result=malloc(length+1)))return NULL;
	output=result;
	for(int index=0;index<count;index++){
		size_t part=strlen(arguments[index]);
		if(index)*(output++)=' ';
		memcpy(output,arguments[index],part),output+=part;
	}
	*output=0;
	return result;
}

static const char*value_name(const char*name){
	return name&&strcmp(name,"@")?name:"";
}

static int print_all_values(regedit_hive*hive,const char*key){
	hive_node_h node=regedit_node(hive,key,false);
	hive_value_h*values;
	int result=0;
	if(!node)return -1;
	if(!(values=hivex_node_values(hive->hive,node)))return -1;
	for(size_t index=0;values[index]&&!result;index++){
		char*name=hivex_value_key(hive->hive,values[index]);
		result=name?regedit_print_value(hive,node,name,stdout):-1;
		free(name);
	}
	free(values);
	return result;
}

int regedit_main(int argc,char**argv){
	static const struct option options[]={
		{"dry-run",no_argument,NULL,'n'},
		{"help",no_argument,NULL,'h'},
		{"prefix",required_argument,NULL,'p'},
		{NULL,0,NULL,0},
	};
	regedit_hive hive;
	bool dry_run=false;
	const char*command,*hive_path,*prefix=NULL;
	int option,result=0;
	while((option=getopt_long(argc,argv,"np:h",options,NULL))!=-1)switch(option){
	case 'n':dry_run=true;break;
	case 'p':prefix=optarg;break;
	case 'h':usage(argv[0]);return 0;
	default:usage(argv[0]);return 2;
	}
	if(argc-optind<2){usage(argv[0]);return 2;}
	hive_path=argv[optind++],command=argv[optind++];
	if(regedit_open(&hive,hive_path,dry_run)<0){
		fprintf(stderr,"regedit: %s: %s\n",hive_path,strerror(errno));
		return 1;
	}
	if(hive.logs)fprintf(stderr,
		"regedit: warning: transaction logs are present, using the synchronized hive\n");
	if(regedit_set_prefix(&hive,prefix)<0){regedit_close(&hive);return 2;}
	if(!strcmp(command,"list")||!strcmp(command,"ls")){
		result=regedit_list(&hive,optind<argc?argv[optind]:"",stdout);
	}else if(!strcmp(command,"dump")){
		result=regedit_dump(&hive,optind<argc?argv[optind]:"",stdout);
	}else if(!strcmp(command,"print")||!strcmp(command,"get")){
		if(optind>=argc){result=print_all_values(&hive,"");goto run;}
		if(optind+1>=argc)result=print_all_values(&hive,argv[optind]);
		else{
			hive_node_h node=regedit_node(&hive,argv[optind],false);
			result=node?regedit_print_value(
				&hive,node,value_name(argv[optind+1]),stdout
			):-1;
		}
	}else if(!strcmp(command,"mkdir")){
		if(optind>=argc){errno=EINVAL;result=-1;}
		else result=regedit_mkdir(&hive,argv[optind]);
	}else if(!strcmp(command,"set")){
		hive_type type;
		char*data;
		if(optind+2>=argc||regedit_type_parse(argv[optind+2],&type)<0){
			errno=EINVAL,result=-1;
		}else if(!(data=join_arguments(argc-optind-3,argv+optind+3)))result=-1;
		else{
			result=regedit_set_text(
				&hive,argv[optind],value_name(argv[optind+1]),type,data
			);
			free(data);
		}
	}else if(!strcmp(command,"delete-key")||!strcmp(command,"delkey")){
		if(optind>=argc){errno=EINVAL;result=-1;}
		else result=regedit_delete_key(&hive,argv[optind]);
	}else if(!strcmp(command,"delete-value")||!strcmp(command,"delvalue")){
		if(optind+1>=argc){errno=EINVAL;result=-1;}
		else result=regedit_delete_value(
			&hive,argv[optind],value_name(argv[optind+1])
		);
	}else if(!strcmp(command,"export")){
		if(argc-optind<1||argc-optind>2){errno=EINVAL;result=-1;}
		else if(argc-optind==1)result=regedit_export(&hive,"",argv[optind]);
		else result=regedit_export(&hive,argv[optind],argv[optind+1]);
	}else if(!strcmp(command,"import")){
		if(optind>=argc){errno=EINVAL;result=-1;}
		else result=regedit_import(
			&hive,argv[optind],optind+1<argc?argv[optind+1]:""
		);
	}else{
		fprintf(stderr,"regedit: unknown command: %s\n",command);
		result=2;
	}
	run:
	if(result<0)fprintf(stderr,"regedit: %s: %s\n",command,strerror(errno));
	else if(dry_run&&hive.dirty)fprintf(stderr,"regedit: dry run, hive not replaced\n");
	else if(regedit_commit(&hive)<0){
		/* No longer pending: replaced, only the directory flush failed. */
		fprintf(stderr,hive.dirty?"regedit: commit %s: %s\n":
			"regedit: %s: written, but not yet safe on disk: %s\n",
			hive_path,strerror(errno));
		result=-1;
	}
	regedit_close(&hive);
	if(result==2)return 2;
	return result<0?1:0;
}
