#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>\n#include <frontend.h>\n#include <frontend_util.h>

class AlisaWakeWordDetector {
public:
    using DetectionCallback = std::function<void()>;

    AlisaWakeWordDetector() = default;
    ~AlisaWakeWordDetector();

    bool Initialize(DetectionCallback callback);
    bool Feed(const int16_t* samples, size_t sample_count);
    bool IsReady() const { return ready_.load(); }

private:
    static constexpr size_t kAudioBlockSamples = 512;
    static constexpr size_t kQueueLength = 8;
    static constexpr size_t kFeatureSize = 40;
    static constexpr size_t kTensorArenaSize = 32 * 1024;
    static constexpr size_t kVariableArenaSize = 1024;
    static constexpr size_t kSlidingWindowSize = 10;
    static constexpr uint8_t kProbabilityCutoff = 230;

    struct AudioBlock {
        uint16_t count;
        int16_t samples[kAudioBlockSamples];
    };

    static void TaskEntry(void* arg);
    void Task();
    bool InitializeModel();
    bool GenerateFeature(const int16_t* samples, size_t count, size_t* consumed, int8_t* feature);
    bool RunInference(const int8_t* feature);
    void ResetDetectionWindow();

    QueueHandle_t queue_{nullptr};
    TaskHandle_t task_{nullptr};
    DetectionCallback callback_;
    std::atomic<bool> ready_{false};\n    std::atomic<bool> initialization_done_{false};
    std::atomic<bool> stopping_{false};

    struct FrontendState* frontend_state_ptr_{nullptr};
    struct FrontendConfig* frontend_config_ptr_{nullptr};
    uint8_t* tensor_arena_{nullptr};
    uint8_t* variable_arena_{nullptr};
    class AlisaTflmState;
    std::unique_ptr<AlisaTflmState> tflm_;
};
