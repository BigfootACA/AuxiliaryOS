/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"confd.h"
#include<ctype.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<strings.h>
#include<sys/stat.h>
#include<unistd.h>

static const char*file_format(const char*path,const char*format){
	if(!format){
		format=strrchr(path,'.');
		if(format)format++;
	}
	if(format&&!strcmp(format,"yml"))format="yaml";
	if(!format||(strcmp(format,"conf")&&strcmp(format,"json")&&strcmp(format,"yaml"))){
		errno=EINVAL;return NULL;
	}
	return format;
}

static void loaded(confd_node*n,bool include){
	n->runtime=false;n->include=include;
	for(size_t i=0;i<n->count;i++)loaded(n->children[i],include);
}

static void clear_runtime(confd_node*n){
	n->runtime=false;
	for(size_t i=0;i<n->count;i++)clear_runtime(n->children[i]);
}

static void encode_node(confd_node*n,ipcbus_writer*w){
	ipcbus_write_array_begin(w);
	ipcbus_write_int(w,n->uid);ipcbus_write_int(w,n->gid);ipcbus_write_int(w,n->mode);
	ipcbus_write_bool(w,n->save);ipcbus_write_bool(w,n->include);
	ipcbus_write_bool(w,n->deleted);ipcbus_write_int(w,n->schema);
	ipcbus_write_bool(w,n->directory);
	if(n->directory){
		ipcbus_write_map_begin(w);
		for(size_t i=0;i<n->count;i++){
			confd_node*c=n->children[i];
			if(!c->save||(!c->directory&&c->include&&!c->runtime))continue;
			ipcbus_write_key(w,c->name);encode_node(c,w);
		}
		ipcbus_write_map_end(w);
	}else if(n->deleted)ipcbus_write_null(w);
	else ipcbus_value_write(n->value,w);
	ipcbus_write_array_end(w);
}

static confd_node*decode_node(const char*name,ipcbus_view v,unsigned depth){
	confd_node*n=NULL;
	int64_t uid,gid,mode,schema;
	bool save,include,deleted,dir;
	ipcbus_view data=ipcbus_view_at(v,8);
	if(depth>CONFD_MAX_DEPTH||ipcbus_view_type(v)!=IPCBUS_TYPE_ARRAY||ipcbus_view_count(v)!=9||
		!ipcbus_view_int(ipcbus_view_at(v,0),&uid)||uid<0||uid>UINT32_MAX||
		!ipcbus_view_int(ipcbus_view_at(v,1),&gid)||gid<0||gid>UINT32_MAX||
		!ipcbus_view_int(ipcbus_view_at(v,2),&mode)||mode<0||mode>0777||
		!ipcbus_view_bool(ipcbus_view_at(v,3),&save)||
		!ipcbus_view_bool(ipcbus_view_at(v,4),&include)||
		!ipcbus_view_bool(ipcbus_view_at(v,5),&deleted)||
		!ipcbus_view_int(ipcbus_view_at(v,6),&schema)||schema< -1||schema>IPCBUS_TYPE_MAP||
		!ipcbus_view_bool(ipcbus_view_at(v,7),&dir)||
		(dir&&ipcbus_view_type(data)!=IPCBUS_TYPE_MAP)||
		(!deleted&&schema&&schema!=(dir?-1:(int)ipcbus_view_type(data)))){
		errno=EINVAL;return NULL;
	}
	if(!(n=confd_node_new(name,dir)))return NULL;
	n->uid=uid;n->gid=gid;n->mode=mode;n->save=save;n->include=include;n->deleted=deleted;n->schema=schema;
	if(!dir){
		if(!deleted&&!(n->value=ipcbus_value_from_view(data)))goto fail;
	}else for(size_t i=0;i<ipcbus_view_count(data);i++){
		const char*key=ipcbus_view_key_at(data,i,NULL);
		char path[CONF_PATH_MAX];
		confd_node*c;
		if(strlen(key)+2>sizeof(path)){errno=EINVAL;goto fail;}
		path[0]='/';strcpy(path+1,key);
		if(!confd_path_valid(path)||strchr(key,'/')){errno=EINVAL;goto fail;}
		if(!(c=decode_node(key,ipcbus_view_at(data,i),depth+1)))goto fail;
		if(confd_insert(n,c)<0){confd_node_free(c);goto fail;}
	}
	return n;
fail:
	confd_node_free(n);return NULL;
}

