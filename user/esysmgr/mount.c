/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Mounts
 *
 *   mount:
 *     source: what                          (required)
 *     target: /a/path                       where, made if it is not there;
 *                                           never / itself (required)
 *     fstype: type                          (required, but with bind or rbind)
 *     options: "a,b=c" | [a, "b=c", {key: b, value: c}]
 *
 * The usual flags among the options, as ro, nosuid, nodev, noexec or
 * relatime, become mount flags; the rest go to the file system as data.
 * What the kernel does not do of them it refuses when the unit starts.
 * Mounting and unmounting are one call each, done at once, so a mount is
 * running as soon as it is started and gone as soon as it is stopped.
 */
#include<errno.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>
#include<unistd.h>
#include<sys/mount.h>
#include<sys/wait.h>
#include<ipcbus-value.h>
#include"esysmgr.h"

#define OPTIONS_MAX 4096

typedef struct mnt{
	char*source;
	char*target;
	char*fstype;
	// all of the options, as they are written back, and what of them is not a flag
	char*options;
	char*data;
	unsigned long flags;
	// mounted by it and not let go, as one that was busy when it stopped
	bool left;
	/*
	 * The child mounting or unmounting it, 0 for none: never done in init
	 * itself, where a file system that does not answer, over a network,
	 * would hold the whole manager still. A stop asked for while it mounts
	 * is done once it has.
	 */
	pid_t helper;
	bool unmounting,stop_due;
}mnt;

#define MNT(u) ((mnt*)(u)->data)

static void mount_free(unit*u){
	mnt*m=MNT(u);
	if(!m)return;
	free(m->source);
	free(m->target);
	free(m->fstype);
	free(m->options);
	free(m->data);
	free(m);
	u->data=NULL;
}

/* ---------------------------------------------------------------- parsing */

#define FAIL(...) do{snprintf(error,len,__VA_ARGS__);return EINVAL;}while(0)

static const struct{
	const char*name;
	unsigned long flag;
	bool clear;
}flag_names[]={
	{"defaults",0,false},
	{"ro",MS_RDONLY,false},{"rw",MS_RDONLY,true},
	{"nosuid",MS_NOSUID,false},{"suid",MS_NOSUID,true},
	{"nodev",MS_NODEV,false},{"dev",MS_NODEV,true},
	{"noexec",MS_NOEXEC,false},{"exec",MS_NOEXEC,true},
	{"noatime",MS_NOATIME,false},{"nodiratime",MS_NODIRATIME,false},
	{"relatime",MS_RELATIME,false},{"strictatime",MS_STRICTATIME,false},
	{"sync",MS_SYNCHRONOUS,false},{"async",MS_SYNCHRONOUS,true},
	{"dirsync",MS_DIRSYNC,false},{"nosymfollow",MS_NOSYMFOLLOW,false},
	{"bind",MS_BIND,false},{"rbind",MS_BIND|MS_REC,false},
};

// what moves or changes mounts that are there already, which is not a mount unit's to do
static const char*const refused[]={
	"remount","move","shared","rshared","private","rprivate",
	"slave","rslave","unbindable","runbindable",
};

// one option of a list: "key", "key=value", or {key: key, value: value}
static bool option_text(const cfg*c,char*buf,size_t len){
	const char*key=NULL,*value=NULL;
	if(c->kind==CFG_SCALAR)key=c->value;
	else if(c->kind==CFG_MAP){
		const cfg*v=cfg_get(c,"value");
		for(size_t i=0;i<c->count;i++)if(strcmp(c->keys[i],"key")&&strcmp(c->keys[i],"value"))return false;
		key=cfg_str(cfg_get(c,"key"));
		// a value of null is there, and empty
		if(v)value=v->kind==CFG_NULL?"":cfg_str(v);
		if(!key||(v&&!value)||strchr(key,'='))return false;
	}else return false;
	if(value)snprintf(buf,len,"%s=%s",key,value);
	else snprintf(buf,len,"%s",key);
	// one that did not fit is refused rather than cut short
	return *buf&&*buf!='='&&!strchr(buf,',')&&strlen(buf)<len-1;
}

