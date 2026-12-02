/* Runtime project load during render: the audio callback must not read a
 * half-swapped engine.  The board uses g_engine_hold (audio outputs silence);
 * this host test serialises the same window with a mutex and runs under TSAN. */
#define _POSIX_C_SOURCE 200809L

#include "engine.h"
#include "seq.h"
#include "model.h"

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static seq_t seq;
static engine_t eng;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int hold;
static _Atomic int stop;
static char project[1024 * 1024];

static void *audio_main(void *arg)
{
    float l[32], r[32];
    (void)arg;

    while (!atomic_load_explicit(&stop, memory_order_relaxed)) {
        pthread_mutex_lock(&lock);
        if (atomic_load_explicit(&hold, memory_order_acquire)) {
            memset(l, 0, sizeof l);
            memset(r, 0, sizeof r);
        } else {
            engine_render(&eng, l, r, 32);
        }
        pthread_mutex_unlock(&lock);
        sched_yield();
    }
    return NULL;
}

int main(void)
{
    seq_config_t sc;
    engine_config_t ec;
    pthread_t audio;
    size_t len;
    int i, failures = 0;

    seq_config_defaults(&sc);
    sc.track_count = 2;
    if (seq_init(&seq, &sc) != 0) return 1;
    engine_config_defaults(&ec);
    ec.max_voices = 8;
    ec.track_type[0] = 0;
    ec.track_type[1] = 0;
    if (engine_init(&eng, &ec) != 0) return 1;
    proj_init(proj_get());
    len = project_file_save(&eng, proj_get(), project, sizeof project);
    if (len == 0) {
        printf("load-hold: project_file_save failed\n");
        return 1;
    }
    if (pthread_create(&audio, NULL, audio_main, NULL) != 0) return 1;

    for (i = 0; i < 200; i++) {
        atomic_store_explicit(&hold, 1, memory_order_release);
        pthread_mutex_lock(&lock);
        if (project_file_load(&eng, proj_get(), project, len) <= 0)
            failures++;
        pthread_mutex_unlock(&lock);
        atomic_store_explicit(&hold, 0, memory_order_release);
        sched_yield();
    }

    atomic_store_explicit(&stop, 1, memory_order_relaxed);
    pthread_join(audio, NULL);
    printf("load-hold: 200 loads during render, failures=%d\n", failures);
    return failures ? 1 : 0;
}
