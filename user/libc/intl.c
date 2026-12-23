/*
 * Message catalogs (gettext) and the LC_MESSAGES locale that picks them.
 *
 * A catalog is a GNU .mo file, mapped once and kept for the life of the
 * process: a string gettext returned may still be held after the locale
 * changes, so no catalog is ever unmapped.
 */
#include<libintl.h>
#include<locale.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<errno.h>
#include<fcntl.h>
#include<unistd.h>
#include<pthread.h>
#include<sys/mman.h>
#include<sys/stat.h>

#define INTL_DIR "/usr/share/locale"
#define INTL_NAME_MAX 64
#define INTL_DOMAIN_MAX 255
/* A longer catalog path is not looked for; user stacks are kept under 4 KiB a frame. */
#define INTL_PATH_MAX 1024
#define INTL_MO_MAGIC 0x950412deU
/* The header, which the smallest catalog still has. */
#define INTL_MO_MIN 28
/* A plural expression nests no deeper than this; a catalog asking for more gets form 0. */
#define INTL_PLURAL_DEPTH 32

typedef struct intl_catalog{
	struct intl_catalog*next;
	char*path;
	const uint8_t*map;
	size_t size;
	bool swap;
	unsigned long nplurals;
	/* The plural= expression in the header, ending at ';' or a newline. */
	const char*plural;
}intl_catalog;

typedef struct intl_domain{
	struct intl_domain*next;
	char*name;
	char*dir;
	/* Catalogs the program added, with the language as path. */
	intl_catalog*added;
	/* The added catalog and the file for the locale as of generation; NULL when none was found. */
	intl_catalog*own,*catalog;
	unsigned generation;
}intl_domain;

static pthread_mutex_t intl_lock=PTHREAD_MUTEX_INITIALIZER;
static intl_domain*intl_domains;
static intl_catalog*intl_catalogs;
static char intl_current[INTL_DOMAIN_MAX+1]="messages";
static char intl_messages[INTL_NAME_MAX]="C";
/* Changes whenever the locale or a binding does, so each domain looks its catalog up again. */
static unsigned intl_generation=1;

static struct lconv intl_lconv={
	.decimal_point=".",
	.thousands_sep="",
	.grouping="",
	.int_curr_symbol="",
	.currency_symbol="",
	.mon_decimal_point="",
	.mon_thousands_sep="",
	.mon_grouping="",
	.positive_sign="",
	.negative_sign="",
	.int_frac_digits=CHAR_MAX,
	.frac_digits=CHAR_MAX,
	.p_cs_precedes=CHAR_MAX,
	.p_sep_by_space=CHAR_MAX,
	.n_cs_precedes=CHAR_MAX,
	.n_sep_by_space=CHAR_MAX,
	.p_sign_posn=CHAR_MAX,
	.n_sign_posn=CHAR_MAX,
	.int_p_cs_precedes=CHAR_MAX,
	.int_p_sep_by_space=CHAR_MAX,
	.int_n_cs_precedes=CHAR_MAX,
	.int_n_sep_by_space=CHAR_MAX,
	.int_p_sign_posn=CHAR_MAX,
	.int_n_sign_posn=CHAR_MAX,
};

struct lconv*localeconv(void){
	return &intl_lconv;
}

static bool intl_is_c(const char*name){
	return !name[0]||!strcmp(name,"C")||!strcmp(name,"POSIX");
}

/* A locale name becomes part of a path, so it may not climb out of the catalog directory. */
static bool intl_valid_name(const char*name){
	size_t length=strlen(name);
	return length<INTL_NAME_MAX&&!strchr(name,'/')&&strcmp(name,".")&&strcmp(name,"..");
}

static const char*intl_environment(int category){
	const char*value;
	if((value=getenv("LC_ALL"))&&value[0])return value;
	if(category==LC_MESSAGES&&(value=getenv("LC_MESSAGES"))&&value[0])return value;
	if((value=getenv("LANG"))&&value[0])return value;
	return "C";
}

