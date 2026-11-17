/*
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Owners, permissions and access control lists: chmod, chown, chgrp,
 * getfacl and setfacl. Users and groups are names from /etc/passwd and
 * /etc/group, or numbers.
 */

#include"toolbox.h"
#include<getopt.h>
#include<sys/xattr.h>
#include<linux/posix_acl_xattr.h>

// every entry a list may have, and a few more to build one in
#define ACL_ENTRIES_MAX 128

// an id from a name in an /etc/passwd style file (field 2), or a number
static bool lookup_id(const char*file,const char*name,unsigned*id){
	unsigned long long number;
	char*text,*line,*save=NULL;
	bool found=false;
	if(!name||!*name)return false;
	if(parse_ull(name,&number,10)){
		if(number>UINT32_MAX-1)return false;
		*id=(unsigned)number;
		return true;
	}
	if(!(text=read_all(file,NULL)))return false;
	for(line=strtok_r(text,"\n",&save);line&&!found;line=strtok_r(NULL,"\n",&save)){
		char*colon=strchr(line,':'),*field;
		if(!colon)continue;
		*colon=0;
		if(strcmp(line,name))continue;
		// name:password:id:..., and an id there, or an empty one would read as 0, root
		if(!(field=strchr(colon+1,':'))||field[1]<'0'||field[1]>'9')continue;
		*id=(unsigned)strtoul(field+1,NULL,10);
		found=true;
	}
	free(text);
	return found;
}

/*
 * fn is given one to change as name in the folder dirfd, shown as path;
 * below says it was found on the way down, when its links must not be
 * followed, or a link put in a tree would have what it points at,
 * anywhere, changed.
 */
typedef int walk_fn(int dirfd,const char*name,const char*path,bool below,void*ctx);

/*
 * Everything in the folder fd, path as it is shown. Each is reached from
 * the folder's descriptor by its own name, and a folder is gone into only
 * as itself, O_NOFOLLOW, and the one looked at: one swapped for a link
 * meanwhile, by whoever owns the tree, is refused rather than followed to
 * wherever it points, as a path walked again from the top would be.
 */
