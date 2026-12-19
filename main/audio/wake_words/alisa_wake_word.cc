#include "alisa_wake_word.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <numeric>

#include <esp_heap_caps.h>
#include <esp_log.h>

#include <frontend.h>
#include <frontend_util.h>
#include <tensorflow/lite/micro/micro_allocator.h>
#include <tensorflow/lite/micro/micro_interpreter.h>
#include <tensorflow/lite/micro/micro_mutable_op_resolver.h>
#include <tensorflow/lite/micro/micro_resource_variable.h>
#include <tensorflow/lite/micro/kernels/micro_ops.h>
#include <tensorflow/lite/schema/schema_generated.h>

#define TAG "AlisaWakeWord"

extern "C" {
extern const uint8_t alisa_mww_tflite_start[] asm("_binary_audio_wake_words_alisa_mww_tflite_start");
extern const uint8_t alisa_mww_tflite_end[] asm("_binary_audio_wake_words_alisa_mww_tflite_end");
}

class AlisaWakeWordDetector::AlisaTflmState {
public:
    tflite::MicroMutableOpResolver<20> resolver;
    tflite::MicroAllocator* allocator{nullptr};
    tflite::MicroResourceVariables* resource_variables{nullptr};
    std::unique_ptr<tflite::MicroInterpreter> interpreter;
    std::array<uint8_t, kSlidingWindowSize> probabilities{};
    size_t probability_index{0};
    size_t stride_index{0};
    size_t stride{0};
    size_t feature_count{0};
    size_t low_probability_count{0};
    bool latched{false};
};

AlisaWakeWordDetector::~AlisaWakeWordDetector() {
    stopping_.store(true);
    if (task_ != nullptr) {
        vTaskDelete(task_);
        task_ = nullptr;
    }
    ready_.store(false);
    tflm_.reset();
    if (frontend_state_ptr_ != nullptr) {
        FrontendFreeStateContents(frontend_state_ptr_);
        free(frontend_state_ptr_);
        frontend_state_ptr_ = nullptr;
    }
    free(frontend_config_ptr_);
    frontend_config_ptr_ = nullptr;
    if (tensor_arena_ != nullptr) {
        heap_caps_free(tensor_arena_);
        tensor_arena_ = nullptr;
    }
    if (variable_arena_ != nullptr) {
        heap_caps_free(variable_arena_);
        variable_arena_ = nullptr;
    }
    if (queue_ != nullptr) {
        vQueueDelete(queue_);
        queue_ = nullptr;
    }
}

bool AlisaWakeWordDetector::Initialize(DetectionCallback callback) {
    if (task_ != nullptr) {
        return true;
    }
    callback_ = std::move(callback);
    queue_ = xQueueCreate(kQueueLength, sizeof(AudioBlock));
    if (queue_ == nullptr) {
        ESP_LOGE(TAG, "Failed to create audio queue");
        return false;
    }
    stopping_.store(false);
    initialization_done_.store(false);
    if (xTaskCreate(TaskEntry, "alisa_mww", 6144, this, 2, &task_) != pdPASS) {
        ESP_LOGE(TAG, "Failed to create inference task");
        vQueueDelete(queue_);
        queue_ = nullptr;
        return false;
    }
    for (int attempt = 0; attempt < 100 && !initialization_done_.load(); ++attempt) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return ready_.load();
}

bool AlisaWakeWordDetector::Feed(const int16_t* samples, size_t sample_count) {
    if (samples == nullptr || sample_count == 0 || queue_ == nullptr || !ready_.load()) {
        return false;
    }
    size_t offset = 0;
    while (offset < sample_count) {
        AudioBlock block{};
        block.count = static_cast<uint16_t>(std::min(kAudioBlockSamples, sample_count - offset));
        std::memcpy(block.samples, samples + offset, block.count * sizeof(int16_t));
        if (xQueueSend(queue_, &block, 0) != pdTRUE) {
            // The AFE fetch task must never wait for neural inference.
            return false;
        }
        offset += block.count;
    }
    return true;
}

void AlisaWakeWordDetector::TaskEntry(void* arg) {
    auto* detector = static_cast<AlisaWakeWordDetector*>(arg);
    detector->Task();
    detector->task_ = nullptr;
    vTaskDelete(nullptr);
}

