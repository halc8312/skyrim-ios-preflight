/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_shortcut.h"
#include "mod_ece_request.h"
#include "loading_menu.h"

#include <assert.h>
#include <string.h>

static uint64_t now = 1000;
static SkyrimEceView view;
uint64_t skyrim_mobile_now(void) { return now; }
SkyrimEceView skyrim_ece_request_snapshot(void) { return view; }

static void journal(void) {
    skyrim_ece_shortcut_event(CLASSIC_MENU_JOURNAL,true,CLASSIC_MENU_JOURNAL);
    assert(skyrim_ece_shortcut_entry() == SKYRIM_ECE_ENTRY_JOURNAL);
}
static void open_console(void) {
    assert(skyrim_ece_shortcut_press(SKYRIM_ECE_ENTRY_JOURNAL));
    assert(skyrim_ece_shortcut_frame() == 0);
    assert(skyrim_ece_shortcut_frame() == 27);
    skyrim_ece_shortcut_event(CLASSIC_MENU_JOURNAL,false,0);
    assert(!skyrim_ece_shortcut_held());
    assert(!skyrim_ece_shortcut_frame());
    assert(skyrim_ece_shortcut_frame() == '`');
    skyrim_ece_shortcut_event(CLASSIC_MENU_CONSOLE,true,CLASSIC_MENU_CONSOLE);
}
static void type_command(void) {
    char seen[32] = {0};
    unsigned previous = 0, length = 0;
    for (unsigned i = 0; i < 160; ++i) {
        unsigned key = skyrim_ece_shortcut_frame();
        if (key && key != previous) { assert(length < sizeof(seen)-1); seen[length++] = (char)key; }
        assert(skyrim_ece_shortcut_held()==key);
        previous = key;
    }
    assert(!strcmp(seen,"showracemenu"));
    assert(skyrim_ece_shortcut_entry() == SKYRIM_ECE_ENTRY_REVIEW);
}

int main(void) {
    journal();
    assert(!skyrim_ece_shortcut_press(SKYRIM_ECE_ENTRY_JOURNAL));
    view.enabled = true;
    skyrim_ece_shortcut_other(42,true);
    skyrim_ece_shortcut_other(42,true);
    skyrim_ece_shortcut_other(63,false);
    assert(!skyrim_ece_shortcut_entry());
    skyrim_ece_shortcut_other(42,false);
    open_console();
    type_command();
    assert(skyrim_ece_shortcut_press(SKYRIM_ECE_ENTRY_REVIEW));
    assert(!skyrim_ece_shortcut_frame());
    assert(skyrim_ece_shortcut_frame()=='\r');
    skyrim_ece_shortcut_event(CLASSIC_MENU_CHARGEN,true,CLASSIC_MENU_CHARGEN|CLASSIC_MENU_CONSOLE);
    bool closed = false;
    for (unsigned i=0;i<20;++i) if (skyrim_ece_shortcut_frame()=='`') { closed=true; break; }
    assert(closed);
    skyrim_ece_shortcut_event(CLASSIC_MENU_CONSOLE,false,CLASSIC_MENU_CHARGEN);
    assert(skyrim_ece_shortcut_entry()==SKYRIM_ECE_ENTRY_FACE && !skyrim_ece_shortcut_held());

    journal(); open_console();
    assert(!skyrim_ece_shortcut_frame()); assert(skyrim_ece_shortcut_frame()=='s');
    skyrim_ece_shortcut_cancel();
    assert(!skyrim_ece_shortcut_held() && !skyrim_ece_shortcut_frame());
    journal(); open_console(); type_command(); ++view.scope.profile_generation;
    assert(!skyrim_ece_shortcut_press(SKYRIM_ECE_ENTRY_REVIEW)); assert(!skyrim_ece_shortcut_frame());
    journal(); open_console(); type_command(); now+=UINT64_C(31000000000);
    assert(!skyrim_ece_shortcut_press(SKYRIM_ECE_ENTRY_REVIEW));
    assert(!skyrim_ece_shortcut_frame() && !skyrim_ece_shortcut_entry());
    journal(); open_console(); skyrim_ece_shortcut_event(CLASSIC_MENU_LOADING,true,CLASSIC_MENU_LOADING|CLASSIC_MENU_CONSOLE);
    assert(!skyrim_ece_shortcut_frame() && !skyrim_ece_shortcut_entry());
    journal(); assert(skyrim_ece_shortcut_press(SKYRIM_ECE_ENTRY_JOURNAL));
    now+=UINT64_C(16000000000);
    assert(!skyrim_ece_shortcut_frame());
    view.quarantined=true; assert(!skyrim_ece_shortcut_press(SKYRIM_ECE_ENTRY_JOURNAL));
}
