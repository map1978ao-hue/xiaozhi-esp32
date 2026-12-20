#include "radio_player.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <memory>
#include <iterator>
#include <mutex>

#include <esp_audio_simple_dec.h>
#include <esp_audio_dec_default.h>
#include <esp_audio_simple_dec_default.h>
#include <esp_log.h>
#include <nvs.h>

#include "board.h"
#include "application.h"
#include "esp_ae_rate_cvt.h"
#include "http.h"

// Keep this config aligned with AudioService's PCM resampler settings.
#define RATE_CVT_CFG(_src_rate, _dest_rate, _channel)                                        \
    (esp_ae_rate_cvt_cfg_t) {                                                                \
        .src_rate = (uint32_t)(_src_rate), .dest_rate = (uint32_t)(_dest_rate),              \
        .channel = (uint8_t)(_channel), .bits_per_sample = ESP_AUDIO_BIT16, .complexity = 2, \
        .perf_type = ESP_AE_RATE_CVT_PERF_TYPE_SPEED,                                        \
    }

namespace {
constexpr const char* TAG = "RadioPlayer";
std::string NormalizeStationName(const std::string& value) {
    std::string normalized;
    normalized.reserve(value.size());
    bool pending_space = false;
    for (unsigned char ch : value) {
        if (std::isspace(ch)) { pending_space = !normalized.empty(); continue; }
        if (pending_space) { normalized.push_back(' '); pending_space = false; }
        normalized.push_back(ch < 0x80 ? static_cast<char>(std::tolower(ch)) : static_cast<char>(ch));
    }
    return normalized;
}
std::string CanonicalStationName(const std::string& value) {
    const auto name = NormalizeStationName(value);
    static const std::pair<const char*, const char*> aliases[] = {
        {"хит fm","Хіт FM"},{"хіт фм","Хіт FM"},{"хит фм","Хіт FM"},
        {"kiss fm","Kiss FM"},{"кисс фм","Kiss FM"},
        {"radio roks","Radio ROKS"},{"радио roks","Radio ROKS"},{"рокс","Radio ROKS"},
        {"мелодия fm","Мелодія FM"},{"мелодія фм","Мелодія FM"},
        {"lounge fm","Lounge FM"},{"лаунж фм","Lounge FM"},
        {"radio relax","Radio Relax"},{"радио релакс","Radio Relax"},{"радіо релакс","Radio Relax"},
        {"наше радио","Наше Радіо"},{"наше радіо","Наше Радіо"},
        {"radio nostalgie","Radio Nostalgie (80-90-е)"},{"radio nostalgie (80-90-е)","Radio Nostalgie (80-90-е)"},{"ностальжи","Radio Nostalgie (80-90-е)"},
        {"kiss fm deep","Kiss FM Deep"},{"kiss deep","Kiss FM Deep"},{"кисс фм дип","Kiss FM Deep"},
        {"радио шансон","Радіо Шансон"},{"радіо шансон","Радіо Шансон"},{"шансон","Радіо Шансон"}
    };
    for (const auto& alias : aliases) if (name == NormalizeStationName(alias.first)) return alias.second;
    return {};
}

constexpr size_t kHttpBufferSize = 2048;
constexpr size_t kPcmBufferSize = 16384;
constexpr int kHttpTimeoutMs = 6000;
}

namespace {
bool RegisterRadioDecoders() {
    static std::once_flag register_once;
    static esp_audio_err_t register_result = ESP_AUDIO_ERR_FAIL;
    std::call_once(register_once, []() {
        const auto decoder_result = esp_audio_dec_register_default();
        const auto simple_result = esp_audio_simple_dec_register_default();
        register_result = (decoder_result == ESP_AUDIO_ERR_OK && simple_result == ESP_AUDIO_ERR_OK)
                              ? ESP_AUDIO_ERR_OK
                              : ESP_AUDIO_ERR_FAIL;
        ESP_LOGI(TAG, "Audio decoder registration: decoder=%d simple=%d", decoder_result, simple_result);
    });
    return register_result == ESP_AUDIO_ERR_OK;
}
}

