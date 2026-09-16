#include "tv.h"
#include "installer.h"
#include <pthread.h>

static pthread_mutex_t state_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct tv_status state = { .phase = TV_READY, .port = 12800, .task_id = -1 };

void tv_snapshot(struct tv_status* out) {
    pthread_mutex_lock(&state_mutex);
    *out = state;
    pthread_mutex_unlock(&state_mutex);
}

void tv_network(const char* ip, int port) {
    pthread_mutex_lock(&state_mutex);
    snprintf(state.ip, sizeof(state.ip), "%s", ip ? ip : "");
    state.port = port;
    pthread_mutex_unlock(&state_mutex);
}

void tv_preparing(void) {
    pthread_mutex_lock(&state_mutex);
    ++state.generation;
    state.phase = TV_PREPARING;
    state.task_id = -1;
    state.title[0] = state.content_id[0] = state.detail[0] = '\0';
    state.transferred = state.total = state.error = 0;
    state.speed = state.sampled_at = 0;
    state.eta = -1;
    pthread_mutex_unlock(&state_mutex);
}

void tv_task(int id, const char* title, const char* content_id, uint64_t total) {
    tv_preparing();
    pthread_mutex_lock(&state_mutex);
    state.task_id = id;
    state.total = total;
    snprintf(state.title, sizeof(state.title), "%s", title);
    snprintf(state.content_id, sizeof(state.content_id), "%s", content_id);
    pthread_mutex_unlock(&state_mutex);
}

void tv_failure(const char* detail, uint32_t code) {
    pthread_mutex_lock(&state_mutex);
    ++state.generation;
    state.phase = TV_FAILED;
    state.error = code;
    state.speed = 0;
    state.eta = -1;
    snprintf(state.detail, sizeof(state.detail), "%s", detail);
    pthread_mutex_unlock(&state_mutex);
}

/* Preserve errors observed by API clients before they unregister the task. */
void tv_task_error(int id, uint32_t code) {
    if (!code) return;
    pthread_mutex_lock(&state_mutex);
    if (state.task_id == id) {
        ++state.generation;
        state.phase = TV_FAILED;
        state.error = code;
        state.speed = 0;
        state.eta = -1;
        snprintf(state.detail, sizeof(state.detail), "The PS4 download service reported an error.");
    }
    pthread_mutex_unlock(&state_mutex);
}

void tv_action(int id, const char* action) {
    pthread_mutex_lock(&state_mutex);
    if (state.task_id == id && state.phase != TV_FAILED && state.phase != TV_COMPLETE) {
        ++state.generation; /* Discard any progress read started before the action. */
        if (!strcmp(action, "/api/pause_task")) state.phase = TV_PAUSED;
        else if (!strcmp(action, "/api/stop_task") || !strcmp(action, "/api/unregister_task")) state.phase = TV_STOPPED;
        else state.phase = TV_PREPARING;
        state.speed = state.sampled_at = 0;
        state.eta = -1;
    }
    pthread_mutex_unlock(&state_mutex);
}

void tv_poll(double now) {
    struct tv_status before;
    struct bgft_download_task_progress_info progress;
    int error = 0;
    tv_snapshot(&before);
    if (before.task_id < 0 || (before.phase != TV_PREPARING && before.phase != TV_DOWNLOADING)) return;
    bool ok = bgft_download_get_task_progress(before.task_id, &progress, &error);
    pthread_mutex_lock(&state_mutex);
    if (state.generation != before.generation || state.task_id != before.task_id) goto done;
    if (!ok) {
        state.speed = 0;
        state.eta = -1;
        state.sampled_at = 0;
        snprintf(state.detail, sizeof(state.detail), "Progress unavailable (0x%08X). Retrying...", (uint32_t)error);
        goto done;
    }
    state.detail[0] = '\0';
    if (progress.error_result) {
        state.phase = TV_FAILED;
        state.error = (uint32_t)progress.error_result;
        state.speed = 0;
        state.eta = -1;
        snprintf(state.detail, sizeof(state.detail), "The PS4 download service reported an error.");
        goto done;
    }
    uint64_t transferred = progress.transferred_total ? progress.transferred_total : progress.transferred;
    uint64_t total = progress.length_total ? progress.length_total : progress.length;
    if (!total) total = state.total;
    double elapsed = now - state.sampled_at;
    state.speed = state.sampled_at > 0 && elapsed > 0 && transferred >= state.transferred
        ? (double)(transferred - state.transferred) / elapsed : 0;
    state.transferred = transferred;
    state.total = total;
    state.sampled_at = now;
    state.eta = state.speed > 0 && total > transferred ? (double)(total - transferred) / state.speed : -1;
    state.phase = transferred ? TV_DOWNLOADING : TV_PREPARING;
    if (total > 0 && transferred >= total) {
        state.phase = TV_COMPLETE;
        state.speed = 0;
        state.eta = 0;
    }
done:
    pthread_mutex_unlock(&state_mutex);
}
