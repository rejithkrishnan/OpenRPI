/*
 * Remote PKG Installer NextGen
 * Copyright (c) 2025-present AldySan and contributors.
 * Licensed under the GNU General Public License v3.0. See LICENSE for details.
 */
#include "taskman.h"
#include "log.h"
#include "util.h"

#include <orbis/libkernel.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define TASKMAN_MAX_TASKS   32
#define TASKMAN_POLL_MS     1000

struct taskman_slot {
    bool used;
    task_info_t info;
    /* internal bookkeeping */
    uint64_t last_poll_transferred;
    uint64_t last_poll_tick_ms;
    bool last_progress_ok;
    uint64_t active_start_ms;
    uint64_t active_accum_ms;
    uint64_t session_base_bytes;
    bool session_base_set;
};

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t s_thread;
static bool s_running = false;
static uint64_t s_generation = 1;
static int s_next_id = 1;
static struct taskman_slot s_slots[TASKMAN_MAX_TASKS];

static taskman_event_t s_event_cb = NULL;
static void* s_event_arg = NULL;

static void bump_generation(void)
{
    __atomic_fetch_add(&s_generation, 1, __ATOMIC_RELEASE);
}

static uint64_t now_ms(void)
{
    /* OpenOrbis musl defines CLOCK_MONOTONIC=1, which is FreeBSD CLOCK_VIRTUAL
     * (CPU time only). sceKernelGetProcessTime() gives true monotonic us. */
    return sceKernelGetProcessTime() / 1000u;
}

static bool is_terminal_state(task_state_t state)
{
    switch (state) {
        case TASK_STATE_COMPLETED:
        case TASK_STATE_ALREADY_INSTALLED:
        case TASK_STATE_FAILED:
        case TASK_STATE_STOPPED:
            return true;
        default:
            return false;
    }
}

static bool is_active_state(task_state_t state)
{
    return state == TASK_STATE_REGISTERED || state == TASK_STATE_RUNNING;
}

static void slot_flush_active_time(struct taskman_slot* slot, uint64_t now,
                                   bool keep_running)
{
    if (slot->active_start_ms > 0) {
        if (now > slot->active_start_ms) {
            slot->active_accum_ms += now - slot->active_start_ms;
        }
        slot->active_start_ms = keep_running ? now : 0;
    } else if (keep_running) {
        slot->active_start_ms = now;
    }
    slot->info.elapsed_ms = slot->active_accum_ms;
}

static void slot_update_avg_speed(struct taskman_slot* slot)
{
    task_info_t* t = &slot->info;

    if (t->elapsed_ms >= 500 && slot->session_base_set &&
        t->transferred_total >= slot->session_base_bytes) {
        uint64_t delta = t->transferred_total - slot->session_base_bytes;
        t->avg_speed_bps = (double)delta / ((double)t->elapsed_ms / 1000.0);
    }
}

static void slot_refresh_derived(struct taskman_slot* slot)
{
    task_info_t* t = &slot->info;
    uint64_t now = now_ms();

    slot_flush_active_time(slot, now, is_active_state(t->state));

    if (!slot->session_base_set) {
        slot->session_base_bytes = t->transferred_total;
        slot->session_base_set = true;
    }

    if (t->length_total > 0) {
        uint64_t pct = t->transferred_total * 100u / t->length_total;
        t->percent = (pct > 100u) ? 100 : (int)pct;
    } else {
        t->percent = 0;
    }

    if (slot->last_poll_tick_ms > 0 && t->transferred_total >= slot->last_poll_transferred) {
        uint64_t dt = now - slot->last_poll_tick_ms;
        if (dt > 200) {
            double inst = (double)(t->transferred_total - slot->last_poll_transferred) *
                          1000.0 / (double)dt;
            /* Exponential moving average to smooth jitter. */
            t->speed_bps = (t->speed_bps <= 0.0) ? inst : (t->speed_bps * 0.5 + inst * 0.5);
            if (t->speed_bps > t->peak_speed_bps) {
                t->peak_speed_bps = t->speed_bps;
            }
        }
    }
    slot_update_avg_speed(slot);
    slot->last_poll_transferred = t->transferred_total;
    slot->last_poll_tick_ms = now;
}

static void notify_terminal(const task_info_t* t)
{
    if (s_event_cb) {
        s_event_cb(t->id, t->state, s_event_arg);
    }
}