RadioPlayer::RadioPlayer(AudioService& audio_service) : audio_service_(audio_service) {}

RadioPlayer& GetRadioPlayer() {
    static RadioPlayer player(Application::GetInstance().GetAudioService());
    return player;
}

RadioPlayer::~RadioPlayer() {
    Stop();
}

std::vector<RadioPlayer::Station> RadioPlayer::Stations() {
    return [] {
        const Station defaults[] = {
            {"Хіт FM", "https://online.hitfm.ua/HitFM_HD", false},
            {"Kiss FM", "https://online.kissfm.ua/KissFM", false},
            {"Radio ROKS", "https://online.radioroks.ua/RadioROKS_HD", false},
            {"Мелодія FM", "https://online.melodiafm.ua/MelodiaFM", false},
            {"Lounge FM", "https://cast.mediaonline.net.ua/loungefm320", false},
            {"Radio Relax", "https://online.radiorelax.ua/RadioRelax", false},
            {"Наше Радіо", "http://online.nasheradio.ua/NasheRadio", false},
            {"Radio Nostalgie (80-90-е)", "http://icecast.luxnet.ua/nostalgi", false},
            {"Kiss FM Deep", "https://online.kissfm.ua/KissFM_Deep", false},
            {"Радіо Шансон", "https://cast.brg.ua/newshanson_main_public_mp3_hq", false},
        };
        std::vector<Station> result;
        nvs_handle_t nvs;
        if (nvs_open("radio", NVS_READONLY, &nvs) == ESP_OK) {
            uint8_t configured = 0;
            nvs_get_u8(nvs, "configured", &configured);
            for (int i = 0; i < 10; ++i) {
                char name_key[12], url_key[12];
                snprintf(name_key, sizeof(name_key), "name%d", i);
                snprintf(url_key, sizeof(url_key), "url%d", i);
                size_t name_len = 0, url_len = 0;
                std::string name, url;
                if (nvs_get_str(nvs, name_key, nullptr, &name_len) == ESP_OK && name_len > 1) {
                    name.resize(name_len);
                    if (nvs_get_str(nvs, name_key, name.data(), &name_len) == ESP_OK) name.resize(name_len - 1);
                    else name.clear();
                }
                if (nvs_get_str(nvs, url_key, nullptr, &url_len) == ESP_OK && url_len > 1) {
                    url.resize(url_len);
                    if (nvs_get_str(nvs, url_key, url.data(), &url_len) == ESP_OK) url.resize(url_len - 1);
                    else url.clear();
                }
                if (configured == 0) {
                    if (name.empty()) name = defaults[i].name;
                    if (url.empty()) url = defaults[i].url;
                }
                if (!name.empty() && !url.empty()) result.push_back({std::move(name), std::move(url), false});
            }
            nvs_close(nvs);
        }
        if (result.empty()) result.assign(std::begin(defaults), std::end(defaults));
        return result;
    }();
}

