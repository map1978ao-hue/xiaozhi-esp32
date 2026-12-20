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
    void PauseForVoice();
    void ResumeAfterVoice();
    // A radio request made during a voice session is started as soon as the
    // assistant has finished speaking, without waiting for a later idle event.
    void OnVoiceResponseStarted();
    bool ShouldFinishVoiceAfterPlayback() const;
    void ClearVoiceResponseFinishRequest();
    // Keep radio mode active until the stream task has fully exited. During a
    // voice pause the stop request is set before the buffered PCM has drained.
    bool IsPlaying() const { return running_.load(); }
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
    bool voice_paused_ = false;       // Protected by mutex_
    bool resume_after_voice_ = false; // Protected by mutex_
    bool start_requested_during_voice_ = false; // Protected by mutex_
    bool voice_response_started_ = false;       // Protected by mutex_

    static void TaskEntry(void* arg);
    void Run();
    static std::vector<Station> Stations();
};

// Shared radio instance used by MCP tools and the application state machine.
RadioPlayer& GetRadioPlayer();
