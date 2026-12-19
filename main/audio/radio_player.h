#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "audio_service.h"

class RadioPlayer {
public:
    explicit RadioPlayer(AudioService& audio_service);
    ~RadioPlayer();

    bool Play(const std::string& station_name);
    std::string NextStation();
    void Stop();
    bool IsPlaying() const { return running_.load() && !stop_requested_.load(); }
    std::string CurrentStation() const;

private:
    struct Station {
        std::string name;
        std::string url;
        bool aac;
    };

    AudioService& audio_service_;
    mutable std::mutex mutex_;
    TaskHandle_t task_handle_ = nullptr;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::string current_station_;
    std::string current_url_;
    bool current_aac_ = false;
    std::string pending_station_;

    static void TaskEntry(void* arg);
    void Run();
    static const std::vector<Station>& Stations();
};
