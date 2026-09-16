#pragma once
#include "common.h"

#define TV_WIDTH 1920
#define TV_HEIGHT 1080
enum tv_phase { TV_READY, TV_PREPARING, TV_DOWNLOADING, TV_PAUSED, TV_STOPPED, TV_COMPLETE, TV_FAILED };
struct tv_status {
    enum tv_phase phase;
    char ip[16], title[256], content_id[64], detail[256];
    int port, task_id;
    uint64_t transferred, total, generation;
    double speed, eta, sampled_at;
    uint32_t error;
};

bool tv_start(void);
void tv_stop(void);
void tv_network(const char* ip, int port);
void tv_preparing(void);
void tv_task(int id, const char* title, const char* content_id, uint64_t total);
void tv_failure(const char* detail, uint32_t code);
void tv_task_error(int id, uint32_t code);
void tv_action(int id, const char* action);
void tv_snapshot(struct tv_status* out);
void tv_poll(double now);
void tv_draw(uint32_t* pixels, const struct tv_status* status);
