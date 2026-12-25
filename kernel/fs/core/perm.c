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
#include<kernel/fs/perm.h>
#include<kernel/ns/file-cap.h>
#include<kernel/task/task-api.h>
#include<kernel/task/perm.h>
#include<kernel/ns/capable.h>

int file_get_perm(file*fo,file_perm*perm){
	fs_driver*drv;
	if(unlikely(!fo||!perm))RET(EINVAL);
	memzero(perm,sizeof(*perm));
	if((drv=file_driver(fo))&&drv->fs_get_perm){
		int r=drv->fs_get_perm(fo,perm);
		if(!r&&fo->url_view)perm->mode&=~(mode_t)(S_ISUID|S_ISGID);
		perm->owned=!r;
		return r;
	}
	perm->mode=fo->mode&07777;
	if(fo->owner_valid){
		perm->uid=fo->owner_uid;
		perm->gid=fo->owner_gid;
		perm->owned=true;
	}
	if(fo->url_view)perm->mode&=~(mode_t)(S_ISUID|S_ISGID);
	return 0;
}

void file_perm_fini(file_perm*perm){
	if(!perm)return;
	perm_acl_put(perm->acl);
	perm->acl=NULL;
}

int file_noatime_permission(file*fo){
	file_perm perm;
	task*t=task_current();
	bool allowed;
	int r;
	if(!t)return EPERM;
	r=file_get_perm(fo,&perm);
	if(r)return r;
	allowed=t->euid==perm.uid||ns_capable(NULL,NS_CAP_FOWNER);
	file_perm_fini(&perm);
	return allowed?0:EPERM;
}

int file_permission_cred(file*fo,const perm_cred*cred,uint32_t want){
	file_perm perm;
	fs_driver*drv;
	int r;
	if(unlikely(!fo||!cred))RET(EINVAL);
	if((r=security_inode_ensure(fo)))return r;
	if((r=security_inode_permission(fo,cred,want)))return r;
	// a folder is searched, never run
	if(fo->type==FILE_FOLDER)want=(want&~PERM_RUN)|PERM_DIRECTORY;
	else if(want&PERM_EXEC)want|=PERM_RUN;
	if((drv=file_driver(fo))&&drv->fs_permission)return drv->fs_permission(fo,cred,want);
	want&=~(PERM_ACCESS|PERM_CHDIR);
	if(!want)return 0;
	if((r=file_get_perm(fo,&perm)))return r;
	r=perm_check(cred,perm.uid,perm.gid,perm.mode,perm.acl,want);
	file_perm_fini(&perm);
	return r;
}

int file_permission(file*fo,uint32_t want){
	task*t=task_current();
	fs_driver*drv;
	perm_cred cred;
	if(unlikely(!fo))RET(EINVAL);
	if(security_hook_active(inode_permission)){
		perm_cred_current(&cred);
		return file_permission_cred(fo,&cred,want);
	}
	if(fo->type==FILE_FOLDER)want&=~PERM_RUN;
	if((drv=file_driver(fo))&&drv->fs_permission){
		perm_cred_current(&cred);
		return drv->fs_permission(fo,&cred,want);
	}
	// every lookup asks, so root is let through before its ids are copied
	if((!t||(!t->euid&&!t->perm_override))&&!(want&PERM_RUN))return 0;
	perm_cred_current(&cred);
	return file_permission_cred(fo,&cred,want);
}

/*
 * Who owns a file, and what its mode is, are looked at and then changed:
 * one change at a time, so a chmod checked against an owner a chown is
 * changing does not land after it, as a set-user-id file of the new owner.
 */
int file_remove_caps_locked(file*fo){
	fs_driver*drv=file_driver(fo);
	size_t size;
	int r;
	if(!drv||!drv->fs_getxattr)return 0;
	r=drv->fs_getxattr(fo,FILE_CAP_XATTR,NULL,0,&size);
	if(r==ENODATA||r==EOPNOTSUPP)return 0;
	if(r)return r;
	if(!drv->fs_removexattr)return EOPNOTSUPP;
	r=drv->fs_removexattr(fo,FILE_CAP_XATTR);
	if(r&&r!=ENODATA)filesystem_write_failed(fo->fs,r);
	return r==ENODATA?0:r;
}

static mode_t drop_sgid(const perm_cred*cred,gid_t gid,mode_t mode){
	if(!(mode&S_ISGID))return 0;
	if(mode&S_IXGRP)return S_ISGID;
	return !perm_cred_in_group(cred,gid)&&!perm_capable(cred,NS_CAP_FSETID)?S_ISGID:0;
}

