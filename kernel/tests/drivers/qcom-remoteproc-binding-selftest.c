/* SPDX-License-Identifier: GPL-2.0-only */
/* Real Qualcomm device-tree remoteproc and transport binding checks. */

#define TAG "qcom-rproc-binding-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/core/fdt.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>

typedef struct fixture_expectation{
	const char*soc;
	const char*compatible;
	const char*driver;
	bool supported;
}fixture_expectation;

static const fixture_expectation expectations[]={
	{"msm8916","qcom,msm8916-mss-pil","qcom-q6v5-mss",true},
	{"msm8916","qcom,rpm-proc","qcom-rpm-proc",true},
	{"msm8916","qcom,pronto-v2-pil",NULL,false},
	{"msm8916","qcom,wcnss",NULL,false},
	{"sdm660","qcom,rpm-proc","qcom-rpm-proc",true},
	{"sdm660","qcom,sdm660-mss-pil","qcom-q6v5-mss",true},
	{"sdm660","qcom,sdm660-adsp-pas","qcom-q6v5-pas",true},
	{"sdm660","qcom,sdm660-cdsp-pas","qcom-q6v5-pas",true},
	{"sdm660","qcom,glink-rpm","qcom-glink-rpm",true},
	{"sm8750","qcom,sm8750-mpss-pas","qcom-q6v5-pas",true},
	{"sm8750","qcom,sm8750-adsp-pas","qcom-q6v5-pas",true},
	{"sm8750","qcom,sm8750-cdsp-pas","qcom-q6v5-pas",true},
	{"glymur","qcom,glymur-adsp-pas","qcom-q6v5-pas",true},
	{"glymur","qcom,glymur-cdsp-pas","qcom-q6v5-pas",true},
	{"glymur","qcom,glymur-soccp-pas",NULL,false},
};

static fdt load_fixture(const char*soc,size_t*size){
	char path[96];
	file*handle=NULL;
	fdt tree=NULL;
	size_t length,done;
	int r;
	strcpy(path,"/tests/qcom-remoteproc/");
	strcat(path,soc);
	strcat(path,".dtb");
	if((r=file_open(NULL,&handle,path,FILE_READ))!=0){
		SETERR(r);
		return NULL;
	}
	if((r=file_get_size(handle,&length))!=0||length<sizeof(struct fdt_header)||
	   length>4U*1024U*1024U||!(tree=malloc(length))){
		SETERR(r?:ENOMEM);
		goto fail;
	}
	if((r=file_read(handle,tree,length,&done))!=0||done!=length||
	   fdt_check_header(tree)||fdt_totalsize(tree)>length){
		SETERR(EINVAL);
		free(tree),tree=NULL;
		goto fail;
	}
	*size=length;
fail:
	file_close(handle);
	return tree;
}

static bool fixture_skipped(const char*soc){
	char path[96];
	file*handle=NULL;
	strcpy(path,"/tests/qcom-remoteproc/");
	strcat(path,soc);
	strcat(path,".skip");
	if(file_open(NULL,&handle,path,FILE_READ))return false;
	file_close(handle);
	return true;
}

static int load_fixture_list(char*list,size_t capacity){
	file*handle=NULL;
	size_t length,done;
	int r=file_open(NULL,&handle,"/tests/qcom-remoteproc/fixtures.list",FILE_READ);
	if(r)return r;
	if((r=file_get_size(handle,&length))!=0)goto out;
	if(!length||length>=capacity){r=EINVAL;goto out;}
	if((r=file_read(handle,list,length,&done))!=0)goto out;
	if(done!=length||list[length-1]!='\n'){r=EINVAL;goto out;}
	list[length]=0;
out:
	file_close(handle);
	return r;
}

