#include <assert.h>
#include "f22_ui_model.h"
int main(void) {
 struct ui_model m={0};
 ui_key(&m,108);assert(m.selected==2);ui_key(&m,353);assert(m.app==3);
 ui_key(&m,3);ui_key(&m,106);ui_key(&m,4);ui_key(&m,353);assert(m.value==5&&!m.error);
 ui_key(&m,108);ui_key(&m,11);ui_key(&m,353);assert(m.error);
 ui_key(&m,522);assert(!m.error&&m.value==0);
 m.value=999999999;ui_operator(&m,'*');m.value=999999999;ui_equal(&m);assert(m.error);
 ui_key(&m,158);assert(!m.app);ui_key(&m,2);assert(m.app==1);
 for(unsigned i=0;i<1000;i++)ui_key(&m,3);assert(m.dial_n==32&&m.dial[32]==0);
 ui_key(&m,158);ui_key(&m,5);assert(m.app==4);
 for(unsigned i=0;i<1000;i++)ui_key(&m,4);assert(m.draft_n==96&&m.draft[96]==0);
 ui_key(&m,158);ui_key(&m,6);assert(m.app==5);
 ui_key(&m,353);assert(m.theme);ui_key(&m,108);ui_key(&m,108);ui_key(&m,353);assert(m.exit_requested);
 struct ui_model n={0};unsigned x,y;
 ui_touch_map(586,288,&x,&y);assert(x>=318&&x<=322&&y>=226&&y<=230);
 ui_touch_map(603,428,&x,&y);assert(x>=473&&x<=477&&y>=204&&y<=209);
 ui_touch_map(518,141,&x,&y);assert(x>=154&&x<=158&&y>=310&&y<=315);
 ui_touch_map(4095,4095,&x,&y);assert(x==639&&y==0);ui_touch_map(0,0,&x,&y);assert(x==0&&y==959);
 assert(!ui_tap(&n,10,10)&&!n.app);
 assert(ui_tap(&n,320+150,220+206+90)&&n.app==4&&n.selected==3);
 assert(!ui_tap(&n,300,500)&&n.app==4);assert(ui_tap(&n,300,40)&&!n.app);
 assert(ui_tap(&n,100,650)&&n.app==5);assert(ui_tap(&n,300,200)&&n.theme);
 assert(ui_tap(&n,300,340)&&n.app==6);assert(ui_tap(&n,300,900)&&!n.app);
 assert(ui_tap(&n,100,650)&&n.app==5&&!n.exit_requested);assert(ui_tap(&n,300,480)&&n.exit_requested);
 struct ui_model g={0};
 assert(ui_tap(&g,111,411)&&g.app==1);ui_tap(&g,273,104);assert(!g.app);
 assert(ui_tap(&g,320,300)&&g.app==1);ui_tap(&g,300,850);assert(!g.app);
 assert(ui_tap(&g,320,415)&&(g.app==3||g.app==4));g.app=0;
 assert(!ui_tap(&g,320,150)&&!g.app);assert(!ui_tap(&g,320,850)&&!g.app);
 ui_hover(&g,600,800);assert(g.selected==5&&!g.app);
 for(unsigned y=0;y<960;y+=7)for(unsigned x=0;x<640;x+=7){struct ui_model h={0};ui_tap(&h,x,y);assert(h.app<=6);}
 return 0;
}