static void task_cleanup_files(const task_info_t* t)
{
    if (t->manifest_path[0]) {
        unlink(t->manifest_path);
    }
    if (t->has_icon && t->icon_path[0]) {
        /* icon_path is /user/data/...; strip the /user mount prefix. */
        char local[64];
        if (util_starts_with(t->icon_path, "/user")) {
            snprintf(local, sizeof(local), "%s", t->icon_path + 5);
            unlink(local);
        }
    }
}

struct poll_item {
    int slot_idx;
    int id;
    int bgft_task_id;
    bool ok;
    SceBgftTaskProgress progress;
};

static bool apply_poll_result(struct taskman_slot* slot, bool ok,
                              const SceBgftTaskProgress* progress)
{
    task_info_t* t = &slot->info;
    bool changed = false;

    if (!ok) {
        if (slot->last_progress_ok &&
            (t->state == TASK_STATE_RUNNING || t->state == TASK_STATE_REGISTERED ||
             t->state == TASK_STATE_PAUSED)) {
            slot_flush_active_time(slot, now_ms(), false);
            slot_update_avg_speed(slot);
            if (t->length_total > 0 && t->transferred_total >= t->length_total) {
                t->state = TASK_STATE_COMPLETED;
                task_cleanup_files(t);
            } else {
                t->state = TASK_STATE_STOPPED;
                task_cleanup_files(t);
            }
            LOG_INFO("task #%d (bgft %d) left the queue: state=%d",
                     t->id, t->bgft_task_id, (int)t->state);
            notify_terminal(t);
            changed = true;
        }
        slot->last_progress_ok = false;
        return changed;
    }
    slot->last_progress_ok = true;

    if (t->transferred_total != (uint64_t)progress->transferredTotal ||
        t->length_total != (uint64_t)progress->lengthTotal ||
        t->rest_sec_total != progress->restSecTotal ||
        t->error_result != progress->errorResult ||
        t->preparing_percent != progress->preparingPercent ||
        t->state == TASK_STATE_REGISTERED) {
        changed = true;
    }

    t->bits = progress->bits;
    t->error_result = progress->errorResult;
    t->length = (uint64_t)progress->length;
    t->transferred = (uint64_t)progress->transferred;
    t->length_total = (uint64_t)progress->lengthTotal;
    t->transferred_total = (uint64_t)progress->transferredTotal;
    t->num_index = progress->numIndex;
    t->num_total = progress->numTotal;
    t->rest_sec = progress->restSec;
    t->rest_sec_total = progress->restSecTotal;
    t->preparing_percent = progress->preparingPercent;
    t->local_copy_percent = progress->localCopyPercent;

    if (progress->errorResult != 0) {
        if (t->state == TASK_STATE_RUNNING || t->state == TASK_STATE_PAUSED ||
            t->state == TASK_STATE_REGISTERED) {
            slot_flush_active_time(slot, now_ms(), false);
            slot_update_avg_speed(slot);
            t->state = TASK_STATE_FAILED;
            t->error = progress->errorResult;
            task_cleanup_files(t);
            LOG_ERROR("task #%d (bgft %d) failed: 0x%08X",
                      t->id, t->bgft_task_id, progress->errorResult);
            notify_terminal(t);
            changed = true;
        }
        return changed;
    }

    if (t->state == TASK_STATE_REGISTERED) {
        if (t->transferred_total > 0 || t->preparing_percent >= 100) {
            t->state = TASK_STATE_RUNNING;
            changed = true;
        }
    }

    {
        uint64_t prev_elapsed = t->elapsed_ms;
        slot_refresh_derived(slot);
        if (t->elapsed_ms != prev_elapsed) {
            changed = true;
        }
    }
    return changed;
}

