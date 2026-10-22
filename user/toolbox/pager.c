/*
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * more and less: text a screen at a time.
 *
 * Both take their keys from /dev/tty, so that they page what a pipe brings
 * as well, and read their input as far as what they show needs, as Linux's
 * do: a pipe that does not end, as from tail -f, is shown as it comes. Where
 * it has nothing more yet, less shows what it has and says it is waiting,
 * until ^X or the interrupt key; more waits for it. To anything but a
 * terminal they copy their input through, as cat does. more goes forward a
 * page or a line at a time and ends at the end of its last file; less goes
 * either way, searches either way, and waits at the end until it is told
 * to quit.
 */

#include"toolbox.h"
#include<poll.h>
#include<limits.h>
#include<regex.h>
#include<stdint.h>

// read at most, from a file or a pipe that may not end
#define PAGER_INPUT_MAX ((size_t)64<<20)
// read in one go
#define PAGER_CHUNK ((size_t)64<<10)
// matches marked on one line at most
#define PAGER_MARKS 32
// what less says while what it shows waits on input that has not come
#define PAGER_WAITING "Waiting for data... (^X or interrupt to abort)"

enum{
	KEY_UP=0x100,KEY_DOWN,KEY_PGUP,KEY_PGDN,KEY_HOME,KEY_END,
};

// a screen row: part of one line, bytes start to end of it; the input is never past 4 GiB
typedef struct prow{
	uint32_t line,start,end;
}prow;

typedef struct pfile{
	const char*name;
	// the name as it is shown, with nothing in it a terminal would act on
	char*shown;
	/*
	 * where more is read from, -1 once a pipe ended or reading failed, and
	 * whether it is ours to close; a regular file stays open at its end,
	 * which eof says, for F to see what is added to it
	 */
	int fd;
	bool own_fd,regular,eof;
	// more than PAGER_INPUT_MAX came, and the rest was not read
	bool cut;
	// a regular file's size, which more's percentage is of, 0 for input of no known size
	size_t size;
	// what was read, NUL ended, each newline a NUL
	char*text;
	size_t used,cap;
	// where each line starts; the last one may have no newline yet
	uint32_t*line_at;
	size_t lines,line_cap;
	bool partial;
	prow*rows;
	size_t nrows,row_cap;
	// the columns rows were made for, 0 before they are, and the lines whose rows are made for good
	int rows_cols;
	size_t rows_lines;
	// less: the first row shown; more: the next row to show
	size_t top;
}pfile;

typedef struct pager{
	bool less;
	pfile*files;
	size_t nfiles,cur;
	int tty;
	struct termios saved;
	bool restore;
	int height,width,lines_option;
	bool chop,numbers,icase,smartcase,raw,one_screen,prompt_help;
	// a key pressed while input was waited for, read_key's next, -1 for none
	int pending_key;
	regex_t re;
	bool have_re;
	char message[160];
}pager;

typedef struct obuf{
	char*data;
	size_t len,cap;
	bool failed;
}obuf;

static pager*active;

/* ---------------------------------------------------------------- output */

static void out_add(obuf*o,const char*s,size_t n){
	if(o->failed||!n)return;
	if(o->len+n>o->cap){
		size_t cap=MAX(o->cap*2,o->len+n+256);
		char*more=realloc(o->data,cap);
		if(!more){
			o->failed=true;
			return;
		}
		o->data=more;
		o->cap=cap;
	}
	memcpy(o->data+o->len,s,n);
	o->len+=n;
}

static void out_str(obuf*o,const char*s){
	out_add(o,s,strlen(s));
}

static void out_fmt(obuf*o,const char*fmt,...){
	char text[256];
	va_list ap;
	int n;
	va_start(ap,fmt);
	n=vsnprintf(text,sizeof(text),fmt,ap);
	va_end(ap);
	if(n>0)out_add(o,text,MIN((size_t)n,sizeof(text)-1));
}

// what o holds written out to the terminal, and o emptied
static void out_flush(obuf*o){
	if(o->len)(void)full_write(1,o->data,o->len);
	o->len=0;
}

/* -------------------------------------------------------------- terminal */

static void terminal_restore(pager*p){
	if(p->restore)(void)tcsetattr(p->tty,TCSAFLUSH,&p->saved);
	p->restore=false;
}

static void on_fatal_signal(int sig){
	if(active)terminal_restore(active);
	(void)full_write(1,"\r\n",2);
	_exit(128+sig);
}

// keys one at a time and no echo, from what the terminal was: ^C is a key here, which quits
static struct termios raw_of(const struct termios*saved){
	struct termios raw=*saved;
	raw.c_lflag&=~(tcflag_t)(ICANON|ECHO|ISIG);
	raw.c_cc[VMIN]=1;
	raw.c_cc[VTIME]=0;
	return raw;
}

/*
 * Stopped from outside, as by kill -STOP's polite form: the terminal as it
 * was for whoever has it meanwhile, and keys one at a time again once
 * continued, the screen drawn again at the next key.
 */
static void on_stop_signal(int sig){
	(void)sig;
	if(active&&active->restore)(void)tcsetattr(active->tty,TCSAFLUSH,&active->saved);
	signal(SIGTSTP,SIG_DFL);
	raise(SIGTSTP);
	signal(SIGTSTP,on_stop_signal);
	if(active&&active->restore){
		struct termios raw=raw_of(&active->saved);
		(void)tcsetattr(active->tty,TCSAFLUSH,&raw);
	}
}

