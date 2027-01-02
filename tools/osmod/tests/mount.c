/* Run against the patched OSKP reader using temporary data made by run.py. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "app/vita/osmod.h"
#include "asset/pak.h"

int main(void) {
    assert(om_catalogue(NULL) && om_count()==1 && om_present(0)==1);
    if(!om_on(0))om_switch(0);
    assert(om_prepare(NULL,NULL) && om_ready(0));
    OskPak *early=osk_pak_mount("early.osk");
    OskPak *overlay=osk_pak_mount(om_path(0));
    OskPak *late=osk_pak_mount("late.osk");
    assert(early && overlay && late);
    OskPak *owner=NULL;
    const OskPakEntry *e=osk_assets_find(1,&owner);
    assert(e && owner==overlay && e->type==OSK_ASSET_TEXTURE);
    char data[4];
    assert(osk_pak_read_sync(owner,e,0,data,sizeof data)==4 && !memcmp(data,"OSKT",4));
    assert(osk_pak_mount(om_path(0))==overlay);
    osk_pak_unmount(overlay);
    assert(osk_assets_find(1,&owner) && owner==overlay);
    osk_pak_unmount(overlay);
    assert(osk_assets_find(1,&owner) && owner==late);
    osk_pak_unmount(late);
    assert(osk_assets_find(1,&owner) && owner==early);
    osk_pak_unmount_all();
    assert(!osk_assets_find(1,&owner) && !owner);
    puts("PASS   Mounted asset, read, priority and unmount");
    return 0;
}