static int walk_folder(int fd,const char*path,walk_fn*fn,void*ctx){
	char buf[1024],child[2048];
	int status=0;
	ssize_t n,off;
	while((n=getdents64(fd,buf,sizeof(buf)))>0)for(off=0;off<n;){
		struct linux_dirent64*d=(void*)(buf+off);
		struct stat st,opened;
		int sub;
		off+=d->reclen;
		if(!strcmp(d->name,".")||!strcmp(d->name,".."))continue;
		if(join_path(child,sizeof(child),path,d->name)<0){
			error_msg("%s/%s: name too long",path,d->name);
			status=1;
			continue;
		}
		if(fn(fd,d->name,child,true,ctx))status=1;
		if(fstatat(fd,d->name,&st,AT_SYMLINK_NOFOLLOW)<0||!S_ISDIR(st.st_mode))continue;
		if((sub=openat(fd,d->name,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0){
			perror_msg(child);
			status=1;
			continue;
		}
		if(fstat(sub,&opened)<0||opened.st_dev!=st.st_dev||opened.st_ino!=st.st_ino){
			error_msg("%s: changed while it was walked",child);
			status=1;
		}else if(walk_folder(sub,child,fn,ctx))status=1;
		close(sub);
	}
	if(n<0){
		perror_msg(path);
		status=1;
	}
	return status;
}

// fn on path, and with recursive on everything under it when it is a folder, not a link to one
static int walk(const char*path,bool recursive,walk_fn*fn,void*ctx){
	struct stat st;
	int fd,status=fn(AT_FDCWD,path,path,false,ctx);
	if(!recursive||lstat(path,&st)<0||!S_ISDIR(st.st_mode))return status;
	if((fd=open(path,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC))<0){
		perror_msg(path);
		return 1;
	}
	if(walk_folder(fd,path,fn,ctx))status=1;
	close(fd);
	return status;
}

typedef struct chmod_ctx{
	const char*mode;
	bool verbose,changes,quiet;
}chmod_ctx;

static int chmod_one(int dirfd,const char*name,const char*path,bool below,void*arg){
	chmod_ctx*ctx=arg;
	struct stat st;
	mode_t mode;
	int flags=below?AT_SYMLINK_NOFOLLOW:0;
	if(fstatat(dirfd,name,&st,flags)<0){
		if(!ctx->quiet)perror_msg(path);
		return 1;
	}
	// a link found in the tree is left alone, as a link has no mode of its own
	if(S_ISLNK(st.st_mode))return 0;
	if(!parse_file_mode(ctx->mode,st.st_mode&07777,S_ISDIR(st.st_mode),&mode)){
		error_msg("invalid mode '%s'",ctx->mode);
		return 1;
	}
	// in a tree, never through a link: one put there since the look is refused
	if(fchmodat(dirfd,name,mode,flags)<0){
		if(!ctx->quiet)perror_msg(path);
		return 1;
	}
	if(ctx->verbose||(ctx->changes&&mode!=(st.st_mode&07777)))
		printf("mode of '%s' changed from %04o to %04o\n",path,(unsigned)(st.st_mode&07777),(unsigned)mode);
	return 0;
}

int chmod_main(int argc,char**argv){
	chmod_ctx ctx={0};
	bool recursive=false;
	int at=1,status=0;
	// by hand: a mode such as -w looks like an option and is not one
	for(;at<argc&&argv[at][0]=='-'&&argv[at][1];at++){
		if(!strcmp(argv[at],"--")){
			at++;
			break;
		}
		if(strspn(argv[at]+1,"Rcfv")!=strlen(argv[at]+1))break;
		for(const char*c=argv[at]+1;*c;c++)switch(*c){
			case 'R':recursive=true;break;
			case 'c':ctx.changes=true;break;
			case 'f':ctx.quiet=true;break;
			default:ctx.verbose=true;break;
		}
	}
	if(argc-at<2){
		error_msg("usage: chmod [-Rcfv] MODE FILE...");
		return 1;
	}
	ctx.mode=argv[at++];
	for(;at<argc;at++)if(walk(argv[at],recursive,chmod_one,&ctx))status=1;
	return status;
}

typedef struct chown_ctx{
	uid_t uid;
	gid_t gid;
	bool nofollow,verbose,quiet;
}chown_ctx;

static int chown_one(int dirfd,const char*name,const char*path,bool below,void*arg){
	chown_ctx*ctx=arg;
	// in a tree, a link itself is given away, never what it points at
	if(fchownat(dirfd,name,ctx->uid,ctx->gid,ctx->nofollow||below?AT_SYMLINK_NOFOLLOW:0)<0){
		if(!ctx->quiet)perror_msg(path);
		return 1;
	}
	if(ctx->verbose)printf("ownership of '%s' retained or changed\n",path);
	return 0;
}

// chown and chgrp share everything but how the first operand is read
static int owner_main(int argc,char**argv,bool group_only){
	chown_ctx ctx={.uid=(uid_t)-1,.gid=(gid_t)-1};
	bool recursive=false;
	int option,status=0;
	unsigned id;
	char*spec,*colon,*group=NULL;
	optind=0;
	while((option=getopt_long(argc,argv,"Rfhv",NULL,NULL))!=-1)switch(option){
		case 'R':recursive=true;break;
		case 'f':ctx.quiet=true;break;
		case 'h':ctx.nofollow=true;break;
		case 'v':ctx.verbose=true;break;
		default:return 1;
	}
	if(argc-optind<2){
		error_msg(group_only?"usage: chgrp [-Rfhv] GROUP FILE...":"usage: chown [-Rfhv] OWNER[:GROUP] FILE...");
		return 1;
	}
	spec=argv[optind++];
	if(group_only)group=spec;
	else if((colon=strchr(spec,':'))||
		// user.group, the old way, only when the whole is no user, as john.smith may be one
		(!lookup_id("/etc/passwd",spec,&id)&&(colon=strchr(spec,'.')))){
		*colon=0;
		group=colon+1;
	}
	if(!group_only&&*spec){
		if(!lookup_id("/etc/passwd",spec,&id)){
			error_msg("invalid user '%s'",spec);
			return 1;
		}
		ctx.uid=id;
	}
	if(group&&*group){
		if(!lookup_id("/etc/group",group,&id)){
			error_msg("invalid group '%s'",group);
			return 1;
		}
		ctx.gid=id;
	}
	for(;optind<argc;optind++)if(walk(argv[optind],recursive,chown_one,&ctx))status=1;
	return status;
}

int chown_main(int argc,char**argv){
	return owner_main(argc,argv,false);
}

int chgrp_main(int argc,char**argv){
	return owner_main(argc,argv,true);
}

// ------------------------------------------------------------------ lists

typedef struct posix_acl_xattr_entry acl_entry;

typedef struct acl_list{
	size_t count;
	acl_entry ent[ACL_ENTRIES_MAX];
}acl_list;

// the three entries a mode stands for
static void acl_from_mode(acl_list*list,mode_t mode){
	list->count=3;
	list->ent[0]=(acl_entry){ACL_USER_OBJ,(uint16_t)((mode>>6)&7),ACL_UNDEFINED_ID};
	list->ent[1]=(acl_entry){ACL_GROUP_OBJ,(uint16_t)((mode>>3)&7),ACL_UNDEFINED_ID};
	list->ent[2]=(acl_entry){ACL_OTHER,(uint16_t)(mode&7),ACL_UNDEFINED_ID};
}

// a list as an extended attribute has it: 0, or -1 with errno, ENODATA for none
static int acl_read(const char*path,const char*name,acl_list*list){
	uint8_t buf[sizeof(struct posix_acl_xattr_header)+sizeof(acl_entry)*ACL_ENTRIES_MAX];
	ssize_t len=getxattr(path,name,buf,sizeof(buf));
	if(len<0)return -1;
	if((size_t)len<sizeof(struct posix_acl_xattr_header)||((size_t)len-sizeof(struct posix_acl_xattr_header))%sizeof(acl_entry)){
		errno=EINVAL;
		return -1;
	}
	list->count=((size_t)len-sizeof(struct posix_acl_xattr_header))/sizeof(acl_entry);
	memcpy(list->ent,buf+sizeof(struct posix_acl_xattr_header),list->count*sizeof(acl_entry));
	return 0;
}

static int acl_write(const char*path,const char*name,acl_list*list){
	uint8_t buf[sizeof(struct posix_acl_xattr_header)+sizeof(acl_entry)*ACL_ENTRIES_MAX];
	struct posix_acl_xattr_header h={POSIX_ACL_XATTR_VERSION};
	for(size_t index=1;index<list->count;index++){
		acl_entry entry=list->ent[index];
		size_t position=index;
		while(position&&(entry.e_tag<list->ent[position-1].e_tag||
		      (entry.e_tag==list->ent[position-1].e_tag&&entry.e_id<list->ent[position-1].e_id))){
			list->ent[position]=list->ent[position-1];
			position--;
		}
		list->ent[position]=entry;
	}
	memcpy(buf,&h,sizeof(h));
	memcpy(buf+sizeof(h),list->ent,list->count*sizeof(acl_entry));
	return setxattr(path,name,buf,posix_acl_xattr_size(list->count),0);
}

static void print_perm(uint16_t perm){
	printf("%c%c%c",perm&ACL_READ?'r':'-',perm&ACL_WRITE?'w':'-',perm&ACL_EXECUTE?'x':'-');
}

static void print_list(const acl_list*list,const char*prefix){
	uint16_t mask=7;
	for(size_t i=0;i<list->count;i++)if(list->ent[i].e_tag==ACL_MASK)mask=list->ent[i].e_perm;
	for(size_t i=0;i<list->count;i++){
		const acl_entry*e=&list->ent[i];
		const char*tag=e->e_tag==ACL_USER_OBJ||e->e_tag==ACL_USER?"user":
			e->e_tag==ACL_GROUP_OBJ||e->e_tag==ACL_GROUP?"group":
			e->e_tag==ACL_MASK?"mask":"other";
		printf("%s%s:",prefix,tag);
		if(e->e_tag==ACL_USER||e->e_tag==ACL_GROUP)printf("%u",(unsigned)e->e_id);
		putchar(':');
		print_perm(e->e_perm);
		// what the mask takes away from a named entry or the owning group
		if((e->e_tag==ACL_USER||e->e_tag==ACL_GROUP||e->e_tag==ACL_GROUP_OBJ)&&(e->e_perm&~mask)){
			printf("\t#effective:");
			print_perm(e->e_perm&mask);
		}
		putchar('\n');
	}
}

int getfacl_main(int argc,char**argv){
	bool only_default=false,only_access=false;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"ad",NULL,NULL))!=-1)switch(option){
		case 'a':only_access=true;break;
		case 'd':only_default=true;break;
		default:return 1;
	}
	if(optind>=argc){
		error_msg("usage: getfacl [-ad] FILE...");
		return 1;
	}
	for(;optind<argc;optind++){
		const char*path=argv[optind];
		acl_list list;
		struct stat st;
		if(stat(path,&st)<0){
			perror_msg(path);
			status=1;
			continue;
		}
		printf("# file: %s\n# owner: %u\n# group: %u\n",path,(unsigned)st.st_uid,(unsigned)st.st_gid);
		if(!only_default){
			if(acl_read(path,XATTR_NAME_POSIX_ACL_ACCESS,&list)<0){
				if(errno!=ENODATA){
					perror_msg(path);
					status=1;
				}
				acl_from_mode(&list,st.st_mode);
			}
			print_list(&list,"");
		}
		if(!only_access&&S_ISDIR(st.st_mode)&&!acl_read(path,XATTR_NAME_POSIX_ACL_DEFAULT,&list))
			print_list(&list,only_default?"":"default:");
		putchar('\n');
	}
	return status;
}

