#include "unix-private.h"
#include<kernel/security/security.h>
#include<kernel/ipc/ipcbus.h>

void unix_file_array_free(file **files, size_t count, uid_t owner)
{
	if (!files)
		return;
	for (size_t i = 0; i < count; i++)
		unix_rights_drop_owner(files[i], owner);
	free(files);
}

int unix_control_import(const socket_message*message,file***files_out,size_t*count_out){
	struct cmsghdr header;
	struct ucred credentials;
	uid_t owner = unix_current_credentials().uid;
	file**files=NULL;
	file*fo;
	size_t offset=0,next,payload,count=0;
	int fd,r=0;
	if(unlikely(!message||!files_out||!count_out))RET(EINVAL);
	*files_out=NULL;
	*count_out=0;
	if(!message->control_length)return 0;
	if(unlikely(message->control_length>message->control.length))RET(EINVAL);
	while(offset<message->control_length){
		if(unlikely(message->control_length-offset<sizeof(header))){
			r=EINVAL;
			goto fail;
		}
		if(unlikely(socket_buffer_read(&message->control,offset,&header,sizeof(header))!=0)){
			r=EFAULT;
			goto fail;
		}
		if(unlikely(header.cmsg_len<CMSG_LEN(0)||header.cmsg_len>message->control_length-offset)){
			r=EINVAL;
			goto fail;
		}
		payload=header.cmsg_len-CMSG_ALIGN(sizeof(header));
		if(header.cmsg_level!=SOL_SOCKET){
			r=EINVAL;
			goto fail;
		}
		switch(header.cmsg_type){
			case SCM_RIGHTS:
				if(unlikely(payload==0||payload%sizeof(fd))){
					r=EINVAL;
					goto fail;
				}
				if(unlikely(payload/sizeof(fd)>FD_MAX-count)){
					r=EMSGSIZE;
					goto fail;
				}
				if(!files){
					files=zalloc(FD_MAX*sizeof(*files));
					if(unlikely(!files)){
						r=ENOMEM;
						goto fail;
					}
				}
				for(size_t i=0;i<payload/sizeof(fd);i++){
					if(unlikely(socket_buffer_read(&message->control,offset+CMSG_ALIGN(sizeof(header))+i*sizeof(fd),&fd,sizeof(fd))!=0)){
						r=EFAULT;
						goto fail;
					}
					fo=fd_get_inflight(fd);
					if(unlikely(!fo)){
						r=errno?:EBADF;
						goto fail;
					}
					/* Epoll pins sockets outside the SCM_RIGHTS collector's graph. */
					if(ipcbus_file_is_bus(fo)||file_is_epoll(fo)){
						file_fd_unref(fo);
						file_unref(fo);
						r=EBADF;
						goto fail;
					}
					r = unix_rights_account_owner(fo, owner);
					if (unlikely(r != 0)) {
						file_fd_unref(fo);
						file_unref(fo);
						goto fail;
					}
					files[count++]=fo;
				}
				break;
			case SCM_CREDENTIALS:
				if(unlikely(payload!=sizeof(credentials))){
					r=EINVAL;
					goto fail;
				}
				if(unlikely(socket_buffer_read(&message->control,offset+CMSG_ALIGN(sizeof(header)),&credentials,sizeof(credentials))!=0)){
					r=EFAULT;
					goto fail;
				}
				// a sender may only claim ids it has, root any
				if(unlikely((credentials.pid&&credentials.pid!=unix_current_credentials().pid)||!unix_credentials_claimable(&credentials))){
					r=EPERM;
					goto fail;
				}
				break;
			default:
				r=EINVAL;
				goto fail;
		}
		next=offset+CMSG_ALIGN(header.cmsg_len);
		if(next>message->control_length){
			if(unlikely(offset+header.cmsg_len!=message->control_length)){
				r=EINVAL;
				goto fail;
			}
			next=message->control_length;
		}
		if(unlikely(next<=offset)){
			r=EINVAL;
			goto fail;
		}
		offset=next;
	}
	if(!count){
		free(files);
		files=NULL;
	}
	*files_out=files;
	*count_out=count;
	return 0;
	fail:
	unix_file_array_free(files, count, owner);
	return SETERR(r);
}

