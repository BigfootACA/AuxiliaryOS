/* SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * The rules a mount follows: what a removable volume may be mounted with,
 * where it may be mounted, and what a caller may ask for.
 */

#include"storaged-private.h"
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mount.h>
#include<unistd.h>

/*
 * The filesystems the service knows: the FAT family, which is what the
 * formatter writes and what the media it handles holds. A caller may not
 * name anything else: tmpfs, 9p and fuse are mount helpers, not
 * filesystems of a volume.
 */
static const char*const storaged_fat_filesystems[]={"vfat","fat","msdos"};

/*
 * The filesystem's own options that may be passed on. Everything else a
 * caller names is refused: an option nobody reads may still mean
 * something to the driver, and the driver runs with the rights of the
 * service.
 */
static const char*const storaged_filesystem_options[]={
	"utf8","utf8=1",
	"shortname","shortname=win","shortname=unix","shortname=dos"
};

/*
 * Media that can be taken away is not trusted to keep its own permissions.
 * A setuid file on it stays a plain file, a device file stays a plain
 * file, and nothing on it is run at all, so nothing that arrives with the
 * media can speak for the system.
 */
unsigned long storaged_mount_flags(void){
	return (unsigned long)(MS_NOSUID|MS_NODEV|MS_NOEXEC);
}

bool storaged_filesystem_allowed(const char*type){
	if(!type||!type[0])return false;
	for(size_t index=0;index<sizeof(storaged_fat_filesystems)/sizeof(*storaged_fat_filesystems);index++)
		if(!strcmp(type,storaged_fat_filesystems[index]))return true;
	return false;
}

bool storaged_format_filesystem_allowed(const char*type){
	/* The formatter writes FAT, and the kernel names it in three ways. */
	return storaged_filesystem_allowed(type);
}

bool storaged_filesystem_same(const char*one,const char*other){
	if(!one||!other)return false;
	if(!strcmp(one,other))return true;
	/* vfat, fat and msdos are one filesystem with three names. */
	return storaged_filesystem_allowed(one)&&storaged_filesystem_allowed(other);
}

static int policy_append(char*data,size_t size,size_t*used,const char*option){
	size_t length=strlen(option);
	if(!length)return 0;
	if(*used&&size-*used<2U){errno=ENAMETOOLONG;return -1;}
	if(!*used&&size<length+1U){errno=ENAMETOOLONG;return -1;}
	if(*used)data[(*used)++]=',';
	if(size-*used<length+1U){errno=ENAMETOOLONG;return -1;}
	memcpy(data+*used,option,length+1U);
	*used+=length;
	return 0;
}

/* An option the filesystem itself may be given. */
static bool policy_filesystem_option(const char*option){
	for(size_t index=0;
	    index<sizeof(storaged_filesystem_options)/sizeof(*storaged_filesystem_options);
	    index++){
		if(!strcmp(option,storaged_filesystem_options[index]))return true;
	}
	return false;
}

/*
 * The owner of the files on the media: the account that asked for the
 * mount. The caller does not name it and cannot: the media is mounted
 * for the one who asked, so that what is on it is theirs.
 */
int storaged_owner_options(uid_t uid,gid_t gid,char*data,size_t size){
	char text[64];
	size_t used;
	int length;
	if(!data||!size){errno=EINVAL;return -1;}
	length=snprintf(text,sizeof(text),"uid=%u,gid=%u",(unsigned)uid,(unsigned)gid);
	if(length<0||(size_t)length>=sizeof(text)){errno=ENAMETOOLONG;return -1;}
	used=strlen(data);
	if(used>=size){errno=ENAMETOOLONG;return -1;}
	return policy_append(data,size,&used,text);
}

/*
 * The bits the media's own permissions are narrowed by: the files on
 * the media belong to the one the mount was made for, and not to
 * everybody. The caller does not name the masks, and may not.
 */
int storaged_mode_options(char*data,size_t size){
	size_t used;
	if(!data||!size){errno=EINVAL;return -1;}
	used=strlen(data);
	if(used>=size){errno=ENAMETOOLONG;return -1;}
	return policy_append(data,size,&used,"fmask=0077,dmask=0077");
}