static int document(confd_store*s,const char*text,size_t size,const char*format,bool defaults,bool include){
	ipcbus_value*v=confd_parse(text,size,format);
	ipcbus_writer w;
	confd_store input={.secrets=s->secrets};
	ipcbus_view root,tree;
	int r=-1,saved;
	if(!v)return -1;
	ipcbus_writer_init(&w,NULL,0);
	if(confd_result(ipcbus_value_write(v,&w))<0)goto done;
	root=ipcbus_view_root(w.buf,w.len,NULL);
	tree=ipcbus_view_get(root,"$confd");
	if(tree.at){
		if(ipcbus_view_count(root)!=1){errno=EINVAL;goto done;}
		if(!(input.root=decode_node("",tree,0)))goto done;
		if(!input.root->directory||input.root->deleted){errno=EINVAL;goto done;}
		if(include)loaded(input.root,true);
	}else{
		if(ipcbus_view_type(root)!=IPCBUS_TYPE_MAP){errno=EINVAL;goto done;}
		if(confd_set(&input,"/",root,true)<0)goto done;
		loaded(input.root,include);
		input.root->mode=0755;
	}
	r=confd_merge(s,input.root,defaults);
done:
	saved=errno;confd_clear(&input);ipcbus_writer_fini(&w);ipcbus_value_free(v);errno=saved;return r;
}

static int load_path(confd_store*s,const char*path,const char*format,bool defaults,bool include,unsigned depth,size_t*bytes);

static char*trim(char*s){
	while(isspace((unsigned char)*s))s++;
	for(char*end=s+strlen(s);end>s&&isspace((unsigned char)end[-1]);)*--end=0;
	return s;
}

static int dotted(char*out,size_t len,const char*prefix,const char*key){
	int n=snprintf(out,len,"%s/%s",prefix,key);
	if(n<0||(size_t)n>=len){errno=E2BIG;return -1;}
	for(char*p=out;*p;p++)if(*p=='.')*p='/';
	if(!confd_path_valid(out)){errno=EINVAL;return -1;}
	return 0;
}

static ipcbus_value*scalar(char*text){
	char*end;
	int64_t value;
	size_t n=strlen(text);
	if(n>=2&&(text[0]=='\''||text[0]=='"')){
		if(text[n-1]!=text[0]){errno=EINVAL;return NULL;}
		if(text[0]=='"')return confd_parse(text,n,"json");
		text[n-1]=0;
		char*out=text+1;
		for(char*p=text+1;*p;p++){
			if(*p=='\\')switch(*++p){
			case '\\':case '\'':case '"':*out++=*p;break;
			case 'n':*out++='\n';break;
			case 'r':*out++='\r';break;
			case 't':*out++='\t';break;
			case 'b':*out++='\b';break;
			case 'f':*out++='\f';break;
			case 'a':*out++='\a';break;
			case 'v':*out++='\v';break;
			default:errno=EINVAL;return NULL;
			}else *out++=*p;
		}
		*out=0;
		return ipcbus_value_string(text+1);
	}
	if(!strcasecmp(text,"true")||!strcasecmp(text,"yes")||!strcasecmp(text,"on"))return ipcbus_value_bool(true);
	if(!strcasecmp(text,"false")||!strcasecmp(text,"no")||!strcasecmp(text,"off"))return ipcbus_value_bool(false);
	errno=0;value=strtoll(text,&end,0);
	if(errno||end==text||*end){errno=errno?:EINVAL;return NULL;}
	return ipcbus_value_int(value);
}

