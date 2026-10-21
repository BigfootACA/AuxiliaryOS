/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Owners, permissions and access control lists of files
 *
 * The rule is <kernel/task/perm.h>'s, the one IPCBUS objects have too; a
 * driver that keeps owners and lists reports and changes them through
 * fs_get_perm and fs_set_perm, and every other file is root's, with the
 * mode its handle has. Checks ask the driver each time rather than trust
 * a handle's copy, since a handle such as a working directory outlives
 * any chmod made through another one.
 */

#include"fs.h"
#include<kernel/fs/metadata.h>
#include<kernel/task/task-api.h>
#include<kernel/task/perm.h>

int file_get_perm(file*fo,file_perm*perm){
	fs_driver*drv;
	if(unlikely(!fo||!perm))RET(EINVAL);
	memzero(perm,sizeof(*perm));
	if((drv=file_driver(fo))&&drv->fs_get_perm)return drv->fs_get_perm(fo,perm);
	perm->mode=fo->mode&07777;
	return 0;
}

void file_perm_fini(file_perm*perm){
	if(!perm)return;
	perm_acl_put(perm->acl);
	perm->acl=NULL;
}

int file_permission_cred(file*fo,const perm_cred*cred,uint32_t want){
	file_perm perm;
	int r;
	if(unlikely(!fo||!cred))RET(EINVAL);
	// a folder is searched, never run
	if(fo->type==FILE_FOLDER)want&=~PERM_RUN;
	// root needs nothing looked up, unless it would run what nobody may
	if(!cred->uid&&!(want&PERM_RUN))return 0;
	if((r=file_get_perm(fo,&perm)))return r;
	r=perm_check(cred,perm.uid,perm.gid,perm.mode,perm.acl,want);
	file_perm_fini(&perm);
	return r;
}

int file_permission(file*fo,uint32_t want){
	task*t=task_current();
	perm_cred cred;
	if(unlikely(!fo))RET(EINVAL);
	if(fo->type==FILE_FOLDER)want&=~PERM_RUN;
	// every lookup asks, so root is let through before its ids are copied
	if((!t||!t->euid)&&!(want&PERM_RUN))return 0;
	perm_cred_current(&cred);
	return file_permission_cred(fo,&cred,want);
}

// a driver that can change owners or lists, on a filesystem that may be written
static int writable(file*fo,fs_driver**drv){
	if(unlikely(!fo))RET(EINVAL);
	if(unlikely(!(*drv=file_driver(fo))))RET(EBADF);
	if(unlikely(fo->fs->mount_flags&MS_RDONLY))RET(EROFS);
	return 0;
}

int file_chmod(file*fo,mode_t mode){
	perm_cred cred;
	file_perm cur,perm={0};
	fs_driver*drv;
	int r;
	if(unlikely(mode&~07777))RET(EINVAL);
	if((r=writable(fo,&drv)))return r;
	perm_cred_current(&cred);
	if((r=file_get_perm(fo,&cur)))return r;
	if(!perm_is_owner(&cred,cur.uid))r=EPERM;
	else{
		// nobody but root makes a file set-group-id for a group it is not in
		if(cred.uid&&fo->type!=FILE_FOLDER&&(mode&S_ISGID)&&!perm_cred_in_group(&cred,cur.gid))mode&=~S_ISGID;
		perm.mode=mode;
		if(drv->fs_set_perm)r=drv->fs_set_perm(fo,FILE_PERM_MODE,&perm);
		else{
			file_metadata metadata={.fields=FILE_METADATA_MODE,.mode=mode};
			r=file_set_metadata(fo,&metadata);
		}
		if(!r)fo->mode=mode;
	}
	file_perm_fini(&cur);
	return r;
}