static void* taskman_thread(void* arg)
{
    (void)arg;

    while (__atomic_load_n(&s_running, __ATOMIC_ACQUIRE)) {
        struct poll_item items[TASKMAN_MAX_TASKS];
        int count = 0;
        int i;
        bool any_changed = false;

        /* Snapshot active task IDs under lock, run BGFT IPC unlocked so
         * the UI thread and HTTP API never stall on kernel/BGFT calls. */
        pthread_mutex_lock(&s_lock);
        for (i = 0; i < TASKMAN_MAX_TASKS; ++i) {
            if (!s_slots[i].used || s_slots[i].info.bgft_task_id < 0) {
                continue;
            }
            switch (s_slots[i].info.state) {
                case TASK_STATE_REGISTERED:
                case TASK_STATE_RUNNING:
                case TASK_STATE_PAUSED:
                    items[count].slot_idx = i;
                    items[count].id = s_slots[i].info.id;
                    items[count].bgft_task_id = s_slots[i].info.bgft_task_id;
                    items[count].ok = false;
                    ++count;
                    break;
                default:
                    break;
            }
        }
        pthread_mutex_unlock(&s_lock);

        for (i = 0; i < count; ++i) {
            int err = 0;
            items[i].ok = bgft_get_progress(items[i].bgft_task_id,
                                            &items[i].progress, &err);
        }

        if (count > 0) {
            pthread_mutex_lock(&s_lock);
            for (i = 0; i < count; ++i) {
                struct taskman_slot* slot = &s_slots[items[i].slot_idx];
                if (slot->used && slot->info.id == items[i].id &&
                    slot->info.bgft_task_id == items[i].bgft_task_id) {
                    if (apply_poll_result(slot, items[i].ok, &items[i].progress)) {
                        any_changed = true;
                    }
                }
            }
            if (any_changed) {
                bump_generation();
            }
            pthread_mutex_unlock(&s_lock);
        }

        usleep(TASKMAN_POLL_MS * 1000);
    }
    return NULL;
}

bool taskman_start(void)
{
    int ret;

    if (__atomic_load_n(&s_running, __ATOMIC_ACQUIRE)) {
        return true;
    }

    memset(s_slots, 0, sizeof(s_slots));
    __atomic_store_n(&s_running, true, __ATOMIC_RELEASE);

    ret = pthread_create(&s_thread, NULL, taskman_thread, NULL);
    if (ret != 0) {
        LOG_ERROR("pthread_create(taskman) failed: %d", ret);
        __atomic_store_n(&s_running, false, __ATOMIC_RELEASE);
        return false;
    }
    return true;
}

void taskman_stop(void)
{
    if (!__atomic_load_n(&s_running, __ATOMIC_ACQUIRE)) {
        return;
    }
    __atomic_store_n(&s_running, false, __ATOMIC_RELEASE);
    pthread_join(s_thread, NULL);
    /* NOTE: tmp manifests/icons of active tasks are intentionally kept:
     * BGFT keeps downloading after the app exits (same as the original). */
}

int taskman_create(const char* url, bool is_ref)
{
    int i;
    int id = -1;
    struct taskman_slot* slot = NULL;

    if (!url) {
        return -1;
    }

    pthread_mutex_lock(&s_lock);
    for (i = 0; i < TASKMAN_MAX_TASKS; ++i) {
        if (!s_slots[i].used) {
            slot = &s_slots[i];
            break;
        }
    }
    if (!slot) {
        /* Registry full: reclaim the oldest terminal-state slot so new
         * installs keep working without an app restart (the dashboard
         * keeps showing the most recent jobs). */
        for (i = 0; i < TASKMAN_MAX_TASKS; ++i) {
            if (s_slots[i].used && is_terminal_state(s_slots[i].info.state)) {
                if (!slot || s_slots[i].info.id < slot->info.id) {
                    slot = &s_slots[i];
                }
            }
        }
    }
    if (slot) {
        memset(slot, 0, sizeof(*slot));
        slot->used = true;
        id = s_next_id++;
        slot->info.id = id;
        slot->info.bgft_task_id = -1;
        slot->info.state = TASK_STATE_PENDING;
        slot->info.speed_bps = 0.0;
        slot->info.is_ref = is_ref;
        snprintf(slot->info.url, sizeof(slot->info.url), "%s", url);
        bump_generation();
    }
    pthread_mutex_unlock(&s_lock);

    if (id < 0) {
        LOG_WARN("taskman: registry full");
    }
    return id;
}

static struct taskman_slot* find_slot(int id)
{
    int i;

    for (i = 0; i < TASKMAN_MAX_TASKS; ++i) {
        if (s_slots[i].used && s_slots[i].info.id == id) {
            return &s_slots[i];
        }
    }
    return NULL;
}

static struct taskman_slot* find_slot_by_bgft(int bgft_task_id)
{
    int i;