static int terminal_raw(pager*p){
	struct termios raw;
	if(tcgetattr(p->tty,&p->saved)<0)return -1;
	raw=raw_of(&p->saved);
	if(tcsetattr(p->tty,TCSAFLUSH,&raw)<0)return -1;
	p->restore=true;
	active=p;
	// whatever ends it from outside leaves the terminal as it found it
	signal(SIGTERM,on_fatal_signal);
	signal(SIGHUP,on_fatal_signal);
	signal(SIGINT,on_fatal_signal);
	signal(SIGQUIT,on_fatal_signal);
	signal(SIGTSTP,on_stop_signal);
	return 0;
}

// the screen's size, again each key, as it may have changed
static void terminal_size(pager*p){
	struct winsize ws={0};
	const char*env;
	p->height=24;
	p->width=80;
	if(!ioctl(p->tty,TIOCGWINSZ,&ws)&&ws.ws_row&&ws.ws_col){
		p->height=ws.ws_row;
		p->width=ws.ws_col;
	}else{
		if((env=getenv("LINES"))&&atoi(env)>0)p->height=atoi(env);
		if((env=getenv("COLUMNS"))&&atoi(env)>0)p->width=atoi(env);
	}
	if(p->lines_option>0&&p->lines_option<p->height)p->height=p->lines_option+1;
	if(p->height<2)p->height=2;
	if(p->width<8)p->width=8;
}

static bool byte_waiting(int fd,int ms){
	struct pollfd pfd={.fd=fd,.events=POLLIN};
	return poll(&pfd,1,ms)>0;
}

// a key, an arrow or a page key as one of KEY_*, -1 at the end of the terminal
static int read_key(pager*p){
	unsigned char c,seq[3];
	if(p->pending_key>=0){
		int k=p->pending_key;
		p->pending_key=-1;
		return k;
	}
	if(read(p->tty,&c,1)!=1)return -1;
	if(c!=27||!byte_waiting(p->tty,50))return c;
	if(read(p->tty,&seq[0],1)!=1)return 27;
	if(seq[0]!='['&&seq[0]!='O')return seq[0];
	if(read(p->tty,&seq[1],1)!=1)return 27;
	switch(seq[1]){
		case 'A':return KEY_UP;
		case 'B':return KEY_DOWN;
		case 'H':return KEY_HOME;
		case 'F':return KEY_END;
	}
	if(seq[1]>='0'&&seq[1]<='9'){
		if(read(p->tty,&seq[2],1)!=1||seq[2]!='~')return 27;
		switch(seq[1]){
			case '1':case '7':return KEY_HOME;
			case '4':case '8':return KEY_END;
			case '5':return KEY_PGUP;
			case '6':return KEY_PGDN;
		}
	}
	return 27;
}

/* ----------------------------------------------------------------- input */

static void file_close(pfile*f){
	if(f->own_fd&&f->fd>=0)close(f->fd);
	f->fd=-1;
}

static void file_free(pfile*f){
	file_close(f);
	free(f->shown);
	free(f->text);
	free(f->line_at);
	free(f->rows);
	memset(f,0,sizeof(*f));
	f->fd=-1;
}

static const char*line_text(const pfile*f,size_t line){
	return f->text+f->line_at[line];
}

// line's length, its newline left out
static size_t line_len(const pfile*f,size_t line){
	size_t end=line+1<f->lines?f->line_at[line+1]-1:f->partial?f->used:f->used-1;
	return end-f->line_at[line];
}

static bool grow(void**v,size_t*cap,size_t want,size_t size){
	size_t n;
	void*more;
	if(want<=*cap)return true;
	n=MAX(*cap*2,want);
	if(!(more=realloc(*v,n*size)))return false;
	*v=more;
	*cap=n;
	return true;
}

/*
 * One read of more of f, waiting ms for it at most, -1 for as long as it
 * takes: 1 when some came, 0 when none has yet, -1 at its end, which is
 * also where PAGER_INPUT_MAX was reached or reading failed.
 */
static int read_more(pfile*f,int ms){
	size_t room=MIN(PAGER_CHUNK,PAGER_INPUT_MAX-f->used),from=f->used;
	ssize_t got;
	if(f->fd<0||f->eof)return -1;
	if(ms>=0&&!byte_waiting(f->fd,ms))return 0;
	if(!grow((void**)&f->text,&f->cap,f->used+room+1,1)){
		file_close(f);
		return -1;
	}
	while((got=read(f->fd,f->text+f->used,room))<0&&errno==EINTR);
	if(got<=0){
		// a file's end may move on; a pipe's does not, and what failed to read ends it as its end would
		if(!got&&f->regular)f->eof=true;
		else file_close(f);
		if(f->text)f->text[f->used]=0;
		return -1;
	}
	f->used+=(size_t)got;
	f->text[f->used]=0;
	for(size_t i=from;i<f->used;i++){
		if(!f->partial){
			if(!grow((void**)&f->line_at,&f->line_cap,f->lines+1,sizeof(*f->line_at))){
				f->used=i;
				f->text[i]=0;
				file_close(f);
				return -1;
			}
			f->line_at[f->lines++]=(uint32_t)i;
			f->partial=true;
		}
		if(f->text[i]=='\n'){
			f->text[i]=0;
			f->partial=false;
		}
	}
	if(f->used>=PAGER_INPUT_MAX){
		f->cut=true;
		file_close(f);
	}
	return 1;
}

// nothing more comes, until F looks again at a file's end
static bool ended(const pfile*f){
	return f->fd<0||f->eof;
}

/*
 * Rows more may write out for good: not those of a line still coming,
 * whose rest would come after it moved past them; less draws them again.
 */