static __attribute__((noinline)) int conf_text(confd_store*s,char*text,const char*file,
	bool defaults,bool include,unsigned depth,size_t*bytes){
	char prefix[CONF_PATH_MAX]="",path[CONF_PATH_MAX],*save=NULL;
	size_t levels[CONFD_MAX_DEPTH],level=0;
	confd_store input={0};
	int r=-1,saved;
	for(char*line=strtok_r(text,"\n",&save);line;line=strtok_r(NULL,"\n",&save)){
		char*p=trim(line),*eq,*end;
		ipcbus_value*v;
		ipcbus_writer w;
		if(!*p||*p=='#'||!strncmp(p,"//",2))continue;
		if(!strncmp(p,"!include ",9)){
			char*name=trim(p+9),*full=NULL;
			if(*name=='/')full=strdup(name);
			else if(asprintf(&full,"%.*s/%s",(int)(strrchr(file,'/')-file),file,name)<0)goto done;
			if(!full)goto done;
			r=load_path(&input,full,NULL,defaults,true,depth+1,bytes);
			free(full);if(r<0)goto done;r=-1;continue;
		}
		if(!strncmp(p,"!tree ",6)){
			if(document(&input,p+6,strlen(p+6),"json",defaults,include)<0)goto done;
			continue;
		}
		if(!strcmp(p,"}")){
			if(!level){errno=EINVAL;goto done;}
			prefix[levels[--level]]=0;continue;
		}
		eq=strchr(p,'=');end=p+strlen(p);
		if(!eq&&end>p&&end[-1]=='{'){
			end[-1]=0;
			if(level>=CONFD_MAX_DEPTH){errno=E2BIG;goto done;}
			levels[level++]=strlen(prefix);
			if(dotted(path,sizeof(path),prefix,trim(p))<0)goto done;
			strcpy(prefix,path);continue;
		}
		if(eq)*eq++=0;
		if(dotted(path,sizeof(path),prefix,trim(p))<0)goto done;
		if(!eq){
			/* A bare key is a deletion, including a default not loaded yet. */
			v=ipcbus_value_null();
		}else v=scalar(trim(eq));
		if(!v)goto done;
		ipcbus_writer_init(&w,NULL,0);
		r=confd_result(ipcbus_value_write(v,&w));
		if(!r)r=confd_set(&input,path,ipcbus_view_root(w.buf,w.len,NULL),false);
		ipcbus_writer_fini(&w);ipcbus_value_free(v);
		if(!r&&!eq)r=confd_delete(&input,path);
		if(r<0)goto done;
		clear_runtime(input.root);
		confd_node*node=confd_lookup(&input,path,0);
		if(node)node->include=include;
		r=-1;
	}
	if(level){errno=EINVAL;goto done;}
	if(!input.root){r=0;goto done;}
	input.root->mode=0755;
	r=confd_merge(s,input.root,defaults);
done:
	saved=errno;confd_clear(&input);errno=saved;return r;
}

static int compare(const void*a,const void*b){
	return strcmp(*(char*const*)a,*(char*const*)b);
}

static __attribute__((noinline)) int load_directory_fd(confd_store*s,const char*path,
	int fd,bool defaults,bool include,unsigned depth,size_t*bytes){
	struct entry{uint64_t ino;int64_t off;uint16_t reclen;uint8_t type;char name[];};
	union{uint64_t align;char bytes[1024];}buf;
	char**names=NULL;
	size_t count=0;
	ssize_t n;
	int r=-1,saved;
	while((n=getdents64(fd,buf.bytes,sizeof(buf.bytes)))>0){
		for(ssize_t off=0;off<n;){
			struct entry*d=(void*)(buf.bytes+off);
			size_t base=offsetof(struct entry,name);
			char**next;
			if((size_t)(n-off)<base+1||d->reclen<base+1||d->reclen>n-off||
				!memchr(d->name,0,d->reclen-base)){errno=EIO;goto done;}
			off+=d->reclen;
			if(!file_format(d->name,NULL))continue;
			if((count+1)*sizeof(*names)>CONFD_MAX_STORE){errno=E2BIG;goto done;}
			if(!(next=realloc(names,(count+1)*sizeof(*names))))goto done;
			names=next;if(!(names[count]=strdup(d->name)))goto done;count++;
		}
	}
	if(n<0)goto done;
	qsort(names,count,sizeof(*names),compare);
	r=0;
	for(size_t i=0;i<count;i++){
		char*full=NULL;
		if(asprintf(&full,"%s/%s",path,names[i])<0){r=-1;break;}
		r=load_path(s,full,NULL,defaults,include,depth+1,bytes);
		free(full);if(r<0)break;
	}
done:
	saved=errno;for(size_t i=0;i<count;i++)free(names[i]);free(names);close(fd);errno=saved;return r;
}