    for (i = 0; i < TASKMAN_MAX_TASKS; ++i) {
        if (s_slots[i].used && s_slots[i].info.bgft_task_id == bgft_task_id) {
            return &s_slots[i];
        }
    }
    return NULL;
}

bool taskman_get(int id, task_info_t* out)
{
    struct taskman_slot* slot;
    bool ok = false;

    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));

    pthread_mutex_lock(&s_lock);
    slot = find_slot(id);
    if (slot) {
        *out = slot->info;
        ok = true;
    }
    pthread_mutex_unlock(&s_lock);
    return ok;
}

bool taskman_find_by_bgft(int bgft_task_id, task_info_t* out)
{
    struct taskman_slot* slot;
    bool ok = false;

    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));

    pthread_mutex_lock(&s_lock);
    slot = find_slot_by_bgft(bgft_task_id);
    if (slot) {
        *out = slot->info;
        ok = true;
    }
    pthread_mutex_unlock(&s_lock);
    return ok;
}

int taskman_count(void)
{
    int i;
    int count = 0;

    pthread_mutex_lock(&s_lock);
    for (i = 0; i < TASKMAN_MAX_TASKS; ++i) {
        if (s_slots[i].used) {
            ++count;
        }
    }
    pthread_mutex_unlock(&s_lock);
    return count;
}

uint64_t taskman_generation(void)
{
    return __atomic_load_n(&s_generation, __ATOMIC_ACQUIRE);
}

void taskman_foreach(taskman_visit_t cb, void* arg)
{
    int i;

    if (!cb) {
        return;
    }
    pthread_mutex_lock(&s_lock);
    for (i = 0; i < TASKMAN_MAX_TASKS; ++i) {
        if (s_slots[i].used) {
            if (!cb(&s_slots[i].info, arg)) {
                break;
            }
        }
    }
    pthread_mutex_unlock(&s_lock);
}

void taskman_on_event(taskman_event_t cb, void* arg)
{
    s_event_cb = cb;
    s_event_arg = arg;
}

bool taskman_set_state(int id, task_state_t state, int error)
{
    struct taskman_slot* slot;
    bool ok = false;

    pthread_mutex_lock(&s_lock);
    slot = find_slot(id);
    if (slot) {
        slot->info.state = state;
        slot->info.error = error;
        slot_flush_active_time(slot, now_ms(), is_active_state(state));
        if (is_terminal_state(state)) {
            slot_update_avg_speed(slot);
        }
        bump_generation();
        ok = true;
    }
    pthread_mutex_unlock(&s_lock);
    return ok;
}

bool taskman_set_system_ver(int id, const char* system_ver)
{
    struct taskman_slot* slot;
    bool ok = false;

    pthread_mutex_lock(&s_lock);
    slot = find_slot(id);
    if (slot) {
        if (system_ver) {
            snprintf(slot->info.system_ver, sizeof(slot->info.system_ver),
                     "%s", system_ver);
        } else {
            slot->info.system_ver[0] = '\0';
        }
        bump_generation();
        ok = true;
    }
    pthread_mutex_unlock(&s_lock);
    return ok;
}

bool taskman_set_registered(int id, int bgft_task_id, const char* content_id,
                            const char* title, uint64_t package_size,
                            bool is_patch, bool has_icon,
                            const char* manifest_path, const char* icon_path,
                            const char* app_ver, const char* content_type,
                            uint32_t piece_count)
{
    struct taskman_slot* slot;
    bool ok = false;

    pthread_mutex_lock(&s_lock);
    slot = find_slot(id);
    if (slot) {
        slot->info.bgft_task_id = bgft_task_id;
        slot->info.state = (bgft_task_id == -1) ? TASK_STATE_ALREADY_INSTALLED
                                                : TASK_STATE_REGISTERED;
        slot_flush_active_time(slot, now_ms(),
                               is_active_state(slot->info.state));
        if (content_id) {
            snprintf(slot->info.content_id, sizeof(slot->info.content_id), "%s", content_id);
        }
        if (title) {
            snprintf(slot->info.title, sizeof(slot->info.title), "%s", title);
        }
        if (app_ver) {
            snprintf(slot->info.app_ver, sizeof(slot->info.app_ver), "%s", app_ver);
        }
        if (content_type) {
            snprintf(slot->info.content_type, sizeof(slot->info.content_type),
                     "%s", content_type);
        }
        slot->info.piece_count = piece_count;
        slot->info.package_size = package_size;
        slot->info.is_patch = is_patch;
        slot->info.has_icon = has_icon;
        if (manifest_path) {
            snprintf(slot->info.manifest_path, sizeof(slot->info.manifest_path),
                     "%s", manifest_path);
        }
        if (icon_path) {
            snprintf(slot->info.icon_path, sizeof(slot->info.icon_path), "%s", icon_path);
        }
        ok = true;
        if (slot->info.state == TASK_STATE_ALREADY_INSTALLED) {
            /* Nothing will download: drop the temp manifest/icon and
             * fire the terminal event so the proxy slot is released. */
            task_cleanup_files(&slot->info);
            notify_terminal(&slot->info);
        }
        bump_generation();
    }
    pthread_mutex_unlock(&s_lock);
    return ok;
}

