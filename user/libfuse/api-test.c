/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include<fcntl.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/mount.h>
#include<poll.h>
static bool fail_requests;
static void*request_calloc(size_t n,size_t size){
	if(fail_requests){fail_requests=false;errno=ENOMEM;return NULL;}
	return calloc(n,size);
}
#define calloc request_calloc
#include"session.c"
#undef calloc
static bool fail_nodes,fail_attr;
static unsigned path_alloc,fail_path;
static unsigned live,closed,passed,failed;
static int access_mask;
static int last_fd;
static void*node_calloc(size_t n,size_t size){
	if(fail_nodes){fail_nodes=false;errno=ENOMEM;return NULL;}
	return calloc(n,size);
}
static void*path_malloc(size_t size){
	if(fail_path&&++path_alloc==fail_path){errno=ENOMEM;return NULL;}
	return malloc(size);
}
#define calloc node_calloc
#define malloc path_malloc
#include"highlevel.c"
#undef calloc
#undef malloc

static void check(bool ok,const char*message){
	if(ok)passed++;else{failed++;printf("FAIL: libfuse %s\n",message);}
}
static int api_getattr(const char*path,struct stat*st,struct fuse_file_info*fi){
	(void)fi;
	if(fail_attr)return -EIO;
	*st=(struct stat){.st_mode=!strcmp(path,"/")?S_IFDIR|0755:S_IFREG|0644,.st_nlink=1};return 0;
}
static int api_open(const char*path,struct fuse_file_info*fi){
	(void)path;int fd=open("/dev/null",O_RDWR);if(fd<0)return -errno;
	fi->fh=last_fd=fd;live++;return 0;
}
static int api_create(const char*path,mode_t mode,struct fuse_file_info*fi){(void)mode;return api_open(path,fi);}
static int api_release(const char*path,struct fuse_file_info*fi){
	(void)path;int r=close(fi->fh);if(!r){live--;closed++;}return r<0?-errno:0;
}
static int api_access(const char*path,int mask){(void)path;access_mask=mask;return -EACCES;}
static const struct fuse_operations ops={.getattr=api_getattr,.open=api_open,.opendir=api_open,
	.create=api_create,.release=api_release,.releasedir=api_release,.access=api_access};