char*setlocale(int category,const char*locale){
	static char result[INTL_NAME_MAX];
	if(category<LC_CTYPE||category>LC_ALL){errno=EINVAL;return NULL;}
	pthread_mutex_lock(&intl_lock);
	if(locale){
		if(!locale[0])locale=intl_environment(category);
		if(!intl_valid_name(locale)){
			pthread_mutex_unlock(&intl_lock);
			errno=EINVAL;
			return NULL;
		}
		if((category==LC_MESSAGES||category==LC_ALL)&&strcmp(intl_messages,locale)){
			strlcpy(intl_messages,locale,sizeof(intl_messages));
			intl_generation++;
		}
	}
	/* Every category but LC_MESSAGES behaves as C; LC_ALL reports the one that does not. */
	strlcpy(result,category==LC_MESSAGES||category==LC_ALL?intl_messages:"C",sizeof(result));
	pthread_mutex_unlock(&intl_lock);
	return result;
}

static inline uint32_t intl_word(const intl_catalog*catalog,size_t index){
	uint32_t value;
	memcpy(&value,catalog->map+index*4,4);
	return catalog->swap?__builtin_bswap32(value):value;
}

/* The string at table entry index: false unless it lies in the file and ends in a NUL. */
static bool intl_entry(const intl_catalog*catalog,uint32_t table,uint32_t index,const char**text,uint32_t*length){
	uint32_t at=table/4+index*2,size,offset;
	if((size_t)at+1>=catalog->size/4)return false;
	size=intl_word(catalog,at),offset=intl_word(catalog,at+1);
	if(offset>=catalog->size||size>=catalog->size-offset||catalog->map[offset+size])return false;
	*text=(const char*)catalog->map+offset,*length=size;
	return true;
}

/* The translation of msgid, by binary search of the sorted originals, as musl does. */
static const char*intl_lookup(const intl_catalog*catalog,const char*msgid,uint32_t*length){
	uint32_t count=intl_word(catalog,2),originals=intl_word(catalog,3),translations=intl_word(catalog,4);
	uint32_t low=0,high=count;
	if((originals|translations)%4)return NULL;
	while(low<high){
		uint32_t middle=low+(high-low)/2,size;
		const char*original;
		int sign;
		if(!intl_entry(catalog,originals,middle,&original,&size))return NULL;
		if(!(sign=strcmp(msgid,original))){
			const char*text;
			if(!intl_entry(catalog,translations,middle,&text,length))return NULL;
			return text;
		}
		if(sign<0)high=middle;
		else low=middle+1;
	}
	return NULL;
}

typedef struct intl_parser{
	const char*at;
	unsigned long n;
	unsigned depth;
	bool failed;
}intl_parser;

static unsigned long intl_ternary(intl_parser*parser);

static void intl_space(intl_parser*parser){
	while(*parser->at==' '||*parser->at=='\t')parser->at++;
}

static bool intl_take(intl_parser*parser,const char*token){
	size_t length=strlen(token);
	intl_space(parser);
	if(strncmp(parser->at,token,length))return false;
	/* "<" must not take the first half of "<=", nor "!" of "!=". */
	if(length==1&&strchr("<>!=",token[0])&&parser->at[1]=='=')return false;
	parser->at+=length;
	return true;
}

static unsigned long intl_primary(intl_parser*parser){
	unsigned long value=0;
	intl_space(parser);
	if(intl_take(parser,"!"))return !intl_primary(parser);
	if(intl_take(parser,"(")){
		value=intl_ternary(parser);
		if(!intl_take(parser,")"))parser->failed=true;
		return value;
	}
	if(*parser->at=='n'){
		parser->at++;
		return parser->n;
	}
	if(*parser->at<'0'||*parser->at>'9'){
		parser->failed=true;
		return 0;
	}
	while(*parser->at>='0'&&*parser->at<='9')value=value*10+(unsigned long)(*parser->at++-'0');
	return value;
}

static unsigned long intl_product(intl_parser*parser){
	unsigned long value=intl_primary(parser),right;
	for(;;){
		if(intl_take(parser,"*"))value*=intl_primary(parser);
		else if(intl_take(parser,"/"))value=(right=intl_primary(parser))?value/right:0;
		else if(intl_take(parser,"%"))value=(right=intl_primary(parser))?value%right:0;
		else return value;
	}
}