static int check_resources(fdt tree,int node,const char*soc,const char*compatible){
	const void*regions=fdt_getprop(tree,node,"memory-region",NULL);
	int child;
	if(!regions)fdt_for_each_subnode(child,tree,node)
		if(fdt_getprop(tree,child,"memory-region",NULL))regions=(void*)1;
	if(!regions)return ENOENT;
	if(!fdt_getprop(tree,node,"interrupts",NULL)&&!fdt_getprop(tree,node,"interrupts-extended",NULL))
		return ENOENT;
	if(!fdt_getprop(tree,node,"clocks",NULL))return ENOENT;
	if(!strcmp(compatible,"qcom,sm8750-mpss-pas")||
	   !strcmp(compatible,"qcom,sm8750-adsp-pas")||
	   !strcmp(compatible,"qcom,sm8750-cdsp-pas")){
		if(!fdt_getprop(tree,node,"power-domains",NULL))return ENOENT;
	}
	log_debug("%s %s: resources present",soc,fdt_get_name(tree,node,NULL));
	return 0;
}

static int qcom_rproc_binding_selftest(void){
	unsigned passed=0,failed=0;
	char list[1024];
	int result=load_fixture_list(list,sizeof(list));
	if(result){
		log_error("failed to load fixture list: %s",strerror(result));
		return result;
	}
	for(char*soc=list,*next;*soc;soc=next+1){
		size_t size=0;
		fdt tree;
		next=strchr(soc,'\n');
		if(!next||next==soc||next-soc>63)return EINVAL;
		*next=0;
		tree=load_fixture(soc,&size);
		if(!tree){
			if(errno==ENOENT&&fixture_skipped(soc)){
				log_debug("SKIP missing /tests/qcom-remoteproc/%s.dtb",soc);
				continue;
			}
			log_error("failed to load %s fixture: %s",soc,strerror(errno));
			failed++;
			continue;
		}
		for(unsigned i=0;i<ARRAY_SIZE(expectations);i++){
			const fixture_expectation*e=&expectations[i];
			unsigned found=0;
			if(strcmp(e->soc,soc))continue;
			for(int node=fdt_next_node(tree,-1,NULL);node>=0;
			    node=fdt_next_node(tree,node,NULL)){
				of_match*match=NULL;
				const driver*drv;
				if(fdt_node_check_compatible(tree,node,e->compatible))continue;
				found++;
				if(!e->supported){
					drv=driver_find_by_node(tree,node,&match);
					if(drv){
						log_error("%s %s unexpectedly selected driver %s",soc,e->compatible,drv->id);
						failed++;
					}else{
						log_debug("%s %s is explicitly unsupported",soc,e->compatible);
						passed++;
					}
					continue;
				}
				if(!fdt_is_enabled(tree,node)){
					log_error("%s %s node is disabled",soc,e->compatible);
					failed++;
					continue;
				}
				drv=driver_find_by_node(tree,node,&match);
				if(!drv||strcmp(drv->id,e->driver)){
					log_error("%s %s selected %s, expected %s",soc,e->compatible,
						drv?drv->id:"no driver",e->driver);
					failed++;
					continue;
				}
				if((!strcmp(e->driver,"qcom-q6v5-mss")||
				    !strcmp(e->driver,"qcom-q6v5-pas"))&&
				   check_resources(tree,node,soc,e->compatible)){
					log_error("%s %s resource description is incomplete",soc,e->compatible);
					failed++;
					continue;
				}
				passed++;
			}
			if(!found){
				log_error("%s has no %s node",soc,e->compatible);
				failed++;
			}
		}
		for(int node=fdt_next_node(tree,-1,NULL);node>=0;
		    node=fdt_next_node(tree,node,NULL)){
			const char*name=fdt_get_name(tree,node,NULL);
			const fixture_expectation*expectation=NULL;
			if(strcmp(name,"remoteproc")&&strncmp(name,"remoteproc@",11))continue;
			for(unsigned i=0;i<ARRAY_SIZE(expectations);i++){
				const fixture_expectation*e=&expectations[i];
				if(!strcmp(e->soc,soc)&&!fdt_node_check_compatible(tree,node,e->compatible)){
					expectation=e;
					break;
				}
			}
			if(!expectation){
				log_error("%s %s has no remoteproc expectation",soc,name);
				failed++;
				continue;
			}
			passed++;
		}
		free(tree);
	}
	log_info("Qualcomm remoteproc binding self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_rproc_binding,"qcom-rproc-binding",
	"real Qualcomm DT remoteproc and transport matching",
	qcom_rproc_binding_selftest,SELFTEST_DEFAULT);