static void dispatch(struct fuse*f,uint32_t opcode,uint64_t ino,const void*body,size_t size,const char*name){
	uint8_t data[256]={0};fuse_in_header*in=(void*)data;
	size_t tail=name?strlen(name)+1:0;
	*in=(fuse_in_header){.len=sizeof(*in)+size+tail,.unique=1,.opcode=opcode,.nodeid=ino};
	if(size)memcpy(in+1,body,size);
	if(tail)memcpy(data+sizeof(*in)+size,name,tail);
	struct fuse_buf buf={.mem=data,.size=in->len};fuse_session_process_buf(f->se,&buf);
}
static unsigned node_count(struct fuse*f){unsigned count=0;for(fuse_node*n=f->nodes;n;n=n->next)count++;return count;}
static void resources(void){
	struct fuse_args args=FUSE_ARGS_INIT(0,NULL);struct fuse*f=fuse_new(&args,&ops,sizeof(ops),NULL);
	check(f!=NULL,"construct a session for reply fault injection");if(!f)return;
	dispatch(f,FUSE_LOOKUP,1,NULL,0,"file");
	check(node_count(f)==1&&!f->se->requests,"failed LOOKUP reply removes its new lookup and request");
	fuse_node*n=fuse_node_path(f,"/file");n->lookups=1;uint64_t ino=n->ino;
	dispatch(f,FUSE_LOOKUP,1,NULL,0,"file");
	check(n->lookups==1&&node_count(f)==2,"failed repeated LOOKUP preserves exactly the prior reference");
	f->se->fd=open("/dev/fuse",O_RDWR|O_NONBLOCK);
	check(f->se->fd>=0,"inject ENOENT replies using an unassociated real FUSE descriptor");
	fuse_open_in open_in={0};
	dispatch(f,FUSE_OPEN,ino,&open_in,sizeof(open_in),NULL);
	check(!live&&!n->opens&&closed==1&&fcntl(last_fd,F_GETFD)<0&&errno==EBADF,
		"OPEN reply failure calls release and closes the actual backing fd");
	dispatch(f,FUSE_OPENDIR,ino,&open_in,sizeof(open_in),NULL);
	check(!live&&!n->opens&&closed==2,"OPENDIR reply failure calls releasedir");
	fuse_create_in create={.mode=S_IFREG|0644};
	fail_attr=true;dispatch(f,FUSE_CREATE,1,&create,sizeof(create),"new");fail_attr=false;
	check(!live&&closed==3&&node_count(f)==2,"CREATE getattr failure releases its successful handle");
	fail_nodes=true;dispatch(f,FUSE_CREATE,1,&create,sizeof(create),"new");
	check(!live&&closed==4&&node_count(f)==2,"CREATE node allocation failure releases its successful handle");
	dispatch(f,FUSE_CREATE,1,&create,sizeof(create),"new");
	check(!live&&closed==5&&node_count(f)==2&&!f->se->requests,
		"CREATE reply failure rolls back opens, lookups and the backing fd");
	fuse_destroy(f);
}
static void options(void){
	char*argv[]={"test","-oro,attr_timeout=0,kernel_cache,allow_other",NULL};
	struct fuse_args args=FUSE_ARGS_INIT(2,argv);struct fuse*f=fuse_new(&args,&ops,sizeof(ops),NULL);
	check(f&&f->cfg.attr_timeout==0&&f->cfg.kernel_cache&&(f->se->mount_flags&MS_RDONLY),
		"library timeout, cache and read-only options initialize their owning objects");
	check(f&&!strcmp(f->se->options,"allow_other"),"only FUSE kernel data remains after consuming library and mount flags");
	if(f){
		int pipefd[2];
		if(!pipe(pipefd)){
			f->se->fd=pipefd[1];fuse_getattr_in in={0};
			dispatch(f,FUSE_GETATTR,1,&in,sizeof(in),NULL);
			struct{fuse_out_header header;fuse_attr_out body;}out;
			size_t got=0;
			while(got<sizeof(out)){
				ssize_t size=read(pipefd[0],(char*)&out+got,sizeof(out)-got);if(size<=0)break;got+=size;
			}
			check(got==sizeof(out)&&out.body.attr_valid==0&&out.body.attr_valid_nsec==0,
				"attr_timeout=0 reaches the actual attribute reply on the wire");
			fuse_access_in access={.mask=R_OK|W_OK};dispatch(f,FUSE_ACCESS,1,&access,sizeof(access),NULL);
			fuse_out_header denied={0};
			check(read(pipefd[0],&denied,sizeof(denied))==sizeof(denied)&&denied.error==-EACCES&&access_mask==(R_OK|W_OK),
				"low-level ACCESS dispatch reaches the high-level callback and preserves its denial");
			close(pipefd[0]);
		}
	}
	fuse_destroy(f);
	argv[1]="-ounsupported-option";errno=0;f=fuse_new(&args,&ops,sizeof(ops),NULL);
	check(!f&&errno==ENOTSUP,"unknown options return an explicit unsupported error");fuse_destroy(f);
}
static int setattr_mask;
static uint64_t setattr_fh;
static bool setattr_fi;
static void api_setattr(fuse_req_t req,fuse_ino_t ino,struct stat*st,int mask,struct fuse_file_info*fi){
	(void)ino;(void)st;setattr_mask=mask;setattr_fi=fi!=NULL;setattr_fh=fi?fi->fh:0;
	fuse_reply_err(req,0);
}
static bool reply_ready(int fd){struct pollfd p={.fd=fd,.events=POLLIN};return poll(&p,1,100)==1;}
static void requests(void){
	struct fuse_lowlevel_ops low={.setattr=api_setattr};struct fuse_args args=FUSE_ARGS_INIT(0,NULL);
	struct fuse_session*se=fuse_session_new(&args,&low,sizeof(low),NULL);int fd[2];
	check(se&&!pipe(fd),"create request allocation fault channel");if(!se)return;
	se->fd=fd[1];struct fuse f={.se=se};
	fuse_setattr_in attr={.valid=FATTR_SIZE|FATTR_FH,.size=7,.fh=42};
	fuse_out_header out;
	dispatch(&f,FUSE_SETATTR,2,&attr,sizeof(attr),NULL);
	check(read(fd[0],&out,sizeof(out))==sizeof(out)&&setattr_mask==FUSE_SET_ATTR_SIZE&&setattr_fi&&setattr_fh==42,
		"low-level setattr exposes only SIZE and carries fh separately");
	attr.valid=FATTR_SIZE|(1U<<31);
	dispatch(&f,FUSE_SETATTR,2,&attr,sizeof(attr),NULL);
	check(read(fd[0],&out,sizeof(out))==sizeof(out)&&setattr_mask==FUSE_SET_ATTR_SIZE&&!setattr_fi,
		"low-level setattr filters unsupported wire bits and omits absent fi");
	uint32_t opcodes[]={FUSE_INIT,FUSE_SETATTR,FUSE_FLUSH,FUSE_RELEASE,FUSE_RELEASEDIR,FUSE_DESTROY};
	uint8_t body[sizeof(fuse_setattr_in)]={0};
	for(unsigned i=0;i<sizeof(opcodes)/sizeof(opcodes[0]);i++){
		fail_requests=true;setattr_mask=-1;dispatch(&f,opcodes[i],2,body,sizeof(body),NULL);
		bool ready=reply_ready(fd[0]);memset(&out,0,sizeof(out));if(ready)read(fd[0],&out,sizeof(out));
		check(ready&&out.error==-ENOMEM&&out.unique==1&&out.len==sizeof(out)&&!se->requests&&setattr_mask==-1,
			"request OOM replies ENOMEM with the original unique without dispatch or allocation");
	}
	fail_requests=true;dispatch(&f,FUSE_FORGET,2,body,sizeof(fuse_forget_in),NULL);
	check(!reply_ready(fd[0])&&!se->requests,"FORGET allocation failure sends no reply");
	close(fd[0]);close(se->fd);se->fd=-1;
	fail_requests=true;dispatch(&f,FUSE_FLUSH,2,body,sizeof(fuse_flush_in),NULL);
	check(se->exited&&se->fd==-1,"failed emergency reply disconnects and terminates the session");
	fuse_session_destroy(se);
}
#define RENAME_ROOT "/tmp/fuse-api-rename"
static unsigned renamed;
static int api_rename(const char*from,const char*to,unsigned flags){
	char a[1024],b[1024];(void)flags;renamed++;
	snprintf(a,sizeof(a),"%s%s",RENAME_ROOT,from);snprintf(b,sizeof(b),"%s%s",RENAME_ROOT,to);
	return rename(a,b)<0?-errno:0;
}
static int rename_reply(struct fuse*f,int fd,const char*from,const char*to){
	fuse_rename_in in={.newdir=1};char body[128]={0};
	memcpy(body,&in,sizeof(in));strcpy(body+sizeof(in),from);strcpy(body+sizeof(in)+strlen(from)+1,to);
	dispatch(f,FUSE_RENAME,1,body,sizeof(in)+strlen(from)+strlen(to)+2,NULL);
	fuse_out_header out={0};return read(fd,&out,sizeof(out))==sizeof(out)?out.error:-EIO;
}
static void renames(void){
	mkdir(RENAME_ROOT,0755);mkdir(RENAME_ROOT "/dir",0755);
	int a=open(RENAME_ROOT "/dir/a",O_CREAT|O_RDWR,0600),b=open(RENAME_ROOT "/dir/b",O_CREAT|O_RDWR,0600);
	check(a>=0&&b>=0,"create real rename backing files");
	unsigned failures=0;
	for(unsigned fault=0;fault<8;fault++){
		struct fuse_operations op=ops;op.rename=api_rename;
		struct fuse_args args=FUSE_ARGS_INIT(0,NULL);struct fuse*f=fuse_new(&args,&op,sizeof(op),NULL);int fd[2];
		if(!f||pipe(fd)){check(false,"create rename fault session");fuse_destroy(f);break;}
		f->se->fd=fd[1];
		fuse_node*dir=fuse_node_path(f,"/dir"),*one=fuse_node_path(f,"/dir/a"),*two=fuse_node_path(f,"/dir/b");
		dir->lookups=one->lookups=two->lookups=1;one->opens=two->opens=1;
		uint64_t ino=dir->ino;
		if(!fault){
			check(rename_reply(f,fd[0],"dir","dir")==0&&!dir->deleted&&fuse_node_path(f,"/dir")->ino==ino,
				"rename to itself preserves live inode identity");
		}
		renamed=path_alloc=0;fail_path=fault;int r=rename_reply(f,fd[0],"dir","moved");fail_path=0;
		struct stat st;bool moved=stat(RENAME_ROOT "/moved/a",&st)==0;
		if(r==-ENOMEM){
			failures++;
			check(!renamed&&!moved&&!strcmp(dir->path,"/dir")&&!strcmp(one->path,"/dir/a")&&!strcmp(two->path,"/dir/b"),
				"rename preparation OOM preserves every live node and the backend");
		}else check(!r&&renamed==1&&moved&&!strcmp(dir->path,"/moved")&&!strcmp(one->path,"/moved/a")&&
			!strcmp(two->path,"/moved/b")&&one->opens==1&&two->opens==1&&fstat(a,&st)==0&&fstat(b,&st)==0,
			"successful rename commits all retained directory and open-child paths");
		if(moved)rename(RENAME_ROOT "/moved",RENAME_ROOT "/dir");
		close(fd[0]);fuse_destroy(f);
		if(fault&&r!=-ENOMEM)break;
	}
	check(failures>=3,"inject allocation failure at every multi-node rename preparation");
	if(a>=0)close(a);
	if(b>=0)close(b);
	unlink(RENAME_ROOT "/dir/a");unlink(RENAME_ROOT "/dir/b");rmdir(RENAME_ROOT "/dir");rmdir(RENAME_ROOT);
}