bool RadioPlayer::Play(const std::string& station_name) {
    const auto canonical_name = CanonicalStationName(station_name);
    const auto requested_name = NormalizeStationName(canonical_name.empty() ? station_name : canonical_name);
    const auto& stations = Stations();
    auto it = std::find_if(stations.begin(), stations.end(), [&](const Station& station) {
        return requested_name == NormalizeStationName(station.name);
    });
    if (it == stations.end()) {
        ESP_LOGW(TAG, "Unknown radio station name: '%s'", station_name.c_str());
        return false;
    }

    const auto device_state = Application::GetInstance().GetDeviceState();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (voice_paused_ || device_state != kDeviceStateIdle) {
            current_station_ = it->name;
            current_url_ = it->url;
            current_aac_ = it->aac;
            // If the user requests radio while a voice session is still active,
            // defer playback until the application returns to Idle.
            voice_paused_ = true;
            resume_after_voice_ = true;
            start_requested_during_voice_ = true;
            // The request can arrive while the assistant is already speaking;
            // in that case the next playback-drained event is the completion.
            voice_response_started_ = (device_state == kDeviceStateSpeaking);
            ESP_LOGI(TAG, "Radio requested during voice session; waiting for assistant playback to finish: %s",
                     it->name.c_str());
            return true;
        }
        if (running_.load()) {
            ESP_LOGW(TAG, "Cannot start '%s': radio is already running", station_name.c_str());
            return false;
        }
        current_station_ = it->name;
        current_url_ = it->url;
        current_aac_ = it->aac;
        stop_requested_.store(false);
        running_.store(true);
    }

    // Radio mode is output-only: do not let the wake-word engine listen to
    // the speaker. The BOOT button explicitly opens a voice interaction.
    if (Application::GetInstance().GetDeviceState() == kDeviceStateIdle) {
        audio_service_.EnableVoiceProcessing(false);
        audio_service_.EnableWakeWordDetection(false);
        ESP_LOGI(TAG, "Radio mode: microphone and wake-word detection disabled");
    }

    if (xTaskCreate(TaskEntry, "radio_stream", 8192, this, 3, &task_handle_) != pdPASS) {
        ESP_LOGE(TAG, "Cannot create radio task (not enough memory or task resources)");
        running_.store(false);
        task_handle_ = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            current_station_.clear();
            current_url_.clear();
        }
        if (Application::GetInstance().GetDeviceState() == kDeviceStateIdle) {
            audio_service_.EnableWakeWordDetection(true);
        }
        return false;
    }
    return true;
}

std::string RadioPlayer::NextStation() {
    const auto& stations = Stations();
    std::string next;
    bool was_running = running_.load();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = std::find_if(stations.begin(), stations.end(), [&](const Station& station) {
            return current_station_ == station.name;
        });
        size_t index = it == stations.end() ? 0 : (static_cast<size_t>(it - stations.begin()) + 1) % stations.size();
        next = stations[index].name;
        if (voice_paused_) {
            current_station_ = stations[index].name;
            current_url_ = stations[index].url;
            current_aac_ = stations[index].aac;
            resume_after_voice_ = true;
            return next;
        }
        if (was_running) {
            pending_station_ = next;
            stop_requested_.store(true);
            return next;
        }
    }
    return Play(next) ? next : std::string();
}

void RadioPlayer::Stop() {
    bool was_running = running_.load();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        voice_paused_ = false;
        resume_after_voice_ = false;
        start_requested_during_voice_ = false;
        voice_response_started_ = false;
        pending_station_.clear();
    }
    stop_requested_.store(true);
    if (!was_running && Application::GetInstance().GetDeviceState() == kDeviceStateIdle) {
        audio_service_.EnableVoiceProcessing(false);
        audio_service_.EnableWakeWordDetection(true);
        ESP_LOGI(TAG, "Radio stopped: normal wake-word mode restored");
    }
}

void RadioPlayer::PauseForVoice() {
    const auto stations = Stations();
    std::lock_guard<std::mutex> lock(mutex_);
    if (!running_.load() || stop_requested_.load()) {
        return;
    }
    // If a station change was already queued, preserve that choice across the pause.
    if (!pending_station_.empty()) {
        auto it = std::find_if(stations.begin(), stations.end(), [&](const Station& station) {
            return station.name == pending_station_;
        });
        if (it != stations.end()) {
            current_station_ = it->name;
            current_url_ = it->url;
            current_aac_ = it->aac;
        }
        pending_station_.clear();
    }
    voice_paused_ = true;
    resume_after_voice_ = true;
    stop_requested_.store(true);
    ESP_LOGI(TAG, "Pausing radio for voice interaction");
}

