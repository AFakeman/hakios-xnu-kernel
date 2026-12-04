/* SPDX-License-Identifier: APSL-2.0
 * Native F22 Pro interface: no dyld or proprietary userspace. Raw Darwin syscalls.
 * The font is generated locally and excluded from the repository.
 */
#include <stdint.h>
#include <stddef.h>
#include "font8x16.h"
#include "f22_ui_model.h"
#include "f22_keymap.h"
#if __has_include("redwood_gsl1691_fw.h")
#include "redwood_gsl1691_fw.h" /* tools/mktouchfw_f22pro.py, from the phone's own kernel; never committed */
#define F22_TOUCH_FW 1
#endif
#define W 640u
#define H 960u
static struct { uint32_t magic,w,h,stride; uint32_t pixel[W*H]; } frame = {0x31463232,W,H,W*4,{0}};
static int console;
static struct ui_model model;
static uint32_t active_cpus=1, memory_mib=768;
static long sc(long n,long a,long b,long c,long d,long e,long f) {
    register long r0 __asm__("x0")=a,r1 __asm__("x1")=b,r2 __asm__("x2")=c;
    register long r3 __asm__("x3")=d,r4 __asm__("x4")=e,r5 __asm__("x5")=f,r16 __asm__("x16")=n;
    __asm__ volatile("svc #0x80" : "+r"(r0) : "r"(r1),"r"(r2),"r"(r3),"r"(r4),"r"(r5),"r"(r16) : "memory","cc");
    return r0;
}
static unsigned len(const char *s) { unsigned n=0;while(s[n])n++;return n; }
static void say(const char *s) { sc(4,console,(long)s,len(s),0,0,0); }
static void number(uint32_t v) { char b[16];unsigned at=sizeof b;do{b[--at]=(char)('0'+v%10);v/=10;}while(v);sc(4,console,(long)(b+at),sizeof b-at,0,0,0); }
static long ctl(const char *name,void *out,size_t *size,const void *in,size_t n) { return sc(274,(long)name,len(name),(long)out,(long)size,(long)in,n); }
static void sleep_ms(unsigned ms) { struct {long sec;int usec;int pad;} t={ms/1000,(ms%1000)*1000,0};sc(93,0,0,0,0,(long)&t,0); }
static void rect(unsigned x,unsigned y,unsigned w,unsigned h,uint32_t color) {
    for(unsigned j=y;j<y+h&&j<H;j++)for(unsigned i=x;i<x+w&&i<W;i++)frame.pixel[j*W+i]=color|0xff000000;
}
static void text(unsigned x,unsigned y,const char *s,unsigned scale,uint32_t color) {
    for(;*s;s++,x+=8*scale) {
        unsigned c=(unsigned char)*s;if(c<32||c>126)c='?';
        for(unsigned j=0;j<16;j++)for(unsigned i=0;i<8;i++)if(font8x16[c-32][j]&(0x80u>>i))rect(x+i*scale,y+j*scale,scale,scale,color);
    }
}
static uint32_t hash(void) { uint32_t h=2166136261u;for(unsigned i=0;i<W*H;i++)h=(h^(frame.pixel[i]|0xff000000))*16777619u;return h; }
static void home(unsigned selected,unsigned tick) {
    static const char *names[]={"PHONE","MESSAGES","CALCULATOR","NOTES","SETTINGS","SYSTEM"};
    static const uint32_t colors[]={0x168a73,0x337cbd,0x935eb3,0xba7c34,0x5c6e8f,0x53704d};
    rect(0,0,W,H,0x101823);rect(0,0,W,62,0x1d2b3b);
    text(24,16,"HakiOS",2,0xffffff);text(420,20,"F22 PRO",1,0x8cdfc9);
    text(30,98,"Welcome",3,0xffffff);text(32,158,"Native Darwin interface",1,0x9eb0c8);
    for(unsigned a=0;a<6;a++) {
        unsigned x=28+(a%2)*304,y=220+(a/2)*206;
        rect(x,y,284,184,a==selected?0xa9f0d7:0x273648);
        rect(x+4,y+4,276,176,colors[a]);
        text(x+20,y+26,a==0?"01":a==1?"02":a==2?"03":a==3?"04":a==4?"05":"06",3,0xffffff);
        text(x+20,y+118,names[a],2,0xffffff);
    }
    rect(28,858,584,4,0x2a4057);rect(28,858,20+(tick%56)*10,4,0x80ddbd);
    text(30,884,"ARROWS: SELECT    OK: OPEN",1,0x9eb0c8);
    text(30,912,"BACK: HOME       ANDROID AUTO RETURN",1,0x7394a8);
}
static void decimal(char *out,int64_t v) {
    char b[24];unsigned n=0,at=0;if(v<0){out[at++]='-';v=-v;}
    do{b[n++]=(char)('0'+v%10);v/=10;}while(v);while(n)out[at++]=b[--n];out[at]=0;
}
static void app_screen(unsigned tick) {
    static const char *names[]={"HOME","PHONE","MESSAGES","CALCULATOR","NOTES","SETTINGS","SYSTEM"};
    if(!model.app){home(model.selected,tick/5);return;}
    rect(0,0,W,H,model.theme?0x243b4c:0x101823);rect(0,0,W,92,0x1d2b3b);
    text(28,26,names[model.app],2,0xffffff);
    if(model.app==3) {
        char value[24];decimal(value,model.value);rect(28,135,584,144,0x263e50);
        text(50,173,model.error?"ERROR":value,3,0xa9f0d7);
        char op[2]={model.op,0};if(model.op)text(560,108,op,2,0xa9f0d7);
        text(32,338,"DIGITS: ENTER NUMBER",2,0xffffff);
        text(32,412,"RIGHT +     LEFT -",2,0x9eb0c8);
        text(32,474,"UP *        DOWN /",2,0x9eb0c8);
        text(32,536,"OK =        STAR CLEAR",2,0x9eb0c8);
        text(32,598,"POUND: DELETE",2,0x9eb0c8);
    } else if(model.app==1) {
        text(32,150,"MODEM OFFLINE",2,0xe1b16e);text(32,238,model.dial,2,0xffffff);
        text(32,400,"DIGITS: NUMBER",2,0x9eb0c8);text(32,460,"POUND: DELETE",2,0x9eb0c8);
    } else if(model.app==2||model.app==4) {
        text(32,130,"RAM-ONLY DRAFT",2,0xe1b16e);
        for(unsigned row=0;row<5;row++){char line[23];unsigned j=0;for(;j<22&&row*22+j<model.draft_n;j++)line[j]=model.draft[row*22+j];line[j]=0;text(32,230+row*44,line,2,0xffffff);}
        text(32,680,"DIGITS: TYPE",2,0x9eb0c8);text(32,740,"POUND: DELETE  STAR: CLEAR",1,0x9eb0c8);
    } else if(model.app==5) {
        static const char *options[]={"TOGGLE THEME","SYSTEM INFO","RETURN TO ANDROID"};
        for(unsigned i=0;i<3;i++){rect(28,150+i*140,584,112,model.setting==i?0x337866:0x263e50);text(46,187+i*140,options[i],2,0xffffff);}
    } else {
        text(32,150,"DARWIN 22.5.0",2,0xffffff);text(32,220,"NATIVE PID 1",2,0x9eb0c8);
        text(32,290,"640 x 960 FRAMEBUFFER",2,0x9eb0c8);text(32,360,"PHYSICAL KEY MATRIX",2,0x9eb0c8);
        char value[24];decimal(value,active_cpus);text(32,430,value,2,0x9eb0c8);text(80,430,"CORES",2,0x9eb0c8);decimal(value,memory_mib);text(220,430,value,2,0x9eb0c8);text(330,430,"MIB",2,0x9eb0c8);
    }
    text(32,898,"BACK OR MENU: HOME",2,0x80ddbd);
}
static void poll_keys(unsigned tick) {
    static unsigned char previous[72],stable[72],seen_up[72],count[72];
    uint32_t keys[8];size_t n=sizeof keys;
    long r=ctl("kern.redwood.f22.keys",keys,&n,0,0);
    if(r||n!=sizeof keys){if(!tick){say("F22KEY: unavailable code=");number((uint32_t)r);say("\n");}return;}
    if(!tick){say("F22KEY: baseline ");for(unsigned i=1;i<8;i++){number(keys[i]);say(" ");}say("\n");}
    for(unsigned i=0;i<72;i++) {
        unsigned down=!(keys[2+i/16]&(1u<<(i%16)));
        if(!down)seen_up[i]=1;
        if(previous[i]==down){if(count[i]<3)count[i]++;}else{previous[i]=(unsigned char)down;count[i]=1;}
        if(count[i]<2||down==stable[i])continue;
        stable[i]=(unsigned char)down;
        if(!down||!seen_up[i]||!f22_keymap[i])continue;
        ui_key(&model,f22_keymap[i]);
        say("F22KEY: index=");number(i);say(" code=");number(f22_keymap[i]);say(" app=");number(model.app);say(" value=");number((uint32_t)model.value);say("\n");
    }
}
static unsigned touch_down,touch_x,touch_y,touch_samples,press_x,press_y,flagged;
static void poll_touch(unsigned tick) {
    static uint32_t last_count=99,last_error=99,last_wake=99,last_ack=99,last_pmic=99,last_fw=99;
    uint32_t touch[24];size_t n=sizeof touch;
    long r=ctl("kern.redwood.f22.touch",touch,&n,0,0);
    if(r||n!=sizeof touch){if(!tick){say("F22TOUCH: unavailable code=");number((uint32_t)r);say("\n");}return;}
    unsigned fingers=!touch[1]&&touch[3]>0&&touch[3]<=10?touch[3]:0;
    /* Raw Y above 12 bits carries controller flags (e.g. 0x4197); the vendor's proprietary
     * filter is not ported, so such samples keep the finger down but are not used as positions. */
    if(fingers&&touch[5]>0xfffu)flagged++;
    else if(fingers) {
        ui_touch_map(touch[4],touch[5],&touch_x,&touch_y);
        if(!touch_samples){press_x=touch_x;press_y=touch_y;}
        touch_samples++;ui_hover(&model,press_x,press_y);
    }
    if(!tick||touch[3]!=last_count||touch[1]!=last_error||touch[15]!=last_wake||touch[14]!=last_ack||touch[18]!=last_pmic||touch[19]!=last_fw||(fingers&&tick%25==0)) {
        say("F22TOUCH: v=");number(touch[0]);say(" err=");number(touch[1]);say(" fw=");number(touch[2]);say(" fingers=");number(touch[3]);
        say(" rawx=");number(touch[4]);say(" rawy=");number(touch[5]);say(" x=");number(touch_x);say(" y=");number(touch_y);
        say(" pins=");number(touch[7]);say(" mode=");number(touch[10]);say(" rst=");number(touch[12]);say(" int=");number(touch[13]);
        say(" ack=");number(touch[14]);say(" wake=");number(touch[15]);say(" reads=");number(touch[8]);say(" errs=");number(touch[9]);
        say(" pmic0=");number(touch[16]);say(" power=");number(touch[17]);say(" pmic=");number(touch[18]);
        say(" fwstate=");number(touch[19]);say(" fwentries=");number(touch[20]);say(" fwstatus=");number(touch[21]);say("\n");
    }
#ifdef F22_TOUCH_FW
    static int fw_sent;
    if(!fw_sent&&touch[15]&2) {
        fw_sent=1;say("F22TOUCH: loading firmware entries=");number(sizeof gsl1691_fw/5);say("\n");
        long fr=ctl("kern.redwood.f22.touchfw",0,0,gsl1691_fw,sizeof gsl1691_fw);
        say("F22TOUCH: firmware load code=");number((uint32_t)fr);say("\n");
    }
#endif
    last_count=touch[3];last_error=touch[1];last_wake=touch[15];last_ack=touch[14];last_pmic=touch[18];last_fw=touch[19];
    if(fingers){touch_down=1;return;}
    if(touch_down&&touch_samples>=1) {
        /* Hit-test where the finger landed; lifting often drifts by tens of pixels. */
        int changed=ui_tap(&model,press_x,press_y);
        say("F22TAP: x=");number(press_x);say(" y=");number(press_y);say(" lift_x=");number(touch_x);say(" lift_y=");number(touch_y);say(" flagged=");number(flagged);say(" app=");number(model.app);say(changed?" changed\n":" ignored\n");
    }
    touch_down=0;touch_samples=0;flagged=0;
}
void start(void) {
    console=(int)sc(5,(long)"/dev/console",2,0,0,0,0);
    say("F22UI: native interface starting\n");
    size_t cpu_size=sizeof active_cpus;uint64_t mem=0;size_t mem_size=sizeof mem;
    ctl("hw.activecpu",&active_cpus,&cpu_size,0,0);ctl("hw.memsize",&mem,&mem_size,0,0);memory_mib=(uint32_t)(mem>>20);
    say("F22UI: active CPUs=");number(active_cpus);say(" memory MiB=");number(memory_mib);say("\n");
    {
        uint32_t e[16];size_t en=sizeof e;long er=ctl("kern.redwood.f22.emmc",e,&en,0,0);
        if(er||en!=sizeof e){say("F22EMMC: unavailable code=");number((uint32_t)er);say("\n");}
        else {say("F22EMMC: stages=");number(e[1]);say(" super_first=");number(e[2]);say(" super_blocks=");number(e[3]);
            say(" meta=");number(e[4]);say(":");number(e[5]);say(" span=");number(e[6]);say(":");number(e[7]);
            say(" nx_blocks=");number(e[8]);say(" ms=");number(e[9]);say(" errors=");number(e[10]);say(" status=");number(e[11]);say(" reads=");number(e[12]);say("\n");}
    }
    {
        /* f22_emmchash=1: hash the whole system span natively, 64 MiB a call, for comparison on the host. */
        uint32_t r[2]={0,64},h[8];size_t hn=sizeof h;
        if(!ctl("kern.redwood.f22.emmchash",h,&hn,r,sizeof r)) {
            for(uint32_t at=0;at<2362;at+=64) {
                r[0]=at;r[1]=2362-at<64?2362-at:64;hn=sizeof h;
                long er=ctl("kern.redwood.f22.emmchash",h,&hn,r,sizeof r);
                say("F22HASH: mib=");number(at);say(" n=");number(r[1]);say(" code=");number((uint32_t)er);say(" err=");number(h[1]);
                say(" hash=");number(h[2]);say(":");number(h[3]);say(" ms=");number(h[4]);say(" retries=");number(h[5]);say(" status=");number(h[6]);say("\n");
            }
            say("F22HASH: done\n");
        }
    }
    uint32_t info[8];size_t size=sizeof info;
    long rc=ctl("kern.redwood.f22.info",info,&size,0,0);
    if(rc||size!=sizeof info||info[1]!=W||info[2]!=H||info[3]!=W*4) {say("F22UI: display unavailable, code=");number((uint32_t)rc);say("\n");for(;;)sleep_ms(1000);}
    unsigned tick=0;
    for(;;tick++) {
        poll_keys(tick);
        poll_touch(tick);
        if(model.exit_requested){uint32_t one=1;say("F22UI: user requested Android\n");ctl("kern.redwood.f22.exit",0,0,&one,sizeof one);for(;;)sleep_ms(1000);}
        if(tick%5){sleep_ms(20);continue;}
        app_screen(tick);
        if(touch_down){rect(touch_x>=18?touch_x-18:0,touch_y>=3?touch_y-3:0,36,6,0xff5a5a);rect(touch_x>=3?touch_x-3:0,touch_y>=18?touch_y-18:0,6,36,0xff5a5a);}
        uint32_t expected=hash();rc=ctl("kern.redwood.f22.frame",0,0,&frame,sizeof frame);
        size=sizeof info;long r=ctl("kern.redwood.f22.info",info,&size,0,0);
        if(tick==0||tick%20==0) {
            say("F22UI: frames=");number(info[5]);say(" expected=");number(expected);say(" readback=");number(info[6]);
            say(!rc&&!r&&expected==info[6]?" MATCH\n":" ERROR\n");
        }
        if(rc||r||expected!=info[6]) {for(;;)sleep_ms(1000);}
        sleep_ms(20);
    }
}