#define HIDE_ROOT "/tmp/fuse-api-hide"
static struct fuse*hide_session;
static fuse_node*hide_target;
static bool hide_fail;
static int hidden_getattr_error;
static char hidden_backend[1024],hidden_saved[1024];
static int hide_stat(const char*path,struct stat*st){
	snprintf(hidden_backend,sizeof(hidden_backend),"%s%s",HIDE_ROOT,path);
	return stat(hidden_backend,st);
}
static int hide_getattr(const char*path,struct stat*st,struct fuse_file_info*fi){
	char real[1024];(void)fi;snprintf(real,sizeof(real),"%s%s",HIDE_ROOT,path);
	if(hidden_getattr_error&&strstr(path,"/.fuse_hidden"))return hidden_getattr_error;
	return stat(real,st)<0?-errno:0;
}
static int hide_open(const char*path,struct fuse_file_info*fi){
	char real[1024];snprintf(real,sizeof(real),"%s%s",HIDE_ROOT,path);
	int fd=open(real,fi->flags);if(fd<0)return -errno;fi->fh=fd;return 0;
}
static int hide_read(const char*path,char*buffer,size_t size,off_t offset,struct fuse_file_info*fi){
	char real[1024];(void)fi;snprintf(real,sizeof(real),"%s%s",HIDE_ROOT,path);
	int fd=open(real,O_RDONLY);if(fd<0)return -errno;
	ssize_t r=pread(fd,buffer,size,offset);int error=errno;close(fd);return r<0?-error:r;
}
static int hide_write(const char*path,const char*buffer,size_t size,off_t offset,struct fuse_file_info*fi){
	char real[1024];(void)fi;snprintf(real,sizeof(real),"%s%s",HIDE_ROOT,path);
	int fd=open(real,O_WRONLY);if(fd<0)return -errno;
	ssize_t r=pwrite(fd,buffer,size,offset);int error=errno;close(fd);return r<0?-error:r;
}
static int hide_release(const char*path,struct fuse_file_info*fi){(void)path;(void)fi;return 0;}
static int hide_rename(const char*from,const char*to,unsigned flags){
	char a[1024],b[1024];if(flags)return -EINVAL;
	if(hide_fail&&!strcmp(from,"/new")&&!strcmp(to,"/old"))return -EIO;
	snprintf(a,sizeof(a),"%s%s",HIDE_ROOT,from);snprintf(b,sizeof(b),"%s%s",HIDE_ROOT,to);
	return rename(a,b)<0?-errno:0;
}
static bool hide_cleanup_fail;
static int hide_unlink(const char*path){
	char real[1024];snprintf(real,sizeof(real),"%s%s",HIDE_ROOT,path);
	if(hide_cleanup_fail){hide_cleanup_fail=false;return -EIO;}
	return unlink(real)<0?-errno:0;
}
static int hide_readdir(const char*path,void*buffer,fuse_fill_dir_t fill,off_t offset,
	struct fuse_file_info*fi,enum fuse_readdir_flags flags
){
	(void)path;(void)offset;(void)fi;(void)flags;
	fill(buffer,".",NULL,0,0);fill(buffer,"..",NULL,0,0);fill(buffer,"visible",NULL,0,0);
	if(hide_target&&!hide_target->deleted){
		const char*name=strrchr(hide_target->path,'/');
		if(name)fill(buffer,name+1,NULL,0,0);
	}
	return 0;
}
static const struct fuse_operations hide_ops={.getattr=hide_getattr,.open=hide_open,.read=hide_read,
	.write=hide_write,.release=hide_release,.rename=hide_rename,.unlink=hide_unlink,.readdir=hide_readdir};