static int file_set_mode_locked(file*fo,fs_driver*drv,mode_t mode){
	file_perm perm={.mode=mode};
	file_metadata metadata={.fields=FILE_METADATA_MODE,.mode=mode};
	int r;
	if(drv->fs_set_perm)r=drv->fs_set_perm(fo,FILE_PERM_MODE,&perm);
	else if(drv->fs_set_metadata){
		r=drv->fs_check_metadata?drv->fs_check_metadata(fo,&metadata):0;
		if(!r)r=drv->fs_set_metadata(fo,&metadata);
	}else return 0;
	if(r)filesystem_write_failed(fo->fs,r);
	if(!r)fo->mode=mode;
	return r;
}

static int file_drop_mode_locked(
	file*fo,fs_driver*drv,mode_t mode,gid_t gid,const perm_cred*cred
){
	mode_t drop=(mode&S_ISUID)|drop_sgid(cred,gid,mode);
	return drop?file_set_mode_locked(fo,drv,mode&~drop):0;
}

int file_drop_privs_locked(file*fo){
	task*t=task_current();
	perm_cred cred;
	fs_driver*drv;
	file_perm cur={0};
	file_metadata metadata={0};
	mode_t mode;
	int r;
	if((r=file_remove_caps_locked(fo)))return r;
	/* Every write asks this; a writer without CAP_FSETID is not denied anything, its set-id bits just drop. */
	if(!t||task_capable_noaudit(t,NS_CAP_FSETID)||fo->type!=FILE_NORMAL||
		!(drv=file_driver(fo)))return 0;
	perm_cred_current(&cred);
	if(drv->fs_get_perm){
		if((r=file_get_perm(fo,&cur)))return r;
		mode=cur.mode;
		r=file_drop_mode_locked(fo,drv,mode,cur.gid,&cred);
		file_perm_fini(&cur);
		return r;
	}
	if(!drv->fs_get_metadata)return 0;
	if((r=drv->fs_get_metadata(fo,&metadata)))return r;
	return file_drop_mode_locked(fo,drv,metadata.mode,0,&cred);
}

// a driver that can change owners or lists, on a filesystem that may be written
static int writable(file*fo,fs_driver**drv){
	if(unlikely(!fo))RET(EINVAL);
	if(fo->url_view)RET(EROFS);
	if(unlikely(!(*drv=file_driver(fo))))RET(EBADF);
	if(unlikely(file_mount_flags(fo)&MS_RDONLY))RET(EROFS);
	return 0;
}

static void mutation_cred(file*fo,fs_driver*drv,perm_cred*cred){
	if(drv&&drv->perm_uses_open_cred)file_get_open_cred(fo,cred);
	else perm_cred_current(cred);
}

int file_chmod(file*fo,mode_t mode){
	perm_cred cred;
	file_perm cur,perm={0};
	fs_driver*drv;
	file_perm_change*change=NULL;
	bool mount_write=false;
	bool cur_valid=false;
	int r;
	if(unlikely(mode&~07777))RET(EINVAL);
	if((r=security_inode_setattr(fo,FILE_PERM_MODE)))return r;
	if((r=writable(fo,&drv)))return r;
	if((r=file_mount_writer_get(fo)))return r;
	mount_write=true;
#ifdef CONFIG_FULL_SELFTEST
	filesystem_test_mutation_hook(fo);
#endif
	mutation_cred(fo,drv,&cred);
	if(!(change=file_perm_change_begin(fo))){
		r=ENOMEM;
		goto out;
	}
	if((r=file_get_perm(fo,&cur))){
		goto out;
	}
	cur_valid=true;
	if(!perm_is_owner(&cred,cur.uid))r=EPERM;
	else{
		if((mode&S_ISGID)&&!perm_cred_in_group(&cred,cur.gid)&&!perm_capable(&cred,NS_CAP_FSETID))mode&=~S_ISGID;
		perm.mode=mode;
		if(drv->fs_set_perm)r=drv->fs_set_perm(fo,FILE_PERM_MODE,&perm);
		else{
			file_metadata metadata={.fields=FILE_METADATA_MODE,.mode=mode};
			r=file_set_metadata(fo,&metadata);
		}
		if(r)filesystem_write_failed(fo->fs,r);
		if(!r)fo->mode=mode;
	}
out:
	if(change)file_perm_change_end(change);
	if(cur_valid)file_perm_fini(&cur);
	if(mount_write)file_mount_writer_put(fo);
	return r;
}