// every option in text, comma separated, sorted into flags and data
static int sort_options(unit*u,mnt*m,const char*text,char*error,size_t len){
	char*copy=strdup(text),*save=NULL;
	size_t used=0,size=strlen(text)+1;
	if(!copy||!(m->data=calloc(1,size))){
		free(copy);
		return ENOMEM;
	}
	for(char*o=strtok_r(copy,",",&save);o;o=strtok_r(NULL,",",&save)){
		size_t k;
		for(k=0;k<sizeof(refused)/sizeof(*refused);k++)if(!strcmp(o,refused[k])){
			snprintf(error,len,"%s: a mount unit does not %s",u->name,o);
			free(copy);
			return EINVAL;
		}
		for(k=0;k<sizeof(flag_names)/sizeof(*flag_names);k++)if(!strcmp(o,flag_names[k].name))break;
		if(k<sizeof(flag_names)/sizeof(*flag_names)){
			if(flag_names[k].clear)m->flags&=~flag_names[k].flag;
			else m->flags|=flag_names[k].flag;
			continue;
		}
		used+=(size_t)snprintf(m->data+used,size-used,"%s%s",used?",":"",o);
	}
	free(copy);
	if(!used){
		free(m->data);
		m->data=NULL;
	}
	return 0;
}

static int parse_options(unit*u,mnt*m,const cfg*c,char*error,size_t len){
	char*text,item[512];
	size_t used=0;
	if(!c||c->kind==CFG_NULL)return 0;
	if(c->kind==CFG_SCALAR){
		if(strlen(c->value)>=OPTIONS_MAX)FAIL("%s: options are too long",u->name);
		if(!(m->options=strdup(c->value)))return ENOMEM;
		return sort_options(u,m,m->options,error,len);
	}
	if(c->kind!=CFG_LIST)FAIL("%s: options is a string or a list",u->name);
	if(!(text=calloc(1,OPTIONS_MAX)))return ENOMEM;
	m->options=text;
	for(size_t i=0;i<c->count;i++){
		if(!option_text(c->items[i],item,sizeof(item)))FAIL("%s: option %zu is no key or key=value",u->name,i+1);
		if(used+strlen(item)+2>=OPTIONS_MAX)FAIL("%s: options are too long",u->name);
		used+=(size_t)snprintf(text+used,OPTIONS_MAX-used,"%s%s",used?",":"",item);
	}
	return sort_options(u,m,text,error,len);
}

// an absolute path with no . or .. and no doubled or trailing slashes; false for one that is not absolute
static bool normalize(const char*path,char*out,size_t len){
	size_t at=0;
	if(path[0]!='/'||strlen(path)>=len)return false;
	out[0]=0;
	for(const char*p=path;*p;){
		const char*end;
		size_t n;
		while(*p=='/')p++;
		if(!*p)break;
		end=strchr(p,'/')?:p+strlen(p);
		n=(size_t)(end-p);
		if(n==2&&p[0]=='.'&&p[1]=='.'){
			while(at>0&&out[at-1]!='/')at--;
			if(at>0)at--;
			out[at]=0;
		}else if(n!=1||p[0]!='.'){
			out[at++]='/';
			memcpy(out+at,p,n);
			at+=n;
			out[at]=0;
		}
		p=end;
	}
	if(!at)snprintf(out,len,"/");
	return true;
}

