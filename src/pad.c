/*
 * Remote PKG Installer NextGen
 * Copyright (c) 2025-present AldySan and contributors.
 * Licensed under the GNU General Public License v3.0. See LICENSE for details.
 *
 * Based on "Remote Package Installer" by flatz.
 *
 * Local controller input, polled straight from the pad service.
 *
 * The pad is read with scePadReadState() once per frame and edge-detected in
 * software. This keeps the input path independent from SDL's joystick
 * subsystem, whose initialization interacts with the user service behind
 * SDL_Init(); the video side of SDL needs none of that. Long-lived PS4 UI
 * apps (Apollo Save Tool, PS4 Cheats Manager) drive their menus the same way.
 */

#include "pad.h"
#include "log.h"

#include <orbis/Pad.h>
#include <orbis/_types/pad.h>
#include <orbis/Sysmodule.h>
#include <orbis/_types/sysmodule.h>

#include <string.h>
#include <time.h>

/* Left-stick synthesis thresholds around the resting position (0x78). */
#define STICK_CENTER   0x78
#define STICK_THRESH   0x68
#define STICK_MIN      (STICK_CENTER - STICK_THRESH)
#define STICK_MAX      (STICK_CENTER + STICK_THRESH)

/* Hold-to-repeat timings (ms) for directional inputs only. */
#define REPEAT_DELAY_MS    380ULL
#define REPEAT_INTERVAL_MS  85ULL

static const uint32_t REPEAT_DIRS[4] = {
    ORBIS_PAD_BUTTON_UP,
    ORBIS_PAD_BUTTON_DOWN,
    ORBIS_PAD_BUTTON_LEFT,
    ORBIS_PAD_BUTTON_RIGHT,
};

struct dir_repeat {
    uint64_t next_repeat_ms;
    bool active;
};

static int s_handle = -1;
static uint32_t s_last_buttons = 0;
static struct dir_repeat s_dir_repeat[4];

static uint64_t mono_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

bool pad_init(int user_id)
{
    OrbisPadData data;
    int ret;

    /* Pad stubs only resolve once the module is loaded into the process:
     * calling scePadInit before this load hangs on an unpatched stub. */
    ret = sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_PAD);
    if (ret != 0) {
        LOG_WARN("sceSysmoduleLoadModuleInternal(PAD) failed: 0x%08X", ret);
        return false;
    }

    ret = scePadInit();
    if (ret < 0) {
        LOG_WARN("scePadInit failed: 0x%08X", ret);
        return false;
    }

    s_handle = scePadOpen(user_id, ORBIS_PAD_PORT_TYPE_STANDARD, 0, NULL);
    if (s_handle < 0) {
        LOG_WARN("scePadOpen failed: 0x%08X", s_handle);
        return false;
    }

    /*
     * Baseline read so the first poll reports an edge only for buttons
     * pressed after startup, not for whatever state the pad happened to
     * be in when the handle was opened.
     */
    memset(s_dir_repeat, 0, sizeof(s_dir_repeat));
    memset(&data, 0, sizeof(data));
    if (scePadReadState(s_handle, &data) == 0 && data.connected) {
        s_last_buttons = data.buttons;
    } else {
        s_last_buttons = 0;
    }

    LOG_INFO("pad: polling handle %d for user %d", s_handle, user_id);
    return true;
}

void pad_fini(void)
{
    if (s_handle >= 0) {
        scePadClose(s_handle);
        s_handle = -1;
    }
    s_last_buttons = 0;
    memset(s_dir_repeat, 0, sizeof(s_dir_repeat));
}

uint32_t pad_poll(void)
{
    OrbisPadData data;
    uint32_t current;
    uint32_t pressed;
    uint64_t now;
    size_t i;

    if (s_handle < 0) {
        return 0;
    }

    memset(&data, 0, sizeof(data));
    if (scePadReadState(s_handle, &data) != 0 || !data.connected) {
        /* Disconnected pad: drop the baseline so a reconnect starts fresh. */
        s_last_buttons = 0;
        memset(s_dir_repeat, 0, sizeof(s_dir_repeat));
        return 0;
    }

    current = data.buttons;

    /* The left stick scrolls the list as well, mirroring the d-pad. */
    if (data.leftStick.y < STICK_MIN) {
        current |= ORBIS_PAD_BUTTON_UP;
    }
    if (data.leftStick.y > STICK_MAX) {
        current |= ORBIS_PAD_BUTTON_DOWN;
    }
    if (data.leftStick.x < STICK_MIN) {
        current |= ORBIS_PAD_BUTTON_LEFT;
    }
    if (data.leftStick.x > STICK_MAX) {
        current |= ORBIS_PAD_BUTTON_RIGHT;
    }

    pressed = current & ~s_last_buttons;
    now = mono_ms();

    for (i = 0; i < sizeof(REPEAT_DIRS) / sizeof(REPEAT_DIRS[0]); ++i) {
        uint32_t mask = REPEAT_DIRS[i];

        if (!(current & mask)) {
            s_dir_repeat[i].active = false;
            s_dir_repeat[i].next_repeat_ms = 0;
            continue;
        }

        if (!(s_last_buttons & mask)) {
            /* Initial press already emitted via edge detection above. */
            s_dir_repeat[i].active = true;
            s_dir_repeat[i].next_repeat_ms = now + REPEAT_DELAY_MS;
        } else if (s_dir_repeat[i].active && now >= s_dir_repeat[i].next_repeat_ms) {
            pressed |= mask;
            s_dir_repeat[i].next_repeat_ms = now + REPEAT_INTERVAL_MS;
        }
    }

    s_last_buttons = current;
    return pressed;
}