bool taskman_pause(int id, int* error)
{
    struct taskman_slot* slot;
    int bgft_id = -1;
    bool ok = false;

    pthread_mutex_lock(&s_lock);
    slot = find_slot(id);
    if (slot) {
        bgft_id = slot->info.bgft_task_id;
    }
    pthread_mutex_unlock(&s_lock);

    if (bgft_id < 0) {
        if (error) {
            *error = 0x80010016;
        }
        return false;
    }
    if (bgft_pause_task(bgft_id, error)) {
        pthread_mutex_lock(&s_lock);
        slot = find_slot(id);
        if (slot && slot->info.bgft_task_id == bgft_id) {
            slot->info.state = TASK_STATE_PAUSED;
            slot_flush_active_time(slot, now_ms(), false);
            slot_update_avg_speed(slot);
            bump_generation();
        }
        pthread_mutex_unlock(&s_lock);
        ok = true;
    }
    return ok;
}

bool taskman_resume(int id, int* error)
{
    struct taskman_slot* slot;
    int bgft_id = -1;
    bool ok = false;

    pthread_mutex_lock(&s_lock);
    slot = find_slot(id);
    if (slot) {
        bgft_id = slot->info.bgft_task_id;
    }
    pthread_mutex_unlock(&s_lock);

    if (bgft_id < 0) {
        if (error) {
            *error = 0x80010016;
        }
        return false;
    }
    if (bgft_resume_task(bgft_id, error)) {
        pthread_mutex_lock(&s_lock);
        slot = find_slot(id);
        if (slot && slot->info.bgft_task_id == bgft_id) {
            uint64_t now = now_ms();
            slot->info.state = TASK_STATE_RUNNING;
            slot_flush_active_time(slot, now, true);
            slot->last_poll_tick_ms = now;
            slot->last_poll_transferred = slot->info.transferred_total;
            bump_generation();
        }
        pthread_mutex_unlock(&s_lock);
        ok = true;
    }
    return ok;
}

bool taskman_stop_task(int id, int* error)
{
    struct taskman_slot* slot;
    int bgft_id = -1;
    bool ok = false;

    pthread_mutex_lock(&s_lock);
    slot = find_slot(id);
    if (slot) {
        bgft_id = slot->info.bgft_task_id;
    }
    pthread_mutex_unlock(&s_lock);

    if (bgft_id < 0) {
        if (error) {
            *error = 0x80010016;
        }
        return false;
    }
    if (bgft_stop_task(bgft_id, error)) {
        pthread_mutex_lock(&s_lock);
        slot = find_slot(id);
        if (slot && slot->info.bgft_task_id == bgft_id) {
            slot->info.state = TASK_STATE_STOPPED;
            slot_flush_active_time(slot, now_ms(), false);
            slot_update_avg_speed(slot);
            task_cleanup_files(&slot->info);
            bump_generation();
        }
        pthread_mutex_unlock(&s_lock);
        ok = true;
    }
    return ok;
}

int taskman_clear_finished(void)
{
    int i;
    int cleared = 0;

    pthread_mutex_lock(&s_lock);
    for (i = 0; i < TASKMAN_MAX_TASKS; ++i) {
        if (s_slots[i].used && is_terminal_state(s_slots[i].info.state)) {
            task_cleanup_files(&s_slots[i].info);
            memset(&s_slots[i], 0, sizeof(s_slots[i]));
            ++cleared;
        }
    }
    if (cleared > 0) {
        bump_generation();
    }
    pthread_mutex_unlock(&s_lock);
    return cleared;
}