static unsigned long intl_sum(intl_parser*parser){
	unsigned long value=intl_product(parser);
	for(;;){
		if(intl_take(parser,"+"))value+=intl_product(parser);
		else if(intl_take(parser,"-"))value-=intl_product(parser);
		else return value;
	}
}

static unsigned long intl_relation(intl_parser*parser){
	unsigned long value=intl_sum(parser);
	for(;;){
		if(intl_take(parser,"<="))value=value<=intl_sum(parser);
		else if(intl_take(parser,">="))value=value>=intl_sum(parser);
		else if(intl_take(parser,"<"))value=value<intl_sum(parser);
		else if(intl_take(parser,">"))value=value>intl_sum(parser);
		else return value;
	}
}

static unsigned long intl_equality(intl_parser*parser){
	unsigned long value=intl_relation(parser);
	for(;;){
		if(intl_take(parser,"=="))value=value==intl_relation(parser);
		else if(intl_take(parser,"!="))value=value!=intl_relation(parser);
		else return value;
	}
}

static unsigned long intl_and(intl_parser*parser){
	unsigned long value=intl_equality(parser);
	while(intl_take(parser,"&&")){
		unsigned long right=intl_equality(parser);
		value=value&&right;
	}
	return value;
}

static unsigned long intl_or(intl_parser*parser){
	unsigned long value=intl_and(parser);
	while(intl_take(parser,"||")){
		unsigned long right=intl_and(parser);
		value=value||right;
	}
	return value;
}

/* Both branches are parsed, so the text after them is reached either way. */
static unsigned long intl_ternary(intl_parser*parser){
	unsigned long value,yes,no;
	if(++parser->depth>INTL_PLURAL_DEPTH){
		parser->failed=true;
		return 0;
	}
	value=intl_or(parser);
	if(intl_take(parser,"?")){
		yes=intl_ternary(parser);
		if(!intl_take(parser,":"))parser->failed=true;
		no=intl_ternary(parser);
		value=value?yes:no;
	}
	parser->depth--;
	return value;
}

static unsigned long intl_plural_form(const intl_catalog*catalog,unsigned long n){
	intl_parser parser={.at=catalog->plural,.n=n};
	unsigned long form;
	if(!catalog->plural)return n!=1;
	form=intl_ternary(&parser);
	intl_space(&parser);
	if(parser.failed||(*parser.at&&*parser.at!=';'&&*parser.at!='\n'&&*parser.at!='\r'))return 0;
	return form<catalog->nplurals?form:0;
}

/* Plural-Forms from the header, the translation of "": nplurals=N; plural=EXPRESSION; */
static void intl_read_header(intl_catalog*catalog){
	const char*header,*line,*end,*field;
	uint32_t length;
	catalog->nplurals=2;
	if(!(header=intl_lookup(catalog,"",&length)))return;
	for(line=header;*line;line=*end?end+1:end){
		end=strchrnul(line,'\n');
		if(strncmp(line,"Plural-Forms:",13))continue;
		if((field=strstr(line,"nplurals="))&&field<end)
			catalog->nplurals=strtoul(field+9,NULL,10)?:1;
		/* "nplurals=" does not hold "plural=", so this finds the expression. */
		if((field=strstr(line,"plural="))&&field<end)catalog->plural=field+7;
		return;
	}
}

/* A catalog of the size bytes at map, which stay the caller's when this fails. */
static intl_catalog*intl_catalog_new(const char*path,const void*map,size_t size){
	intl_catalog*catalog;
	uint32_t magic;
	memcpy(&magic,map,4);
	if(magic!=INTL_MO_MAGIC&&__builtin_bswap32(magic)!=INTL_MO_MAGIC){errno=EINVAL;return NULL;}
	if(!(catalog=calloc(1,sizeof(*catalog))))return NULL;
	if(!(catalog->path=strdup(path))){
		free(catalog);
		return NULL;
	}
	catalog->map=map,catalog->size=size;
	catalog->swap=magic!=INTL_MO_MAGIC;
	intl_read_header(catalog);
	return catalog;
}