void RadioPlayer::OnVoiceResponseStarted() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (start_requested_during_voice_) {
        voice_response_started_ = true;
        ESP_LOGI(TAG, "Assistant response started; radio will take over after playback drains");
    }
}

bool RadioPlayer::ShouldFinishVoiceAfterPlayback() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return start_requested_during_voice_ && voice_response_started_;
}

void RadioPlayer::ClearVoiceResponseFinishRequest() {
    std::lock_guard<std::mutex> lock(mutex_);
    start_requested_during_voice_ = false;
    voice_response_started_ = false;
}

void RadioPlayer::ResumeAfterVoice() {
    std::string station;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        start_requested_during_voice_ = false;
        voice_response_started_ = false;
        if (!voice_paused_) {
            return;
        }
        voice_paused_ = false;
        if (running_.load()) {
            // The stream task is still shutting down; TaskEntry will restart it.
            resume_after_voice_ = true;
            return;
        }
        if (resume_after_voice_) {
            resume_after_voice_ = false;
            station = current_station_;
        }
    }
    if (!station.empty()) {
        ESP_LOGI(TAG, "Resuming radio after voice interaction: %s", station.c_str());
        Play(station);
    }
}

std::string RadioPlayer::CurrentStation() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return current_station_;
}

void RadioPlayer::TaskEntry(void* arg) {
    auto* player = static_cast<RadioPlayer*>(arg);
    player->Run();
    std::string next_station;
    {
        std::lock_guard<std::mutex> lock(player->mutex_);
        player->task_handle_ = nullptr;
        player->running_.store(false);
        if (!player->voice_paused_) {
            if (!player->pending_station_.empty()) {
                next_station.swap(player->pending_station_);
            } else if (player->resume_after_voice_) {
                next_station = player->current_station_;
                player->resume_after_voice_ = false;
            }
        }
    }
    if (!next_station.empty()) {
        player->Play(next_station);
    } else if (Application::GetInstance().GetDeviceState() == kDeviceStateIdle) {
        // Stream ended or was stopped by the user. Restore the regular
        // XiaoZhi wake-word path only after the radio task has fully exited.
        player->audio_service_.EnableVoiceProcessing(false);
        player->audio_service_.EnableWakeWordDetection(true);
        ESP_LOGI(TAG, "Radio task finished: normal wake-word mode restored");
    }
    vTaskDelete(nullptr);
}

