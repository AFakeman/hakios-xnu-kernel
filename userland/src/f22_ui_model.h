/* SPDX-License-Identifier: MIT; native UI state, independent of hardware and syscalls. */
#ifndef F22_UI_MODEL_H
#define F22_UI_MODEL_H
#include <stdint.h>
struct ui_model { unsigned app,selected,theme,setting,exit_requested; int64_t value,lhs; char op; unsigned fresh,error; char dial[33],draft[97]; unsigned dial_n,draft_n; };
static void ui_operator(struct ui_model *m,char op) {m->lhs=m->value;m->op=op;m->fresh=1;m->error=0;}
static void ui_equal(struct ui_model *m) {
    int64_t r=m->value;
    if(m->op=='+')r=m->lhs+m->value;
    if(m->op=='-')r=m->lhs-m->value;
    if(m->op=='*')r=m->lhs*m->value;
    if(m->op=='/') {if(!m->value){m->error=1;return;}r=m->lhs/m->value;}
    if(r>999999999||r< -999999999){m->error=1;return;}
    m->value=r;m->op=0;m->fresh=1;
}
static void ui_key(struct ui_model *m,unsigned code) {
    int digit=code>=2&&code<=10?(int)code-1:code==11?0:-1;
    if(code==139||code==158){m->app=0;return;}
    if(!m->app) {
        if(code==105&&m->selected%2)m->selected--;
        if(code==106&&!(m->selected%2))m->selected++;
        if(code==103&&m->selected>=2)m->selected-=2;
        if(code==108&&m->selected<4)m->selected+=2;
        if(code==353||code==28)m->app=m->selected+1;
        if(digit>=1&&digit<=6){m->selected=(unsigned)digit-1;m->app=(unsigned)digit;}
        return;
    }
    if(m->app==3) {
        if(digit>=0) {if(m->fresh||m->error){m->value=0;m->fresh=m->error=0;}if(m->value>=0&&m->value<=99999999)m->value=m->value*10+digit;}
        if(code==106)ui_operator(m,'+');if(code==105)ui_operator(m,'-');
        if(code==103)ui_operator(m,'*');if(code==108)ui_operator(m,'/');
        if(code==353||code==28)ui_equal(m);
        if(code==522){m->value=m->lhs=0;m->error=m->op=m->fresh=0;}
        if(code==523)m->value/=10;
    } else if(m->app==1) {
        if(digit>=0&&m->dial_n<32){m->dial[m->dial_n++]=(char)('0'+digit);m->dial[m->dial_n]=0;}
        if(code==523&&m->dial_n)m->dial[--m->dial_n]=0;
        if(code==522){m->dial_n=0;m->dial[0]=0;}
    } else if(m->app==2||m->app==4) {
        if(digit>=0&&m->draft_n<96){m->draft[m->draft_n++]=(char)('0'+digit);m->draft[m->draft_n]=0;}
        if(code==523&&m->draft_n)m->draft[--m->draft_n]=0;
        if(code==522){m->draft_n=0;m->draft[0]=0;}
    } else if(m->app==5) {
        if(code==103&&m->setting)m->setting--;
        if(code==108&&m->setting<2)m->setting++;
        if(code==353||code==28){if(m->setting==0)m->theme^=1;if(m->setting==1)m->app=6;if(m->setting==2)m->exit_requested=1;}
    }
}
/* GSL1691 raw report -> 640x960 screen. Fitted from three paired Android log lines
 * (raw 586,288 -> 320,228; 603,428 -> 475,207; 518,141 -> 156,313): axes are swapped. */
static void ui_touch_map(unsigned rawx,unsigned rawy,unsigned *x,unsigned *y) {
    unsigned sx=rawy*640u/576u,sy=rawx*960u/768u;
    *x=sx>639u?639u:sx;*y=sy>=960u?0u:959u-sy;
}
/* Home tile nearest to (x,y) within a 24-pixel tolerance, so taps in the gaps between
 * tiles still land; -1 when nothing is close enough. */
static int ui_tile_at(unsigned x,unsigned y) {
    int best=-1;unsigned best_d=25;
    for(unsigned a=0;a<6;a++) {
        unsigned tx=28+(a%2)*304,ty=220+(a/2)*206;
        unsigned dx=x<tx?tx-x:x>=tx+284?x-(tx+283):0,dy=y<ty?ty-y:y>=ty+184?y-(ty+183):0;
        unsigned d=dx>dy?dx:dy;
        if(d<best_d){best_d=d;best=(int)a;}
    }
    return best;
}
/* Finger down over the home screen: highlight the tile that a release would open. */
static void ui_hover(struct ui_model *m,unsigned x,unsigned y) {
    int a=m->app?-1:ui_tile_at(x,y);
    if(a>=0)m->selected=(unsigned)a;
}
/* A completed tap at screen (x,y). Returns 1 when it changed the interface. */
static int ui_tap(struct ui_model *m,unsigned x,unsigned y) {
    if(!m->app) {
        int a=ui_tile_at(x,y);
        if(a<0)return 0;
        m->selected=(unsigned)a;m->app=(unsigned)a+1;return 1;
    }
    if(y<120||y>=840){m->app=0;return 1;}
    if(m->app==5) {
        for(unsigned i=0;i<3;i++)if(x>=16&&x<624&&y>=140+i*140&&y<272+i*140) {
            m->setting=i;ui_key(m,353);return 1;
        }
    }
    return 0;
}
#endif
