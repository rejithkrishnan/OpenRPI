/*
 * Remote PKG Installer NextGen
 * Copyright (c) 2025-present AldySan and contributors.
 * Licensed under the GNU General Public License v3.0. See LICENSE for details.
 */
#include "storage.h"
#include "log.h"

#include <pthread.h>
#include <sys/statfs.h>
#include <time.h>

#define STORAGE_MOUNT "/data"

/* The dashboard reads the free space every frame; statfs is a filesystem
 * round-trip, so the result is cached for five seconds instead.
 * NOTE: OpenOrbis libc's statvfs() leaves the caller's struct uninitialized,
 * so we call FreeBSD/libkernel statfs() directly. */
#define STORAGE_CACHE_S 5.0

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static bool s_valid = false;
static uint64_t s_free_cached = 0;
static uint64_t s_total_cached = 0;
static double s_cached_at = 0.0;

static double mono_sec(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1000000000.0;
}

static bool refresh_locked(void)
{
    struct statfs st;
    double now = mono_sec();

    if (s_valid && now - s_cached_at < STORAGE_CACHE_S) {
        return true;
    }
    if (statfs(STORAGE_MOUNT, &st) != 0) {
        LOG_WARN("statfs(" STORAGE_MOUNT ") failed");
        return false;
    }
    s_free_cached = (st.f_bavail > 0)
                    ? (uint64_t)st.f_bavail * (uint64_t)st.f_bsize
                    : 0;
    s_total_cached = (uint64_t)st.f_blocks * (uint64_t)st.f_bsize;
    s_cached_at = now;
    s_valid = true;
    return true;
}

bool storage_get_free(uint64_t* free_bytes)
{
    bool ok;

    if (!free_bytes) {
        return false;
    }
    pthread_mutex_lock(&s_lock);
    ok = refresh_locked();
    if (ok) {
        *free_bytes = s_free_cached;
    }
    pthread_mutex_unlock(&s_lock);
    return ok;
}

bool storage_get_total(uint64_t* total_bytes)
{
    bool ok;

    if (!total_bytes) {
        return false;
    }
    pthread_mutex_lock(&s_lock);
    ok = refresh_locked();
    if (ok) {
        *total_bytes = s_total_cached;
    }
    pthread_mutex_unlock(&s_lock);
    return ok;
}