static size_t shown_rows(const pager*p,const pfile*f){
	size_t n=f->nrows;
	if(p->less||ended(f)||!f->partial)return n;
	while(n&&f->rows[n-1].line+1==f->lines)n--;
	return n;
}

/*
 * name as it may be shown: a control character of either kind, which a
 * terminal would act on, as a name made to clear the screen or move about
 * on it would have it do, is shown as ?.
 */
static char*shown_name(const char*name){
	size_t len=strlen(name);
	char*out=malloc(len+1);
	if(!out)return NULL;
	for(size_t i=0;i<=len;i++){
		unsigned char c=(unsigned char)name[i];
		out[i]=c&&(c<0x20||c==0x7f)?'?':(char)c;
		// C1 in UTF-8, C2 80 to C2 9F, CSI among them
		if(c==0xc2&&i+1<len&&(unsigned char)name[i+1]>=0x80&&(unsigned char)name[i+1]<=0x9f){
			out[i]='?';
			out[++i]='?';
		}
	}
	return out;
}

// a file, or standard input for "-", opened to be read as it is shown; 0 or an errno
static int file_open(pfile*f,const char*name){
	struct stat st;
	f->name=name;
	f->own_fd=strcmp(name,"-")!=0;
	if((f->fd=f->own_fd?open(name,O_RDONLY|O_CLOEXEC):0)<0)return errno;
	if(!(f->shown=shown_name(name))){
		file_free(f);
		return ENOMEM;
	}
	if(!fstat(f->fd,&st)&&S_ISDIR(st.st_mode)){
		file_free(f);
		return EISDIR;
	}
	if((f->regular=S_ISREG(st.st_mode))&&st.st_size>0)f->size=(size_t)st.st_size;
	return 0;
}

/* --------------------------------------------------------------- display */

/*
 * One character of s, len long, at *at: how many columns it takes from
 * column col, written as it is shown into o unless o is NULL, and *at
 * moved past it. A tab goes to the next stop of eight, a control
 * character shows as ^X, a byte that is no UTF-8 as ?, and with raw an
 * SGR sequence passes through and takes no columns.
 */
static int glyph(const pager*p,const char*s,size_t len,size_t*at,int col,obuf*o){
	unsigned char c=(unsigned char)s[*at];
	if(c=='\t'){
		int w=8-col%8;
		(*at)++;
		if(o)out_add(o,"        ",(size_t)w);
		return w;
	}
	if(c==27&&p->raw&&*at+1<len&&s[*at+1]=='['){
		size_t end=*at+2;
		while(end<len&&!((unsigned char)s[end]>=0x40&&(unsigned char)s[end]<=0x7e))end++;
		if(end<len&&s[end]=='m'){
			if(o)out_add(o,s+*at,end+1-*at);
			*at=end+1;
			return 0;
		}
	}
	if(c<0x20||c==0x7f){
		char shown[2]={'^',(char)(c^0x40)};
		(*at)++;
		if(o)out_add(o,shown,2);
		return 2;
	}
	if(c<0x80){
		(*at)++;
		if(o)out_add(o,(const char*)&c,1);
		return 1;
	}
	{
		uint32_t cp;
		bool valid;
		size_t n=utf8_decode(s+*at,len-*at,&cp,&valid);
		int w;
		if(!valid||!n){
			(*at)++;
			if(o)out_str(o,"?");
			return 1;
		}
		w=unicode_width(cp);
		*at+=n;
		// one with no width to show, a C1 control among them, as CSI is: a terminal would act on it
		if(w<0){
			if(o)out_str(o,"?");
			return 1;
		}
		if(o)out_add(o,s+*at-n,n);
		return w;
	}
}

static int text_columns(const pager*p){
	return p->numbers?MAX(p->width-8,8):p->width;
}

// line's rows for cols columns, after those there are; false when out of memory
static bool line_rows(pager*p,pfile*f,size_t line,int cols){
	const char*s=line_text(f,line);
	size_t len=line_len(f,line),start=0;
	do{
		size_t at=start;
		int col=0;
		if(!p->chop)while(at<len){
			size_t before=at;
			int w=glyph(p,s,len,&at,col,NULL);
			// what does not fit starts the next row, but each row takes one at least
			if(col+w>cols&&before>start){
				at=before;
				break;
			}
			col+=w;
		}else at=len;
		if(!grow((void**)&f->rows,&f->row_cap,f->nrows+1,sizeof(*f->rows)))return false;
		f->rows[f->nrows++]=(prow){(uint32_t)line,(uint32_t)start,(uint32_t)at};
		start=at;
	}while(start<len);
	return true;
}

/*
 * f's rows for the screen's width, all made again when that has changed,
 * else made for the lines read since, a line still coming made again;
 * false when out of memory.
 */
static bool rows_make(pager*p,pfile*f){
	int cols=text_columns(p);
	size_t top_line=SIZE_MAX;
	bool at_end=false;
	if(f->rows_cols!=cols){
		// the top stays on the line it was on, and one at the end at the end it is now, however many rows that is
		if(f->top<f->nrows)top_line=f->rows[f->top].line;
		else at_end=f->nrows>0;
		f->nrows=0;
		f->rows_lines=0;
		f->rows_cols=cols;
	}else{
		// those of a line that was still coming go, to be made again
		while(f->nrows&&f->rows[f->nrows-1].line>=f->rows_lines)f->nrows--;
	}
	for(size_t line=f->rows_lines;line<f->lines;line++)if(!line_rows(p,f,line,cols)){
		f->rows_cols=0;
		return false;
	}
	f->rows_lines=f->partial?f->lines-1:f->lines;
	if(top_line!=SIZE_MAX){
		f->top=0;
		while(f->top<f->nrows&&f->rows[f->top].line<top_line)f->top++;
	}else if(at_end)f->top=f->nrows;
	return true;
}