int file_chown(file*fo,uid_t uid,gid_t gid){
	perm_cred cred;
	file_perm cur,perm={0};
	fs_driver*drv;
	int r;
	if((r=writable(fo,&drv)))return r;
	perm_cred_current(&cred);
	if((r=file_get_perm(fo,&cur)))return r;
	if(uid==(uid_t)-1)uid=cur.uid;
	if(gid==(gid_t)-1)gid=cur.gid;
	// root gives files to anyone, an owner only to a group it is in
	if(cred.uid&&(uid!=cur.uid||cred.uid!=cur.uid||(gid!=cur.gid&&!perm_cred_in_group(&cred,gid))))r=EPERM;
	else if(uid==cur.uid&&gid==cur.gid&&!drv->fs_set_perm)r=0;
	else if(!drv->fs_set_perm)r=EPERM;
	else{
		perm.uid=uid;
		perm.gid=gid;
		perm.mode=cur.mode;
		// a program given away no longer runs as its old owner
		if(fo->type!=FILE_FOLDER){
			perm.mode&=~(mode_t)S_ISUID;
			if(perm.mode&S_IXGRP)perm.mode&=~(mode_t)S_ISGID;
		}
		r=drv->fs_set_perm(fo,FILE_PERM_OWNER|FILE_PERM_GROUP|FILE_PERM_MODE,&perm);
		if(!r)fo->mode=perm.mode;
	}
	file_perm_fini(&cur);
	return r;
}

// a list's extended attribute form into buf, cap bytes, its length in *len
static int acl_out(const perm_acl*acl,const uint32_t*mode,void*buf,size_t cap,size_t*len){
	*len=perm_acl_size(acl);
	if(!cap)return 0;
	if(unlikely(!buf))RET(EINVAL);
	if(*len>cap)return ERANGE;
	perm_acl_write(acl,mode,buf);
	return 0;
}

int file_get_acl(file*fo,int type,void*buf,size_t cap,size_t*len){
	fs_driver*drv;
	file_perm perm;
	perm_acl*acl=NULL;
	uint32_t mode;
	int r;
	if(unlikely(!fo||!len))RET(EINVAL);
	*len=0;
	if(type==ACL_TYPE_ACCESS){
		if((r=file_get_perm(fo,&perm)))return r;
		mode=perm.mode;
		r=perm.acl?acl_out(perm.acl,&mode,buf,cap,len):ENODATA;
		file_perm_fini(&perm);
		return r;
	}
	if(unlikely(type!=ACL_TYPE_DEFAULT))RET(EINVAL);
	if(fo->type!=FILE_FOLDER||!(drv=file_driver(fo))||!drv->fs_get_default_acl)return ENODATA;
	if((r=drv->fs_get_default_acl(fo,&acl)))return r;
	r=acl?acl_out(acl,NULL,buf,cap,len):ENODATA;
	perm_acl_put(acl);
	return r;
}

int file_set_acl(file*fo,int type,const void*data,size_t len){
	file_perm cur,perm={0};
	perm_acl*acl=NULL;
	perm_cred cred;
	fs_driver*drv;
	int r;
	if((r=writable(fo,&drv)))return r;
	if(unlikely(type!=ACL_TYPE_ACCESS&&type!=ACL_TYPE_DEFAULT))RET(EINVAL);
	if(len&&(r=perm_acl_parse(data,len,&acl)))return r;
	perm_cred_current(&cred);
	if((r=file_get_perm(fo,&cur))){
		perm_acl_put(acl);
		return r;
	}
	if(!perm_is_owner(&cred,cur.uid))r=EPERM;
	else if(type==ACL_TYPE_DEFAULT){
		// only a folder has one, and removing what is not there is no error
		if(fo->type!=FILE_FOLDER)r=acl?EACCES:0;
		else if(!drv->fs_set_default_acl)r=ENOTSUP;
		else r=drv->fs_set_default_acl(fo,acl);
	}else if(!drv->fs_set_perm)r=ENOTSUP;
	else{
		unsigned what=FILE_PERM_ACL;
		// a list says what the permission bits are; its base entries alone are only that
		if(acl){
			perm.mode=(cur.mode&~(mode_t)PERM_MODE_BITS)|perm_acl_mode(acl);
			what|=FILE_PERM_MODE;
			if(!perm_acl_minimal(acl))perm.acl=acl;
		}
		if(!(r=drv->fs_set_perm(fo,what,&perm))&&(what&FILE_PERM_MODE))fo->mode=perm.mode;
	}
	file_perm_fini(&cur);
	perm_acl_put(acl);
	return r;
}