static intl_catalog*intl_open(const char*path){
	intl_catalog*catalog;
	struct stat st;
	void*map;
	int fd;
	for(catalog=intl_catalogs;catalog;catalog=catalog->next)
		if(!strcmp(catalog->path,path))return catalog;
	if((fd=open(path,O_RDONLY|O_CLOEXEC))<0)return NULL;
	if(fstat(fd,&st)<0||!S_ISREG(st.st_mode)||st.st_size<INTL_MO_MIN||(uint64_t)st.st_size>UINT32_MAX){
		close(fd);
		return NULL;
	}
	map=mmap(NULL,(size_t)st.st_size,PROT_READ,MAP_PRIVATE,fd,0);
	close(fd);
	if(map==MAP_FAILED)return NULL;
	if(!(catalog=intl_catalog_new(path,map,(size_t)st.st_size))){
		munmap(map,(size_t)st.st_size);
		return NULL;
	}
	catalog->next=intl_catalogs,intl_catalogs=catalog;
	return catalog;
}

static intl_catalog*intl_find_added(const intl_domain*domain,const char*language){
	for(intl_catalog*catalog=domain->added;catalog;catalog=catalog->next)
		if(!strcmp(catalog->path,language))return catalog;
	return NULL;
}

/* The catalog for one language, trying it as given and then without @modifier, .codeset and _territory. */
static intl_catalog*intl_find_language(const intl_domain*domain,const char*language,size_t length,bool added){
	char name[INTL_NAME_MAX],path[INTL_PATH_MAX];
	intl_catalog*catalog;
	char*cut;
	if(!length||length>=sizeof(name))return NULL;
	memcpy(name,language,length),name[length]=0;
	if(intl_is_c(name)||!intl_valid_name(name))return NULL;
	for(;;){
		if(added)catalog=intl_find_added(domain,name);
		else if(snprintf(path,sizeof(path),"%s/%s/LC_MESSAGES/%s.mo",
			domain->dir?:INTL_DIR,name,domain->name)<(int)sizeof(path))catalog=intl_open(path);
		else catalog=NULL;
		if(catalog)return catalog;
		if((cut=strchr(name,'@'))||(cut=strchr(name,'.'))||(cut=strchr(name,'_')))*cut=0;
		else return NULL;
	}
}

static intl_domain*intl_domain_get(const char*name,bool create){
	intl_domain*domain;
	for(domain=intl_domains;domain;domain=domain->next)
		if(!strcmp(domain->name,name))return domain;
	if(!create||!(domain=calloc(1,sizeof(*domain))))return NULL;
	if(!(domain->name=strdup(name))){
		free(domain);
		return NULL;
	}
	domain->next=intl_domains,intl_domains=domain;
	return domain;
}

/* The catalog for domain in the current locale, LANGUAGE's list first. */
static intl_catalog*intl_find(const intl_domain*domain,bool added){
	const char*list,*end;
	intl_catalog*catalog;
	if(intl_is_c(intl_messages)||(added&&!domain->added))return NULL;
	if((list=getenv("LANGUAGE")))for(;*list;list=*end?end+1:end){
		end=strchrnul(list,':');
		if((catalog=intl_find_language(domain,list,(size_t)(end-list),added)))return catalog;
	}
	return intl_find_language(domain,intl_messages,strlen(intl_messages),added);
}

/* With intl_lock held: name's domain, its catalogs being those of the current locale. */
static intl_domain*intl_resolve(const char*name){
	intl_domain*domain=intl_domain_get(name,true);
	if(!domain||domain->generation==intl_generation)return domain;
	domain->generation=intl_generation;
	domain->own=intl_find(domain,true);
	domain->catalog=intl_find(domain,false);
	return domain;
}

/* The text for msgid, or its form for n when plural; NULL when catalog has none. */
static const char*intl_translate(const intl_catalog*catalog,const char*msgid,bool plural,unsigned long n){
	const char*text,*end;
	uint32_t length;
	if(!catalog||!(text=intl_lookup(catalog,msgid,&length)))return NULL;
	if(plural){
		/* The forms follow one another, each ending in a NUL. */
		end=text+length;
		for(unsigned long form=intl_plural_form(catalog,n);form&&text<end;form--)text+=strlen(text)+1;
		if(text>=end)return NULL;
	}
	return text[0]?text:NULL;
}