static int load_path(confd_store*s,const char*path,const char*format,bool defaults,bool include,unsigned depth,size_t*bytes){
	struct stat st;
	FILE*file=NULL;
	char*text=NULL;
	size_t n;
	int fd=-1,r=-1,saved;
	if(depth>=8){errno=ELOOP;return -1;}
	if((fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW))<0)return -1;
	if(fstat(fd,&st)<0)goto done;
	if(S_ISDIR(st.st_mode)){
		r=load_directory_fd(s,path,fd,defaults,include,depth,bytes);fd=-1;goto done;
	}
	if(!S_ISREG(st.st_mode)){errno=EINVAL;goto done;}
	if(!(format=file_format(path,format)))goto done;
	if(st.st_size<0||(uint64_t)st.st_size>CONFD_MAX_TEXT-*bytes){errno=E2BIG;goto done;}
	if(!(file=fdopen(fd,"r")))goto done;
	fd=-1;
	if(!(text=malloc((size_t)st.st_size+2)))goto done;
	n=fread(text,1,(size_t)st.st_size+1,file);
	if(ferror(file)){errno=EIO;goto done;}
	if(n!=(size_t)st.st_size||memchr(text,0,n)){errno=EINVAL;goto done;}
	text[n]=0;*bytes+=n;
	r=!strcmp(format,"conf")?conf_text(s,text,path,defaults,include,depth,bytes):
		document(s,text,n,format,defaults,include);
done:
	saved=errno;
	if(text){explicit_bzero(text,(size_t)st.st_size+2);free(text);}
	if(file)fclose(file);
	if(fd>=0)close(fd);
	errno=saved;return r;
}

int confd_load(confd_store*s,const char*path,const char*format,bool defaults,bool include){
	confd_store next;
	size_t bytes=0;
	int r,saved;
	if(!path||path[0]!='/'){errno=EINVAL;return -1;}
	if(confd_clone(s,&next)<0)return -1;
	r=load_path(&next,path,format,defaults,include,0,&bytes);
	if(!r)r=confd_commit(s,&next);
	saved=errno;confd_clear(&next);errno=saved;return r;
}

// whether text gives the same value again when it is loaded
static int reads_back(const char*text,const char*format,const ipcbus_writer*saved){
	ipcbus_value*v=confd_parse(text,strlen(text),format);
	ipcbus_writer w;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	r=v?confd_result(ipcbus_value_write(v,&w)):-1;
	if(!r&&(w.len!=saved->len||memcmp(w.buf,saved->buf,w.len))){errno=EILSEQ;r=-1;}
	ipcbus_writer_fini(&w);ipcbus_value_free(v);
	return r;
}

int confd_save(confd_store*s,const char*path,const char*format){
	ipcbus_writer w;
	ipcbus_value*v=NULL;
	const char*encoding;
	char*text=NULL,*temporary=NULL,*parent=NULL,*slash;
	FILE*file=NULL;
	int fd=-1,dir=-1,r=-1,saved;
	if(!path||path[0]!='/'||!(format=file_format(path,format))){errno=EINVAL;return -1;}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_key(&w,"$confd");
	if(!s->root){
		confd_store empty={0};
		if(confd_clone(s,&empty)<0)goto done;
		encode_node(empty.root,&w);confd_clear(&empty);
	}else{
		confd_node root=*s->root;
		if(!root.save)root.count=0;
		encode_node(&root,&w);
	}
	ipcbus_write_map_end(&w);
	if(w.error){errno=w.error;goto done;}
	encoding=!strcmp(format,"conf")?"json":format;
	// a file that cannot be loaded would take every setting with it
	if(!(v=ipcbus_value_from_view(ipcbus_view_root(w.buf,w.len,NULL)))||
		!(text=confd_format(v,encoding))||reads_back(text,encoding,&w)<0)goto done;
	if(asprintf(&temporary,"%s.tmp.XXXXXX",path)<0||!(parent=strdup(path)))goto done;
	slash=strrchr(parent,'/');if(slash==parent)slash[1]=0;else *slash=0;
	if((dir=open(parent,O_RDONLY|O_DIRECTORY|O_CLOEXEC))<0||(fd=mkstemp(temporary))<0)goto done;
	if(!(file=fdopen(fd,"w")))goto done;
	fd=-1;
	if((!strcmp(format,"conf")&&fputs("!tree ",file)<0)||fputs(text,file)<0||fputc('\n',file)<0||
		fflush(file)<0||fsync(fileno(file))<0)goto done;
	if(fclose(file)<0){file=NULL;goto done;}file=NULL;
	if(rename(temporary,path)<0||fsync(dir)<0)goto done;
	r=0;
done:
	saved=errno?:EIO;
	if(file)fclose(file);
	if(fd>=0)close(fd);
	if(dir>=0)close(dir);
	if(temporary&&r<0)unlink(temporary);
	free(temporary);free(parent);free(text);ipcbus_value_free(v);ipcbus_writer_fini(&w);errno=saved;return r;
}
