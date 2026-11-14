/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <linux/posix_acl_xattr.h>
#include <netinet/in.h>
#include <ipcbus.h>
#include <sys/wait.h>
#include <stdc/syscall.h>
#include <linux/kexec.h>
#include "access.h"

extern void ktest_check(bool ok, const char *what);

static bool denial_boot(void)
{
	char line[1024];
	int fd = open("/proc/cmdline", O_RDONLY);
	if (fd < 0) return false;
	ssize_t length = read(fd, line, sizeof(line) - 1);
	close(fd);
	if (length <= 0) return false;
	line[length] = 0;
	return strstr(line, "security_test=yes") != NULL;
}

static int busctl_call(const char *method)
{
	pid_t child=fork();
	if(child<0)return -1;
	if(!child){
		char *args[]={"busctl","call","/ktest/security",(char*)method,NULL};
		execv("/bin/busctl",args);
		_exit(127);
	}
	int status;
	if(waitpid(child,&status,0)!=child||!WIFEXITED(status))return -1;
	return WEXITSTATUS(status);
}

static void receive_veto(const char *original,int type)
{
	int pair[2],passed=open("/dev/null",O_RDONLY);
	if(socketpair(AF_UNIX,type,0,pair)||passed<0){
		ktest_check(false,"LSM MF-3: create receive fixture");
		if(passed>=0)close(passed);
		return;
	}
	char payload[]="payload",received[sizeof(payload)],untouched[sizeof(payload)];
	char control[CMSG_SPACE(sizeof(int))]={0},out[CMSG_SPACE(sizeof(int))],saved[sizeof(out)];
	struct iovec siov={payload,sizeof(payload)},riov={received,sizeof(received)};
	struct msghdr send={.msg_iov=&siov,.msg_iovlen=1,.msg_control=control,.msg_controllen=sizeof(control)};
	struct cmsghdr *header=CMSG_FIRSTHDR(&send);
	header->cmsg_len=CMSG_LEN(sizeof(int));header->cmsg_level=SOL_SOCKET;header->cmsg_type=SCM_RIGHTS;
	memcpy(CMSG_DATA(header),&passed,sizeof(passed));
	ktest_check(sendmsg(pair[0],&send,0)==sizeof(payload),"LSM MF-3: enqueue SCM_RIGHTS payload");
	int next=dup(passed);
	if(next>=0)close(next);
	memset(untouched,0xa5,sizeof(untouched));memset(saved,0xa5,sizeof(saved));
	prctl(PR_SET_NAME,"lsm-recv-deny",0,0,0);
	for(unsigned peek=0;peek<2;peek++){
		memcpy(received,untouched,sizeof(received));memcpy(out,saved,sizeof(out));
		struct msghdr recv={.msg_iov=&riov,.msg_iovlen=1,.msg_control=out,.msg_controllen=sizeof(out)};
		errno=0;
		bool denied=recvmsg(pair[1],&recv,MSG_DONTWAIT|(peek?MSG_PEEK:0))==-1&&errno==EACCES;
		char description[100];
		snprintf(description,sizeof(description),"LSM MF-3: type %d peek %u veto preserves payload and control",type,peek);
		ktest_check(denied&&!memcmp(received,untouched,sizeof(received))&&!memcmp(out,saved,sizeof(out)),description);
	}
	int after=dup(passed);
	ktest_check(next>=0&&after==next,"LSM MF-3: receive veto publishes no descriptors");
	if(after>=0)close(after);
	prctl(PR_SET_NAME,original,0,0,0);
	struct msghdr recv={.msg_iov=&riov,.msg_iovlen=1,.msg_control=out,.msg_controllen=sizeof(out)};
	bool recovered=recvmsg(pair[1],&recv,MSG_DONTWAIT)==sizeof(payload);
	header=recovered?CMSG_FIRSTHDR(&recv):NULL;
	int installed=-1;
	if(header&&header->cmsg_level==SOL_SOCKET&&header->cmsg_type==SCM_RIGHTS&&header->cmsg_len==CMSG_LEN(sizeof(int)))
		memcpy(&installed,CMSG_DATA(header),sizeof(installed));
	ktest_check(recovered&&!memcmp(received,payload,sizeof(payload))&&installed>=0&&fcntl(installed,F_GETFD)>=0,
		"LSM MF-3: payload and rights recover after veto");
	if(installed>=0)close(installed);
	close(passed);close(pair[0]);close(pair[1]);
}