static int mount_parse(unit*u,const cfg*c,char*error,size_t len){
	mnt*m;
	char path[1024];
	int r;
	if(!c||c->kind!=CFG_MAP)FAIL("%s: a mount needs a mount: map",u->name);
	if(!(m=calloc(1,sizeof(*m))))return ENOMEM;
	u->data=m;
	for(size_t i=0;i<c->count;i++){
		const char*key=c->keys[i];
		const cfg*v=c->items[i];
		if(!strcmp(key,"source")){
			if(!cfg_str(v)||!*cfg_str(v))FAIL("%s: source is what to mount",u->name);
			if(!(m->source=strdup(cfg_str(v))))return ENOMEM;
		}else if(!strcmp(key,"target")){
			if(!cfg_str(v)||!normalize(cfg_str(v),path,sizeof(path)))FAIL("%s: target is an absolute path",u->name);
			if(!strcmp(path,"/"))FAIL("%s: / is not a mount unit's to mount",u->name);
			if(!(m->target=strdup(path)))return ENOMEM;
		}else if(!strcmp(key,"fstype")){
			if(v->kind==CFG_NULL)continue;
			if(!cfg_str(v))FAIL("%s: fstype is a file system type",u->name);
			if(*cfg_str(v)&&!(m->fstype=strdup(cfg_str(v))))return ENOMEM;
		}else if(!strcmp(key,"options")){
			if((r=parse_options(u,m,v,error,len)))return r;
		}else FAIL("%s: a mount has no %s",u->name,key);
	}
	if(!m->source)FAIL("%s: a mount needs a source",u->name);
	if(!m->target)FAIL("%s: a mount needs a target",u->name);
	if(!m->fstype&&!(m->flags&MS_BIND))FAIL("%s: a mount needs an fstype, unless it binds",u->name);
	return 0;
}

/* ---------------------------------------------------------------- the ops */

static void helper_done(void*ctx,pid_t pid,int status);

// a child doing what call does, which it ends with as an errno, 0 for done; 0 or why it could not start
static int run_helper(unit*u,bool unmounting){
	mnt*m=MNT(u);
	pid_t pid=fork();
	if(pid<0)return errno;
	if(!pid){
		int r=0;
		// a bind takes no type, but the call wants one there; the unmount takes no flags but none
		if(unmounting?umount2(m->target,0)<0:mount(m->source,m->target,m->fstype?:"none",m->flags,m->data)<0)r=errno;
		_exit(r&0xff);
	}
	m->helper=pid;
	m->unmounting=unmounting;
	child_watch(pid,helper_done,u);
	return 0;
}

static void unmount_done(unit*u,int r){
	mnt*m=MNT(u);
	char reason[256];
	// not a mount point any more: gone already, by someone else
	if(!r||r==EINVAL||r==ENOENT){
		unit_set_stopped(u,RES_SUCCESS,NULL);
		return;
	}
	snprintf(reason,sizeof(reason),"cannot unmount %s: %s",m->target,strerror(r));
	m->left=true;
	unit_set_stopped(u,RES_FAILED,reason);
}

static void mount_done(unit*u,int r){
	mnt*m=MNT(u);
	if(r){
		// which of what it asked for the kernel does not do, it does not say
		const char*why=r==EOPNOTSUPP?"the kernel does not do some of its options":strerror(r);
		char reason[640];
		if(m->data)snprintf(reason,sizeof(reason),"mounting %s on %s with %s: %s",m->source,m->target,m->data,why);
		else snprintf(reason,sizeof(reason),"mounting %s on %s: %s",m->source,m->target,why);
		unit_set_stopped(u,RES_FAILED,reason);
		return;
	}
	mgr_log(LOG_DEBUG,"%s: mounted %s on %s",u->name,m->source,m->target);
	if(m->stop_due){
		// stopped while it mounted: unmounted now it has
		m->stop_due=false;
		if((r=run_helper(u,true)))unmount_done(u,r);
		return;
	}
	unit_set_active(u,STAT_RUNNING);
}

static void helper_done(void*ctx,pid_t pid,int status){
	unit*u=ctx;
	mnt*m=MNT(u);
	// killed, as a stop does to one that hangs: it did not get done
	int r=WIFEXITED(status)?WEXITSTATUS(status):EINTR;
	(void)pid;
	m->helper=0;
	if(m->unmounting)unmount_done(u,r);
	else if(r&&m->stop_due){
		char source[512],fstype[64];
		m->stop_due=false;
		/*
		 * Killed, the mount may have been done all the same, the kill
		 * coming between it and the child's end: nothing was there when it
		 * began, so what is there now is its own, and is unmounted.
		 */
		if(mounted_at(m->target,source,sizeof(source),fstype,sizeof(fstype))){
			if((r=run_helper(u,true)))unmount_done(u,r);
		}else unit_set_stopped(u,RES_SUCCESS,NULL);
	}else mount_done(u,r);
}

