/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"sshd.h"
#include<conf.h>
#include<crypt.h>
#include<mbedtls/base64.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<time.h>
#include<unistd.h>

/* Where the accounts are read from: only the tests have a reason to say otherwise. */
const char*ssh_file_passwd="/etc/passwd",*ssh_file_group="/etc/group";

static bool member(const char*list,const char*name){
	size_t length=strlen(name);
	while(*list){
		const char*end=strchr(list,',');
		size_t size=end?(size_t)(end-list):strlen(list);
		if(size==length&&!memcmp(list,name,size))return true;
		if(!end)break;
		list=end+1;
	}
	return false;
}

static __attribute__((noinline)) bool groups(sshuser*u){
	char line[2048];
	FILE*f=fopen(ssh_file_group,"r");
	if(!f)return true;
	while(fgets(line,sizeof(line),f)){
		char*first=strchr(line,':'),*second=first?strchr(first+1,':'):NULL;
		char*third=second?strchr(second+1,':'):NULL;
		if(!third)continue;
		*third=0;
		char*newline=strchr(third+1,'\n');
		if(newline)*newline=0;
		char*end;
		errno=0;
		unsigned long gid=strtoul(second+1,&end,10);
		if(!second[1]||*end||errno||gid>=UINT32_MAX||
			gid==u->gid||!member(third+1,u->name))continue;
		if(u->group_count==SSH_GROUPS){fclose(f);return false;}
		u->groups[u->group_count++]=gid;
	}
	bool ok=!ferror(f);
	fclose(f);return ok;
}