static int unix_control_write(socket_message*message,size_t*offset,int type,const void*data,size_t length){
	struct cmsghdr header={
		.cmsg_len=CMSG_LEN(length),
		.cmsg_level=SOL_SOCKET,
		.cmsg_type=type,
	};
	static const uint8_t zero[sizeof(size_t)]={0};
	size_t space=CMSG_SPACE(length),padding=space-header.cmsg_len;
	if(unlikely(!message||!offset||space>message->control.length-*offset))RET(ENOSPC);
	if(socket_buffer_write(&message->control,*offset,&header,sizeof(header))!=0)RET(EFAULT);
	if(length&&socket_buffer_write(&message->control,*offset+CMSG_ALIGN(sizeof(header)),data,length)!=0)RET(EFAULT);
	if(padding&&socket_buffer_write(&message->control,*offset+header.cmsg_len,zero,padding)!=0)RET(EFAULT);
	*offset+=space;
	return 0;
}

int unix_control_emit(unix_endpoint*receiver,socket_message*message,const unix_packet*packet){
	int*installed=NULL;
	int*values=NULL;
	file **passing = NULL;
	size_t used=0,count=0,fit,available;
	uint32_t fdflags;
	int fd,r;
	if(unlikely(!receiver||!message||!packet))RET(EINVAL);
	message->control_length=0;
	if(__atomic_load_n(&receiver->passcred,__ATOMIC_ACQUIRE)){
		if(CMSG_SPACE(sizeof(packet->credentials))>message->control.length-used)message->result_flags|=MSG_CTRUNC;
		else if((r=unix_control_write(message,&used,SCM_CREDENTIALS,&packet->credentials,sizeof(packet->credentials)))!=0)return r;
	}
	if(packet->control_consumed||!packet->file_count){
		message->control_length=used;
		return 0;
	}
	available=message->control.length-used;
	fit=packet->file_count;
	while(fit&&CMSG_SPACE(fit*sizeof(int))>available)fit--;
	if(fit<packet->file_count)message->result_flags|=MSG_CTRUNC;
	if(!fit){
		message->control_length=used;
		return 0;
	}
	installed=zalloc(sizeof(*installed)*fit);
	values=zalloc(sizeof(*values)*fit);
	passing = zalloc(sizeof(*passing) * fit);
	if (unlikely(!installed || !values || !passing)) {
		free(installed);
		free(values);
		free(passing);
		RET(ENOMEM);
	}
	fdflags=has_bit(message->flags,MSG_CMSG_CLOEXEC)?FD_CLOEXEC:0;
	for(size_t i=0;i<fit;i++){
		fd = fd_reserve(0);
		if(fd<0){
			message->result_flags|=MSG_CTRUNC;
			break;
		}
		installed[count]=fd;
		values[count] = fd;
		passing[count] = file_ref(packet->files[i]);
		count++;
	}
	if (!count) {
		message->control_length = used;
		free(installed);
		free(values);
		free(passing);
		return 0;
	}
	r = unix_control_write(message, &used, SCM_RIGHTS, values,
			       count * sizeof(values[0]));
	if (r)
		goto rollback;
	r = fd_install_reserved_array(installed, passing, count, fdflags);
	if (r) {
		if (r < 0)
			r = -r;
		goto rollback;
	}
	message->control_length=used;
	free(installed);
	free(values);
	free(passing);
	return 0;
	rollback:
	for (size_t i = 0; i < count; i++)
		fd_unreserve(installed[i]);
	for (size_t i = 0; i < count; i++)
		file_unref(passing[i]);
	free(installed);
	free(values);
	free(passing);
	return SETERR(r);
}

int unix_control_check(const unix_packet*packet){
	if(!packet)return EINVAL;
	if(packet->control_consumed)return 0;
	for(size_t i=0;i<packet->file_count;i++){
		int error=security_file_receive(packet->files[i]);
		if(error)return error;
	}
	return 0;
}
