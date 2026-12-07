#pragma once

#include <cstdint>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

namespace gfx {

// 共享的 CPU1 水平分带并行渲染工作线程（供 3D 鱼缸与中式锦鲤池复用，避免重复占用 8 KB 内部栈）
class BandWorker {
public:
    using BandFn = void (*)(void* ctx, int clip_y0, int clip_y1);

    BandWorker() = default;
    ~BandWorker();

    BandWorker(const BandWorker&) = delete;
    BandWorker& operator=(const BandWorker&) = delete;

    bool Start();
    void Stop();

    bool Dispatch(BandFn fn, void* ctx, int clip_y0, int clip_y1);
    bool WaitDone(uint32_t timeout_ms = 1000);

    bool IsRunning() const { return task_ != nullptr; }
    uint32_t StackFreeBytes() const;

private:
    static void WorkerTask(void* arg);

    SemaphoreHandle_t start_sem_ = nullptr;
    SemaphoreHandle_t done_sem_ = nullptr;
    TaskHandle_t task_ = nullptr;

    BandFn fn_ = nullptr;
    void* ctx_ = nullptr;
    int clip_y0_ = 0;
    int clip_y1_ = 0;
};

}  // namespace gfx
