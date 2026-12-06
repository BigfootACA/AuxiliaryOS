/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/security/policy.h>

static const char *const file_perms[]={"read","write","open"};
static const char *const process_perms[]={"transition"};
static const struct mac_class schema[]={
	{"file",file_perms,3},{"process",process_perms,1},
};

int main(int argc,char **argv)
{
	if(argc!=3)return 2;
	FILE *input=fopen(argv[1],"rb");
	if(!input)return 2;
	fseek(input,0,SEEK_END);
	long length=ftell(input);
	if(length<0){fclose(input);return 2;}
	rewind(input);
	void *data=malloc(length?length:1);
	if(!data){fclose(input);return 2;}
	if(fread(data,1,length,input)!=(size_t)length){free(data);fclose(input);return 2;}
	fclose(input);
	struct mac_policy *policy=NULL;
	int error=mac_policy_parse(data,length,strtoull(argv[2],NULL,10),schema,2,&policy);
	bool valid=true;
	if(!error){
		struct mac_context app,object,init;
		struct mac_decision decision;
		valid=!mac_context_parse(policy,"system_u:system_r:app_t:s0:c0",&app)&&
			!mac_context_parse(policy,"system_u:object_r:data_t:s0:c0",&object)&&
			!mac_context_parse(policy,"system_u:system_r:init_t:s0",&init);
		if(valid){
			valid=!mac_policy_decide(policy,&app,&object,0,&decision)&&decision.allowed==1&&decision.dontaudit==4;
			struct mac_context other_level;
			if(!mac_context_parse(policy,"system_u:object_r:data_t:s1:c0",&other_level)){
				valid=valid&&!mac_policy_decide(policy,&app,&other_level,0,&decision)&&decision.allowed==1&&decision.auditallow==1;
				const char *file_label=mac_policy_label(policy,5,"/tmp/mac-labeled/child");
				valid=valid&&file_label&&!strcmp(file_label,"system_u:object_r:data_t:s0:c0,c1")&&
					!mac_policy_label(policy,5,"/tmp/mac-labeled-other");
			}
			object.categories[0]=2;
			valid=valid&&!mac_policy_decide(policy,&app,&object,0,&decision)&&!decision.allowed;
			valid=valid&&!mac_policy_decide(policy,&init,&object,0,&decision)&&decision.allowed==3;
			valid=valid&&!mac_policy_decide(policy,&app,&app,0,&decision)&&!decision.allowed;
			valid=valid&&!mac_policy_boolean(policy,"development",true)&&
				!mac_policy_decide(policy,&app,&app,0,&decision)&&decision.allowed==4;
			valid=valid&&mac_context_parse(policy,"system_u:system_r:app_t:s0:c0,c0",&object)!=0&&
				mac_context_parse(policy,"system_u:system_r:app_t:s0:",&object)!=0;
			const char *label=mac_policy_label(policy,1,"/system/config/child");
			valid=valid&&label&&!strcmp(label,"system_u:object_r:data_t:s0:c0,c1")&&
				!mac_policy_label(policy,1,"/system/configuration")&&
				mac_policy_label(policy,2,"/dev/input/event0")&&
				!mac_policy_label(policy,2,"/dev/input/event0/child");
		}
	}
	mac_policy_free(policy);
	free(data);
	return error?3:valid?0:4;
}