// the first row of line
static size_t row_of_line(const pfile*f,size_t line){
	size_t lo=0,hi=f->nrows;
	while(lo<hi){
		size_t mid=lo+(hi-lo)/2;
		if(f->rows[mid].line<line)lo=mid+1;
		else hi=mid;
	}
	return lo;
}

// where the pattern matches on line, at most max of them, as byte ranges
static size_t marks_of(const pager*p,const pfile*f,size_t line,regmatch_t*marks,size_t max){
	const char*s=line_text(f,line);
	size_t n=0,at=0,len=line_len(f,line);
	if(!p->have_re)return 0;
	while(n<max&&at<=len){
		regmatch_t m;
		if(regexec(&p->re,s+at,1,&m,at?REG_NOTBOL:0))break;
		marks[n].rm_so=(regoff_t)(at+(size_t)m.rm_so);
		marks[n].rm_eo=(regoff_t)(at+(size_t)m.rm_eo);
		n++;
		at+=m.rm_eo>m.rm_so?(size_t)m.rm_eo:(size_t)m.rm_so+1;
	}
	return n;
}

// a row as it is shown, the pattern's matches in reverse video
static void row_render(const pager*p,const pfile*f,const prow*r,obuf*o){
	const char*s=line_text(f,r->line);
	size_t len=line_len(f,r->line),at=r->start,nmarks;
	regmatch_t marks[PAGER_MARKS];
	int col=0,cols=text_columns(p);
	bool marked=false;
	if(p->numbers){
		if(!r->start)out_fmt(o,"%7zu ",(size_t)r->line+1);
		else out_str(o,"        ");
	}
	nmarks=marks_of(p,f,r->line,marks,PAGER_MARKS);
	while(at<r->end){
		bool in=false;
		size_t before=at;
		obuf one={0};
		int w;
		for(size_t i=0;i<nmarks&&!in;i++)in=at>=(size_t)marks[i].rm_so&&at<(size_t)marks[i].rm_eo;
		w=glyph(p,s,len,&at,col,&one);
		// a chopped line ends at the edge of the screen
		if(p->chop&&col+w>cols&&before>r->start){
			free(one.data);
			break;
		}
		if(in!=marked)out_str(o,(marked=in)?"\033[7m":"\033[27m");
		out_add(o,one.data,one.len);
		free(one.data);
		col+=w;
	}
	if(marked)out_str(o,"\033[27m");
	// colours a line set do not run on into the next
	if(p->raw)out_str(o,"\033[0m");
}

/* ------------------------------------------------------------- waiting */

// what a wait for input ended with
typedef enum fill_end{
	FILL_DONE,
	// ^X or the interrupt key: shown is what there is
	FILL_GIVEN_UP,
	// more's q
	FILL_QUIT,
}fill_end;

static void less_draw(pager*p);

/*
 * A key the terminal has for one waiting on input: ^X or the interrupt
 * key gives up waiting with less, q or the interrupt key quits more, and
 * any other is kept for read_key, as less keeps it until it is done;
 * FILL_DONE for none or one kept, FILL_QUIT for a terminal gone too.
 */
static fill_end key_while_waiting(pager*p,int ms){
	struct pollfd pfd={.fd=p->tty,.events=POLLIN};
	int k,kept=p->pending_key;
	if(poll(&pfd,1,ms)<=0)return FILL_DONE;
	if(!(pfd.revents&POLLIN))return FILL_QUIT;
	// from the terminal itself, not the key kept before, which read_key would hand back first
	p->pending_key=-1;
	k=read_key(p);
	// the first kept stays first, as keys typed ahead are taken in turn
	p->pending_key=kept;
	if(k<0)return FILL_QUIT;
	if(p->less&&(k==24||k==3)){
		p->message[0]=0;
		return FILL_GIVEN_UP;
	}
	if(!p->less&&(k=='q'||k=='Q'||k==3))return FILL_QUIT;
	if(p->pending_key<0)p->pending_key=k;
	return FILL_DONE;
}

/*
 * Rows read for f until it has want of them, or its end: when what came
 * so far is not enough, less shows it saying it waits, more writes out
 * into o what it has not yet unless o is NULL, and either waits for more
 * to come, or for a key that gives up waiting. Input that keeps coming is
 * given up on the same way, the terminal looked at after each chunk.
 */
static fill_end fill(pager*p,pfile*f,size_t want,obuf*o){
	for(;;){
		struct pollfd fds[2];
		fill_end end;
		int r;
		if(!rows_make(p,f)){
			snprintf(p->message,sizeof(p->message),"out of memory");
			return FILL_GIVEN_UP;
		}
		if(shown_rows(p,f)>=want||ended(f))return FILL_DONE;
		if((r=read_more(f,0))>0){
			if((end=key_while_waiting(p,0))!=FILL_DONE)return end;
			continue;
		}
		if(r<0)continue;
		// a writer a moment slow is not shown as one that stopped
		if(byte_waiting(f->fd,100))continue;
		if(p->less){
			snprintf(p->message,sizeof(p->message),"%s",PAGER_WAITING);
			less_draw(p);
		}else if(o){
			// what came so far, as more writes out lines as they come
			while(f->top<shown_rows(p,f)&&f->top<want){
				row_render(p,f,&f->rows[f->top++],o);
				out_str(o,"\033[K\r\n");
			}
			out_flush(o);
		}
		fds[0]=(struct pollfd){.fd=f->fd,.events=POLLIN};
		fds[1]=(struct pollfd){.fd=p->tty,.events=POLLIN};
		if(poll(fds,2,-1)<0&&errno!=EINTR)return FILL_GIVEN_UP;
		// a terminal hung up has no more keys, and is not waited on for them
		if(fds[1].revents&(POLLHUP|POLLERR|POLLNVAL)&&!(fds[1].revents&POLLIN))return FILL_QUIT;
		if(fds[1].revents&POLLIN&&(end=key_while_waiting(p,0))!=FILL_DONE)return end;
	}
}