bool AlisaWakeWordDetector::InitializeModel() {
    const size_t model_size = alisa_mww_tflite_end - alisa_mww_tflite_start;
    if (model_size < 8 || std::memcmp(alisa_mww_tflite_start + 4, "TFL3", 4) != 0) {
        ESP_LOGE(TAG, "Embedded Alisa model is missing or invalid");
        return false;
    }

    frontend_config_ptr_ = static_cast<FrontendConfig*>(calloc(1, sizeof(FrontendConfig)));
    frontend_state_ptr_ = static_cast<FrontendState*>(calloc(1, sizeof(FrontendState)));
    if (frontend_config_ptr_ == nullptr || frontend_state_ptr_ == nullptr) {
        ESP_LOGE(TAG, "Unable to allocate audio frontend");
        return false;
    }
    FrontendFillConfigWithDefaults(frontend_config_ptr_);
    frontend_config_ptr_->window.size_ms = 30;
    frontend_config_ptr_->window.step_size_ms = 10;
    frontend_config_ptr_->filterbank.num_channels = kFeatureSize;
    frontend_config_ptr_->filterbank.lower_band_limit = 125.0f;
    frontend_config_ptr_->filterbank.upper_band_limit = 7500.0f;
    frontend_config_ptr_->noise_reduction.smoothing_bits = 10;
    frontend_config_ptr_->noise_reduction.even_smoothing = 0.025f;
    frontend_config_ptr_->noise_reduction.odd_smoothing = 0.06f;
    frontend_config_ptr_->noise_reduction.min_signal_remaining = 0.05f;
    frontend_config_ptr_->pcan_gain_control.enable_pcan = true;
    frontend_config_ptr_->pcan_gain_control.strength = 0.95f;
    frontend_config_ptr_->pcan_gain_control.offset = 80.0f;
    frontend_config_ptr_->pcan_gain_control.gain_bits = 21;
    frontend_config_ptr_->log_scale.enable_log = true;
    frontend_config_ptr_->log_scale.scale_shift = 6;
    if (!FrontendPopulateState(frontend_config_ptr_, frontend_state_ptr_, 16000)) {
        ESP_LOGE(TAG, "Failed to initialize 16 kHz audio frontend");
        return false;
    }

    tensor_arena_ = static_cast<uint8_t*>(heap_caps_malloc(kTensorArenaSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    variable_arena_ = static_cast<uint8_t*>(heap_caps_malloc(kVariableArenaSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (tensor_arena_ == nullptr || variable_arena_ == nullptr) {
        ESP_LOGE(TAG, "Unable to allocate TFLite arenas in PSRAM");
        return false;
    }

    tflm_ = std::make_unique<AlisaTflmState>();
    auto add_op = [this](TfLiteStatus status, const char* name) {
        if (status != kTfLiteOk) {
            ESP_LOGE(TAG, "Failed to register TFLite op: %s", name);
            return false;
        }
        return true;
    };
#define ALISA_ADD_OP(name) if (!add_op(tflm_->resolver.Add##name(), #name)) return false
    ALISA_ADD_OP(CallOnce);
    ALISA_ADD_OP(VarHandle);
    ALISA_ADD_OP(Reshape);
    ALISA_ADD_OP(ReadVariable);
    ALISA_ADD_OP(StridedSlice);
    ALISA_ADD_OP(Concatenation);
    ALISA_ADD_OP(AssignVariable);
    ALISA_ADD_OP(Conv2D);
    ALISA_ADD_OP(Mul);
    ALISA_ADD_OP(Add);
    ALISA_ADD_OP(Mean);
    ALISA_ADD_OP(FullyConnected);
    ALISA_ADD_OP(Logistic);
    ALISA_ADD_OP(Quantize);
    ALISA_ADD_OP(DepthwiseConv2D);
    ALISA_ADD_OP(AveragePool2D);
    ALISA_ADD_OP(MaxPool2D);
    ALISA_ADD_OP(Pad);
    ALISA_ADD_OP(Pack);
    ALISA_ADD_OP(SplitV);
#undef ALISA_ADD_OP

    tflm_->allocator = tflite::MicroAllocator::Create(variable_arena_, kVariableArenaSize);
    if (tflm_->allocator == nullptr) {
        ESP_LOGE(TAG, "Failed to create TFLite variable allocator");
        return false;
    }
    tflm_->resource_variables = tflite::MicroResourceVariables::Create(tflm_->allocator, 20);
    if (tflm_->resource_variables == nullptr) {
        ESP_LOGE(TAG, "Failed to create TFLite resource variables");
        return false;
    }

    const tflite::Model* model = tflite::GetModel(alisa_mww_tflite_start);
    if (model->version() != TFLITE_SCHEMA_VERSION) {
        ESP_LOGE(TAG, "Unsupported TFLite schema version: %d", model->version());
        return false;
    }
    tflm_->interpreter = std::make_unique<tflite::MicroInterpreter>(
        model, tflm_->resolver, tensor_arena_, kTensorArenaSize, tflm_->resource_variables);
    if (tflm_->interpreter->AllocateTensors() != kTfLiteOk) {
        ESP_LOGE(TAG, "TFLite AllocateTensors failed (arena=%u)", static_cast<unsigned>(kTensorArenaSize));
        return false;
    }
    TfLiteTensor* input = tflm_->interpreter->input(0);
    TfLiteTensor* output = tflm_->interpreter->output(0);
    if (input == nullptr || output == nullptr || input->type != kTfLiteInt8 ||
        input->dims->size != 3 || input->dims->data[0] != 1 ||
        input->dims->data[2] != static_cast<int>(kFeatureSize) ||
        output->type != kTfLiteUInt8 || output->dims->size != 2 ||
        output->dims->data[0] != 1 || output->dims->data[1] != 1) {
        ESP_LOGE(TAG, "Alisa model tensor dimensions/types are not supported");
        return false;
    }
    tflm_->stride = input->dims->data[1];
    if (tflm_->stride == 0) {
        ESP_LOGE(TAG, "Invalid Alisa model stride");
        return false;
    }
    ESP_LOGI(TAG, "Russian wake-word model ready: %u bytes, arena=%u, stride=%u, cutoff=%.2f",
             static_cast<unsigned>(model_size), static_cast<unsigned>(kTensorArenaSize),
             static_cast<unsigned>(tflm_->stride), kProbabilityCutoff / 255.0f);
    return true;
}

bool AlisaWakeWordDetector::GenerateFeature(const int16_t* samples, size_t count,
                                             size_t* consumed, int8_t* feature) {
    *consumed = 0;
    FrontendOutput output = FrontendProcessSamples(frontend_state_ptr_, samples, count, consumed);
    if (output.size == 0) {
        return false;
    }
    if (output.size != kFeatureSize) {
        ESP_LOGW(TAG, "Unexpected frontend feature size: %u", static_cast<unsigned>(output.size));
        return false;
    }
    for (size_t i = 0; i < kFeatureSize; ++i) {
        int32_t value = ((static_cast<int32_t>(output.values[i]) * 256) + 333) / 666;
        value = std::clamp(value - 128, -128, 127);
        feature[i] = static_cast<int8_t>(value);
    }
    return true;
}

void AlisaWakeWordDetector::ResetDetectionWindow() {
    if (!tflm_) return;
    tflm_->probabilities.fill(0);
    tflm_->probability_index = 0;
    tflm_->feature_count = 0;
    tflm_->low_probability_count = 0;
    tflm_->latched = false;
    tflm_->stride_index = 0;
}

bool AlisaWakeWordDetector::RunInference(const int8_t* feature) {
    TfLiteTensor* input = tflm_->interpreter->input(0);
    auto* input_data = input->data.int8;
    std::memmove(input_data + kFeatureSize * tflm_->stride_index, feature, kFeatureSize);
    ++tflm_->stride_index;
    ++tflm_->feature_count;
    if (tflm_->stride_index < tflm_->stride) {
        return true;
    }
    tflm_->stride_index = 0;
    if (tflm_->interpreter->Invoke() != kTfLiteOk) {
        ESP_LOGE(TAG, "Alisa TFLite inference failed");
        return false;
    }
    tflm_->probabilities[tflm_->probability_index] = tflm_->interpreter->output(0)->data.uint8[0];
    tflm_->probability_index = (tflm_->probability_index + 1) % kSlidingWindowSize;
    const uint32_t sum = std::accumulate(tflm_->probabilities.begin(), tflm_->probabilities.end(), 0U);
    const uint8_t average = static_cast<uint8_t>(sum / kSlidingWindowSize);
    if (!tflm_->latched && tflm_->feature_count >= 100 && average >= kProbabilityCutoff) {
        tflm_->latched = true;
        tflm_->low_probability_count = 0;
        ESP_LOGI(TAG, "Detected Russian wake word: Алиса (probability %.2f)", average / 255.0f);
        if (callback_) callback_();
    } else if (tflm_->latched) {
        if (average < 102) {
            ++tflm_->low_probability_count;
            if (tflm_->low_probability_count >= 30) {
                ResetDetectionWindow();
            }
        } else {
            tflm_->low_probability_count = 0;
        }
    }
    return true;
}

void AlisaWakeWordDetector::Task() {
    if (!InitializeModel()) {
        ESP_LOGE(TAG, "Alisa detector initialization failed; wake word unavailable");
        initialization_done_.store(true);
        return;
    }
    ready_.store(true);
    initialization_done_.store(true);
    AudioBlock block{};
    int8_t feature[kFeatureSize];
    while (!stopping_.load()) {
        if (xQueueReceive(queue_, &block, pdMS_TO_TICKS(100)) != pdTRUE) {
            continue;
        }
        size_t offset = 0;
        while (offset < block.count) {
            size_t consumed = 0;
            if (GenerateFeature(block.samples + offset, block.count - offset, &consumed, feature)) {
                if (!RunInference(feature)) {
                    ready_.store(false);
                    return;
                }
            }
            if (consumed == 0) break;
            offset += consumed;
        }
    }
    ready_.store(false);
}
