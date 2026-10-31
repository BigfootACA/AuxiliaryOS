/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<fcntl.h>
#include<sys/stat.h>
#include<unistd.h>
#include"../netd/netd.h"
#include"tests.h"

static int test_ephemeral(void){
	static netd n;
	static const uint8_t passphrase[]="correct horse battery staple";
	uint8_t value[NETD_WIFI_CREDENTIAL_MAX];
	char type[16]="";
	size_t length=0;
	struct test_result r={0};
	memset(&n,0,sizeof(n));
	test_check(&r,!netd_secret_save(&n,"home","passphrase",passphrase,
		sizeof(passphrase)-1,false),"save an ephemeral credential");
	test_check(&r,netd_secret_exists(&n,"home")&&
		!netd_secret_load(&n,"home",type,sizeof(type),value,sizeof(value),
		&length)&&!strcmp(type,"passphrase")&&
		length==sizeof(passphrase)-1&&!memcmp(value,passphrase,length),
		"load the exact ephemeral credential bytes");
	memset(value,0,sizeof(value));
	test_check(&r,!netd_secret_remove(&n,"home")&&
		!netd_secret_exists(&n,"home"),"remove an ephemeral credential");
	test_check(&r,netd_secret_save(&n,"home","pmk",passphrase,32,false)==0&&
		netd_secret_save(&n,"home","pmk",passphrase,31,false)==EINVAL,
		"require a 32-byte PMK");
	test_check(&r,netd_secret_save(&n,"../bad","passphrase",passphrase,8,
		false)==EINVAL,"reject an unsafe profile identity");
	test_check(&r,netd_secret_save(&n,"home","passphrase",passphrase,
		NETD_WIFI_CREDENTIAL_MAX+1,false)==EINVAL,
		"reject an oversized credential");
	printf("nettools secret ephemeral test: %s\n",r.failed?"failed":"passed");
	return (int)r.failed;
}

static int test_persistent(void){
	static netd n;
	static const uint8_t first[]="first secret";
	static const uint8_t second[]="second secret";
	static char root[128],directory[160],wifi_dir[192],file[256],type[16];
	static char key[192],text[NETD_WIFI_SECRET_MAX+1];
	static char content[NETD_WIFI_SECRET_MAX+1];
	static uint8_t value[NETD_WIFI_CREDENTIAL_MAX];
	size_t length=0,used=0;
	struct stat st;
	struct test_result r={0};
	memset(&n,0,sizeof(n));
	type[0]=0;
	snprintf(root,sizeof(root),"/tmp/nettools-secrets-%ld",(long)getpid());
	snprintf(directory,sizeof(directory),"%s/wifi",root);
	snprintf(wifi_dir,sizeof(wifi_dir),"%s/wifi",root);
	snprintf(file,sizeof(file),"%s/home",wifi_dir);
	netd_secret_set_path(&n,root);
	snprintf(key,sizeof(key),"%s/secret.key",root);
	netd_secret_set_key_path(&n,key);
	test_check(&r,!netd_secret_save(&n,"home","passphrase",first,
		sizeof(first)-1,true),"persist a credential");
	test_check(&r,netd_secret_exists(&n,"home")&&!lstat(directory,&st)&&
		S_ISDIR(st.st_mode)&&(st.st_mode&0777)==0700&&
		!lstat(file,&st)&&S_ISREG(st.st_mode)&&(st.st_mode&0777)==0600,
		"store with root-controlled modes");
	{
		int fd=open(file,O_RDONLY|O_CLOEXEC);
		ssize_t got=fd<0?-1:read(fd,text,sizeof(text)-1);
		if(fd>=0)close(fd);
		if(got>0)used=(size_t)got;
		text[used]=0;
		snprintf(content,sizeof(content),"%.*s",(int)(sizeof(first)-1),first);
		test_check(&r,used>0&&!strstr(text,"value_hex")&&
			!strstr(text,content),
			"persist authenticated ciphertext without the credential");
		test_check(&r,!lstat(key,&st)&&S_ISREG(st.st_mode)&&
			(st.st_mode&0777)==0600&&st.st_size==32,
			"keep the encryption key outside the credential record");
	}
	test_check(&r,!netd_secret_load(&n,"home",type,sizeof(type),value,
		sizeof(value),&length)&&!strcmp(type,"passphrase")&&
		length==sizeof(first)-1&&!memcmp(value,first,length),
		"reload a persisted credential");
	test_check(&r,!netd_secret_save(&n,"home","passphrase",second,
		sizeof(second)-1,true)&&!netd_secret_load(&n,"home",type,
		sizeof(type),value,sizeof(value),&length)&&
		length==sizeof(second)-1&&!memcmp(value,second,length),
		"atomically replace a persisted credential");
	test_check(&r,!chmod(file,0644)&&!netd_secret_exists(&n,"home")&&
		netd_secret_load(&n,"home",type,sizeof(type),value,sizeof(value),
		&length)==EINVAL,"reject credentials with unsafe file modes");
	test_check(&r,!unlink(file)&&!symlink("/etc/passwd",file)&&
		!netd_secret_exists(&n,"home")&&netd_secret_load(&n,"home",type,
		sizeof(type),value,sizeof(value),&length)==ELOOP,
		"never follow a credential symlink");
	{
		char other[256];
		snprintf(other,sizeof(other),"%s/other",wifi_dir);
		test_check(&r,!unlink(file)&&!netd_secret_save(&n,"other",
			"passphrase",first,sizeof(first)-1,true)&&!rename(other,file),
			"prepare a mismatched credential record");
		test_check(&r,netd_secret_load(&n,"home",type,sizeof(type),value,
			sizeof(value),&length)==EINVAL,
			"reject a credential prepared for another profile");
	}
	unlink(file);
	rmdir(wifi_dir);
	unlink(key);
	rmdir(root);
	(void)directory;
	printf("nettools secret persistent test: %s\n",r.failed?"failed":"passed");
	return (int)r.failed;
}

int test_secrets(void){
	int failed=0;
	failed+=test_ephemeral();
	failed+=test_persistent();
	return failed;
}