/* ---------------------------------------------------------------- search */

// the pattern from the user, compiled; false when there was none or it is no pattern
static bool pattern_set(pager*p,const char*text){
	int flags=REG_EXTENDED|REG_NEWLINE;
	bool upper=false;
	int r;
	for(const char*c=text;*c;c++)if(isupper((unsigned char)*c))upper=true;
	// -i ignores case unless the pattern has an upper case letter; -I always
	if(p->icase&&(!p->smartcase||!upper))flags|=REG_ICASE;
	if(p->have_re)regfree(&p->re);
	p->have_re=false;
	if(!*text)return false;
	if((r=regcomp(&p->re,text,flags))){
		char why[100];
		regerror(r,&p->re,why,sizeof(why));
		snprintf(p->message,sizeof(p->message),"%s",why);
		return false;
	}
	p->have_re=true;
	return true;
}

/*
 * The next line from line, forward or back, that the pattern matches;
 * false for none. Forward, it reads on until one does, or the input ends,
 * or waiting for more is given up.
 */
static bool search_from(pager*p,pfile*f,size_t line,bool forward,size_t*found,obuf*o){
	if(!p->have_re)return false;
	if(!forward){
		for(size_t i=MIN(line,f->lines?f->lines-1:0);f->lines;i--){
			regmatch_t m;
			if(!regexec(&p->re,line_text(f,i),1,&m,0)){
				*found=i;
				return true;
			}
			if(!i)break;
		}
		return false;
	}
	for(;;){
		regmatch_t m;
		// a line still coming is looked at again once it is whole
		size_t whole=f->partial?f->lines-1:f->lines;
		for(;line<whole;line++)if(!regexec(&p->re,line_text(f,line),1,&m,0)){
			*found=line;
			return true;
		}
		if(ended(f)){
			if(line<f->lines&&!regexec(&p->re,line_text(f,line),1,&m,0)){
				*found=line;
				return true;
			}
			return false;
		}
		if(fill(p,f,f->nrows+1,o)!=FILL_DONE)return false;
	}
}

// a line typed on the bottom row after prefix, into buf; false when given up with ESC or ^C
static bool read_line(pager*p,const char*prefix,char*buf,size_t size){
	size_t n=0;
	obuf o={0};
	out_fmt(&o,"\r\033[K%s",prefix);
	out_flush(&o);
	for(;;){
		int k=read_key(p);
		if(k<0||k==27||k==3){
			free(o.data);
			return false;
		}
		if(k=='\r'||k=='\n')break;
		if((k==127||k==8)&&n){
			n--;
			out_str(&o,"\b \b");
		}else if(k>=32&&k<256&&n+1<size){
			char c=(char)k;
			buf[n++]=c;
			out_add(&o,&c,1);
		}
		out_flush(&o);
	}
	buf[n]=0;
	free(o.data);
	return true;
}

/* ------------------------------------------------------------------ less */

static size_t page_rows(const pager*p){
	return (size_t)(p->height-1);
}

static size_t top_max(const pager*p,const pfile*f){
	return f->nrows>page_rows(p)?f->nrows-page_rows(p):0;
}

static void less_draw(pager*p){
	pfile*f=&p->files[p->cur];
	obuf o={0};
	if(!rows_make(p,f)){
		snprintf(p->message,sizeof(p->message),"out of memory");
		f->nrows=0;
	}
	if(f->top>top_max(p,f))f->top=top_max(p,f);
	for(size_t i=0;i<page_rows(p);i++){
		out_fmt(&o,"\033[%zu;1H\033[2K",i+1);
		if(f->top+i<f->nrows)row_render(p,f,&f->rows[f->top+i],&o);
		else out_str(&o,"~");
	}
	out_fmt(&o,"\033[%d;1H\033[2K\033[7m",p->height);
	if(p->message[0]){
		out_str(&o,p->message);
		p->message[0]=0;
	}else if(f->top>=top_max(p,f)&&ended(f)){
		// the end of what was read, not of the input, when that was cut
		const char*end=f->cut?"(END: only the first 64 MiB were read)":"(END)";
		if(p->cur+1<p->nfiles)out_fmt(&o,"%s - Next: %s",end,p->files[p->cur+1].shown);
		else out_str(&o,end);
	}else if(!f->top)out_str(&o,strcmp(f->name,"-")?f->shown:":");
	else out_str(&o,":");
	out_str(&o,"\033[27m");
	out_flush(&o);
	free(o.data);
}

static const char less_help[]=
	"  q Q ^C          quit\n"
	"  space f PgDn    forward a screen      b PgUp      back a screen\n"
	"  Enter j Down    forward a line        k y Up      back a line\n"
	"  d ^D            forward half a screen u ^U        back half a screen\n"
	"  g < Home        the first line        G > End     the last line\n"
	"  F               follow what comes, until ^X or ^C\n"
	"  /PATTERN        search forward        ?PATTERN    search back\n"
	"  n               the next match        N           the one before\n"
	"  :n :p           the next file         the file before\n"
	"  r ^L            draw again            =           where this is\n"
	"\n  press a key to go back";