int storaged_parse_mount_options(
	unsigned long*flags,char*data,size_t size,const char*text,bool*asked_write
){
	char*copy,*save=NULL;
	size_t used=0;
	bool explicit_rw=false;
	if(!flags||!data||!size||!asked_write){errno=EINVAL;return -1;}
	*asked_write=false;
	*flags=0;
	data[0]=0;
	if(!text||!text[0])goto done;
	if(!(copy=strdup(text)))return -1;
	for(char*option=strtok_r(copy,",",&save);option;
	    option=strtok_r(NULL,",",&save)){
		if(!strcmp(option,"defaults"))continue;
		if(!strcmp(option,"rw")){
			*flags&=~(unsigned long)MS_RDONLY;
			explicit_rw=true;
			continue;
		}
		if(!strcmp(option,"ro")){
			*flags|=MS_RDONLY;
			explicit_rw=false;
		}
		else if(!strcmp(option,"nosuid"))*flags|=MS_NOSUID;
		else if(!strcmp(option,"nodev"))*flags|=MS_NODEV;
		else if(!strcmp(option,"noexec"))*flags|=MS_NOEXEC;
		else if(!strcmp(option,"sync"))*flags|=MS_SYNCHRONOUS;
		else if(!strcmp(option,"async"))*flags&=~(unsigned long)MS_SYNCHRONOUS;
		else if(!strcmp(option,"noatime"))*flags|=MS_NOATIME;
		else if(!strcmp(option,"atime"))*flags&=~(unsigned long)MS_NOATIME;
		else if(!strcmp(option,"nodiratime"))*flags|=MS_NODIRATIME;
		else if(!strcmp(option,"diratime"))*flags&=~(unsigned long)MS_NODIRATIME;
		else if(!strcmp(option,"relatime"))*flags|=MS_RELATIME;
		else if(!strcmp(option,"norelatime"))*flags&=~(unsigned long)MS_RELATIME;
		else if(!strcmp(option,"strictatime"))*flags|=MS_STRICTATIME;
		else if(!strcmp(option,"nostrictatime"))*flags&=~(unsigned long)MS_STRICTATIME;
		else if(!strcmp(option,"lazytime"))*flags|=MS_LAZYTIME;
		else if(!strcmp(option,"nolazytime"))*flags&=~(unsigned long)MS_LAZYTIME;
		else if(!strcmp(option,"nosymfollow"))*flags|=MS_NOSYMFOLLOW;
		else if(!strcmp(option,"symfollow"))*flags&=~(unsigned long)MS_NOSYMFOLLOW;
		/*
		 * A caller may not ask for what the policy holds: media that
		 * runs, media that carries a setuid bit and media that brings
		 * device files along are all refused, not quietly ignored.
		 */
		else if(!strcmp(option,"suid")||!strcmp(option,"dev")||
			!strcmp(option,"exec")){
			free(copy);
			errno=EINVAL;
			return -1;
		}
		/*
		 * The owner of the files on the media is the service's to
		 * decide, not the caller's to name.
		 */
		else if(
			!strncmp(option,"uid=",4U)||!strncmp(option,"gid=",4U)||
			!strncmp(option,"fmask=",6U)||!strncmp(option,"dmask=",6U)
		){
			free(copy);
			errno=EINVAL;
			return -1;
		}
		/*
		 * A security context is something the policy engine would set,
		 * and it is not built yet, so a request that carries one is
		 * refused rather than quietly mounted without it.
		 */
		else if(!strncmp(option,"context=",8U)){
			free(copy);
			errno=ENOTSUP;
			return -1;
		}else if(policy_filesystem_option(option)){
			if(policy_append(data,size,&used,option)<0){
				int saved=errno;
				free(copy);
				errno=saved;
				return -1;
			}
		}else{
			/* An option nobody knows is not one to pass on. */
			free(copy);
			errno=EINVAL;
			return -1;
		}
	}
	if(explicit_rw&&policy_append(data,size,&used,"rw")<0){
		int saved=errno;
		free(copy);
		errno=saved;
		return -1;
	}
	free(copy);
done:
	/* Untrusted media keeps what it needs, whatever was asked for. */
	*flags|=storaged_mount_flags();
	*asked_write=explicit_rw;
	return 0;
}

int storaged_parse_options(
	unsigned long*flags,char*data,size_t size,const char*text
){
	bool asked_write;
	return storaged_parse_mount_options(flags,data,size,text,&asked_write);
}