static void xattr_veto(const char *original)
{
	const char *path="/tmp/lsm-xattr-test";
	char value[8];
	unlink(path);
	int fd=open(path,O_CREAT|O_EXCL|O_RDWR,0600);
	ktest_check(fd>=0,"LSM xattr: create fixture");
	if(fd<0)return;
	ktest_check(fsetxattr(fd,"security.test","old",3,0)==0,"LSM xattr: initialize label");
	prctl(PR_SET_NAME,"lsm-xattr-deny",0,0,0);
	errno=0;
	ktest_check(fsetxattr(fd,"security.test","new",3,0)==-1&&errno==EACCES,"LSM xattr: deny security label set");
	errno=0;
	ktest_check(fsetxattr(fd,XATTR_NAME_POSIX_ACL_ACCESS,"x",1,0)==-1&&errno==EACCES,"LSM xattr: deny ACL set");
	errno=0;
	ktest_check(fgetxattr(fd,"security.test",value,sizeof(value))==-1&&errno==EACCES,"LSM xattr: deny security label get");
	errno=0;
	ktest_check(fgetxattr(fd,XATTR_NAME_POSIX_ACL_ACCESS,value,sizeof(value))==-1&&errno==EACCES,"LSM xattr: deny ACL get");
	errno=0;
	ktest_check(flistxattr(fd,value,sizeof(value))==-1&&errno==EACCES,"LSM xattr: deny list");
	errno=0;
	ktest_check(fremovexattr(fd,"security.test")==-1&&errno==EACCES,"LSM xattr: deny security label removal");
	errno=0;
	ktest_check(fremovexattr(fd,XATTR_NAME_POSIX_ACL_ACCESS)==-1&&errno==EACCES,"LSM xattr: deny ACL removal");
	prctl(PR_SET_NAME,original,0,0,0);
	ktest_check(fgetxattr(fd,"security.test",value,sizeof(value))==3&&!memcmp(value,"old",3),"LSM xattr: denied mutations preserve label");
	ktest_check(fremovexattr(fd,"security.test")==0,"LSM xattr: removal succeeds after veto");
	close(fd);
	unlink(path);
}

