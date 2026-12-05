/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_shortcut.h"
#include "loading_menu.h"
#include "mod_ece_request.h"
#include "mobile_core.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>

enum Phase { IDLE, EXIT_JOURNAL, OPEN_CONSOLE, TYPE_COMMAND, REVIEW, SUBMIT, EXIT_CONSOLE };
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static enum Phase phase;
static unsigned menus, frame, command_index;
static char command[32];
static unsigned scale_percent;
static uint32_t blockers[16];
static unsigned blocker_count;
static bool overflow;
static uint64_t generation, deadline, editor_generation, editor_deadline;
static bool command_opened_face;
static atomic_uint held;
static atomic_bool active;
static atomic_bool hair_pending;
static atomic_int hair_result;
static uint64_t hair_generation, hair_deadline, hair_next_attempt;
static uint32_t hair_rgb;

bool skyrim_ece_request_hair_rgb(uint64_t owner, uint32_t rgb) {
    SkyrimEceView view = skyrim_ece_request_snapshot();
    if (rgb > 0xffffff || !owner || !view.enabled || view.quarantined ||
        view.scope.profile_generation != owner) return false;
    pthread_mutex_lock(&lock);
    bool accepted = !atomic_load(&hair_pending) && menus == CLASSIC_MENU_JOURNAL && !blocker_count && !overflow;
    if (accepted) {
        hair_rgb = rgb;
        hair_generation = owner;
        hair_deadline = skyrim_mobile_now() + UINT64_C(25000000000);
        hair_next_attempt = 0;
        atomic_store(&hair_result, 0);
        atomic_store(&hair_pending, true);
    }
    pthread_mutex_unlock(&lock);
    return accepted;
}

static bool hair_current(SkyrimEceView view, uint64_t now) {
    if (!atomic_load(&hair_pending)) return false;
    if (view.enabled && !view.quarantined && view.scope.profile_generation == hair_generation && now < hair_deadline)
        return true;
    atomic_store(&hair_result, -1);
    atomic_store(&hair_pending, false);
    return false;
}

bool skyrim_ece_next_hair_rgb(uint64_t *owner, uint32_t *rgb) {
    if (!atomic_load(&hair_pending)) return false;
    SkyrimEceView view = skyrim_ece_request_snapshot();
    uint64_t now = skyrim_mobile_now();
    pthread_mutex_lock(&lock);
    bool ready = hair_current(view, now) && now >= hair_next_attempt;
    if (ready) {
        *owner = hair_generation;
        *rgb = hair_rgb;
        hair_next_attempt = now + UINT64_C(100000000);
    }
    pthread_mutex_unlock(&lock);
    return ready;
}

void skyrim_ece_finish_hair_rgb(uint64_t owner, bool success) {
    pthread_mutex_lock(&lock);
    if (atomic_load(&hair_pending) && owner == hair_generation) {
        atomic_store(&hair_result, success ? 1 : -1);
        atomic_store(&hair_pending, false);
    }
    pthread_mutex_unlock(&lock);
}

int skyrim_ece_hair_result(void) {
    if (atomic_load(&hair_pending)) {
        SkyrimEceView view = skyrim_ece_request_snapshot();
        pthread_mutex_lock(&lock);
        hair_current(view, skyrim_mobile_now());
        pthread_mutex_unlock(&lock);
    }
    return atomic_exchange(&hair_result, 0);
}

/* No game or UIKit calls under lock. Fixed commands have an explicit review:
 * a player's previous console line must never be submitted by a timer. */
static void stop(void) {
    phase = IDLE;
    editor_generation = 0;
    command_opened_face = false;
    scale_percent = 0;
    atomic_store(&held, 0);
    atomic_store(&active, false);
}

void skyrim_ece_shortcut_cancel(void) {
    pthread_mutex_lock(&lock);
    stop();
    pthread_mutex_unlock(&lock);
}

void skyrim_ece_shortcut_event(unsigned menu, bool opening, unsigned open) {
    pthread_mutex_lock(&lock);
    menus = open;
    if (phase == EXIT_JOURNAL && menu == CLASSIC_MENU_JOURNAL && !opening && !open) {
        phase = OPEN_CONSOLE;
        frame = 0;
        atomic_store(&held, 0);
    } else if (phase == OPEN_CONSOLE && menu == CLASSIC_MENU_CONSOLE && opening && open == menu) {
        phase = TYPE_COMMAND;
        frame = command_index = 0;
        atomic_store(&held, 0);
    } else if (!scale_percent && ((phase == SUBMIT && frame >= 2) || phase == EXIT_CONSOLE) &&
               menu == CLASSIC_MENU_CHARGEN && opening && open == (CLASSIC_MENU_CHARGEN | CLASSIC_MENU_CONSOLE)) {
        command_opened_face = true;
    } else if (command_opened_face && menu == CLASSIC_MENU_CONSOLE && !opening && open == CLASSIC_MENU_CHARGEN) {
        stop();
        editor_generation = generation;
        editor_deadline = deadline;
    } else if (phase != IDLE || editor_generation) {
        stop();
    }
    pthread_mutex_unlock(&lock);
}