static int mount_start(unit*u){
	mnt*m=MNT(u);
	char source[512],fstype[64];
	int r;
	/*
	 * One it could not unmount before, or what it would mount mounted by
	 * someone else, is taken up again rather than mounted over. Anything
	 * else there is not its own: neither used as if it were, nor unmounted
	 * when it stops.
	 */
	if(mounted_at(m->target,source,sizeof(source),fstype,sizeof(fstype))){
		if(!m->left&&(m->flags&MS_BIND||strcmp(source,m->source)||strcmp(fstype,m->fstype))){
			unit_set_reason(u,"%s of %s is mounted on %s already",source,fstype,m->target);
			return EBUSY;
		}
		mgr_log(LOG_DEBUG,"%s: %s is mounted already",u->name,m->target);
		m->left=false;
		unit_set_active(u,STAT_RUNNING);
		return 0;
	}
	m->left=false;
	m->stop_due=false;
	if((r=mkdir_p(m->target,0755))){
		unit_set_reason(u,"cannot make %s: %s",m->target,strerror(r));
		return r;
	}
	// running once the helper says it is mounted
	if((r=run_helper(u,false)))unit_set_reason(u,"cannot mount %s: %s",m->target,strerror(r));
	return r;
}

static void mount_stop(unit*u){
	mnt*m=MNT(u);
	int r;
	if(m->helper){
		/*
		 * Still mounting, perhaps stuck there: told to give up, and
		 * unmounted after should it have got done meanwhile; still
		 * unmounting, it ends as that does.
		 */
		if(!m->unmounting){
			m->stop_due=true;
			(void)kill(m->helper,SIGKILL);
		}
		return;
	}
	if((r=run_helper(u,true)))unmount_done(u,r);
}

/*
 * The options as anyone may see them, which is anyone who asks: a value
 * of one whose name says it is a secret is left out.
 */
static void shown_options(const char*options,char*out,size_t len){
	static const char*const secret[]={"pass","cred","secret","key","token","auth"};
	size_t at=0;
	out[0]=0;
	for(const char*o=options;o&&*o&&at<len-1;){
		const char*end=strchr(o,',')?:o+strlen(o),*eq=memchr(o,'=',(size_t)(end-o));
		bool hide=false;
		for(size_t i=0;eq&&!hide&&i<sizeof(secret)/sizeof(*secret);i++){
			size_t k=strlen(secret[i]);
			for(const char*c=o;!hide&&c+k<=eq;c++)hide=!strncasecmp(c,secret[i],k);
		}
		at+=(size_t)snprintf(out+at,len-at,"%s%.*s%s",at?",":"",(int)((hide?eq+1:end)-o),o,hide?"***":"");
		if(at>=len)at=len-1;
		o=*end?end+1:end;
	}
}

static void mount_describe(unit*u,void*writer){
	ipcbus_writer*w=writer;
	mnt*m=MNT(u);
	// as long as the options may be, too much for init's stack
	char*shown=malloc(OPTIONS_MAX);
	// what is mounted: "source" is every unit's, the file it came from, and a key is there once
	ipcbus_write_key(w,"what");
	ipcbus_write_string(w,m->source);
	ipcbus_write_key(w,"target");
	ipcbus_write_string(w,m->target);
	ipcbus_write_key(w,"fstype");
	ipcbus_write_string(w,m->fstype?:"");
	ipcbus_write_key(w,"options");
	if(shown)shown_options(m->options,shown,OPTIONS_MAX);
	ipcbus_write_string(w,shown?:"");
	free(shown);
}

const unit_ops mount_ops={
	.parse=mount_parse,
	.start=mount_start,
	.stop=mount_stop,
	.describe=mount_describe,
	.free=mount_free,
};
