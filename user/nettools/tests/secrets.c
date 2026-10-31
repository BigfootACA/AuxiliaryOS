/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<fcntl.h>
#include<stdlib.h>
#include<sys/stat.h>
#include<unistd.h>
#include"../netd/netd.h"
#include"tests.h"

static bool contains_bytes(const void*haystack,size_t length,const void*needle,
	size_t needle_length){
	const uint8_t*h=haystack,*n=needle;
	if(!needle_length||needle_length>length)return false;
	for(size_t i=0;i+needle_length<=length;i++)
		if(!memcmp(h+i,n,needle_length))return true;
	return false;
}

static size_t read_text(const char*path,char*buffer,size_t capacity){
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	size_t used=0;
	if(fd<0)return 0;
	while(used+1<capacity){
		ssize_t got=read(fd,buffer+used,capacity-1-used);
		if(got>0)used+=(size_t)got;
		else if(!got)break;
		else if(errno!=EINTR)break;
	}
	close(fd);
	buffer[used]=0;
	return used;
}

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
	{
		static char output[1024];
		int pipefd[2]={-1,-1},saved_out=dup(STDOUT_FILENO);
		int saved_err=dup(STDERR_FILENO);
		size_t used=0;
		if(!pipe(pipefd)&&saved_out>=0&&saved_err>=0){
			(void)dup2(pipefd[1],STDOUT_FILENO);
			(void)dup2(pipefd[1],STDERR_FILENO);
			close(pipefd[1]);
			(void)netd_secret_load(&n,"home",type,sizeof(type),value,
				sizeof(value),&length);
			fflush(stdout);fflush(stderr);
			(void)dup2(saved_out,STDOUT_FILENO);
			(void)dup2(saved_err,STDERR_FILENO);
			close(saved_out);close(saved_err);
			while(used+1<sizeof(output)){
				ssize_t got=read(pipefd[0],output+used,
					sizeof(output)-1-used);
				if(got>0)used+=(size_t)got;
				else break;
			}
			close(pipefd[0]);
			output[used]=0;
			test_check(&r,!contains_bytes(output,used,first,
				sizeof(first)-1),
				"never log a credential to the console or a monitor");
		}else{
			if(pipefd[0]>=0)close(pipefd[0]);
			if(pipefd[1]>=0)close(pipefd[1]);
			if(saved_out>=0)close(saved_out);
			if(saved_err>=0)close(saved_err);
			test_check(&r,false,"capture credential log output");
		}
	}
	test_check(&r,!netd_secret_save(&n,"home","passphrase",second,
		sizeof(second)-1,true)&&!netd_secret_load(&n,"home",type,
		sizeof(type),value,sizeof(value),&length)&&
		length==sizeof(second)-1&&!memcmp(value,second,length),
		"atomically replace a persisted credential");
	{
		static char original[NETD_WIFI_SECRET_MAX+1];
		static char changed[NETD_WIFI_SECRET_MAX+1];
		static uint8_t key_bytes[32];
		size_t original_length=0,key_length=0;
		int fd=open(file,O_RDONLY|O_CLOEXEC),kfd;
		ssize_t got=fd<0?-1:read(fd,original,sizeof(original)-1);
		if(fd>=0)close(fd);
		if(got>0)original_length=(size_t)got;
		original[original_length]=0;
		kfd=open(key,O_RDONLY|O_CLOEXEC);
		got=kfd<0?-1:read(kfd,key_bytes,sizeof(key_bytes));
		if(kfd>=0)close(kfd);
		if(got==(ssize_t)sizeof(key_bytes))key_length=sizeof(key_bytes);
		memcpy(changed,original,original_length+1);
		{
			char*tag=strstr(changed,"\"tag_hex\":\"");
			if(tag)tag[11]=tag[11]=='0'?'1':'0';
		}
		fd=open(file,O_WRONLY|O_TRUNC);
		if(fd>=0){
			(void)write(fd,changed,original_length);
			close(fd);
		}
		test_check(&r,key_length==sizeof(key_bytes)&&
			netd_secret_load(&n,"home",type,sizeof(type),value,
			sizeof(value),&length)==EBADMSG,
			"reject a tampered credential tag");
		fd=open(file,O_WRONLY|O_TRUNC);
		if(fd>=0){
			(void)write(fd,original,original_length);
			close(fd);
		}
		{
			char*cipher=strstr(original,"\"ciphertext_hex\":\"");
			memcpy(changed,original,original_length+1);
			cipher=strstr(changed,"\"ciphertext_hex\":\"");
			if(cipher)cipher[18]=cipher[18]=='0'?'1':'0';
			fd=open(file,O_WRONLY|O_TRUNC);
			if(fd>=0){
				(void)write(fd,changed,original_length);
				close(fd);
			}
		}
		test_check(&r,netd_secret_load(&n,"home",type,sizeof(type),value,
			sizeof(value),&length)==EBADMSG,
			"reject tampered credential ciphertext");
		fd=open(file,O_WRONLY|O_TRUNC);
		if(fd>=0){
			(void)write(fd,original,original_length);
			close(fd);
		}
		memset(changed,0,sizeof(changed));
		fd=open(key,O_WRONLY);
		if(fd>=0){
			(void)write(fd,changed,sizeof(key_bytes));
			close(fd);
		}
		test_check(&r,netd_secret_load(&n,"home",type,sizeof(type),value,
			sizeof(value),&length)==EBADMSG,
			"reject a credential under another key");
		fd=open(key,O_WRONLY|O_TRUNC);
		if(fd>=0){
			(void)write(fd,key_bytes,sizeof(key_bytes));
			close(fd);
		}
	}
	{
		static uint8_t value2[NETD_WIFI_CREDENTIAL_MAX];
		size_t length2=0;
		test_check(&r,!netd_secret_save(&n,"other","passphrase",second,
			sizeof(second)-1,true),"save a second credential record");
		test_check(&r,netd_secret_load(&n,"other",type,sizeof(type),value2,
			sizeof(value2),&length2)==0&&length2==sizeof(second)-1,
			"load the second credential record");
		{
			static char home_text[NETD_WIFI_SECRET_MAX+1];
			static char other_text[NETD_WIFI_SECRET_MAX+1];
			cJSON*home_json=NULL,*other_json=NULL;
			const char*fields[]={"nonce_hex","ciphertext_hex","tag_hex"};
			static char other_file[256];
			size_t home_length=read_text(file,home_text,
				sizeof(home_text));
			snprintf(other_file,sizeof(other_file),"%s/other",wifi_dir);
			read_text(other_file,other_text,sizeof(other_text));
			home_json=cJSON_Parse(home_text);
			other_json=cJSON_Parse(other_text);
			for(size_t i=0;home_json&&other_json&&i<3;i++){
				const char*text=net_json_string(other_json,fields[i],NULL);
				cJSON_ReplaceItemInObject(home_json,fields[i],
					cJSON_CreateString(text?:""));
			}
			if(home_json){
				char*printed=cJSON_PrintUnformatted(home_json);
				int fd=open(file,O_WRONLY|O_TRUNC);
				if(fd>=0&&printed){
					(void)write(fd,printed,strlen(printed));
				}
				if(fd>=0)close(fd);
				free(printed);
			}
			cJSON_Delete(home_json);
			cJSON_Delete(other_json);
			test_check(&r,netd_secret_load(&n,"home",type,sizeof(type),
				value,sizeof(value),&length)==EBADMSG,
				"bind the ciphertext to its profile through AEAD data");
			{
				int fd=open(file,O_WRONLY|O_TRUNC);
				if(fd>=0){
					(void)write(fd,home_text,home_length);
					close(fd);
				}
			}
		}
	}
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
