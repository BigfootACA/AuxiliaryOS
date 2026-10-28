/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<pkgd/manifest.h>
#include"../pkgd.h"
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>

static unsigned checks,failures;
static void check(int ok,const char*message){checks++;if(!ok){failures++;printf("FAIL: %s\n",message);}}

static int load(const char*path,pkgd_manifest*out){
	char hash[65];return pkgd_read_archive(path,out,hash);
}
static const char*fixture(const char*name){
	static char path[512];
	if(!access(name,R_OK))return name;
	snprintf(path,sizeof(path),"/tests/extpkg/fixtures/%s",name);
	return path;
}

int main(void){
	pkgd_manifest*manifest=calloc(1,sizeof(*manifest));
	check(manifest&&load(fixture("hello-world.zip"),manifest)==0,"hello-world manifest parses");
	manifest->icon[0]='.';manifest->icon[1]='.';manifest->icon[2]='/';manifest->icon[3]='x';manifest->icon[4]=0;
	check(pkgd_manifest_validate_paths(manifest)<0,"manifest path traversal is rejected");
	check(!strcmp(manifest->id,"hello-world")&&manifest->code==1&&manifest->config_count==1,"sample app metadata");
	check(load(fixture("2048.zip"),manifest)==0&&manifest->config_count==1,"2048 manifest parses");
	check(load(fixture("sophon-theme.zip"),manifest)==0&&manifest->config_count==1&&
	      manifest->configs[0].type==PKGD_CONFIG_ICON_THEME&&!strcmp(manifest->id,"legacy-sophon-god")&&
	      !strcmp(manifest->name,"Sophon God Theme"),"legacy icon-theme archive is synthesized");
	check(load(fixture("sweat-smile-theme.zip"),manifest)==0&&manifest->config_count==1&&
	      manifest->configs[0].type==PKGD_CONFIG_ICON_THEME&&!strcmp(manifest->id,"legacy-sweat-smile")&&
	      !strcmp(manifest->name,"Sweat Smile Theme"),"second legacy icon-theme archive is synthesized");
	{
		const char*unknown=fixture("unknown-layout.zip");FILE*file=fopen(unknown,"wb");
		static const unsigned char empty_zip[]={0x50,0x4b,0x05,0x06,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0};
		check(file&&fwrite(empty_zip,1,sizeof(empty_zip),file)==sizeof(empty_zip)&&!fclose(file)&&
		      load(unknown,manifest)<0,"archive with no known layout is rejected");unlink(unknown);
	}
	printf("pkgd selftest: %u checks, %u failures\n",checks,failures);
	free(manifest);
	return failures?1:0;
}