// one entry of a setfacl argument: [d[efault]:]u[ser]|g[roup]|m[ask]|o[ther]:[ID][:PERMS]
static bool parse_entry(char*text,bool want_perm,bool*dflt,acl_entry*e){
	char*tag=text,*id,*perm=NULL;
	*dflt=false;
	if(!strncmp(tag,"default:",8)){
		*dflt=true;
		tag+=8;
	}else if(!strncmp(tag,"d:",2)){
		*dflt=true;
		tag+=2;
	}
	if(!(id=strchr(tag,':')))return false;
	*id++=0;
	if((perm=strchr(id,':')))*perm++=0;
	if(!strcmp(tag,"u")||!strcmp(tag,"user"))e->e_tag=*id?ACL_USER:ACL_USER_OBJ;
	else if(!strcmp(tag,"g")||!strcmp(tag,"group"))e->e_tag=*id?ACL_GROUP:ACL_GROUP_OBJ;
	else if(!strcmp(tag,"m")||!strcmp(tag,"mask"))e->e_tag=ACL_MASK;
	else if(!strcmp(tag,"o")||!strcmp(tag,"other"))e->e_tag=ACL_OTHER;
	else return false;
	e->e_id=ACL_UNDEFINED_ID;
	if(e->e_tag==ACL_USER||e->e_tag==ACL_GROUP){
		unsigned value;
		if(!lookup_id(e->e_tag==ACL_USER?"/etc/passwd":"/etc/group",id,&value))return false;
		e->e_id=value;
	}else if(*id)return false;
	e->e_perm=0;
	if(!want_perm)return !perm||!*perm;
	if(!perm||!*perm)return false;
	for(;*perm;perm++)switch(*perm){
		case 'r':e->e_perm|=ACL_READ;break;
		case 'w':e->e_perm|=ACL_WRITE;break;
		case 'x':e->e_perm|=ACL_EXECUTE;break;
		case '-':break;
		default:
			if(*perm<'0'||*perm>'7'||perm[1])return false;
			e->e_perm=(uint16_t)(*perm-'0');
		break;
	}
	return true;
}