// forward n rows, reading what that needs; as far as there is when waiting is given up
static void less_forward(pager*p,pfile*f,size_t n){
	(void)fill(p,f,f->top+n+page_rows(p),NULL);
	f->top=MIN(f->top+n,top_max(p,f));
}

/*
 * F: the end of what comes, as it comes, a chunk at a time with the
 * screen drawn after each, until ^X or the interrupt key. A file's end is
 * looked at again every second, as what is added to a log is; a pipe's
 * is its end.
 */
static void less_follow(pager*p,pfile*f){
	for(;;){
		struct pollfd fds[2];
		int r;
		// a file's end may have moved since
		if(f->regular)f->eof=false;
		r=read_more(f,0);
		(void)rows_make(p,f);
		f->top=top_max(p,f);
		if(f->fd<0)return;
		snprintf(p->message,sizeof(p->message),"%s",PAGER_WAITING);
		less_draw(p);
		if(r>0){
			if(key_while_waiting(p,0)!=FILL_DONE)return;
			continue;
		}
		fds[0]=(struct pollfd){.fd=f->eof?p->tty:f->fd,.events=POLLIN};
		fds[1]=(struct pollfd){.fd=p->tty,.events=POLLIN};
		if(poll(fds,2,f->eof?1000:-1)<0&&errno!=EINTR)return;
		if(fds[1].revents&(POLLHUP|POLLERR|POLLNVAL)&&!(fds[1].revents&POLLIN))return;
		// ^X and the interrupt key end it, as with less; another is kept for after
		if(fds[1].revents&POLLIN&&key_while_waiting(p,0)!=FILL_DONE)return;
	}
}

static void less_search(pager*p,bool forward,bool again){
	pfile*f=&p->files[p->cur];
	size_t line=f->nrows&&f->top<f->nrows?f->rows[f->top].line:0,found;
	if(!again){
		char text[256];
		if(!read_line(p,forward?"/":"?",text,sizeof(text))||!pattern_set(p,text))return;
		// as less does the first time: forward from the first line shown, back from the last
		if(!forward&&f->nrows)line=f->rows[MIN(f->top+page_rows(p),f->nrows)-1].line;
		if(search_from(p,f,line,forward,&found,NULL)){
			(void)fill(p,f,row_of_line(f,found)+page_rows(p),NULL);
			f->top=row_of_line(f,found);
			return;
		}
	}else if((forward||line>0)&&search_from(p,f,forward?line+1:line-1,forward,&found,NULL)){
		(void)fill(p,f,row_of_line(f,found)+page_rows(p),NULL);
		f->top=row_of_line(f,found);
		return;
	}
	if(!p->message[0])snprintf(p->message,sizeof(p->message),p->have_re?"Pattern not found":"No previous pattern");
}

static int less_run(pager*p){
	bool forward=true,need=true;
	for(;;){
		pfile*f=&p->files[p->cur];
		size_t page,half;
		int k;
		terminal_size(p);
		// a screen of what comes, from wherever it is now, or as much as there is once waiting is given up
		if(need)(void)fill(p,f,f->top+page_rows(p),NULL);
		need=false;
		less_draw(p);
		if((k=read_key(p))<0)break;
		terminal_size(p);
		(void)rows_make(p,f);
		page=page_rows(p);
		half=MAX(page/2,(size_t)1);
		switch(k){
			case 'q':case 'Q':case 3:return 0;
			case ' ':case 'f':case 6:case 22:case KEY_PGDN:less_forward(p,f,page);break;
			case 'b':case 2:case KEY_PGUP:f->top=f->top>page?f->top-page:0;break;
			case '\r':case '\n':case 'j':case 'e':case 5:case 14:case KEY_DOWN:less_forward(p,f,1);break;
			case 'k':case 'y':case 25:case 16:case 11:case KEY_UP:if(f->top)f->top--;break;
			case 'd':case 4:less_forward(p,f,half);break;
			case 'u':case 21:f->top=f->top>half?f->top-half:0;break;
			case 'g':case '<':case KEY_HOME:f->top=0;break;
			// all of it, however long that takes to come, unless waiting is given up
			case 'G':case '>':case KEY_END:
				(void)fill(p,f,SIZE_MAX,NULL);
				f->top=top_max(p,f);
				break;
			case 'F':less_follow(p,f);break;
			case '/':forward=true;less_search(p,true,false);break;
			case '?':forward=false;less_search(p,false,false);break;
			case 'n':less_search(p,forward,true);break;
			case 'N':less_search(p,!forward,true);break;
			case 'r':case 'R':case 12:break;
			case '=':
				snprintf(p->message,sizeof(p->message),"%s lines %zu-%zu/%zu%s",
					strcmp(f->name,"-")?f->shown:"standard input",
					f->nrows?(size_t)f->rows[f->top].line+1:0,
					f->nrows?(size_t)f->rows[MIN(f->top+page,f->nrows)-1].line+1:0,f->lines,ended(f)?"":"+");
				break;
			case ':':{
				int next=read_key(p);
				if(next=='n'&&p->cur+1<p->nfiles){
					p->cur++;
					need=true;
				}else if(next=='p'&&p->cur)p->cur--;
				else if(next=='n'||next=='p')snprintf(p->message,sizeof(p->message),"No %s file",next=='n'?"next":"previous");
				else if(next=='q')return 0;
				break;
			}
			case 'h':case 'H':{
				obuf o={0};
				out_str(&o,"\033[H\033[2J");
				for(const char*c=less_help;*c;c++)out_add(&o,*c=='\n'?"\r\n":c,*c=='\n'?2:1);
				out_flush(&o);
				free(o.data);
				(void)read_key(p);
				break;
			}
		}
	}
	return 0;
}