char*dcngettext(const char*name,const char*msgid,const char*plural,unsigned long n,int category){
	const char*text=NULL,*fallback=plural&&n!=1?plural:msgid;
	const intl_domain*domain;
	int saved=errno;
	if(!msgid)return NULL;
	if(category!=LC_MESSAGES)return (char*)fallback;
	pthread_mutex_lock(&intl_lock);
	if((domain=intl_resolve(name?:intl_current))&&
		!(text=intl_translate(domain->own,msgid,plural!=NULL,n)))
		text=intl_translate(domain->catalog,msgid,plural!=NULL,n);
	pthread_mutex_unlock(&intl_lock);
	errno=saved;
	return (char*)(text?:fallback);
}

char*dcgettext(const char*domain,const char*msgid,int category){
	return dcngettext(domain,msgid,NULL,1,category);
}

char*dngettext(const char*domain,const char*msgid,const char*plural,unsigned long n){
	return dcngettext(domain,msgid,plural,n,LC_MESSAGES);
}

char*ngettext(const char*msgid,const char*plural,unsigned long n){
	return dcngettext(NULL,msgid,plural,n,LC_MESSAGES);
}

char*dgettext(const char*domain,const char*msgid){
	return dcngettext(domain,msgid,NULL,1,LC_MESSAGES);
}

char*gettext(const char*msgid){
	return dcngettext(NULL,msgid,NULL,1,LC_MESSAGES);
}

char*textdomain(const char*domain){
	static char result[INTL_DOMAIN_MAX+1];
	pthread_mutex_lock(&intl_lock);
	if(domain){
		if(strlen(domain)>INTL_DOMAIN_MAX||strchr(domain,'/')){
			pthread_mutex_unlock(&intl_lock);
			errno=EINVAL;
			return NULL;
		}
		strlcpy(intl_current,domain[0]?domain:"messages",sizeof(intl_current));
	}
	strlcpy(result,intl_current,sizeof(result));
	pthread_mutex_unlock(&intl_lock);
	return result;
}

char*bindtextdomain(const char*name,const char*dir){
	intl_domain*domain;
	char*copy,*result=NULL;
	if(!name||!name[0]||strchr(name,'/')){errno=EINVAL;return NULL;}
	pthread_mutex_lock(&intl_lock);
	if(!(domain=intl_domain_get(name,dir!=NULL))){
		pthread_mutex_unlock(&intl_lock);
		return dir?NULL:(char*)INTL_DIR;
	}
	if(dir){
		/* The old directory string is kept: a caller may still hold what this returned before. */
		if(!(copy=strdup(dir))){
			pthread_mutex_unlock(&intl_lock);
			return NULL;
		}
		domain->dir=copy;
		intl_generation++;
	}
	result=domain->dir?:(char*)INTL_DIR;
	pthread_mutex_unlock(&intl_lock);
	return result;
}

int gettext_add_catalog(const char*name,const char*locale,const void*data,size_t size){
	intl_domain*domain;
	intl_catalog*catalog;
	void*copy;
	if(!name||!name[0]||strchr(name,'/')||!locale||!locale[0]||!intl_valid_name(locale)||
		!data||size<INTL_MO_MIN||size>UINT32_MAX){errno=EINVAL;return -1;}
	if(!(copy=malloc(size)))return -1;
	memcpy(copy,data,size);
	pthread_mutex_lock(&intl_lock);
	if(!(domain=intl_domain_get(name,true))||!(catalog=intl_catalog_new(locale,copy,size))){
		pthread_mutex_unlock(&intl_lock);
		free(copy);
		return -1;
	}
	catalog->next=domain->added,domain->added=catalog;
	intl_generation++;
	pthread_mutex_unlock(&intl_lock);
	return 0;
}

/* Catalogs and programs are UTF-8 throughout; there is nothing to convert. */
char*bind_textdomain_codeset(const char*domain,const char*codeset){
	(void)domain;
	return codeset?(char*)"UTF-8":NULL;
}
