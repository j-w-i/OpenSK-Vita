/* The real menu with a deterministic clock, scripted buttons and a text sink. */
#include "platform/input.h"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
static const u32 *keys;
static unsigned polls;
void osk_input_poll(OskInput *in){
    assert(polls<32);
    *in=(OskInput){.pressed=keys[polls++]};
}
static u64 osk_time_us(void){return 90000ull*polls;}
static void osk_gfx_begin_frame(void){}
static void osk_gfx_end_frame(void){}
static void osk_gfx_rect(int x,int y,int w,int h,u32 color){
    (void)color;assert(x>=0 && y>=0 && w>=0 && h>=0 && x+w<=960 && y+h<=544);
}
static void osk_gfx_debug_text(int x,int y,u32 color,const char *fmt,...){
    (void)color;
    assert(x>=0&&y>=0&&x<960&&y<544);
    va_list ap;
    va_start(ap,fmt);
    vprintf(fmt,ap);
    va_end(ap);
    putchar('\n');
}
#include "app/vita/package_menu.inc.h"

static int stop(const OmProgress *p){
    assert(p->id && *p->id);
    printf("Cancel %s\n",p->id);
    return 0;
}
static int show(const OmProgress *p){
    assert(p->id && *p->id);
    printf("Check %s\n",p->id);
    return 1;
}
#include <osk/textail.h>
#include <stdlib.h>
static void preview(void){
    unsigned n=om_tail_reserve();
    assert(n==64+48+4);
    OskTexTailHeader *h=calloc(1,64+n);
    assert(h);
    h->magic=OSK_TEXTAIL_MAGIC; h->version=1; h->header_size=64;
    h->entry_offset=h->data_offset=64; h->max_dim=16;
    om_tail_merge(h,64,64+n);
    assert(h->entry_count==1 && h->data_offset==112 && h->data_size==4);
    OskTexTailEntry *entry=(void *)(h+1);
    assert(entry->key==3 && entry->tail_size==4 && entry->tail_offset==0);
    assert(!memcmp((char *)h+h->data_offset,"RGBA",4));
    free(h);
}
int main(int argc,char **argv){
    assert(argc==2);
    const char *op=argv[1];
    int bad=-1;
    if(strcmp(op,"off"))assert(!om_catalogue(stop) && !om_count() && !om_menu_present());
    assert(om_catalogue(show) && !om_ready(0));
    for(int j=0;j<om_count();j++)assert(!*om_path(j));
    if(!strcmp(op,"off")){
        assert(om_count()==0 && !om_menu_present() && !om_on(0));
    }else if(!strcmp(op,"choose")){
        assert(om_count()==1 && om_menu_present() && !om_on(0));
        const u32 press[32]={0,0,OSK_BTN_CROSS,OSK_BTN_START};
        keys=press;
        om_choose();
        assert(om_ready(0) && !strcmp(om_path(0),"mods/BasePack.osmod"));
    }else if(!strcmp(op,"skip")){
        assert(om_on(0));
        const u32 press[32]={0,0,OSK_BTN_START,OSK_BTN_CIRCLE,OSK_BTN_CIRCLE};
        keys=press;
        om_choose();
        assert(!om_ready(0) && !om_on(0) && !om_save());
    }else if(!strcmp(op,"all")){
        assert(om_count()==2 && om_on(0) && !om_on(1));
        om_switch(0);
        om_switch(1);
        assert(om_wanted(1)&&!om_on(1)&&*om_problem(1));
        assert(!om_prepare(show,&bad)&&bad==1&&!om_ready(0));
        om_switch(0);
        assert(om_on(0)&&om_on(1)&&!om_ready(1));
        assert(!om_prepare(stop,&bad)&&bad==-1&&!om_save());
        const u32 press[32]={0,OSK_BTN_DOWN,OSK_BTN_UP,OSK_BTN_START};
        keys=press;
        om_choose();
        assert(om_ready(0)&&om_ready(1));
        assert(om_catalogue(NULL)&&om_on(0)&&om_on(1));
        assert(om_prepare(show,&bad)&&om_ready(1));
        om_switch(0);
        assert(!om_ready(1)&&!om_on(1)&&!om_save());
        om_switch(0);
        assert(om_prepare(show,&bad)&&om_ready(0)&&om_ready(1)&&om_save());
    }else if(!strcmp(op,"clash")){
        assert(om_present(0)==1&&om_present(1)==1);
        assert(om_wanted(0)&&om_wanted(1));
        assert(om_on(0)&&!om_on(1)&&*om_problem(1));
        assert(!om_prepare(show,&bad)&&bad==1&&!om_ready(0));
    }else if(!strcmp(op,"bad")){
        assert(om_count()==2&&om_present(0)<0&&!om_on(0));
        om_switch(0);
        assert(!om_wanted(0));
    }else if(!strcmp(op,"crc")){
        assert(om_on(0)&&om_on(1));
        assert(!om_prepare(show,&bad)&&bad==1&&!om_ready(0)&&!om_ready(1)&&!om_save());
    }else if(!strcmp(op,"preview")){
        assert(om_count()==1 && om_present(0)==1);
        om_switch(0);
        assert(om_prepare(show,&bad)&&om_ready(0));
        preview();
    }else if(!strcmp(op,"limit")){
        assert(om_count()==32 && om_present(31)==1);
        for(int j=0;j<32;j++)om_switch(j);
        assert(om_prepare(NULL,&bad)&&om_ready(0)&&om_ready(31));
    }else assert(0);
    om_report(stdout);
    return 0;
}