/* ------------------------------------------------------------------ more */

/*
 * rows from f->top on, count of them at most, written out in turn, each
 * as it comes; FILL_QUIT when q was pressed while waiting for them.
 */
static fill_end more_show(pager*p,pfile*f,size_t count,obuf*o){
	size_t until=f->top+count;
	if(fill(p,f,until,o)==FILL_QUIT)return FILL_QUIT;
	for(;f->top<until&&f->top<shown_rows(p,f);f->top++){
		row_render(p,f,&f->rows[f->top],o);
		out_str(o,"\033[K\r\n");
	}
	return FILL_DONE;
}

static void more_prompt(pager*p,pfile*f,obuf*o){
	out_str(o,"\r\033[K\033[7m");
	if(p->message[0]){
		out_str(o,p->message);
		p->message[0]=0;
	}else if(f->top>=f->nrows&&ended(f))out_fmt(o,"--More--(Next file: %s)",p->files[p->cur+1].shown);
	// how far through a file, in bytes, as Linux's more has it; a pipe has no length to be through
	else if(f->size&&f->top<f->nrows)
		out_fmt(o,"--More--(%zu%%)",MIN((size_t)(f->line_at[f->rows[f->top].line]+f->rows[f->top].start)*100/f->size,(size_t)100));
	else out_str(o,"--More--");
	out_str(o,"\033[27m");
	if(p->prompt_help)out_str(o,"[Press space to continue, 'q' to quit.]");
	out_flush(o);
}

static const char more_help[]=
	"  space f         the next screen       Enter j     the next line\n"
	"  d ^D            half a screen         b ^B        back a screen\n"
	"  /PATTERN        search                n           the next match\n"
	"  =               the line number       :n :p       the next file, the one before\n"
	"  ^L              draw again            q Q         quit\n";

static int more_run(pager*p){
	obuf o={0};
	bool first=true;
	while(p->cur<p->nfiles){
		pfile*f=&p->files[p->cur];
		size_t page;
		terminal_size(p);
		if(!rows_make(p,f)){
			error_msg("out of memory");
			free(o.data);
			return 1;
		}
		page=page_rows(p);
		if(f->top==0){
			size_t header=0;
			if(p->nfiles>1){
				out_fmt(&o,"%s::::::::::::::\r\n%s\r\n::::::::::::::\r\n",first?"":"\r\033[K",f->shown);
				header=3;
			}
			first=false;
			if(more_show(p,f,page>header?page-header:1,&o)==FILL_QUIT)goto quit;
		}
		for(;;){
			int k;
			size_t found;
			// what comes next, if anything does, decides whether this is the end
			if(f->top>=shown_rows(p,f)&&!ended(f)&&fill(p,f,f->top+1,&o)==FILL_QUIT)goto quit;
			// done with the last file: done
			if(f->top>=f->nrows&&ended(f)&&p->cur+1>=p->nfiles){
				out_flush(&o);
				free(o.data);
				return 0;
			}
			more_prompt(p,f,&o);
			if((k=read_key(p))<0||k=='q'||k=='Q'||k==3)goto quit;
			terminal_size(p);
			(void)rows_make(p,f);
			page=page_rows(p);
			if(f->top>=f->nrows&&ended(f)&&(k==' '||k=='\r'||k=='\n'||k=='f')){
				out_str(&o,"\r\033[K");
				// from its start, with its header, however far it was gone through before
				p->files[++p->cur].top=0;
				break;
			}
			switch(k){
				case ' ':case 'f':case 6:case KEY_PGDN:
					out_str(&o,"\r\033[K");
					if(more_show(p,f,page,&o)==FILL_QUIT)goto quit;
					break;
				case '\r':case '\n':case 'j':case KEY_DOWN:
					out_str(&o,"\r\033[K");
					if(more_show(p,f,1,&o)==FILL_QUIT)goto quit;
					break;
				case 'd':case 4:
					out_str(&o,"\r\033[K");
					if(more_show(p,f,MAX(page/2,(size_t)1),&o)==FILL_QUIT)goto quit;
					break;
				case 'b':case 2:case KEY_PGUP:
					// the screen before the one shown, from the top of the screen
					f->top=f->top>2*page?f->top-2*page:0;
					out_str(&o,"\033[H\033[2J");
					if(more_show(p,f,page,&o)==FILL_QUIT)goto quit;
					break;
				case 12:
					f->top=f->top>page?f->top-page:0;
					out_str(&o,"\033[H\033[2J");
					if(more_show(p,f,page,&o)==FILL_QUIT)goto quit;
					break;
				case '=':
					snprintf(p->message,sizeof(p->message),"%zu",f->top&&f->top<=f->nrows?(size_t)f->rows[f->top-1].line+1:0);
					break;
				case '/':case 'n':{
					char text[256];
					size_t line=f->top<f->nrows?f->rows[f->top].line:f->lines;
					if(k=='/'&&(!read_line(p,"/",text,sizeof(text))||!pattern_set(p,text)))break;
					// nothing written out while it looks: what it skips over is not shown
					if(!search_from(p,f,line,true,&found,NULL)){
						if(!p->message[0])snprintf(p->message,sizeof(p->message),p->have_re?"Pattern not found":"No previous regular expression");
						break;
					}
					// from two lines before the match, as more does
					f->top=row_of_line(f,found>2?found-2:0);
					out_str(&o,"\r\033[K...skipping\r\n");
					if(more_show(p,f,page>1?page-1:1,&o)==FILL_QUIT)goto quit;
					break;
				}
				case ':':{
					int next=read_key(p);
					if(next=='n'&&p->cur+1<p->nfiles){
						out_str(&o,"\r\033[K");
						p->files[++p->cur].top=0;
						f=NULL;
					}else if(next=='p'&&p->cur){
						out_str(&o,"\r\033[K");
						p->files[--p->cur].top=0;
						f=NULL;
					}
					break;
				}
				case 'h':case '?':
					out_str(&o,"\r\033[K");
					for(const char*c=more_help;*c;c++)out_add(&o,*c=='\n'?"\r\n":c,*c=='\n'?2:1);
					break;
			}
			if(!f)break;
		}
	}
	out_flush(&o);
	free(o.data);
	return 0;
quit:
	out_str(&o,"\r\033[K");
	out_flush(&o);
	free(o.data);
	return 0;
}