static acl_entry*find_entry(acl_list*list,uint16_t tag,uint32_t id){
	for(size_t i=0;i<list->count;i++)
		if(list->ent[i].e_tag==tag&&(list->ent[i].e_id==id||(tag!=ACL_USER&&tag!=ACL_GROUP)))return &list->ent[i];
	return NULL;
}

/*
 * The mask is what the group class may have at most: with named entries
 * there must be one, which unless it was given is their union.
 */
static void fix_mask(acl_list*list,bool given){
	uint16_t all=0;
	bool named=false;
	acl_entry*mask;
	for(size_t i=0;i<list->count;i++){
		uint16_t tag=list->ent[i].e_tag;
		if(tag==ACL_USER||tag==ACL_GROUP)named=true;
		if(tag==ACL_USER||tag==ACL_GROUP||tag==ACL_GROUP_OBJ)all|=list->ent[i].e_perm;
	}
	mask=find_entry(list,ACL_MASK,0);
	if(!named&&mask&&!given){
		*mask=list->ent[--list->count];
		return;
	}
	if(!named)return;
	if(!mask&&list->count<ACL_ENTRIES_MAX){
		mask=&list->ent[list->count++];
		*mask=(acl_entry){ACL_MASK,0,ACL_UNDEFINED_ID};
		given=false;
	}
	if(mask&&!given)mask->e_perm=all;
}

