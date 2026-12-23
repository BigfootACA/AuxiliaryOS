/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"procfs-private.h"
#include<kernel/mm/vma.h>

static size_t pci_config_size(const pci_dev*dev){
	return dev&&dev->cfg_size==PCI_CFG_SPACE_EXP_SIZE?PCI_CFG_SPACE_EXP_SIZE:PCI_CFG_SPACE_SIZE;
}

int proc_check_pos(file*fo,off_t pos){
	proc_node*n;
	pci_dev*dev;
	if(unlikely(!fo||pos<0||(n=fo->userdata)==NULL))RET(EINVAL);
	if(n->kind==PROC_PCI_CONFIG){
		if(unlikely(!(dev=find_pci_device(n->domain,n->bus,n->devfn))))RET(ENODEV);
		if(unlikely((uint64_t)pos>pci_config_size(dev)))RET(EINVAL);
	}
	return 0;
}

int proc_get_size(file*fo,size_t*size){
	proc_node*n;
	pci_dev*dev;
	char target[32];
	size_t used=0;
	int r;
	if(unlikely(!fo||!size||(n=fo->userdata)==NULL))RET(EINVAL);
	CHKRET(proc_check_dumpable(n));
	if(n->kind==PROC_PCI_CONFIG){
		if(unlikely(!(dev=find_pci_device(n->domain,n->bus,n->devfn))))RET(ENODEV);
		*size=pci_config_size(dev);
		return 0;
	}
	if(kind_type(n->kind)==FILE_FOLDER)RET(EISDIR);
	/* Offsets are user virtual addresses; there is no meaningful size. */
	if(n->kind==PROC_PID_MEM){
		*size=0;
		return 0;
	}
	if(kind_type(n->kind)==FILE_SYMLINK){
		CHKRET(proc_readlink(fo,target,sizeof(target),&used));
		*size=used;
		return 0;
	}
	if(n->kind==PROC_PID_MAPS||n->kind==PROC_PID_NUMA_MAPS||
		n->kind==PROC_PID_ENVIRON){
		mm_struct*mm=NULL;
		int mm_result=proc_mm_get_current(n,TASK_PTRACE_FSCREDS,&mm);
		if(mm_result==ESRCH||mm_result==ESTALE){
			*size=0;
			return 0;
		}
		if(mm_result)return mm_result;
		mm_unref(mm);
	}
	CHKRET(mutex_lock(&n->text_lock));
	r=ensure_text_locked(n,false);
	if(r==0)*size=n->text_len;
	mutex_unlock(&n->text_lock);
	return r;
}

int proc_statfs(filesystem*fs,struct statfs*st){
	(void)fs;
	if(unlikely(!st))RET(EINVAL);
	st->f_type=PROC_SUPER_MAGIC;
	st->f_bsize=PAGE_SIZE;
	st->f_frsize=PAGE_SIZE;
	st->f_namelen=FILE_NAME_MAX-1;
	return 0;
}
