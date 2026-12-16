#include "hub.h"

#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static HubProgress g_tasks[16];
static atomic_uint_fast64_t g_redraw_gen;

void hub_notify_redraw(void)
{
    atomic_fetch_add_explicit(&g_redraw_gen, 1, memory_order_release);
}

uint64_t hub_redraw_generation(void)
{
    return atomic_load_explicit(&g_redraw_gen, memory_order_acquire);
}

bool hub_progress_publish(const HubProgress *task)
{
    if (!task || !task->id[0] || !memchr(task->id, 0, sizeof(task->id)))
        return false;
    pthread_mutex_lock(&g_lock);
    HubProgress *slot = NULL;
    for (size_t i = 0; i < sizeof(g_tasks) / sizeof(*g_tasks); ++i) {
        if (!strcmp(g_tasks[i].id, task->id)) {
            slot = &g_tasks[i];
            break;
        }
        if (!slot && !g_tasks[i].id[0])
            slot = &g_tasks[i];
    }
    if (slot) {
        *slot = *task;
        slot->title[sizeof(slot->title) - 1] = '\0';
        slot->detail[sizeof(slot->detail) - 1] = '\0';
        if (slot->permille > 1000)
            slot->permille = 1000;
    }
    pthread_mutex_unlock(&g_lock);
    if (slot)
        hub_notify_redraw();
    return slot != NULL;
}

size_t hub_progress_snapshot(HubProgress *output, size_t capacity)
{
    size_t n = 0;
    pthread_mutex_lock(&g_lock);
    for (size_t i = 0; i < sizeof(g_tasks) / sizeof(*g_tasks) && n < capacity; ++i)
        if (g_tasks[i].id[0])
            output[n++] = g_tasks[i];
    pthread_mutex_unlock(&g_lock);
    return n;
}

void hub_progress_remove(const char *id)
{
    if (!id || !*id)
        return;
    bool removed = false;
    pthread_mutex_lock(&g_lock);
    for (size_t i = 0; i < sizeof(g_tasks) / sizeof(*g_tasks); ++i) {
        if (!strcmp(g_tasks[i].id, id)) {
            g_tasks[i] = (HubProgress){0};
            removed = true;
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (removed)
        hub_notify_redraw();
}