typedef struct setfacl_op{
	char kind;
	char*arg;
}setfacl_op;

static int setfacl_file(const char*path,const setfacl_op*ops,size_t nops,bool to_default){
	// too big for the stack with the buffers below it
	static acl_list lists[2];
	bool loaded[2]={false,false},dirty[2]={false,false},mask_given[2]={false,false},removed[2]={false,false};
	static const char*const names[2]={XATTR_NAME_POSIX_ACL_ACCESS,XATTR_NAME_POSIX_ACL_DEFAULT};
	struct stat st;
	if(stat(path,&st)<0){
		perror_msg(path);
		return 1;
	}
	for(size_t i=0;i<nops;i++){
		const setfacl_op*op=&ops[i];
		if(op->kind=='b'||op->kind=='k'){
			for(int which=op->kind=='b'?0:1;which<2;which++){
				removed[which]=true;
				dirty[which]=false;
				loaded[which]=false;
			}
			continue;
		}
		// all of it, however long: one cut short would name another entry
		char*copy=strdup(op->arg),*save=NULL;
		if(!copy){
			perror_msg(NULL);
			return 1;
		}
		for(char*one=strtok_r(copy,",",&save);one;one=strtok_r(NULL,",",&save)){
			acl_entry e,*at;
			bool dflt;
			int which;
			if(!parse_entry(one,op->kind!='x',&dflt,&e)){
				error_msg("invalid entry '%s'",one);
				free(copy);
				return 1;
			}
			which=(dflt||to_default)?1:0;
			if(!loaded[which]){
				// a new default list starts from the base entries the mode says
				if(removed[which]||acl_read(path,names[which],&lists[which])<0)acl_from_mode(&lists[which],st.st_mode);
				loaded[which]=true;
				removed[which]=false;
			}
			if(e.e_tag==ACL_MASK)mask_given[which]=op->kind!='x';
			at=find_entry(&lists[which],e.e_tag,e.e_id);
			if(op->kind=='x'){
				if(at)*at=lists[which].ent[--lists[which].count];
			}else if(at)at->e_perm=e.e_perm;
			else if(lists[which].count<ACL_ENTRIES_MAX)lists[which].ent[lists[which].count++]=e;
			dirty[which]=true;
		}
		free(copy);
	}
	for(int which=0;which<2;which++){
		if(removed[which]&&removexattr(path,names[which])<0&&errno!=ENODATA){
			perror_msg(path);
			return 1;
		}
		if(!dirty[which])continue;
		fix_mask(&lists[which],mask_given[which]);
		if(acl_write(path,names[which],&lists[which])<0){
			perror_msg(path);
			return 1;
		}
	}
	return 0;
}

int setfacl_main(int argc,char**argv){
	setfacl_op ops[32];
	size_t nops=0;
	bool to_default=false;
	int option,status=0;
	optind=0;
	while((option=getopt_long(argc,argv,"m:x:bkd",NULL,NULL))!=-1){
		if(nops>=ARRAY_SIZE(ops)){
			error_msg("too many operations");
			return 1;
		}
		switch(option){
			case 'm':case 'x':ops[nops++]=(setfacl_op){(char)option,optarg};break;
			case 'b':case 'k':ops[nops++]=(setfacl_op){(char)option,NULL};break;
			case 'd':to_default=true;break;
			default:return 1;
		}
	}
	if(!nops||optind>=argc){
		error_msg("usage: setfacl [-bkd] [-m ACL] [-x ACL] FILE...");
		return 1;
	}
	for(;optind<argc;optind++)if(setfacl_file(argv[optind],ops,nops,to_default))status=1;
	return status;
}