static fuse_node*find_node(struct fuse*f,const char*path){
	for(fuse_node*n=f->nodes;n;n=n->next)if(!strcmp(n->path,path))return n;
	return NULL;
}
static int wire_reply(struct fuse*f,int fd,void*body,size_t capacity,size_t*length){
	struct{fuse_out_header header;uint8_t body[2048];}out;
	size_t got=0;
	(void)f;
	while(got<sizeof(out.header)){ssize_t n=read(fd,(uint8_t*)&out+got,sizeof(out.header)-got);if(n<=0)return -EIO;got+=n;}
	if(out.header.error)return out.header.error;
	size_t size=out.header.len-sizeof(out.header);
	if(size>sizeof(out.body)||size>capacity)return -EIO;
	got=0;while(got<size){ssize_t n=read(fd,out.body+got,size-got);if(n<=0)return -EIO;got+=n;}
	if(length)*length=size;
	if(size)memcpy(body,out.body,size);
	return 0;
}
static uint64_t wire_lookup(struct fuse*f,int fd,const char*name){
	dispatch(f,FUSE_LOOKUP,1,NULL,0,name);
	fuse_entry_out entry;size_t size=0;
	return !wire_reply(f,fd,&entry,sizeof(entry),&size)&&size==sizeof(entry)?entry.nodeid:0;
}
static int wire_open(struct fuse*f,int fd,uint64_t ino){
	fuse_open_in in={.flags=O_RDWR};dispatch(f,FUSE_OPEN,ino,&in,sizeof(in),NULL);
	fuse_open_out out;size_t size=0;
	return wire_reply(f,fd,&out,sizeof(out),&size)||size!=sizeof(out)?-EIO:0;
}
static int wire_read(struct fuse*f,int fd,uint64_t ino,char*data,size_t capacity){
	fuse_read_in in={.size=capacity};dispatch(f,FUSE_READ,ino,&in,sizeof(in),NULL);
	struct fuse_out_header header;size_t got=0;
	while(got<sizeof(header)){ssize_t n=read(fd,(uint8_t*)&header+got,sizeof(header)-got);if(n<=0)return -EIO;got+=n;}
	if(header.error)return header.error;
	size_t size=header.len-sizeof(header);if(size>capacity)return -EIO;
	got=0;while(got<size){ssize_t n=read(fd,data+got,size-got);if(n<=0)return -EIO;got+=n;}
	return size;
}
static bool wire_readdir_hidden(struct fuse*f,int fd){
	fuse_read_in in={.size=1024};dispatch(f,FUSE_READDIR,1,&in,sizeof(in),NULL);
	uint8_t body[1024];size_t size=0;
	return !wire_reply(f,fd,body,sizeof(body),&size)&&memmem(body,size,".fuse_hidden",12);
}
static void wire_rename(struct fuse*f,int fd,const char*from,const char*to){
	fuse_rename_in in={.newdir=1};char body[128]={0};
	memcpy(body,&in,sizeof(in));strcpy(body+sizeof(in),from);strcpy(body+sizeof(in)+strlen(from)+1,to);
	dispatch(f,FUSE_RENAME,1,body,sizeof(in)+strlen(from)+strlen(to)+2,NULL);
	fuse_out_header out={0};if(read(fd,&out,sizeof(out))!=sizeof(out))check(false,"read rename reply");
	check(!out.error,"rename backed by hidden names succeeds");
}
static int wire_rename_error(struct fuse*f,int fd,const char*from,const char*to){
	fuse_rename_in in={.newdir=1};char body[128]={0};
	memcpy(body,&in,sizeof(in));strcpy(body+sizeof(in),from);strcpy(body+sizeof(in)+strlen(from)+1,to);
	dispatch(f,FUSE_RENAME,1,body,sizeof(in)+strlen(from)+strlen(to)+2,NULL);
	fuse_out_header out={0};return read(fd,&out,sizeof(out))==sizeof(out)?out.error:-EIO;
}
static int wire_unlink_error(struct fuse*f,int fd,const char*name){
	dispatch(f,FUSE_UNLINK,1,NULL,0,name);fuse_out_header out={0};
	return read(fd,&out,sizeof(out))==sizeof(out)?out.error:-EIO;
}
static void wire_release(struct fuse*f,int fd,uint64_t ino){
	fuse_release_in in={0};dispatch(f,FUSE_RELEASE,ino,&in,sizeof(in),NULL);
	fuse_out_header out={0};check(read(fd,&out,sizeof(out))==sizeof(out)&&!out.error,"release a hidden file");
}
static int wire_release_error(struct fuse*f,int fd,uint64_t ino){
	fuse_release_in in={0};dispatch(f,FUSE_RELEASE,ino,&in,sizeof(in),NULL);
	fuse_out_header out={0};return read(fd,&out,sizeof(out))==sizeof(out)?out.error:-EIO;
}
static void*api_hard_init(struct fuse_conn_info*conn,struct fuse_config*cfg);
static void hidden_handles(void){
	mkdir(HIDE_ROOT,0755);
	int source=open(HIDE_ROOT "/new",O_CREAT|O_RDWR,0600),target=open(HIDE_ROOT "/old",O_CREAT|O_RDWR,0600);
	if(source>=0)write(source,"new",3);
	if(target>=0)write(target,"old",3);
	if(source>=0)close(source);
	if(target>=0)close(target);
	struct fuse_args args=FUSE_ARGS_INIT(0,NULL);struct fuse*f=fuse_new(&args,&hide_ops,sizeof(hide_ops),NULL);int fd[2];
	if(!f||pipe(fd)){check(false,"create real hidden-name session");return;}
	f->se->fd=fd[1];hide_session=f;char data[8]={0};
	uint64_t old=wire_lookup(f,fd[0],"old");hide_target=find_node(f,"/old");
	uint64_t fresh=wire_lookup(f,fd[0],"new");
	check(old&&fresh&&hide_target&&!wire_open(f,fd[0],old),"open the target before replacement");
	wire_rename(f,fd[0],"new","old");
	check(hide_target&&strstr(hide_target->path,".fuse_hidden"),
		"the opened target keeps its original inode through a hidden path");
	check(wire_read(f,fd[0],old,data,sizeof(data))==3&&!memcmp(data,"old",3),
		"an open target reads the original inode after rename replacement");
	check(!wire_readdir_hidden(f,fd[0]),"readdir hides an open replaced target's migration name");
	memset(data,0,sizeof(data));check(wire_read(f,fd[0],fresh,data,sizeof(data))==3&&!memcmp(data,"new",3),
		"the replacement inode keeps its new contents");
	if(hide_target){
		const char*name=strrchr(hide_target->path,'/');
		check(name&&strstr(name,".fuse_hidden"),"the opened target is migrated to a hidden name");
	}
	char old_hidden[1024]={0};if(hide_target)strcpy(old_hidden,hide_target->path);
	wire_release(f,fd[0],old);
	struct stat st;check(stat(HIDE_ROOT "/old",&st)==0,"the replacement path survives releasing the old handle");
	check(old_hidden[0]&&hide_stat(old_hidden,&st)<0,"releasing the final hidden handle removes its backing name");
	close(fd[0]);fuse_destroy(f);unlink(HIDE_ROOT "/old");unlink(HIDE_ROOT "/new");

	source=open(HIDE_ROOT "/new",O_CREAT|O_RDWR,0600);target=open(HIDE_ROOT "/old",O_CREAT|O_RDWR,0600);
	if(source>=0)write(source,"new",3);
	if(target>=0)write(target,"old",3);
	if(source>=0)close(source);
	if(target>=0)close(target);
	f=fuse_new(&args,&hide_ops,sizeof(hide_ops),NULL);if(!f||pipe(fd)){check(false,"create rename rollback session");return;}
	f->se->fd=fd[1];uint64_t rollback_old=wire_lookup(f,fd[0],"old"),rollback_new=wire_lookup(f,fd[0],"new");
	hide_target=find_node(f,"/old");check(rollback_old&&rollback_new&&!wire_open(f,fd[0],rollback_old),"open the replacement target for rollback");
	hide_fail=true;int rename_error=wire_rename_error(f,fd[0],"new","old");hide_fail=false;
	check(rename_error==-EIO&&hide_target&&!strcmp(hide_target->path,"/old"),
		"a failed replacement rename restores the hidden target path");
	memset(data,0,sizeof(data));check(wire_read(f,fd[0],rollback_old,data,sizeof(data))==3&&!memcmp(data,"old",3),
		"rename rollback preserves the original target contents");
	wire_release(f,fd[0],rollback_old);close(fd[0]);fuse_destroy(f);
	unlink(HIDE_ROOT "/old");unlink(HIDE_ROOT "/new");

	int replay=open(HIDE_ROOT "/old",O_CREAT|O_RDWR,0600);if(replay>=0)write(replay,"old",3);
	if(replay>=0)close(replay);
	f=fuse_new(&args,&hide_ops,sizeof(hide_ops),NULL);if(!f||pipe(fd)){check(false,"recreate hidden-name session");return;}
	f->se->fd=fd[1];hide_session=f;uint64_t ino=wire_lookup(f,fd[0],"old");hide_target=find_node(f,"/old");
	check(ino&&!wire_open(f,fd[0],ino),"open a file before unlink");
	dispatch(f,FUSE_UNLINK,1,NULL,0,"old");
	fuse_out_header out={0};check(read(fd[0],&out,sizeof(out))==sizeof(out)&&!out.error,"unlink the opened name");
	memset(data,0,sizeof(data));check(wire_read(f,fd[0],ino,data,sizeof(data))==3&&!memcmp(data,"old",3),
		"an unlinked open file remains readable by path through its hidden name");
	char unlink_hidden[1024]={0};if(hide_target)strcpy(unlink_hidden,hide_target->path);
	wire_release(f,fd[0],ino);
	check(unlink_hidden[0]&&hide_stat(unlink_hidden,&st)<0,"the final release removes an unlinked hidden file");
	close(fd[0]);fuse_destroy(f);unlink(HIDE_ROOT "/new");rmdir(HIDE_ROOT);

}
static bool file_equals(const char*path,const char*value){
	char data[16]={0};int fd=open(path,O_RDONLY);
	ssize_t size=fd<0?-1:read(fd,data,sizeof(data));if(fd>=0)close(fd);
	return size==(ssize_t)strlen(value)&&!memcmp(data,value,size);
}
static void hidden_name_errors(void){
	mkdir(HIDE_ROOT,0755);int fd=open(HIDE_ROOT "/old",O_CREAT|O_RDWR,0600);
	if(fd>=0)write(fd,"old",3);
	if(fd>=0)close(fd);
	char occupied[1024];snprintf(occupied,sizeof(occupied),HIDE_ROOT "/.fuse_hidden%08x%08x",
		(unsigned)getpid(),0U);fd=open(occupied,O_CREAT|O_RDWR,0600);
	if(fd>=0)write(fd,"keep",4);
	if(fd>=0)close(fd);
	struct fuse_args args=FUSE_ARGS_INIT(0,NULL);struct fuse*f=fuse_new(&args,&hide_ops,sizeof(hide_ops),NULL);int pipefd[2];
	if(!f||pipe(pipefd)){check(false,"create hidden-name probe error session");goto out;}
	f->se->fd=pipefd[1];uint64_t ino=wire_lookup(f,pipefd[0],"old");hide_target=find_node(f,"/old");
	check(ino&&!wire_open(f,pipefd[0],ino),"open a target before a hidden-name lookup error");
	hidden_getattr_error=-EIO;int r=wire_unlink_error(f,pipefd[0],"old");hidden_getattr_error=0;
	check(r==-EIO&&hide_target&&!strcmp(hide_target->path,"/old")&&file_equals(HIDE_ROOT "/old","old")&&
		file_equals(occupied,"keep"),"a hidden-name getattr error aborts migration without overwriting either file");
	wire_release(f,pipefd[0],ino);close(pipefd[0]);fuse_destroy(f);f=NULL;

	f=fuse_new(&args,&hide_ops,sizeof(hide_ops),NULL);if(!f||pipe(pipefd)){check(false,"create hidden-name collision session");goto out;}
	f->se->fd=pipefd[1];ino=wire_lookup(f,pipefd[0],"old");hide_target=find_node(f,"/old");
	check(ino&&!wire_open(f,pipefd[0],ino),"open a target before a hidden-name collision");
	const char*occupied_name=strrchr(occupied,'/');
	int unlink_error=wire_unlink_error(f,pipefd[0],"old");
	const char*hidden_name=hide_target?strrchr(hide_target->path,'/'):NULL;
	check(!unlink_error&&hide_target&&strstr(hide_target->path,".fuse_hidden")&&
		hidden_name&&occupied_name&&strcmp(hidden_name,occupied_name),"an occupied hidden name is skipped for the next suffix");
	hidden_saved[0]=0;if(hide_target)strcpy(hidden_saved,hide_target->path);
	wire_release(f,pipefd[0],ino);close(pipefd[0]);fuse_destroy(f);f=NULL;
	struct stat st;check(file_equals(occupied,"keep"),"hidden-name collision preserves the occupied entry");
	check(hidden_saved[0]&&hide_stat(hidden_saved,&st)<0,"the selected hidden suffix is reserved for the open inode");
out:
	fuse_destroy(f);unlink(HIDE_ROOT "/old");unlink(occupied);rmdir(HIDE_ROOT);
}
static void hidden_cleanup(void){
	mkdir(HIDE_ROOT,0755);int fd=open(HIDE_ROOT "/old",O_CREAT|O_RDWR,0600);
	if(fd>=0)write(fd,"old",3);
	if(fd>=0)close(fd);
	struct fuse_args args=FUSE_ARGS_INIT(0,NULL);struct fuse*f=fuse_new(&args,&hide_ops,sizeof(hide_ops),NULL);int pipefd[2];
	if(!f||pipe(pipefd)){check(false,"create hidden cleanup retry session");goto out;}
	f->se->fd=pipefd[1];uint64_t ino=wire_lookup(f,pipefd[0],"old");hide_target=find_node(f,"/old");
	check(ino&&!wire_open(f,pipefd[0],ino)&&!wire_unlink_error(f,pipefd[0],"old")&&hide_target&&hide_target->cleanup_pending,
		"an open unlink marks its hidden backing for cleanup");
	hidden_saved[0]=0;if(hide_target)strcpy(hidden_saved,hide_target->path);
	hide_cleanup_fail=true;int r=wire_release_error(f,pipefd[0],ino);
	check(r==-EIO&&hide_target&&find_node(f,hide_target->path)&&hide_target->cleanup_pending,
		"failed hidden cleanup retains the node for a later retry");
	struct stat st;int cleanup_stat=hidden_saved[0]?hide_stat(hidden_saved,&st):-1;
	check(cleanup_stat==0,"the failed hidden cleanup leaves its backing file visible");
	fuse_forget_in forget={.nlookup=1};dispatch(f,FUSE_FORGET,ino,&forget,sizeof(forget),NULL);
	check(hidden_saved[0]&&hide_stat(hidden_saved,&st)<0&&!find_node(f,hidden_saved)&&!fuse_node_id(f,ino),
		"FORGET retries hidden cleanup and releases the node only after success");
	close(pipefd[0]);fuse_destroy(f);f=NULL;unlink(HIDE_ROOT "/old");

	fd=open(HIDE_ROOT "/old",O_CREAT|O_RDWR,0600);
	if(fd>=0)write(fd,"old",3);
	if(fd>=0)close(fd);
	struct fuse_operations operations=hide_ops;operations.unlink=NULL;
	f=fuse_new(&args,&operations,sizeof(operations),NULL);if(!f||pipe(pipefd)){check(false,"create missing unlink callback session");goto out;}
	f->se->fd=pipefd[1];ino=wire_lookup(f,pipefd[0],"old");hide_target=find_node(f,"/old");
	check(ino&&!wire_open(f,pipefd[0],ino),"open a target before missing callback validation");
	check(wire_unlink_error(f,pipefd[0],"old")==-ENOSYS&&hide_target&&!strcmp(hide_target->path,"/old")&&
		file_equals(HIDE_ROOT "/old","old"),"unlink without a cleanup callback refuses to create a permanent hidden file");
	wire_release(f,pipefd[0],ino);close(pipefd[0]);fuse_destroy(f);f=NULL;
out:
	fuse_destroy(f);unlink(HIDE_ROOT "/old");rmdir(HIDE_ROOT);
}
static void*api_hard_init(struct fuse_conn_info*conn,struct fuse_config*cfg){
	(void)conn;cfg->hard_remove=1;return NULL;
}
static void hard_remove_open(void){
	mkdir(HIDE_ROOT,0755);int fd=open(HIDE_ROOT "/old",O_CREAT|O_RDWR,0600);
	if(fd>=0)write(fd,"old",3);
	if(fd>=0)close(fd);
	struct fuse_operations operations=hide_ops;operations.init=api_hard_init;
	struct fuse_args args=FUSE_ARGS_INIT(0,NULL);struct fuse*f=fuse_new(&args,&operations,sizeof(operations),NULL);int pipefd[2];
	if(!f||pipe(pipefd)){check(false,"create hard_remove session");return;}
	f->se->fd=pipefd[1];hide_target=NULL;fuse_init_in init={.major=7,.minor=31};
	dispatch(f,FUSE_INIT,0,&init,sizeof(init),NULL);fuse_init_out init_out;size_t init_size=0;
	check(!wire_reply(f,pipefd[0],&init_out,sizeof(init_out),&init_size)&&init_size==sizeof(init_out),
		"negotiate the hard_remove session");
	uint64_t ino=wire_lookup(f,pipefd[0],"old");hide_target=find_node(f,"/old");
	check(ino&&!wire_open(f,pipefd[0],ino),"open a target under hard_remove");
	dispatch(f,FUSE_UNLINK,1,NULL,0,"old");fuse_out_header out={0};
	check(read(pipefd[0],&out,sizeof(out))==sizeof(out)&&out.error==-EBUSY,
		"hard_remove refuses unlink while the target remains open");
	struct stat st;check(stat(HIDE_ROOT "/old",&st)==0,"hard_remove leaves the refused target in place");
	wire_release(f,pipefd[0],ino);close(pipefd[0]);fuse_destroy(f);
	unlink(HIDE_ROOT "/old");rmdir(HIDE_ROOT);
}
static void*api_plus_init(struct fuse_conn_info*conn,struct fuse_config*cfg);
static void readdirplus_capability(void){
	struct fuse_operations operations=ops;operations.init=api_plus_init;
	struct fuse_args args=FUSE_ARGS_INIT(0,NULL);struct fuse*f=fuse_new(&args,&operations,sizeof(operations),NULL);int fd[2];
	if(!f||pipe(fd)){check(false,"create READDIRPLUS capability session");return;}
	f->se->fd=fd[1];fuse_init_in in={.major=7,.minor=31,.flags=FUSE_CAP_READDIRPLUS};
	dispatch(f,FUSE_INIT,0,&in,sizeof(in),NULL);
	struct{fuse_out_header header;fuse_init_out body;}out;size_t got=0;
	while(got<sizeof(out)){ssize_t n=read(fd[0],(uint8_t*)&out+got,sizeof(out)-got);if(n<=0)break;got+=n;}
	check(got==sizeof(out)&&!(out.body.flags&FUSE_CAP_READDIRPLUS),
		"the high-level adapter clears READDIRPLUS before INIT negotiation");
	close(fd[0]);fuse_destroy(f);
}
static void*api_plus_init(struct fuse_conn_info*conn,struct fuse_config*cfg){
	(void)cfg;conn->want|=FUSE_CAP_READDIRPLUS;return NULL;
}
static int directory_sync(const char*path){
	int a=open(path,O_RDONLY|O_DIRECTORY),b=a<0?-1:openat(a,".",O_RDONLY|O_DIRECTORY);
	bool ok=a>=0&&b>=0&&fsync(a)==0;
	if(a>=0)close(a);
	ok=b>=0&&fsync(b)==0&&ok;
	if(b>=0)close(b);
	if(ok)puts("FUSE_DIRECTORY_OK");
	return ok?0:1;
}
int main(int argc,char**argv){
	if(argc==2)return directory_sync(argv[1]);
	resources();options();requests();renames();hidden_handles();hidden_name_errors();hidden_cleanup();
	hard_remove_open();readdirplus_capability();
	printf("libfuse API tests: %u passed, %u failed\n",passed,failed);return failed?1:0;
}