static void security_hooks(void)
{
	if (!denial_boot()) return;
	char original[16] = {0};
	struct timespec time;
	int nice=getpriority(PRIO_PROCESS,0);
	uid_t uid=getuid(),euid=geteuid();
	int sock=socket(AF_INET,SOCK_DGRAM,0);
	struct sockaddr_in address={.sin_family=AF_INET};
	ktest_check(sock>=0,"LSM: create socket for bind veto");
	int bus=ipcbus_create();
	ktest_check(bus>=0,"LSM: create bus for method veto");
	ipcbus_result reply={0};
	int call=ipcbus_call_method(bus,"/bus","Ping",NULL,&reply);
	ktest_check(call==0,"LSM: method allowed before veto");
	if(!call)ipcbus_result_release(bus,&reply);
	ktest_check(prctl(PR_GET_NAME, original, 0, 0, 0) == 0,
		"LSM: save caller name");
	xattr_veto(original);
	receive_veto(original,SOCK_STREAM);
	receive_veto(original,SOCK_DGRAM);
	receive_veto(original,SOCK_SEQPACKET);
	ktest_check(clock_gettime(CLOCK_REALTIME, &time) == 0,
		"LSM: read clock for capability denial");
	ktest_check(clock_settime(CLOCK_REALTIME, &time) == 0,
		"LSM: clock mutation is permitted before the veto");
	ktest_check(kill(getpid(),0)==0 && setpriority(PRIO_PROCESS,0,nice)==0 &&
		setuid(uid)==0,"LSM: task operations are permitted before veto");
	char path[80];
	snprintf(path,sizeof(path),"/tmp/lsm-create-%u",(unsigned)getpid());
	unlink(path);
	int file=open(path,O_CREAT|O_EXCL|O_RDWR,0600);
	ktest_check(file>=0,"LSM: file creation permitted before veto");
	if(file>=0)close(file);
	unlink(path);
	ktest_check(prctl(PR_SET_NAME, "lsm-deny", 0, 0, 0) == 0,
		"LSM: select ktest denial identity");
	errno = 0;
	ktest_check(clock_settime(CLOCK_REALTIME, &time) == -1 && errno == EPERM,
		"LSM: capable veto reaches clock_settime");
	errno=0;
	ktest_check(kill(getpid(),0)==-1 && errno==EACCES,
		"LSM: task_kill veto reaches kill");
	errno=0;
	ktest_check(setpriority(PRIO_PROCESS,0,nice)==-1 && errno==EACCES &&
		getpriority(PRIO_PROCESS,0)==nice,"LSM: setnice veto preserves priority");
	errno=0;
	ktest_check(setuid(uid)==-1 && errno==EACCES && getuid()==uid && geteuid()==euid,
		"LSM: credential veto preserves identity");
	errno=0;
	file=open(path,O_CREAT|O_EXCL|O_RDWR,0600);
	ktest_check(file==-1&&errno==EACCES,"LSM: inode_create veto reaches open O_CREAT");
	if(file>=0)close(file);
	ktest_check(access(path,F_OK)==-1&&errno==ENOENT,"LSM: denied creation leaves no inode");
	char linkpath[80];
	snprintf(linkpath,sizeof(linkpath),"/tmp/lsm-link-%u",(unsigned)getpid());
	unlink(linkpath);prctl(PR_SET_NAME,"lsm-init-deny",0,0,0);errno=0;
	ktest_check(symlink(path,linkpath)==-1&&errno==EACCES,
		"LSM MF-1: symlink init veto reaches caller");
	struct stat st;
	ktest_check(lstat(linkpath,&st)==-1&&errno==ENOENT,"LSM MF-1: denied symlink is absent");
	unlink(linkpath);errno=0;
	ktest_check(mknod(linkpath,S_IFCHR|0600,makedev(1,3))==-1&&errno==EACCES,
		"LSM MF-1: mknod init veto reaches caller");
	ktest_check(lstat(linkpath,&st)==-1&&errno==ENOENT,"LSM MF-1: denied mknod is absent");
	unlink(linkpath);prctl(PR_SET_NAME,original,0,0,0);
	ktest_check(symlink(path,linkpath)==0&&lstat(linkpath,&st)==0&&S_ISLNK(st.st_mode),
		"LSM MF-1: symlink recovers after veto");
	unlink(linkpath);
	ktest_check(mknod(linkpath,S_IFCHR|0600,makedev(1,3))==0&&lstat(linkpath,&st)==0&&S_ISCHR(st.st_mode),
		"LSM MF-1: mknod recovers after veto");
	unlink(linkpath);
	prctl(PR_SET_NAME,"lsm-deny",0,0,0);
	errno=0;
	ktest_check(bind(sock,(struct sockaddr*)&address,sizeof(address))==-1&&errno==EACCES,
		"LSM: socket_bind veto reaches bind");
	errno=0;
	call=ipcbus_call_method(bus,"/bus","Ping",NULL,&reply);
	ktest_check(call==-1&&errno==EACCES,"LSM: method veto reaches ipcbus caller");
	if(!call)ipcbus_result_release(bus,&reply);
	ktest_check(prctl(PR_SET_NAME, original, 0, 0, 0) == 0,
		"LSM: restore caller name");
	ktest_check(clock_settime(CLOCK_REALTIME, &time) == 0,
		"LSM: clock mutation is permitted after the veto");
	ktest_check(kill(getpid(),0)==0 && setpriority(PRIO_PROCESS,0,nice)==0 &&
		setuid(uid)==0,"LSM: task operations recover after veto");
	file=open(path,O_CREAT|O_EXCL|O_RDWR,0600);
	ktest_check(file>=0,"LSM: file creation recovers after veto");
	if(file>=0)close(file);
	unlink(path);
	ktest_check(bind(sock,(struct sockaddr*)&address,sizeof(address))==0,
		"LSM: denied bind leaves socket unbound");
	if(sock>=0)close(sock);
	call=ipcbus_call_method(bus,"/bus","Ping",NULL,&reply);
	ktest_check(call==0,"LSM: method recovers after veto");
	if(!call)ipcbus_result_release(bus,&reply);
	ipcbus_value *one=ipcbus_value_int(1),*two=ipcbus_value_int(2);
	int batch_props[2]={ipcbus_create_property(bus,"/ktest/security","BatchA",0,one,NULL,NULL),
		ipcbus_create_property(bus,"/ktest/security","BatchB",0,two,NULL,NULL)};
	const ipcbus_value *batch_values[2]={two,one};
	ktest_check(batch_props[0]>=0&&batch_props[1]>=0,"LSM: create properties for batch veto");
	prctl(PR_SET_NAME,"lsm-batch-deny",0,0,0);errno=0;
	ktest_check(ipcbus_property_set(batch_props[1],one)==-1&&errno==EACCES,
		"LSM MF-4: single property sender reaches veto");
	ktest_check(ipcbus_property_set_many(batch_props,batch_values,2)==-1&&errno==EACCES,
		"LSM MF-4: property batch sender reaches veto");
	prctl(PR_SET_NAME,original,0,0,0);
	for(unsigned i=0;i<2;i++){
		ipcbus_result current={0};int64_t number=0;
		int read_result=ipcbus_read_property(bus,"/ktest/security",i?"BatchB":"BatchA",&current);
		ktest_check(!read_result&&ipcbus_view_int(current.value,&number)&&number==(i?2:1),
			"LSM MF-4: denied batch preserves every property");
		if(!read_result)ipcbus_result_release(bus,&current);
	}
	ktest_check(ipcbus_property_set_many(batch_props,batch_values,2)==0,
		"LSM MF-4: batch recovers after sender veto");
	if(batch_props[0]>=0)close(batch_props[0]);
	if(batch_props[1]>=0)close(batch_props[1]);
	ipcbus_value_free(one);ipcbus_value_free(two);
	if(bus>=0)ipcbus_destroy(bus);
	ktest_check(busctl_call("Allowed")==0,"LSM: busctl control method succeeds");
	ktest_check(busctl_call("Denied")==1,"LSM: method veto reaches busctl call");
	ktest_check(prctl(PR_SET_NAME,"lsm-device-deny",0,0,0)==0,"LSM: select device veto");
	errno=0;
	file=open("/dev/null",O_RDONLY);
	ktest_check(file==-1&&errno==EACCES,"LSM: device_open veto reaches open");
	if(file>=0)close(file);
	prctl(PR_SET_NAME,original,0,0,0);
	file=open("/dev/null",O_RDONLY);
	ktest_check(file>=0,"LSM: device open recovers after veto");
	if(file>=0)close(file);
#ifdef __aarch64__
	file=open(path,O_CREAT|O_EXCL|O_RDWR,0600);
	char image[64]={0};
	ktest_check(file>=0&&write(file,image,sizeof(image))==sizeof(image),"LSM: create invalid kexec input");
	if(file>=0)close(file);
	file=open(path,O_RDONLY);
	ktest_check(syscall(294,file,-1,0,0,KEXEC_FILE_NO_INITRAMFS,0)==-ENOEXEC,"LSM: kexec control reaches image parser");
	prctl(PR_SET_NAME,"lsm-read-deny",0,0,0);
	ktest_check(syscall(294,file,-1,0,0,KEXEC_FILE_NO_INITRAMFS,0)==-EACCES,"LSM: kernel_read_file veto reaches kexec_file_load");
	prctl(PR_SET_NAME,original,0,0,0);
	ktest_check(syscall(294,file,-1,0,0,KEXEC_FILE_NO_INITRAMFS,0)==-ENOEXEC,"LSM: kexec read recovers after veto");
	if(file>=0)close(file);
	unlink(path);
#endif
}

KTEST_ACCESS(security_hooks_test, "security-hooks", security_hooks);