static __attribute__((noinline)) bool account(sshbuf name,sshuser*u){
	char line[2048],wanted[64];
	if(!ssh_copy(name,wanted,sizeof(wanted))||!wanted[0]||
		strspn(wanted,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=strlen(wanted))return false;
	FILE*f=fopen(ssh_file_passwd,"r");
	if(!f)return false;
	bool found=false;
	while(fgets(line,sizeof(line),f)){
		char*part[7],*at=line;
		for(unsigned i=0;i<7;i++){
			part[i]=at;
			char*end=strchr(at,i==6?'\n':':');
			if(!end){at=NULL;break;}
			*end=0;at=end+1;
		}
		if(!at||strcmp(part[0],wanted))continue;
		char*end;
		unsigned long uid=strtoul(part[2],&end,10);
		/* An id of -1 is what setres[gu]id keeps, not an account's. */
		if(!*part[2]||*end||uid>=UINT32_MAX)break;
		unsigned long gid=strtoul(part[3],&end,10);
		if(!*part[3]||*end||gid>=UINT32_MAX||part[5][0]!='/'||part[6][0]!='/'||
			strlen(part[5])>=sizeof(u->home)||strlen(part[6])>=sizeof(u->shell)||
			strstr(part[6],"nologin")||!strcmp(part[6],"/bin/false"))break;
		free(u->groups);
		*u=(sshuser){.uid=uid,.gid=gid,.group_count=1};
		if(!(u->groups=malloc(SSH_GROUPS*sizeof(*u->groups))))break;
		u->groups[0]=gid;
		strcpy(u->name,wanted);strcpy(u->home,part[5]);strcpy(u->shell,part[6]);found=true;break;
	}
	fclose(f);return found&&groups(u);
}

static bool safe(const struct stat*st,const sshuser*u,bool directory){
	return (directory?S_ISDIR(st->st_mode):S_ISREG(st->st_mode))&&
		(st->st_uid==u->uid||!st->st_uid)&&!(st->st_mode&022);
}

static bool authorized(const sshuser*u,sshbuf key){
	struct stat st;
	char*line=malloc(8192);
	int home=-1,dir=-1,fd=-1;
	FILE*f=NULL;
	bool found=false;
	if(!line||(home=open(u->home,O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0||fstat(home,&st)<0||!safe(&st,u,true)||
		(dir=openat(home,".ssh",O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0||fstat(dir,&st)<0||!safe(&st,u,true)||
		(fd=openat(dir,"authorized_keys",O_RDONLY|O_NOFOLLOW|O_CLOEXEC))<0||fstat(fd,&st)<0||
		!safe(&st,u,false)||st.st_size>1024*1024||(f=fdopen(fd,"r"))==NULL)goto done;
	fd=-1;
	while(fgets(line,8192,f)){
		if(!strchr(line,'\n')&&!feof(f))break;
		char*save=NULL,*kind=strtok_r(line," \t\r\n",&save),*encoded=strtok_r(NULL," \t\r\n",&save);
		if(!kind||!encoded||(strcmp(kind,"ssh-ed25519")&&strcmp(kind,"ssh-rsa")))continue;
		uint8_t*decoded=malloc(strlen(encoded));
		size_t length=0;
		if(!decoded)break;
		sshbuf scan=ssh_view(key.d,key.len);
		if(!mbedtls_base64_decode(decoded,strlen(encoded),&length,(void*)encoded,strlen(encoded))&&
			length==key.len&&ssh_equal_bytes(decoded,key.d,length)&&ssh_equal(ssh_getstring(&scan),kind))found=true;
		free(decoded);
		if(found)break;
	}
done:
	if(f)fclose(f);
	if(fd>=0)close(fd);
	if(dir>=0)close(dir);
	if(home>=0)close(home);
	free(line);return found;
}

static bool password(const sshuser*u,sshbuf pass){
	char text[257],path[128];
	bool match=false;
	int bus=-1;
	if(!ssh_copy(pass,text,sizeof(text))||!text[0])goto done;
	snprintf(path,sizeof(path),"/users/%s/password",u->name);
	if((bus=ipcbus_create())<0)goto done;
	if(conf_secret_verify(bus,path,"sshd",text,&match)<0)match=false;
done:
	if(bus>=0)ipcbus_destroy(bus);
	explicit_bzero(text,sizeof(text));return match;
}

static void dummy_password(sshbuf pass){
	char text[257];
	struct crypt_data hash={0};
	if(!ssh_copy(pass,text,sizeof(text)))strcpy(text,"invalid");
	(void)crypt_r(text,"$6$sshdummy$",&hash);
	explicit_bzero(text,sizeof(text));explicit_bzero(&hash,sizeof(hash));
}

/* Whether name may log in with key, as the worker, which can read the accounts and their keys, says. */
int ssh_auth_key(sshconn*c,sshbuf name,sshbuf key){
	return account(name,&c->user)&&(c->user.uid||c->config->root)&&authorized(&c->user,key)?0:-1;
}

/* The same for a password; one that cannot be tried is hashed all the same, so it costs as much as one that can. */
int ssh_auth_password(sshconn*c,sshbuf name,sshbuf pass){
	bool allowed=c->config->password&&account(name,&c->user)&&(c->user.uid||c->config->root==2);
	if(!allowed){dummy_password(pass);return -1;}
	return password(&c->user,pass)?0:-1;
}

/*
 * One USERAUTH_REQUEST whose type byte is read: -1 when the peer broke the
 * protocol, else whether the account is proven, only asked about, or tried none.
 * The child that reads the peer can read no account, key or password: it asks
 * the worker, and what it says is checked again by ssh_auth_confirm.
 */
static int request(sshconn*c,const sshbuf*b,sshbuf packet,sshbuf*reply,sshbuf*signed_data,
	bool*ok,bool*probe,bool*none){
	sshbuf name=ssh_getstring(&packet),target=ssh_getstring(&packet),method=ssh_getstring(&packet);
	if(!ssh_equal(target,"ssh-connection")||packet.bad)return -1;
	*ok=*probe=false;
	*none=ssh_equal(method,"none");
	if(ssh_equal(method,"publickey")){
		unsigned signed_request=ssh_get8(&packet);
		sshbuf algorithm=ssh_getstring(&packet),key=ssh_getstring(&packet);
		char alg[32];
		if(signed_request>1||!ssh_copy(algorithm,alg,sizeof(alg)))return -1;
		bool supported=!strcmp(alg,"ssh-ed25519")||!strcmp(alg,"rsa-sha2-256")||!strcmp(alg,"rsa-sha2-512");
		sshbuf keyscan=ssh_view(key.d,key.len),kind=ssh_getstring(&keyscan);
		supported=supported&&ssh_equal(kind,!strcmp(alg,"ssh-ed25519")?"ssh-ed25519":"ssh-rsa");
		*ok=supported&&!(c->remote?ssh_monitor_key(c,name,key):ssh_auth_key(c,name,key));
		if(!signed_request){
			if(!ssh_done(&packet))return -1;
			*probe=true;
			if(*ok){ssh_u8(reply,60);ssh_string(reply,algorithm.d,algorithm.len);ssh_string(reply,key.d,key.len);}
		}else{
			size_t size=packet.pos;
			sshbuf signature=ssh_getstring(&packet);
			if(!ssh_done(&packet))return -1;
			ssh_reset(signed_data);ssh_string(signed_data,c->session,32);ssh_put(signed_data,b->d,size);
			*ok=*ok&&!signed_data->bad&&!ssh_verify(key,alg,signature,signed_data->d,signed_data->len);
		}
	}else if(ssh_equal(method,"password")){
		unsigned change=ssh_get8(&packet);
		sshbuf pass=ssh_getstring(&packet);
		if(!ssh_done(&packet))return -1;
		if(change)dummy_password(pass);
		else *ok=!(c->remote?ssh_monitor_password(c,name,pass):ssh_auth_password(c,name,pass));
	}else if(*none){if(!ssh_done(&packet))return -1;}
	else packet.pos=packet.len;
	return 0;
}

/*
 * The monitor checks again the request the child says succeeded: the account
 * must really hold the credentials, and the signature must be over the session
 * id of this connection, which the monitor made itself with its own host key,
 * so a request that was signed for another server's session proves nothing here.
 */
int ssh_auth_confirm(sshconn*c,const void*data,size_t size){
	sshbuf b=ssh_view(data,size),packet=b,reply={0},signed_data={0};
	bool ok=false,probe=false,none=false;
	int r=-1;
	if(size&&ssh_get8(&packet)==50&&!request(c,&b,packet,&reply,&signed_data,&ok,&probe,&none)&&ok&&!probe)r=0;
	ssh_free(&reply);ssh_free(&signed_data);return r;
}

int ssh_auth(sshconn*c){
	sshbuf b={0},reply={0},signed_data={0};
	int r=-1;
	unsigned failures=0,requests=0;
	bool service=false;
	struct timespec start,now;
	clock_gettime(CLOCK_MONOTONIC,&start);
	while(failures<6&&requests++<24){
		clock_gettime(CLOCK_MONOTONIC,&now);
		if(now.tv_sec-start.tv_sec>c->config->grace||ssh_next(c,&b))break;
		int64_t started=ssh_now();
		sshbuf packet=ssh_view(b.d,b.len);
		unsigned type=ssh_get8(&packet);
		ssh_reset(&reply);
		if(type==1)break;
		if(type==20){if(ssh_kex(c,&b))break;continue;}
		if(type==2||type==4)continue;
		if(type==5){
			if(!ssh_equal(ssh_getstring(&packet),"ssh-userauth")||!ssh_done(&packet))break;
			ssh_u8(&reply,6);ssh_text(&reply,"ssh-userauth");
			if(ssh_send(c,&reply))break;
			service=true;continue;
		}
		if(type!=50||!service)break;
		bool ok,probe,none;
		if(request(c,&b,packet,&reply,&signed_data,&ok,&probe,&none))break;
		if(ok&&!probe){
			if(ssh_confirm(c,&b))break;
			ssh_u8(&reply,52);
			if(!ssh_send(c,&reply)){c->authenticated=true;r=0;}
			break;
		}
		if(!reply.len){
			ssh_u8(&reply,51);ssh_text(&reply,c->config->password?"publickey,password":"publickey");ssh_u8(&reply,0);
			if(!none)failures++;
			int64_t delay=started+200-ssh_now();
			if(delay>0){struct timespec pause={.tv_nsec=delay*1000000};nanosleep(&pause,NULL);}
		}
		if(ssh_send(c,&reply))break;
	}
	ssh_free(&b);ssh_free(&reply);ssh_free(&signed_data);return r;
}