int storaged_label_name(const char*label,char*out,size_t size){
	size_t used=0;
	if(!out||!size){errno=EINVAL;return -1;}
	out[0]=0;
	if(!label||!label[0])return 0;
	for(const char*at=label;*at;at++){
		unsigned char c=(unsigned char)*at;
		char safe;
		/*
		 * A label is written by whoever made the media, and it holds a
		 * space as often as anything else. A slash, a backslash and a
		 * colon are turned away, so that a name can never leave the
		 * media root.
		 */
		if(c=='/'||c=='\\'||c==':')safe='_';
		else if(isalnum(c)||c=='.'||c=='_'||c=='-'||c==' ')safe=(char)c;
		else safe='_';
		if(used+1U>=size){errno=ENAMETOOLONG;return -1;}
		out[used++]=safe;
	}
	out[used]=0;
	/* A name of dots would name the media root or its parent. */
	if(!strcmp(out,".")||!strcmp(out,"..")){
		out[0]=0;
		return 0;
	}
	return 0;
}

int storaged_mount_point(const storaged_volume*volume,char*out,size_t size){
	char name[STORAGED_LABEL_MAX];
	int used;
	if(!volume||!out||!size){errno=EINVAL;return -1;}
	if(storaged_label_name(volume->label,name,sizeof(name))<0)return -1;
	if(!name[0]){
		if(storaged_label_name(volume->name,name,sizeof(name))<0)return -1;
	}
	if(!name[0]){errno=ENOENT;return -1;}
	used=snprintf(out,size,"%s/%s",STORAGED_MEDIA_ROOT,name);
	if(used<0||(size_t)used>=size){errno=ENAMETOOLONG;return -1;}
	return 0;
}

bool storaged_target_valid(const char*target){
	size_t root_length=strlen(STORAGED_MEDIA_ROOT);
	const char*component;
	if(!target||target[0]!='/')return false;
	/* The media root itself is not a place to mount a volume on. */
	if(strlen(target)<=root_length)return false;
	if(strncmp(target,STORAGED_MEDIA_ROOT,root_length))return false;
	if(target[root_length]!='/')return false;
	/* What follows the root is a path of names, and each one is a name. */
	for(component=target+root_length+1;;){
		const char*end;
		size_t length;
		end=strchr(component,'/');
		length=end?(size_t)(end-component):strlen(component);
		/* An empty name is the same place twice, or the root again. */
		if(!length)return false;
		if(length==1U&&component[0]=='.')return false;
		if(length==2U&&component[0]=='.'&&component[1]=='.')return false;
		if(!end)return true;
		/* A trailing or doubled slash names nothing at all. */
		if(!end[1]||end[1]=='/')return false;
		component=end+1;
	}
}

/*
 * Formatting destroys what is on the device, so only root may ask for it.
 * Everyone else may mount and unmount: the media is readable anyway, and
 * what the policy adds is the flags untrusted media needs.
 */
bool storaged_format_allowed(uid_t caller){
	return caller==0;
}

/*
 * The mount point, and the directories above it that are not there yet.
 * Every step is made under the directory the service holds, and no step
 * follows a symbolic link: a link under the media root cannot take the
 * mount out of it.
 */
int storaged_make_target(const char*root,const char*target){
	char path[STORAGED_PATH_MAX];
	char*component,*slash;
	size_t length,root_length;
	int dir=-1;
	if(!root||!target){errno=EINVAL;return -1;}
	root_length=strlen(root);
	if(!root_length||root[root_length-1]=='/'){errno=EINVAL;return -1;}
	length=strlen(target);
	if(length>=sizeof(path)){errno=ENAMETOOLONG;return -1;}
	memcpy(path,target,length+1U);
	if(strncmp(path,root,root_length)||path[root_length]!='/'){
		errno=EPERM;
		return -1;
	}
	/* The media root itself: it is a directory, and not a link. */
	if((dir=open(root,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0)return -1;
	component=path+root_length+1U;
	for(;;){
		int next;
		slash=strchr(component,'/');
		if(slash)*slash=0;
		if(!component[0]||!strcmp(component,".")||!strcmp(component,"..")){
			errno=EPERM;
			goto fail;
		}
		if(mkdirat(dir,component,0755)<0&&errno!=EEXIST)goto fail;
		/* A link is not a directory: it is refused, not followed. */
		next=openat(dir,component,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
		if(next<0)goto fail;
		close(dir);
		dir=next;
		if(!slash)break;
		*slash='/';
		component=slash+1;
	}
	close(dir);
	return 0;
fail:
	{
		int saved=errno;
		close(dir);
		errno=saved;
	}
	return -1;
}