/* ------------------------------------------------------------------ both */

// each file's text to standard output as it is, for anything but a terminal
static int copy_through(int argc,char**argv){
	int status=0;
	if(optind>=argc)return copy_fd(0,1)<0?1:0;
	for(int i=optind;i<argc;i++){
		int fd=strcmp(argv[i],"-")?open(argv[i],O_RDONLY|O_CLOEXEC):0;
		if(fd<0){
			perror_msg(argv[i]);
			status=1;
			continue;
		}
		if(copy_fd(fd,1)<0){
			perror_msg(argv[i]);
			status=1;
		}
		if(fd)close(fd);
	}
	return status;
}

static int pager_main(pager*p,int argc,char**argv){
	size_t opened=0;
	int status=0,r;
	if(!isatty(1))return copy_through(argc,argv);
	if(optind>=argc&&isatty(0)){
		error_msg("missing filename");
		return 1;
	}
	if((p->tty=open("/dev/tty",O_RDWR|O_CLOEXEC))<0){
		if(!isatty(2))return copy_through(argc,argv);
		p->tty=2;
	}
	p->nfiles=optind<argc?(size_t)(argc-optind):1;
	if(!(p->files=calloc(p->nfiles,sizeof(*p->files)))){
		perror_msg(NULL);
		return 1;
	}
	for(size_t i=0;i<p->nfiles;i++){
		const char*name=optind<argc?argv[optind+(int)i]:"-";
		// the terminal as input would take the keys meant for the pager as text
		if(!strcmp(name,"-")&&isatty(0)){
			error_msg("missing filename");
			status=1;
			continue;
		}
		if((r=file_open(&p->files[opened],name))){
			errno=r;
			perror_msg(name);
			status=1;
			continue;
		}
		opened++;
	}
	p->nfiles=opened;
	if(opened&&terminal_raw(p)<0){
		perror_msg("/dev/tty");
		status=1;
		opened=0;
	}
	if(opened){
		pfile*f=&p->files[0];
		fill_end end=FILL_DONE;
		bool fits=false;
		terminal_size(p);
		/*
		 * less -F: what fits on one screen is written out, and that is all;
		 * whether it does is known once a screen and a row more came, or
		 * all there is, waited for with nothing drawn, as more waits.
		 */
		if(p->less&&p->one_screen&&p->nfiles==1){
			p->less=false;
			end=fill(p,f,page_rows(p)+1,NULL);
			p->less=true;
			fits=end==FILL_DONE&&ended(f)&&f->nrows<=page_rows(p);
		}
		if(end==FILL_QUIT){
			// q or the interrupt key while it was looked at: it quits, nothing shown
		}else if(fits){
			obuf o={0};
			(void)more_show(p,f,page_rows(p),&o);
			out_flush(&o);
			free(o.data);
		}else if(p->less){
			if(less_run(p))status=1;
			(void)full_write(1,"\r\033[K",4);
		}else if(more_run(p))status=1;
		terminal_restore(p);
	}
	for(size_t i=0;i<p->nfiles;i++)file_free(&p->files[i]);
	free(p->files);
	if(p->have_re)regfree(&p->re);
	if(p->tty>2)close(p->tty);
	active=NULL;
	return status;
}

int more_main(int argc,char**argv){
	pager p={.pending_key=-1};
	int option;
	optind=0;
	while((option=getopt(argc,argv,"dn:"))!=-1)switch(option){
		case 'd':p.prompt_help=true;break;
		case 'n':
			if((p.lines_option=atoi(optarg))<=0){
				error_msg("invalid number of lines '%s'",optarg);
				return 1;
			}
			break;
		default:return 1;
	}
	return pager_main(&p,argc,argv);
}

int less_main(int argc,char**argv){
	pager p={.less=true,.pending_key=-1};
	int option;
	optind=0;
	while((option=getopt(argc,argv,"FIiNRSX"))!=-1)switch(option){
		case 'F':p.one_screen=true;break;
		case 'I':p.icase=true;p.smartcase=false;break;
		case 'i':p.icase=p.smartcase=true;break;
		case 'N':p.numbers=true;break;
		case 'R':p.raw=true;break;
		case 'S':p.chop=true;break;
		// the screen is never switched, so there is nothing to keep it from
		case 'X':break;
		default:return 1;
	}
	return pager_main(&p,argc,argv);
}