int file_create_begin(file*parent,file_flag flag,mode_t mode,bool folder,file_create_perm*fn){
	perm_acl*dflt=NULL;
	perm_cred cred;
	file_perm dir;
	fs_driver*drv;
	task*t;
	int r;
	memzero(fn,sizeof(*fn));
	mode&=07777;
	if((r=file_permission(parent,PERM_WRITE|PERM_EXEC)))return r;
	perm_cred_current(&cred);
	if((r=file_get_perm(parent,&dir)))return r;
	fn->perm.uid=cred.uid;
	// a set-group-id folder gives its group to what is made in it, and the bit to folders
	if(dir.mode&S_ISGID){
		fn->perm.gid=dir.gid;
		if(folder)mode|=S_ISGID;
	}else fn->perm.gid=cred.gid;
	file_perm_fini(&dir);
	if(!folder&&(mode&S_ISGID)&&cred.uid&&!perm_cred_in_group(&cred,fn->perm.gid))mode&=~(mode_t)S_ISGID;
	if((drv=file_driver(parent))&&drv->fs_get_default_acl&&(r=drv->fs_get_default_acl(parent,&dflt)))return r;
	if(dflt){
		// the folder's default list decides instead of the umask
		uint32_t bits=mode&PERM_MODE_BITS;
		r=perm_acl_inherit(dflt,&bits,&fn->perm.acl);
		mode=(mode&~(mode_t)PERM_MODE_BITS)|bits;
		// and a folder takes it as its own default
		if(!r&&folder)fn->dflt=perm_acl_get(dflt);
		perm_acl_put(dflt);
		if(r)return r;
	}else if(has_bit(flag,FILE_UMASK)&&(t=task_current()))mode&=~(t->umask&PERM_MODE_BITS);
	fn->perm.mode=mode;
	return 0;
}

void file_create_end(file*fo,file_create_perm*fn){
	fs_driver*drv;
	unsigned what=0;
	if(fo&&(drv=file_driver(fo))){
		// a file is made root's, so only another owner has to be set
		if(fn->perm.uid)what|=FILE_PERM_OWNER;
		if(fn->perm.gid)what|=FILE_PERM_GROUP;
		if(fn->perm.acl)what|=FILE_PERM_ACL|FILE_PERM_MODE;
		// where the format keeps owners and lists, else it has none to set
		if(what&&drv->fs_set_perm)(void)drv->fs_set_perm(fo,what,&fn->perm);
		if(fn->dflt&&drv->fs_set_default_acl)(void)drv->fs_set_default_acl(fo,fn->dflt);
	}
	perm_acl_put(fn->perm.acl);
	perm_acl_put(fn->dflt);
	memzero(fn,sizeof(*fn));
}

int file_may_delete(file*dir,file*fo){
	file_perm d,f;
	perm_cred cred;
	int r;
	if(!dir)return 0;
	if((r=file_permission(dir,PERM_WRITE|PERM_EXEC)))return r;
	perm_cred_current(&cred);
	if(!cred.uid)return 0;
	if((r=file_get_perm(dir,&d)))return r;
	// in a sticky folder, only the name's owner or the folder's may take it away
	if((d.mode&S_ISVTX)&&!(r=file_get_perm(fo,&f))){
		if(cred.uid!=f.uid&&cred.uid!=d.uid)r=EPERM;
		file_perm_fini(&f);
	}
	file_perm_fini(&d);
	return r;
}