void skyrim_ece_shortcut_other(uint32_t name, bool opening) {
    pthread_mutex_lock(&lock);
    unsigned i = 0;
    while (i < blocker_count && blockers[i] != name) ++i;
    if (opening && i == blocker_count) {
        if (blocker_count == sizeof(blockers) / sizeof(blockers[0])) overflow = true;
        else blockers[blocker_count++] = name;
    } else if (!opening && i < blocker_count) {
        blockers[i] = blockers[--blocker_count];
    }
    stop();
    pthread_mutex_unlock(&lock);
}

static enum SkyrimEceEntry entry(void) {
    if (blocker_count || overflow) return SKYRIM_ECE_ENTRY_NONE;
    if (phase == REVIEW && menus == CLASSIC_MENU_CONSOLE) return SKYRIM_ECE_ENTRY_REVIEW;
    if (phase != IDLE) return SKYRIM_ECE_ENTRY_NONE;
    if (menus == CLASSIC_MENU_JOURNAL) return SKYRIM_ECE_ENTRY_JOURNAL;
    if (menus == CLASSIC_MENU_CHARGEN) return SKYRIM_ECE_ENTRY_FACE;
    return SKYRIM_ECE_ENTRY_NONE;
}

enum SkyrimEceEntry skyrim_ece_shortcut_entry(void) {
    pthread_mutex_lock(&lock);
    enum SkyrimEceEntry result = entry();
    pthread_mutex_unlock(&lock);
    return result;
}

bool skyrim_ece_shortcut_take_editor(uint64_t owner) {
    pthread_mutex_lock(&lock);
    bool ready = owner && owner == editor_generation && entry() == SKYRIM_ECE_ENTRY_FACE &&
        skyrim_mobile_now() < editor_deadline;
    editor_generation = 0;
    pthread_mutex_unlock(&lock);
    return ready;
}

static bool press(enum SkyrimEceEntry button, unsigned percent) {
    SkyrimEceView view = skyrim_ece_request_snapshot();
    pthread_mutex_lock(&lock);
    bool ok = view.enabled && !view.quarantined && entry() == button &&
        (button == SKYRIM_ECE_ENTRY_JOURNAL ||
         (button == SKYRIM_ECE_ENTRY_REVIEW && skyrim_mobile_now() < deadline &&
          generation == view.scope.profile_generation && percent == scale_percent));
    if (ok) {
        if (button == SKYRIM_ECE_ENTRY_JOURNAL) {
            scale_percent = percent;
            if (percent)
                snprintf(command, sizeof command, "player.setscale %u.%02u", percent / 100, percent % 100);
            else
                snprintf(command, sizeof command, "showracemenu");
        }
        phase = button == SKYRIM_ECE_ENTRY_JOURNAL ? EXIT_JOURNAL : SUBMIT;
        generation = view.scope.profile_generation;
        deadline = skyrim_mobile_now() + UINT64_C(15000000000);
        frame = 0;
        atomic_store(&active, true);
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

bool skyrim_ece_shortcut_press(enum SkyrimEceEntry button) {
    return press(button, 0);
}

static atomic_uint slider_scale=1;
void skyrim_ece_shortcut_set_slider_scale(unsigned scale) {
    atomic_store(&slider_scale,scale==2?2u:1u);
}
unsigned skyrim_ece_shortcut_slider_scale(void) {
    return atomic_load(&slider_scale);
}
static bool valid_height(unsigned percent) {
    unsigned distance=30u*skyrim_ece_shortcut_slider_scale();
    return percent>=100u-distance && percent<=100u+distance;
}
bool skyrim_ece_shortcut_height(unsigned percent) {
    return valid_height(percent) && press(SKYRIM_ECE_ENTRY_JOURNAL, percent);
}

unsigned skyrim_ece_shortcut_review_height(void) {
    pthread_mutex_lock(&lock);
    unsigned percent = entry() == SKYRIM_ECE_ENTRY_REVIEW ? scale_percent : 0;
    pthread_mutex_unlock(&lock);
    return percent;
}

bool skyrim_ece_shortcut_confirm_height(unsigned percent) {
    return valid_height(percent) && press(SKYRIM_ECE_ENTRY_REVIEW, percent);
}

unsigned skyrim_ece_shortcut_frame(void) {
    if (!atomic_load(&active)) return 0;
    SkyrimEceView view = skyrim_ece_request_snapshot();
    pthread_mutex_lock(&lock);
    unsigned key = 0;
    const uint64_t now = skyrim_mobile_now();
    if (now >= deadline || !view.enabled || view.quarantined || generation != view.scope.profile_generation) {
        stop();
    } else {
        ++frame;
        switch (phase) {
        case EXIT_JOURNAL: case OPEN_CONSOLE: case EXIT_CONSOLE:
            if (frame >= 2 && frame <= 4) key = phase == EXIT_JOURNAL ? 27u : '`';
            break;
        case TYPE_COMMAND: {
            if (frame >= 2 && frame <= 4) key = (unsigned char)command[command_index];
            if (frame == 6) {
                frame = 0;
                if (command[++command_index] == '\0') {
                    phase = REVIEW;
                    deadline = now + UINT64_C(30000000000);
                }
            }
            break;
        }
        case SUBMIT:
            if (frame >= 2 && frame <= 4) key = '\r';
            if (frame == 7) { phase = EXIT_CONSOLE; frame = 0; }
            break;
        default: break;
        }
    }
    atomic_store(&held, key);
    pthread_mutex_unlock(&lock);
    return key;
}

unsigned skyrim_ece_shortcut_held(void) { return atomic_load(&held); }