void RadioPlayer::Run() {
    std::string url;
    bool aac = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        url = current_url_;
        aac = current_aac_;
    }

    auto network = Board::GetInstance().GetNetwork();
    auto http = network ? network->CreateHttp(0) : nullptr;
    if (!http) {
        ESP_LOGE(TAG, "Network unavailable");
        return;
    }

    http->SetTimeout(kHttpTimeoutMs);
    http->SetHeader("Accept", "audio/mpeg, audio/aac, audio/*");
    http->SetHeader("Accept-Encoding", "identity");
    auto opened = http->Open("GET", url);
    if (!opened) {
        ESP_LOGE(TAG, "Cannot open radio stream: %s", opened.error().ToString().c_str());
        http->Close();
        return;
    }

    auto status = http->GetStatusCode();
    if (status) {
        ESP_LOGI(TAG, "Radio HTTP response: %d, station=%s", *status, CurrentStation().c_str());
    }
    if (!status || *status < 200 || *status >= 300) {
        ESP_LOGE(TAG, "Radio HTTP status error");
        http->Close();
        return;
    }

    if (!RegisterRadioDecoders()) {
        ESP_LOGE(TAG, "Cannot register MP3 audio decoders");
        http->Close();
        return;
    }

    esp_audio_simple_dec_cfg_t decoder_cfg = {};
    decoder_cfg.dec_type = aac ? ESP_AUDIO_SIMPLE_DEC_TYPE_AAC : ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
    decoder_cfg.dec_cfg = nullptr;
    decoder_cfg.cfg_size = 0;
    decoder_cfg.use_frame_dec = false;

    esp_audio_simple_dec_handle_t decoder = nullptr;
    auto dec_ret = esp_audio_simple_dec_open(&decoder_cfg, &decoder);
    if (dec_ret != ESP_AUDIO_ERR_OK || decoder == nullptr) {
        ESP_LOGE(TAG, "Cannot initialize radio decoder: %d", dec_ret);
        http->Close();
        return;
    }

    std::vector<uint8_t> input(kHttpBufferSize * 2);
    size_t pending_size = 0;
    std::vector<uint8_t> decoded(kPcmBufferSize);
    esp_ae_rate_cvt_handle_t resampler = nullptr;
    int resampler_input_rate = 0;
    uint32_t media_position_ms = 0;

    while (!stop_requested_.load()) {
        if (pending_size == input.size()) {
            if (input.size() >= 65536) {
                ESP_LOGE(TAG, "MP3 decoder made no progress with %u buffered bytes",
                         static_cast<unsigned>(pending_size));
                break;
            }
            input.resize(std::min<size_t>(input.size() * 2, 65536));
        }
        auto read = http->Read(reinterpret_cast<char*>(input.data() + pending_size),
                               input.size() - pending_size);
        if (!read) {
            ESP_LOGE(TAG, "Radio stream read error: %s", read.error().ToString().c_str());
            break;
        }
        if (*read == 0) {
            ESP_LOGW(TAG, "Radio stream ended");
            break;
        }

        esp_audio_simple_dec_raw_t raw = {
            .buffer = input.data(),
            .len = static_cast<uint32_t>(pending_size + *read),
            .eos = false,
            .consumed = 0,
            .frame_recover = ESP_AUDIO_SIMPLE_DEC_RECOVERY_NONE,
        };

        while (raw.len > 0 && !stop_requested_.load()) {
            raw.consumed = 0;
            esp_audio_simple_dec_out_t out = {
                .buffer = decoded.data(),
                .len = static_cast<uint32_t>(decoded.size()),
                .needed_size = 0,
                .decoded_size = 0,
            };

            auto result = esp_audio_simple_dec_process(decoder, &raw, &out);
            if (result == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH && out.needed_size > decoded.size()) {
                decoded.resize(out.needed_size);
                continue;
            }
            if (result != ESP_AUDIO_ERR_OK) {
                ESP_LOGE(TAG, "Radio decode failed: %d", result);
                stop_requested_.store(true);
                break;
            }
            if (raw.consumed > raw.len) {
                ESP_LOGE(TAG, "Radio decoder reported invalid input consumption");
                stop_requested_.store(true);
                break;
            }
            if (out.decoded_size == 0) {
                if (raw.consumed == 0) {
                    // The decoder needs more bytes to complete this frame.
                    // Keep the unconsumed tail and append the next HTTP read.
                    break;
                }
                raw.buffer += raw.consumed;
                raw.len -= raw.consumed;
                raw.consumed = 0;
                continue;
            }

            esp_audio_simple_dec_info_t info = {};
            if (esp_audio_simple_dec_get_info(decoder, &info) != ESP_AUDIO_ERR_OK ||
                info.bits_per_sample != 16 || info.channel == 0) {
                ESP_LOGE(TAG, "Unsupported radio PCM format");
                stop_requested_.store(true);
                break;
            }

            static bool logged_pcm_format = false;
            if (!logged_pcm_format) {
                ESP_LOGI(TAG, "Decoded radio PCM: %u Hz, %u channel(s), %u bit",
                         static_cast<unsigned>(info.sample_rate),
                         static_cast<unsigned>(info.channel),
                         static_cast<unsigned>(info.bits_per_sample));
                logged_pcm_format = true;
            }

            if (resampler_input_rate != static_cast<int>(info.sample_rate)) {
                if (resampler != nullptr) {
                    esp_ae_rate_cvt_close(resampler);
                    resampler = nullptr;
                }
                esp_ae_rate_cvt_cfg_t cfg = RATE_CVT_CFG(info.sample_rate,
                    Board::GetInstance().GetAudioCodec()->output_sample_rate(), ESP_AUDIO_MONO);
                auto cvt_ret = esp_ae_rate_cvt_open(&cfg, &resampler);
                if (resampler == nullptr) {
                    ESP_LOGE(TAG, "Cannot create radio resampler: %d", cvt_ret);
                    stop_requested_.store(true);
                    break;
                }
                resampler_input_rate = info.sample_rate;
            }

            const auto* stereo = reinterpret_cast<const int16_t*>(decoded.data());
            const size_t sample_count = out.decoded_size / sizeof(int16_t) / info.channel;
            std::vector<int16_t> mono(sample_count);
            for (size_t i = 0; i < sample_count; ++i) {
                int32_t sum = 0;
                for (size_t channel = 0; channel < info.channel; ++channel) {
                    sum += stereo[i * info.channel + channel];
                }
                mono[i] = static_cast<int16_t>(sum / info.channel);
            }

            uint32_t max_output = 0;
            esp_ae_rate_cvt_get_max_out_sample_num(resampler, mono.size(), &max_output);
            std::vector<int16_t> resampled(max_output);
            uint32_t actual_output = max_output;
            auto cvt_result = esp_ae_rate_cvt_process(resampler,
                reinterpret_cast<esp_ae_sample_t*>(mono.data()), mono.size(),
                reinterpret_cast<esp_ae_sample_t*>(resampled.data()), &actual_output);
            if (cvt_result != ESP_OK) {
                ESP_LOGE(TAG, "Radio resampling failed: %d", cvt_result);
                stop_requested_.store(true);
                break;
            }
            resampled.resize(actual_output);

            const int output_channels = Board::GetInstance().GetAudioCodec()->output_channels();
            if (output_channels == 2) {
                std::vector<int16_t> stereo_output(resampled.size() * 2);
                for (size_t i = 0; i < resampled.size(); ++i) {
                    stereo_output[i * 2] = resampled[i];
                    stereo_output[i * 2 + 1] = resampled[i];
                }
                resampled = std::move(stereo_output);
            }

            const size_t output_sample_count = resampled.size();
            if (!audio_service_.PushPcmToPlaybackQueue(std::move(resampled), 0,
                    media_position_ms, true)) {
                ESP_LOGE(TAG, "Radio PCM playback queue rejected %u samples",
                         static_cast<unsigned>(output_sample_count));
                stop_requested_.store(true);
                break;
            }
            static bool logged_first_pcm = false;
            if (!logged_first_pcm) {
                ESP_LOGI(TAG, "First radio PCM queued: %u samples, output=%d Hz, channels=%d, volume=%d",
                         static_cast<unsigned>(output_sample_count),
                         Board::GetInstance().GetAudioCodec()->output_sample_rate(),
                         Board::GetInstance().GetAudioCodec()->output_channels(),
                         Board::GetInstance().GetAudioCodec()->output_volume());
                logged_first_pcm = true;
            }
            media_position_ms += static_cast<uint32_t>(sample_count * 1000 / info.sample_rate);

            if (raw.consumed == 0) {
                // Output without input progress must not spin forever.
                break;
            }
            raw.buffer += raw.consumed;
            raw.len -= raw.consumed;
            raw.consumed = 0;
        }

        // Preserve any incomplete MP3 frame; never overwrite bytes the decoder
        // has not consumed when the next network chunk arrives.
        pending_size = raw.len;
        if (pending_size > 0 && raw.buffer != input.data()) {
            memmove(input.data(), raw.buffer, pending_size);
        }
    }

    if (resampler != nullptr) {
        esp_ae_rate_cvt_close(resampler);
    }
    esp_audio_simple_dec_close(decoder);
    http->Close();
    ESP_LOGI(TAG, "Radio stream stopped");
}
