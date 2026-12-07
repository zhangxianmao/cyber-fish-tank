#include "band_worker.h"

#include <esp_log.h>

namespace gfx {

namespace {
constexpr const char* kTag = "BandWorker";
constexpr uint32_t kWorkerStackBytes = 8192;
constexpr UBaseType_t kWorkerPriority = 4;  // 低于 CPU1 刷屏任务 (5)，高于触摸任务 (3)
}  // namespace

BandWorker::~BandWorker() {
    Stop();
}

bool BandWorker::Start() {
    if (task_) return true;

    start_sem_ = xSemaphoreCreateBinary();
    done_sem_ = xSemaphoreCreateBinary();
    if (!start_sem_ || !done_sem_) {
        Stop();
        return false;
    }

    if (xTaskCreatePinnedToCore(WorkerTask, "tank_render1", kWorkerStackBytes, this,
                                kWorkerPriority, &task_, 1) != pdPASS) {
        task_ = nullptr;
        Stop();
        ESP_LOGW(kTag, "Failed to create CPU1 render worker");
        return false;
    }
    return true;
}

void BandWorker::Stop() {
    if (task_) {
        vTaskDelete(task_);
        task_ = nullptr;
    }
    if (start_sem_) {
        vSemaphoreDelete(start_sem_);
        start_sem_ = nullptr;
    }
    if (done_sem_) {
        vSemaphoreDelete(done_sem_);
        done_sem_ = nullptr;
    }
}

void BandWorker::WorkerTask(void* arg) {
    auto* self = static_cast<BandWorker*>(arg);
    while (true) {
        if (xSemaphoreTake(self->start_sem_, portMAX_DELAY) == pdTRUE) {
            if (self->fn_) {
                self->fn_(self->ctx_, self->clip_y0_, self->clip_y1_);
            }
            xSemaphoreGive(self->done_sem_);
        }
    }
}

bool BandWorker::Dispatch(BandFn fn, void* ctx, int clip_y0, int clip_y1) {
    if (!task_ || !start_sem_ || !done_sem_ || !fn) return false;
    fn_ = fn;
    ctx_ = ctx;
    clip_y0_ = clip_y0;
    clip_y1_ = clip_y1;
    xSemaphoreGive(start_sem_);
    return true;
}

bool BandWorker::WaitDone(uint32_t timeout_ms) {
    if (!task_ || !done_sem_) return true;
    return xSemaphoreTake(done_sem_, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

uint32_t BandWorker::StackFreeBytes() const {
    return task_ ? static_cast<uint32_t>(uxTaskGetStackHighWaterMark(task_)) : 0;
}

}  // namespace gfx
