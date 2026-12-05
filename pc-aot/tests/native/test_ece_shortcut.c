/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_shortcut.h"
#include "mod_ece_request.h"
#include "loading_menu.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint64_t now = 1000;
static SkyrimEceView view;
uint64_t skyrim_mobile_now(void) { return now; }
SkyrimEceView skyrim_ece_request_snapshot(void) { return view; }

static void journal(void) {
    skyrim_ece_shortcut_event(CLASSIC_MENU_JOURNAL,true,CLASSIC_MENU_JOURNAL);
    assert(skyrim_ece_shortcut_entry() == SKYRIM_ECE_ENTRY_JOURNAL);
}
static void open_selected_console(void) {
    assert(skyrim_ece_shortcut_frame() == 0);
    assert(skyrim_ece_shortcut_frame() == 27);
    skyrim_ece_shortcut_event(CLASSIC_MENU_JOURNAL,false,0);
    assert(!skyrim_ece_shortcut_held());
    assert(!skyrim_ece_shortcut_frame());
    assert(skyrim_ece_shortcut_frame() == '`');
    skyrim_ece_shortcut_event(CLASSIC_MENU_CONSOLE,true,CLASSIC_MENU_CONSOLE);
}
static void open_console(void) {
    assert(skyrim_ece_shortcut_press(SKYRIM_ECE_ENTRY_JOURNAL));
    open_selected_console();
}
static void expect_command(const char *expected) {
    char seen[32] = {0};
    unsigned previous = 0, length = 0;
    for (unsigned i = 0; i < 160; ++i) {
        unsigned key = skyrim_ece_shortcut_frame();
        if (key && key != previous) { assert(length < sizeof(seen)-1); seen[length++] = (char)key; }
        assert(skyrim_ece_shortcut_held()==key);
        previous = key;
    }
    assert(!strcmp(seen,expected));
    assert(skyrim_ece_shortcut_entry() == SKYRIM_ECE_ENTRY_REVIEW);
}
static void type_command(void) { expect_command("showracemenu"); }

static void height_choices(unsigned scale) {
    skyrim_ece_shortcut_set_slider_scale(scale);
    unsigned low=100-30*scale,high=100+30*scale;
    journal();
    assert(!skyrim_ece_shortcut_height(low-1) && !skyrim_ece_shortcut_height(high+1));
    for (unsigned value=low; value<=high; ++value) {
        char expected[32];
        snprintf(expected,sizeof expected,"player.setscale %u.%02u",value/100,value%100);
        assert(skyrim_ece_shortcut_height(value));
        open_selected_console();
        expect_command(expected);
        assert(skyrim_ece_shortcut_review_height()==value);
        assert(!skyrim_ece_shortcut_press(SKYRIM_ECE_ENTRY_REVIEW));
        assert(!skyrim_ece_shortcut_confirm_height(value==high?low:value+1));
        assert(skyrim_ece_shortcut_confirm_height(value));
        bool enter=false, close=false;
        for (unsigned i=0;i<16;++i) {
            unsigned key=skyrim_ece_shortcut_frame();
            enter |= key=='\r';
            close |= key=='`';
        }
        assert(enter && close);
        skyrim_ece_shortcut_event(CLASSIC_MENU_CONSOLE,false,0);
        assert(!skyrim_ece_shortcut_held() && !skyrim_ece_shortcut_review_height());
        journal();
    }
    assert(skyrim_ece_shortcut_height(90));
    open_selected_console(); expect_command("player.setscale 0.90");
    ++view.scope.profile_generation;
    assert(!skyrim_ece_shortcut_confirm_height(90));
    assert(!skyrim_ece_shortcut_frame());
    assert(!skyrim_ece_shortcut_review_height());
    journal();
}

static void request_editor(void) {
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

}

int main(void) {
    journal();
    assert(!skyrim_ece_shortcut_press(SKYRIM_ECE_ENTRY_JOURNAL));
    view.enabled = true;
    height_choices(1);
    height_choices(2);
    skyrim_ece_shortcut_set_slider_scale(1);
    uint64_t owner = view.scope.profile_generation, pending = 0;
    uint32_t rgb = 0;
    assert(owner && !skyrim_ece_request_hair_rgb(owner, 0x1000000));
    assert(skyrim_ece_request_hair_rgb(owner, 0x804020));
    assert(!skyrim_ece_request_hair_rgb(owner, 0xabcdef));
    assert(skyrim_ece_next_hair_rgb(&pending, &rgb) && pending == owner && rgb == 0x804020);
    assert(!skyrim_ece_next_hair_rgb(&pending, &rgb));
    now += UINT64_C(100000000);
    assert(skyrim_ece_next_hair_rgb(&pending, &rgb));
    skyrim_ece_finish_hair_rgb(owner + 1, true);
    assert(!skyrim_ece_hair_result());
    skyrim_ece_finish_hair_rgb(owner, true);
    assert(skyrim_ece_hair_result() == 1 && !skyrim_ece_hair_result());
    assert(skyrim_ece_request_hair_rgb(owner, 0));
    ++view.scope.profile_generation;
    assert(!skyrim_ece_next_hair_rgb(&pending, &rgb) && skyrim_ece_hair_result() == -1);
    assert(!skyrim_ece_request_hair_rgb(owner, 0));
    assert(skyrim_ece_request_hair_rgb(owner + 1, 0xffffff));
    now += UINT64_C(26000000000);
    assert(skyrim_ece_hair_result() == -1 && !skyrim_ece_next_hair_rgb(&pending, &rgb));
    skyrim_ece_shortcut_other(42,true);
    skyrim_ece_shortcut_other(42,true);
    skyrim_ece_shortcut_other(63,false);
    assert(!skyrim_ece_shortcut_entry());
    skyrim_ece_shortcut_other(42,false);
    for (unsigned scenario=0; scenario<5; ++scenario) {
        journal(); request_editor();
        switch(scenario){
            case 1: skyrim_ece_shortcut_cancel(); break;
            case 2: skyrim_ece_shortcut_other(42,true); skyrim_ece_shortcut_other(42,false); break;
            case 3: ++view.scope.profile_generation; break;
            case 4: now+=UINT64_C(16000000000); break;
        }
        assert(skyrim_ece_shortcut_take_editor(view.scope.profile_generation)==(scenario==0));
        assert(!skyrim_ece_shortcut_take_editor(view.scope.profile_generation));
    }
    journal(); open_console(); type_command();
    skyrim_ece_shortcut_cancel();
    skyrim_ece_shortcut_event(CLASSIC_MENU_CHARGEN,true,CLASSIC_MENU_CHARGEN);
    assert(!skyrim_ece_shortcut_take_editor(view.scope.profile_generation));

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
