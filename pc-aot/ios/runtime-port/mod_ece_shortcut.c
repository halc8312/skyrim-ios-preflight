/* SPDX-License-Identifier: GPL-3.0-only */
#include "mod_ece_shortcut.h"
#include "loading_menu.h"
#include "mod_ece_request.h"
#include "mobile_core.h"
#include <pthread.h>
#include <stdatomic.h>

enum Phase { IDLE, EXIT_JOURNAL, OPEN_CONSOLE, TYPE_COMMAND, REVIEW, SUBMIT, EXIT_CONSOLE };
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static enum Phase phase;
static unsigned menus, frame, command_index;
static uint32_t blockers[16];
static unsigned blocker_count;
static bool overflow;
static uint64_t generation, deadline;
static atomic_uint held;
static atomic_bool active;

/* No game or UIKit calls under lock. The only fixed command has an explicit
 * review step: a player's previous console line must never be submitted by a timer. */
static void stop(void) {
    phase = IDLE;
    atomic_store(&held, 0);
    atomic_store(&active, false);
}

void skyrim_ece_shortcut_cancel(void) {
    if (!atomic_load(&active)) return;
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
    } else if ((phase == SUBMIT || phase == EXIT_CONSOLE) &&
               menu == CLASSIC_MENU_CHARGEN && opening && (open & CLASSIC_MENU_CONSOLE)) {
        /* RaceSexMenu may open before the console is dismissed. */
    } else if (phase != IDLE) {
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

bool skyrim_ece_shortcut_press(enum SkyrimEceEntry button) {
    SkyrimEceView view = skyrim_ece_request_snapshot();
    pthread_mutex_lock(&lock);
    bool ok = view.enabled && !view.quarantined && entry() == button &&
        (button == SKYRIM_ECE_ENTRY_JOURNAL ||
         (button == SKYRIM_ECE_ENTRY_REVIEW && skyrim_mobile_now() < deadline &&
          generation == view.scope.profile_generation));
    if (ok) {
        phase = button == SKYRIM_ECE_ENTRY_JOURNAL ? EXIT_JOURNAL : SUBMIT;
        generation = view.scope.profile_generation;
        deadline = skyrim_mobile_now() + UINT64_C(15000000000);
        frame = 0;
        atomic_store(&active, true);
    }
    pthread_mutex_unlock(&lock);
    return ok;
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
            static const char command[] = "showracemenu";
            if (frame >= 2 && frame <= 4) key = (unsigned char)command[command_index];
            if (frame == 6) {
                frame = 0;
                if (++command_index == sizeof(command) - 1) {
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