int file_chown(file*fo,uid_t uid,gid_t gid){
	perm_cred cred;
	file_perm cur,perm={0};
	fs_driver*drv;
	file_perm_change*change=NULL;
	bool mount_write=false;
	bool cur_valid=false;
	int r;
	if((r=security_inode_setattr(fo,FILE_PERM_OWNER|FILE_PERM_GROUP)))return r;
	if((r=writable(fo,&drv)))return r;
	if((r=file_mount_writer_get(fo)))return r;
	mount_write=true;
#ifdef CONFIG_FULL_SELFTEST
	filesystem_test_mutation_hook(fo);
#endif
	mutation_cred(fo,drv,&cred);
	if(!(change=file_perm_change_begin(fo))){
		r=ENOMEM;
		goto out;
	}
	if((r=file_get_perm(fo,&cur))){
		goto out;
	}
	cur_valid=true;
	if(uid==(uid_t)-1)uid=cur.uid;
	if(gid==(gid_t)-1)gid=cur.gid;
	if(!perm_capable(&cred,NS_CAP_CHOWN)&&
		(uid!=cur.uid||cred.uid!=cur.uid||(gid!=cur.gid&&!perm_cred_in_group(&cred,gid))))r=EPERM;
	else if(uid==cur.uid&&gid==cur.gid&&!drv->fs_set_perm){
		if(fo->type==FILE_FOLDER)r=0;
		else if(!(r=file_remove_caps_locked(fo)))
			r=file_drop_mode_locked(fo,drv,cur.mode,cur.gid,&cred);
	}
	else if(!drv->fs_set_perm)r=EPERM;
	else{
		if(fo->type!=FILE_FOLDER&&(r=file_remove_caps_locked(fo)))goto out;
		perm.uid=uid;
		perm.gid=gid;
		perm.mode=cur.mode;
		// a program given away no longer runs as its old owner
		if(fo->type!=FILE_FOLDER)perm.mode&=~(S_ISUID|drop_sgid(&cred,cur.gid,cur.mode));
		r=drv->fs_set_perm(fo,FILE_PERM_OWNER|FILE_PERM_GROUP|FILE_PERM_MODE,&perm);
		if(r)filesystem_write_failed(fo->fs,r);
		if(!r)fo->mode=perm.mode;
	}
out:
	if(change)file_perm_change_end(change);
	if(cur_valid)file_perm_fini(&cur);
	if(mount_write)file_mount_writer_put(fo);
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
	if((r=security_inode_get_acl(fo,type)))return r;
	*len=0;
	if(unlikely(type!=ACL_TYPE_ACCESS&&type!=ACL_TYPE_DEFAULT))RET(EINVAL);
	if(!(drv=file_driver(fo))||!drv->supports_acl)return EOPNOTSUPP;
	if(type==ACL_TYPE_ACCESS){
		if((r=file_get_perm(fo,&perm)))return r;
		mode=perm.mode;
		r=perm.acl?acl_out(perm.acl,&mode,buf,cap,len):ENODATA;
		file_perm_fini(&perm);
		return r;
	}
	if(fo->type!=FILE_FOLDER||!drv->fs_get_default_acl)return ENODATA;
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
	file_perm_change*change=NULL;
	bool mount_write=false;
	bool cur_valid=false;
	int r;
	if(unlikely(type!=ACL_TYPE_ACCESS&&type!=ACL_TYPE_DEFAULT))return EINVAL;
	if((r=security_inode_set_acl(fo,type)))return r;
	if(!(drv=file_driver(fo))||!drv->supports_acl)return EOPNOTSUPP;
	if((r=writable(fo,&drv)))return r;
	if((r=file_mount_writer_get(fo)))return r;
	mount_write=true;
#ifdef CONFIG_FULL_SELFTEST
	filesystem_test_mutation_hook(fo);
#endif
	if(unlikely(type!=ACL_TYPE_ACCESS&&type!=ACL_TYPE_DEFAULT)){
		r=EINVAL;
		goto out;
	}
	if(len&&(r=perm_acl_parse(data,len,&acl)))goto out;
	mutation_cred(fo,drv,&cred);
	if(!(change=file_perm_change_begin(fo))){
		r=ENOMEM;
		goto out;
	}
	if((r=file_get_perm(fo,&cur))){
		goto out;
	}
	cur_valid=true;
	if(!perm_is_owner(&cred,cur.uid))r=EPERM;
	else if(type==ACL_TYPE_DEFAULT){
		// only a folder has one, and removing what is not there is no error
		if(fo->type!=FILE_FOLDER)r=acl?EACCES:0;
		else if(!drv->fs_set_default_acl)r=ENOTSUP;
		else{
			r=drv->fs_set_default_acl(fo,acl);
			if(r)filesystem_write_failed(fo->fs,r);
		}
	}else if(!drv->fs_set_perm)r=ENOTSUP;
	else{
		unsigned what=FILE_PERM_ACL;
		// a list says what the permission bits are; its base entries alone are only that
		if(acl){
			perm.mode=(cur.mode&~(mode_t)PERM_MODE_BITS)|perm_acl_mode(acl);
			what|=FILE_PERM_MODE;
			if(!perm_acl_minimal(acl))perm.acl=acl;
		}
		r=drv->fs_set_perm(fo,what,&perm);
		if(r)filesystem_write_failed(fo->fs,r);
		else if(what&FILE_PERM_MODE)fo->mode=perm.mode;
	}
out:
	if(change)file_perm_change_end(change);
	if(cur_valid)file_perm_fini(&cur);
	perm_acl_put(acl);
	if(mount_write)file_mount_writer_put(fo);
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
	if(!folder&&(mode&S_ISGID)&&!perm_cred_in_group(&cred,fn->perm.gid)&&!perm_capable(&cred,NS_CAP_FSETID))
		mode&=~S_ISGID;
	if((drv=file_driver(parent))&&drv->fs_get_default_acl&&(r=drv->fs_get_default_acl(parent,&dflt)))return r;
	if(dflt){
		if(!drv->fs_set_perm||!drv->fs_set_default_acl){
			perm_acl_put(dflt);
			return EOPNOTSUPP;
		}
		// the folder's default list decides instead of the umask
		uint32_t bits=mode&PERM_MODE_BITS;
		r=perm_acl_inherit(dflt,&bits,&fn->perm.acl);
		mode=(mode&~(mode_t)PERM_MODE_BITS)|bits;
		// and a folder takes it as its own default
		if(!r&&folder)fn->dflt=perm_acl_get(dflt);
		perm_acl_put(dflt);
		if(r)return r;
	}else if(has_bit(flag,FILE_UMASK)&&(t=task_current()))mode&=~(task_get_umask(t)&PERM_MODE_BITS);
	/*
	 * A folder's set-group-id grants nothing; a file's waits for its owner
	 * where owners are kept. Where they are not, the bits stay as asked
	 * and grant nothing either, exec taking no ids from such a file.
	 */
	if(!folder&&drv&&drv->fs_set_perm){
		fn->setid=mode&(S_ISUID|S_ISGID);
		mode&=~(mode_t)(S_ISUID|S_ISGID);
	}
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
		// set together with the owner, never before it
		if(fn->setid){
			fn->perm.mode|=fn->setid;
			what|=FILE_PERM_MODE;
		}
		// where the format keeps owners and lists, else it has none to set
		if(what||fn->dflt){
			file_perm_change*change=file_perm_change_begin(fo);
			if(change){
				int r=0;
				if(what&&drv->fs_set_perm)r=drv->fs_set_perm(fo,what,&fn->perm);
				if(fn->dflt&&drv->fs_set_default_acl){
					int fr=drv->fs_set_default_acl(fo,fn->dflt);
					if(fr&&!r)r=fr;
				}
				if(r)filesystem_write_failed(fo->fs,r);
				file_perm_change_end(change);
			}
		}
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
	if((r=file_get_perm(dir,&d)))return r;
	// in a sticky folder, only the name's owner or the folder's may take it away
	if((d.mode&S_ISVTX)&&!(r=file_get_perm(fo,&f))){
		if(cred.uid!=f.uid&&cred.uid!=d.uid&&
			   !perm_capable(&cred,NS_CAP_FOWNER))r=EPERM;
		file_perm_fini(&f);
	}
	file_perm_fini(&d);
	return r;
}

int file_rename_target_check(file*folder,file*target){
	file_perm d,f;
	perm_cred cred;
	int r;
	if(!folder||!target)return EINVAL;
	perm_cred_current(&cred);
	if(perm_capable(&cred,NS_CAP_FOWNER))return 0;
	if((r=file_get_perm(folder,&d)))return r;
	if(d.mode&S_ISVTX){
		if((r=file_get_perm(target,&f)))goto out;
		if(cred.uid!=f.uid&&cred.uid!=d.uid)r=EPERM;
		file_perm_fini(&f);
	}
out:
	file_perm_fini(&d);
	return r;
}

int file_rename_target_check_cred(
	const perm_cred*cred,uid_t folder_uid,mode_t folder_mode,uid_t target_uid
){
	if(!cred)return EINVAL;
	if(perm_capable(cred,NS_CAP_FOWNER))return 0;
	if((folder_mode&S_ISVTX)&&cred->uid!=target_uid&&cred->uid!=folder_uid)
		return EPERM;
	return 0;
}
