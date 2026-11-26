#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<wchar.h>
#include<stdlib.h>

weak_func size_t mbsnrtowcs(wchar_t*wcs,const char**src,size_t n,size_t wn,mbstate_t*st){
	size_t l,cnt=0,n2;
	wchar_t*ws,wbuf[256];
	static mbstate_t internal_state;
	const char*s=*src,*tmp_s;
	if(!st)st=&internal_state;
	if(!wcs)ws=wbuf,wn=ARRAYLEN(wbuf);
	else ws=wcs;
	while(s&&wn&&((n2=n/4)>=wn||n2>32)){
		if(n2>=wn)n2=wn;
		tmp_s=s;
		l=mbsrtowcs(ws,&s,n2,st);
		if(!(l+1)){cnt=l,wn=0;break;}
		if(ws!=wbuf)ws+=l,wn-=l;
		n=s?n-(s-tmp_s):0,cnt+=l;
	}
	if(s)while(wn&&n){
		l=mbrtowc(ws,s,n,st);
		if(l==(size_t)-1){cnt=l;break;}
		if(l==(size_t)-2){cnt=l,s+=n,n=0;break;}
		if(!l){s=0;break;}
		s+=l,n-=l,ws++,wn--,cnt++;
	}
	if(wcs)*src=s;
	return cnt;
}
