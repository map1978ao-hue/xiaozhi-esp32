#include "oled_display.h"
#include "assets/lang_config.h"
#include "lvgl_font.h"
#include "lvgl_theme.h"
#include "settings.h"

#include <algorithm>
#include <string>
#include <cstring>

#include <esp_err.h>
#include <esp_log.h>
#include <esp_lvgl_port.h>
#include <material_symbols.h>
#include <noto_emoji.h>

#define TAG "OledDisplay"

LV_FONT_DECLARE(BUILTIN_TEXT_FONT);
LV_FONT_DECLARE(BUILTIN_ICON_FONT);
LV_FONT_DECLARE(font_material_symbols_30_1);
LV_FONT_DECLARE(font_noto_emoji_30_1);
LV_FONT_DECLARE(lv_font_montserrat_24);
LV_FONT_DECLARE(lv_font_montserrat_28);
LV_FONT_DECLARE(lv_font_montserrat_36);
LV_FONT_DECLARE(lv_font_montserrat_44);
LV_FONT_DECLARE(lv_font_montserrat_48);

static void SetEmotionScale(void* object, int32_t scale) {
    lv_obj_set_style_transform_scale(static_cast<lv_obj_t*>(object), scale, 0);
}

static void SetMouthHeight(void* object, int32_t height) {
    auto* mouth = static_cast<lv_obj_t*>(object);
    lv_obj_set_height(mouth, height);
    if (height >= 8) {
        // Open rounded mouth during speech.
        lv_obj_set_width(mouth, 12);
        lv_obj_set_style_border_side(mouth, LV_BORDER_SIDE_FULL, 0);
        lv_obj_set_style_bg_opa(mouth, LV_OPA_COVER, 0);
    } else {
        // Closed curved smile between syllables.
        lv_obj_set_width(mouth, 22);
        lv_obj_set_style_border_side(mouth, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_bg_opa(mouth, LV_OPA_TRANSP, 0);
    }
    lv_obj_align(mouth, LV_ALIGN_CENTER, 0, 15);
}

static void SetWaveScale(void* object, int32_t scale) {
    lv_obj_set_style_transform_scale(static_cast<lv_obj_t*>(object), scale, 0);
}

static void SetWaveOpacity(void* object, int32_t opacity) {
    lv_obj_set_style_opa(static_cast<lv_obj_t*>(object), static_cast<lv_opa_t>(opacity), 0);
}

OledDisplay::OledDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                         int width, int height, bool mirror_x, bool mirror_y)
    : panel_io_(panel_io), panel_(panel) {
    width_ = width;
    height_ = height;

    auto text_font = std::make_shared<LvglBuiltInFont>(&BUILTIN_TEXT_FONT);
    auto icon_font = std::make_shared<LvglBuiltInFont>(&BUILTIN_ICON_FONT);
    auto large_icon_font = std::make_shared<LvglBuiltInFont>(&font_material_symbols_30_1);
    auto emoji_font = std::make_shared<LvglBuiltInFont>(&font_noto_emoji_30_1);

    auto dark_theme = new LvglTheme("dark");
    dark_theme->set_text_font(text_font);
    dark_theme->set_icon_font(icon_font);
    dark_theme->set_large_icon_font(large_icon_font);
    dark_theme->set_emoji_font(emoji_font);

    auto& theme_manager = LvglThemeManager::GetInstance();
    theme_manager.RegisterTheme("dark", dark_theme);
    current_theme_ = dark_theme;

    ESP_LOGI(TAG, "Initialize LVGL");
    lvgl_port_cfg_t port_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    port_cfg.task_priority = 1;
    port_cfg.task_stack = 6144;
#if CONFIG_SOC_CPU_CORES_NUM > 1
    port_cfg.task_affinity = 1;
#endif
    lvgl_port_init(&port_cfg);

    ESP_LOGI(TAG, "Adding OLED display");
    const lvgl_port_display_cfg_t display_cfg = {
        .io_handle = panel_io_,
        .panel_handle = panel_,
        .control_handle = nullptr,
        .buffer_size = static_cast<uint32_t>(width_ * height_),
        .double_buffer = false,
        .trans_size = 0,
        .hres = static_cast<uint32_t>(width_),
        .vres = static_cast<uint32_t>(height_),
        .monochrome = true,
        .rotation =
            {
                .swap_xy = false,
                .mirror_x = mirror_x,
                .mirror_y = mirror_y,
            },
        .flags =
            {
                .buff_dma = 1,
                .buff_spiram = 0,
                .sw_rotate = 0,
                .full_refresh = 0,
                .direct_mode = 0,
            },
    };

    display_ = lvgl_port_add_disp(&display_cfg);
    if (display_ == nullptr) {
        ESP_LOGE(TAG, "Failed to add display");
        return;
    }

    // Note: SetupUI() should be called by Application::Initialize(), not in constructor
    // to ensure lvgl objects are created after the display is fully initialized.
}

void OledDisplay::SetupUI() {
    // Prevent duplicate calls - if already called, return early
    if (setup_ui_called_) {
        ESP_LOGW(TAG, "SetupUI() called multiple times, skipping duplicate call");
        return;
    }

    Display::SetupUI();  // Mark SetupUI as called
    if (height_ == 64) {
        SetupUI_128x64();
    } else {
        SetupUI_128x32();
    }
}

OledDisplay::~OledDisplay() {
    if (content_ != nullptr) {
        lv_obj_del(content_);
    }

    bool is_128x64_layout = (top_bar_ != nullptr);
    if (status_bar_ != nullptr && is_128x64_layout) {
        status_label_ = nullptr;
        notification_label_ = nullptr;
        lv_obj_del(status_bar_);
    }
    if (top_bar_ != nullptr) {
        network_label_ = nullptr;
        mute_label_ = nullptr;
        battery_label_ = nullptr;
        lv_obj_del(top_bar_);
    }
    if (side_bar_ != nullptr) {
        if (!is_128x64_layout) {
            status_label_ = nullptr;
            notification_label_ = nullptr;
            network_label_ = nullptr;
            mute_label_ = nullptr;
            battery_label_ = nullptr;
        }
        lv_obj_del(side_bar_);
    }
    if (container_ != nullptr) {
        lv_obj_del(container_);
    }

    if (panel_ != nullptr) {
        esp_lcd_panel_del(panel_);
    }
    if (panel_io_ != nullptr) {
        esp_lcd_panel_io_del(panel_io_);
    }
    lvgl_port_deinit();
}

bool OledDisplay::Lock(int timeout_ms) { return lvgl_port_lock(timeout_ms); }

void OledDisplay::Unlock() { lvgl_port_unlock(); }

void OledDisplay::ShowNotification(const char* notification, int duration_ms) {
    if (notification == nullptr) {
        return;
    }

    const std::string message(notification);
    const std::string wifi_prefix(Lang::Strings::CONNECT_TO);
    wifi_connecting_screen_ = !wifi_prefix.empty() &&
                              message.compare(0, wifi_prefix.size(), wifi_prefix) == 0;
    if (height_ == 64 && wifi_connecting_screen_) {
        // Clear any previous server ticker before the base notification timer
        // can reveal the status label again after the SSID notice expires.
        server_connecting_screen_ = false;
        if (status_label_ != nullptr) {
            lv_label_set_text(status_label_, "");
            lv_obj_add_flag(status_label_, LV_OBJ_FLAG_HIDDEN);
        }
    }
    LvglDisplay::ShowNotification(notification, duration_ms);

    if (height_ == 64 && wifi_connecting_screen_) {
        SetCompactFaceMode(false, false, false);
        if (emotion_label_ != nullptr) {
            lv_obj_add_flag(emotion_label_, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void OledDisplay::SetStatus(const char* status) {
    if (status == nullptr || status_label_ == nullptr) {
        return;
    }

    // Never show the server-connection ticker on the compact OLED.
    // Wi-Fi association and server startup are separate phases; the ticker
    // is confusing during boot and can reappear after notification timeout.
    if (height_ == 64 && std::strcmp(status, Lang::Strings::CONNECTING) == 0) {
        server_connecting_screen_ = false;
        lv_label_set_text(status_label_, "");
        lv_obj_add_flag(status_label_, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    // Device state is reported before SetEmotion(), so the face animation can
    // distinguish listening from speaking without changing application logic.
    speaking_screen_ = (std::strcmp(status, Lang::Strings::SPEAKING) == 0);
    listening_screen_ = (std::strcmp(status, Lang::Strings::LISTENING) == 0);
    if (height_ == 64 && (speaking_screen_ || listening_screen_)) {
        interaction_started_ = true;
    }

    const size_t len = std::strlen(status);
    const bool is_time = len == 5 && status[2] == ':';
    const bool is_date = len == 10 && status[2] == '.' && status[5] == '.';

    // Keep the Wi-Fi connection notice clean: clock/date ticker updates can
    // arrive while Wi-Fi is still joining, but must not replace or overlap it.
    if (height_ == 64 && wifi_connecting_screen_ && (is_time || is_date)) {
        // Keep clock/date ticker hidden until the Wi-Fi join finishes and the
        // server CONNECTING status arrives, even if the temporary notice expires.
        return;
    }

    const char* const setup_messages[] = {
        Lang::Strings::INITIALIZING,
        Lang::Strings::LOADING_PROTOCOL,
        Lang::Strings::WIFI_CONFIG_MODE,
        Lang::Strings::ENTERING_WIFI_CONFIG_MODE,
        Lang::Strings::SCANNING_WIFI,
        Lang::Strings::CHECKING_NEW_VERSION,
        Lang::Strings::UPGRADING,
        Lang::Strings::ACTIVATION,
        Lang::Strings::SERVER_NOT_FOUND,
        Lang::Strings::SERVER_NOT_CONNECTED,
        Lang::Strings::SERVER_TIMEOUT,
        Lang::Strings::SERVER_ERROR,
        Lang::Strings::CONNECTING,
    };
    bool is_setup_message = false;
    for (const char* candidate : setup_messages) {
        if (candidate != nullptr && std::strcmp(status, candidate) == 0) {
            is_setup_message = true;
            break;
        }
    }
    if (!is_time && !is_date && !is_setup_message) {
        return;
    }

    DisplayLockGuard lock(this);
    if (!is_time && !is_date) {
        server_connecting_screen_ =
            std::strcmp(status, Lang::Strings::CONNECTING) == 0;
    }
    if (is_time || is_date) {
        wifi_config_screen_ = false;
        clock_visible_ = true;
        date_visible_ = is_date;
        if (!server_connecting_screen_) {
            lv_obj_add_flag(status_label_, LV_OBJ_FLAG_HIDDEN);
        }
        if (notification_label_ != nullptr) {
            lv_obj_add_flag(notification_label_, LV_OBJ_FLAG_HIDDEN);
        }

        if (is_time) {
            lv_label_set_text(clock_label_, status);
            lv_obj_add_flag(date_label_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_text_font(clock_label_, &lv_font_montserrat_48, 0);
            lv_obj_align(clock_label_, LV_ALIGN_CENTER, 0, 14);
            lv_obj_remove_flag(clock_label_, LV_OBJ_FLAG_HIDDEN);
        } else {
            // Keep separators close to the digits. The previous two-space padding
            // made the circular ticker unnecessarily long and created a large loop gap.
            std::string spaced_date;
            spaced_date.reserve(std::strlen(status) + 4);
            for (const char* p = status; *p; ++p) {
                if (*p == '.') {
                    spaced_date += " . ";
                } else {
                    spaced_date += *p;
                }
            }
            // Keep a wider blank interval between circular repetitions of the date (build validation).
            spaced_date += "        ";
            lv_label_set_text(date_label_, spaced_date.c_str());
            lv_obj_add_flag(clock_label_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_text_font(date_label_, &lv_font_montserrat_44, 0);
            lv_label_set_long_mode(date_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
            // Slow, readable ticker; LVGL animates only this label.
            lv_obj_set_style_anim_duration(date_label_,
                                           lv_anim_speed_clamped(18, 300, 60000),
                                           LV_PART_MAIN);
            lv_obj_align(date_label_, LV_ALIGN_CENTER, 0, 16);
            lv_obj_remove_flag(date_label_, LV_OBJ_FLAG_HIDDEN);
        }
    } else {
        clock_visible_ = false;
        date_visible_ = false;
        wifi_config_screen_ = (std::strcmp(status, Lang::Strings::WIFI_CONFIG_MODE) == 0);
        wifi_connecting_screen_ = false;
        lv_obj_add_flag(clock_label_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(date_label_, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(status_label_, status);
        lv_obj_set_style_text_font(status_label_,
                                   static_cast<LvglTheme*>(current_theme_)->text_font()->font(), 0);
        if (server_connecting_screen_) {
            // Put connection status in a dedicated strip below the Wi-Fi icon.
            // The clock/date labels are shifted down so the two areas do not overlap.
            lv_obj_set_size(status_label_, LV_HOR_RES, 14);
            lv_obj_set_pos(status_label_, 0, 11);
            lv_obj_set_style_text_font(status_label_,
                                       static_cast<LvglTheme*>(current_theme_)->text_font()->font(), 0);
            lv_obj_set_style_text_align(status_label_, LV_TEXT_ALIGN_CENTER, 0);
        } else {
            lv_obj_set_width(status_label_, LV_HOR_RES);
            lv_obj_align(status_label_, LV_ALIGN_TOP_MID, 0, 15);
            lv_obj_set_style_text_align(status_label_, LV_TEXT_ALIGN_CENTER, 0);
        }
        if (notification_label_ != nullptr && wifi_config_screen_) {
            lv_obj_set_pos(notification_label_, 0, 32);
            lv_obj_set_size(notification_label_, LV_HOR_RES, 32);
        }
    }
    lv_obj_remove_flag(status_label_, LV_OBJ_FLAG_HIDDEN);
    if ((is_time || is_date) && !server_connecting_screen_) {
        lv_obj_add_flag(status_label_, LV_OBJ_FLAG_HIDDEN);
    }
}
void OledDisplay::SetChatMessage(const char* role, const char* content) {
    if (height_ == 64) {
        // The only chat text retained on the compact OLED is the Wi-Fi portal
        // address shown during first-time provisioning. Normal dialogue stays hidden.
        if (role == nullptr || std::strcmp(role, "system") != 0 ||
            notification_label_ == nullptr || content == nullptr) {
            return;
        }
        const std::string message = content;
        const bool has_portal_address =
            message.find("http://") != std::string::npos ||
            message.find("https://") != std::string::npos ||
            message.find("192.168.") != std::string::npos ||
            message.find(".local") != std::string::npos;
        if (!has_portal_address && !message.empty()) {
            return;
        }
        DisplayLockGuard lock(this);
        if (message.empty()) {
            lv_label_set_text(notification_label_, "");
            lv_obj_add_flag(notification_label_, LV_OBJ_FLAG_HIDDEN);
            wifi_config_screen_ = false;
            return;
        }
        std::string display_message = message;
        std::replace(display_message.begin(), display_message.end(), '\n', ' ');
        lv_label_set_text(notification_label_, display_message.c_str());
        lv_label_set_long_mode(notification_label_, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(notification_label_, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(notification_label_,
                                   static_cast<LvglTheme*>(current_theme_)->text_font()->font(), 0);
        lv_obj_set_pos(notification_label_, 0, 32);
        lv_obj_set_size(notification_label_, LV_HOR_RES, 32);
        lv_obj_remove_flag(notification_label_, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    DisplayLockGuard lock(this);
    if (chat_message_label_ == nullptr) {
        return;
    }

    // Replace all newlines with spaces
    std::string content_str = content;
    std::replace(content_str.begin(), content_str.end(), '\n', ' ');

    lv_anim_delete(chat_message_label_, nullptr);
    if (content_right_ == nullptr) {
        lv_label_set_text(chat_message_label_, content_str.c_str());
    } else {
        if (content == nullptr || content[0] == '\0') {
            lv_obj_add_flag(content_right_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_label_set_text(chat_message_label_, content_str.c_str());
            lv_obj_remove_flag(content_right_, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void OledDisplay::RemoveChatMessage(const char* role, const char* content) {
    DisplayLockGuard lock(this);
    if (chat_message_label_ == nullptr || content == nullptr) {
        return;
    }
    // OLED has one text slot and does not distinguish message roles.
    std::string content_str = content;
    std::replace(content_str.begin(), content_str.end(), '\n', ' ');
    if (content_str != lv_label_get_text(chat_message_label_)) {
        return;
    }
    lv_anim_delete(chat_message_label_, nullptr);
    lv_label_set_text(chat_message_label_, "");
    if (content_right_ != nullptr) {
        lv_obj_add_flag(content_right_, LV_OBJ_FLAG_HIDDEN);
    }
}

void OledDisplay::SetupUI_128x64() {
    DisplayLockGuard lock(this);

    auto lvgl_theme = static_cast<LvglTheme*>(current_theme_);
    auto text_font = lvgl_theme->text_font()->font();
    auto icon_font = lvgl_theme->icon_font()->font();
    auto large_icon_font = lvgl_theme->large_icon_font()->font();

    auto screen = lv_screen_active();
    lv_obj_set_style_text_font(screen, text_font, 0);
    lv_obj_set_style_text_color(screen, lv_color_black(), 0);

    /* Container */
    container_ = lv_obj_create(screen);
    lv_obj_set_size(container_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_flex_flow(container_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(container_, 0, 0);
    lv_obj_set_style_border_width(container_, 0, 0);
    lv_obj_set_style_pad_row(container_, 0, 0);

    /* Layer 1: Top bar - for status icons */
    top_bar_ = lv_obj_create(container_);
    lv_obj_set_size(top_bar_, LV_HOR_RES, 16);
    lv_obj_set_style_radius(top_bar_, 0, 0);
    lv_obj_set_style_bg_opa(top_bar_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(top_bar_, 0, 0);
    lv_obj_set_style_pad_all(top_bar_, 0, 0);
    lv_obj_set_flex_flow(top_bar_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top_bar_, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollbar_mode(top_bar_, LV_SCROLLBAR_MODE_OFF);

    network_label_ = lv_label_create(top_bar_);
    lv_label_set_text(network_label_, "");
    lv_obj_set_style_text_font(network_label_, icon_font, 0);

    lv_obj_t* right_icons = lv_obj_create(top_bar_);
    lv_obj_set_size(right_icons, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(right_icons, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(right_icons, 0, 0);
    lv_obj_set_style_pad_all(right_icons, 0, 0);
    lv_obj_set_flex_flow(right_icons, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(right_icons, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    // No mute/status text on the compact 128x64 screen.

    battery_label_ = lv_label_create(right_icons);
    lv_label_set_text(battery_label_, "");
    lv_obj_set_style_text_font(battery_label_, icon_font, 0);
    lv_obj_add_flag(battery_label_, LV_OBJ_FLAG_HIDDEN);

    /* Layer 2: Status bar - for center text labels */
    status_bar_ = lv_obj_create(screen);
    lv_obj_set_size(status_bar_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_radius(status_bar_, 0, 0);
    lv_obj_set_style_bg_opa(status_bar_, LV_OPA_TRANSP, 0);  // Transparent background
    lv_obj_set_style_border_width(status_bar_, 0, 0);
    lv_obj_set_style_pad_all(status_bar_, 0, 0);
    lv_obj_set_scrollbar_mode(status_bar_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_layout(status_bar_, LV_LAYOUT_NONE, 0);  // Use absolute positioning
    lv_obj_align(status_bar_, LV_ALIGN_TOP_MID, 0, 0);        // Full-screen clock overlay

    notification_label_ = lv_label_create(status_bar_);
    lv_obj_set_width(notification_label_, LV_HOR_RES);
    lv_obj_set_style_text_align(notification_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(notification_label_, "");
    lv_obj_align(notification_label_, LV_ALIGN_CENTER, 0, 0);
    lv_obj_add_flag(notification_label_, LV_OBJ_FLAG_HIDDEN);

    // Separate clock and date labels let each use its own size and position.
    clock_label_ = lv_label_create(status_bar_);
    lv_obj_set_size(clock_label_, LV_HOR_RES, LV_SIZE_CONTENT);
    lv_obj_set_style_text_align(clock_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(clock_label_, "00:00");
    lv_obj_add_flag(clock_label_, LV_OBJ_FLAG_HIDDEN);

    date_label_ = lv_label_create(status_bar_);
    lv_obj_set_size(date_label_, LV_HOR_RES, LV_SIZE_CONTENT);
    lv_obj_set_style_text_align(date_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(date_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_label_set_text(date_label_, "00.00.0000");
    lv_obj_add_flag(date_label_, LV_OBJ_FLAG_HIDDEN);

    status_label_ = lv_label_create(status_bar_);
    lv_obj_set_width(status_label_, LV_HOR_RES);
    lv_label_set_long_mode(status_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(status_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(status_label_, Lang::Strings::INITIALIZING);
    lv_obj_align(status_label_, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_text_font(status_label_, &lv_font_montserrat_28, 0);
    lv_obj_add_flag(status_label_, LV_OBJ_FLAG_HIDDEN);

    /* Content */
    content_ = lv_obj_create(container_);
    lv_obj_set_scrollbar_mode(content_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_style_radius(content_, 0, 0);
    lv_obj_set_style_pad_all(content_, 0, 0);
    lv_obj_set_width(content_, LV_HOR_RES);
    lv_obj_set_flex_grow(content_, 1);
    lv_obj_set_flex_flow(content_, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_flex_main_place(content_, LV_FLEX_ALIGN_CENTER, 0);

    content_left_ = lv_obj_create(content_);
    lv_obj_set_size(content_left_, LV_HOR_RES, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(content_left_, 0, 0);
    lv_obj_set_style_border_width(content_left_, 0, 0);

    // Keep the mute glyph as a separate label. The normal compact-screen face
    // is drawn from lightweight LVGL primitives so its mouth can animate alone.
    emotion_label_ = lv_label_create(status_bar_);
    lv_obj_set_style_text_font(emotion_label_, large_icon_font, 0);
    lv_label_set_text(emotion_label_, MATERIAL_SYMBOLS_VOLUME_OFF);
    lv_obj_center(emotion_label_);
    lv_obj_add_flag(emotion_label_, LV_OBJ_FLAG_HIDDEN);

    face_container_ = lv_obj_create(status_bar_);
    lv_obj_set_size(face_container_, 60, 60);
    lv_obj_center(face_container_);
    lv_obj_set_style_bg_opa(face_container_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(face_container_, 0, 0);
    lv_obj_set_style_pad_all(face_container_, 0, 0);
    lv_obj_add_flag(face_container_, LV_OBJ_FLAG_HIDDEN);

    face_outline_ = lv_obj_create(face_container_);
    lv_obj_set_size(face_outline_, 56, 56);
    lv_obj_center(face_outline_);
    lv_obj_set_style_radius(face_outline_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(face_outline_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_color(face_outline_, lv_color_black(), 0);
    lv_obj_set_style_border_width(face_outline_, 2, 0);
    lv_obj_set_style_pad_all(face_outline_, 0, 0);

    face_left_eye_ = lv_obj_create(face_outline_);
    face_right_eye_ = lv_obj_create(face_outline_);
    for (auto* eye : {face_left_eye_, face_right_eye_}) {
        lv_obj_set_size(eye, 6, 6);
        lv_obj_set_style_radius(eye, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(eye, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(eye, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(eye, 0, 0);
    }
    lv_obj_set_pos(face_left_eye_, 13, 16);
    lv_obj_set_pos(face_right_eye_, 35, 16);

    face_mouth_ = lv_obj_create(face_outline_);
    lv_obj_set_size(face_mouth_, 22, 7);
    lv_obj_set_style_radius(face_mouth_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(face_mouth_, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(face_mouth_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_color(face_mouth_, lv_color_black(), 0);
    lv_obj_set_style_border_width(face_mouth_, 2, 0);
    lv_obj_set_style_border_side(face_mouth_, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_align(face_mouth_, LV_ALIGN_CENTER, 0, 15);

    // Six bracket labels form sound waves around the face: small at the edges,
    // progressively larger toward the smile. The animation ripples inward.
    const lv_font_t* bracket_fonts[] = {
        &lv_font_montserrat_24, &lv_font_montserrat_24,
        &lv_font_montserrat_28, &lv_font_montserrat_28,
        &lv_font_montserrat_36, &lv_font_montserrat_36,
    };
    const char* bracket_text[] = {")", "(", ")", "(", ")", "("};
    const lv_coord_t bracket_x[] = {2, 110, 14, 98, 26, 86};
    for (int i = 0; i < 6; ++i) {
        listening_waves_[i] = lv_label_create(status_bar_);
        lv_label_set_text(listening_waves_[i], bracket_text[i]);
        lv_obj_set_size(listening_waves_[i], 16, 40);
        lv_obj_set_style_text_font(listening_waves_[i], bracket_fonts[i], 0);
        lv_obj_set_style_text_color(listening_waves_[i], lv_color_black(), 0);
        lv_obj_set_style_text_align(listening_waves_[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_bg_opa(listening_waves_[i], LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(listening_waves_[i], 0, 0);
        lv_obj_set_style_transform_pivot_x(listening_waves_[i], 8, 0);
        lv_obj_set_style_transform_pivot_y(listening_waves_[i], 20, 0);
        lv_obj_set_pos(listening_waves_[i], bracket_x[i], 12);
        lv_obj_set_style_transform_scale(listening_waves_[i], 256, 0);
        lv_obj_set_style_opa(listening_waves_[i], LV_OPA_COVER, 0);
        lv_obj_add_flag(listening_waves_[i], LV_OBJ_FLAG_HIDDEN);
    }

    // Chat/subtitle labels and their scrolling animation are deliberately
    // not created on the compact 128x64 display. The Wi-Fi portal uses the
    // separate notification_label_ above.

    low_battery_popup_ = lv_obj_create(screen);
    lv_obj_set_scrollbar_mode(low_battery_popup_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_size(low_battery_popup_, LV_HOR_RES * 0.9, text_font->line_height * 2);
    lv_obj_align(low_battery_popup_, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(low_battery_popup_, lv_color_black(), 0);
    lv_obj_set_style_radius(low_battery_popup_, 10, 0);
    low_battery_label_ = lv_label_create(low_battery_popup_);
    lv_label_set_text(low_battery_label_, Lang::Strings::BATTERY_NEED_CHARGE);
    lv_obj_set_style_text_color(low_battery_label_, lv_color_white(), 0);
    lv_obj_center(low_battery_label_);
    lv_obj_add_flag(low_battery_popup_, LV_OBJ_FLAG_HIDDEN);
}

void OledDisplay::SetupUI_128x32() {
    DisplayLockGuard lock(this);

    auto lvgl_theme = static_cast<LvglTheme*>(current_theme_);
    auto text_font = lvgl_theme->text_font()->font();
    auto icon_font = lvgl_theme->icon_font()->font();
    auto large_icon_font = lvgl_theme->large_icon_font()->font();

    auto screen = lv_screen_active();
    lv_obj_set_style_text_font(screen, text_font, 0);

    /* Container */
    container_ = lv_obj_create(screen);
    lv_obj_set_size(container_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_flex_flow(container_, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_all(container_, 0, 0);
    lv_obj_set_style_border_width(container_, 0, 0);
    lv_obj_set_style_pad_column(container_, 0, 0);

    /* Emotion label on the left side */
    content_ = lv_obj_create(container_);
    lv_obj_set_size(content_, 32, 32);
    lv_obj_set_style_pad_all(content_, 0, 0);
    lv_obj_set_style_border_width(content_, 0, 0);
    lv_obj_set_style_radius(content_, 0, 0);

    emotion_label_ = lv_label_create(content_);
    lv_obj_set_style_text_font(emotion_label_, large_icon_font, 0);
    lv_label_set_text(emotion_label_, MATERIAL_SYMBOLS_ROBOT_2);
    lv_obj_center(emotion_label_);

    /* Right side */
    side_bar_ = lv_obj_create(container_);
    lv_obj_set_size(side_bar_, width_ - 32, 32);
    lv_obj_set_flex_flow(side_bar_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(side_bar_, 0, 0);
    lv_obj_set_style_border_width(side_bar_, 0, 0);
    lv_obj_set_style_radius(side_bar_, 0, 0);
    lv_obj_set_style_pad_row(side_bar_, 0, 0);

    /* Status bar */
    status_bar_ = lv_obj_create(side_bar_);
    lv_obj_set_size(status_bar_, width_ - 32, 16);
    lv_obj_set_style_radius(status_bar_, 0, 0);
    lv_obj_set_flex_flow(status_bar_, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_all(status_bar_, 0, 0);
    lv_obj_set_style_border_width(status_bar_, 0, 0);
    lv_obj_set_style_pad_column(status_bar_, 0, 0);

    status_label_ = lv_label_create(status_bar_);
    lv_obj_set_flex_grow(status_label_, 1);
    lv_obj_set_style_pad_left(status_label_, 2, 0);
    lv_label_set_text(status_label_, Lang::Strings::INITIALIZING);

    notification_label_ = lv_label_create(status_bar_);
    lv_obj_set_flex_grow(notification_label_, 1);
    lv_obj_set_style_pad_left(notification_label_, 2, 0);
    lv_label_set_text(notification_label_, "");
    lv_obj_add_flag(notification_label_, LV_OBJ_FLAG_HIDDEN);

    mute_label_ = lv_label_create(status_bar_);
    lv_label_set_text(mute_label_, "");
    lv_obj_set_style_text_font(mute_label_, icon_font, 0);

    network_label_ = lv_label_create(status_bar_);
    lv_label_set_text(network_label_, "");
    lv_obj_set_style_text_font(network_label_, icon_font, 0);

    battery_label_ = lv_label_create(status_bar_);
    lv_label_set_text(battery_label_, "");
    lv_obj_set_style_text_font(battery_label_, icon_font, 0);

    chat_message_label_ = lv_label_create(side_bar_);
    lv_obj_set_size(chat_message_label_, width_ - 32, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_left(chat_message_label_, 2, 0);
    lv_label_set_long_mode(chat_message_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_label_set_text(chat_message_label_, "");

    // Start scrolling subtitle after a delay
    static lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_delay(&a, 1000);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_obj_set_style_anim(chat_message_label_, &a, LV_PART_MAIN);
    lv_obj_set_style_anim_duration(chat_message_label_, lv_anim_speed_clamped(60, 300, 60000),
                                   LV_PART_MAIN);
}

bool OledDisplay::SetEmotion(const char* emotion) {
    auto lvgl_theme = static_cast<LvglTheme*>(current_theme_);
    const char* utf8 = noto_emoji_get_utf8(emotion);
    const lv_font_t* emotion_font = lvgl_theme->emoji_font()->font();
    if (utf8 == nullptr) {
        utf8 = material_symbols_get_utf8(emotion);
        emotion_font = lvgl_theme->large_icon_font()->font();
    }

    DisplayLockGuard lock(this);
    if (emotion_label_ == nullptr) {
        return false;
    }

    // Keep the OLED face completely off during power-up and Wi-Fi boot.
    // It becomes available only after the first real listening/speaking state.
    if (height_ == 64 && !interaction_started_ && !muted_) {
        SetCompactFaceMode(false, false, false);
        lv_anim_delete(emotion_label_, SetEmotionScale);
        lv_obj_set_style_transform_scale(emotion_label_, 256, 0);
        lv_obj_add_flag(emotion_label_, LV_OBJ_FLAG_HIDDEN);
        return true;
    }

    if (height_ == 64 && muted_) {
        SetCompactFaceMode(false, false, false);
        lv_anim_delete(emotion_label_, SetEmotionScale);
        lv_obj_set_style_transform_scale(emotion_label_, 256, 0);
        lv_obj_set_style_text_font(emotion_label_, lvgl_theme->large_icon_font()->font(), 0);
        lv_label_set_text(emotion_label_, MATERIAL_SYMBOLS_VOLUME_OFF);
        lv_obj_add_flag(clock_label_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(date_label_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(status_label_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(emotion_label_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_center(emotion_label_);
        return true;
    }

    // Keep the face off the Wi-Fi SSID notification and server-connection
    // status screen; these screens are text-first and must remain uncluttered.
    if (height_ == 64 && (wifi_connecting_screen_ || server_connecting_screen_)) {
        SetCompactFaceMode(false, false, false);
        lv_anim_delete(emotion_label_, SetEmotionScale);
        lv_obj_set_style_transform_scale(emotion_label_, 256, 0);
        lv_obj_add_flag(emotion_label_, LV_OBJ_FLAG_HIDDEN);
        return true;
    }

    // During Wi-Fi provisioning the setup text and portal address have priority.
    if (height_ == 64 && wifi_config_screen_) {
        SetCompactFaceMode(false, false, false);
        lv_anim_delete(emotion_label_, SetEmotionScale);
        lv_obj_set_style_transform_scale(emotion_label_, 256, 0);
        lv_obj_add_flag(emotion_label_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(status_label_, LV_OBJ_FLAG_HIDDEN);
        return true;
    }

    if (utf8 != nullptr) {
        lv_obj_set_style_text_font(emotion_label_, emotion_font, 0);
        if (height_ == 64 && std::strcmp(emotion, "neutral") == 0 &&
            !listening_screen_ && !speaking_screen_) {
            SetCompactFaceMode(false, false, false);
            lv_anim_delete(emotion_label_, SetEmotionScale);
            lv_obj_set_style_transform_scale(emotion_label_, 256, 0);
            lv_obj_add_flag(emotion_label_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(status_label_, LV_OBJ_FLAG_HIDDEN);
            if (clock_visible_) {
                if (date_visible_) {
                    lv_obj_remove_flag(date_label_, LV_OBJ_FLAG_HIDDEN);
                } else {
                    lv_obj_remove_flag(clock_label_, LV_OBJ_FLAG_HIDDEN);
                }
            }
        } else {
            if (height_ == 64) {
                lv_obj_add_flag(clock_label_, LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_flag(date_label_, LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_flag(status_label_, LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_flag(emotion_label_, LV_OBJ_FLAG_HIDDEN);
                SetCompactFaceMode(true, listening_screen_, speaking_screen_);
            } else {
                lv_label_set_text(emotion_label_, utf8);
            }
        }
        return true;
    }

    lv_anim_delete(emotion_label_, SetEmotionScale);
    lv_obj_set_style_transform_scale(emotion_label_, 256, 0);
    lv_obj_set_style_text_font(emotion_label_, lvgl_theme->emoji_font()->font(), 0);
    lv_label_set_text(emotion_label_, NOTO_EMOJI_NEUTRAL);
    return false;
}
void OledDisplay::SetCompactFaceMode(bool visible, bool listening, bool speaking) {
    if (face_container_ == nullptr || face_mouth_ == nullptr) {
        return;
    }

    lv_anim_delete(face_mouth_, SetMouthHeight);
    for (auto* wave : listening_waves_) {
        if (wave != nullptr) {
            lv_anim_delete(wave, SetWaveScale);
            lv_anim_delete(wave, SetWaveOpacity);
            lv_obj_set_style_transform_scale(wave, 256, 0);
            lv_obj_set_style_opa(wave, LV_OPA_COVER, 0);
            lv_obj_add_flag(wave, LV_OBJ_FLAG_HIDDEN);
        }
    }

    if (!visible) {
        lv_obj_add_flag(face_container_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_height(face_mouth_, 7);
        lv_obj_set_width(face_mouth_, 22);
        lv_obj_set_style_border_side(face_mouth_, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_bg_opa(face_mouth_, LV_OPA_TRANSP, 0);
        lv_obj_align(face_mouth_, LV_ALIGN_CENTER, 0, 15);
        return;
    }

    lv_obj_remove_flag(face_container_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_height(face_mouth_, 7);
    lv_obj_set_width(face_mouth_, 22);
    lv_obj_set_style_border_side(face_mouth_, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_bg_opa(face_mouth_, LV_OPA_TRANSP, 0);
    lv_obj_align(face_mouth_, LV_ALIGN_CENTER, 0, 15);

    if (speaking) {
        lv_anim_t mouth_anim;
        lv_anim_init(&mouth_anim);
        lv_anim_set_var(&mouth_anim, face_mouth_);
        lv_anim_set_exec_cb(&mouth_anim, SetMouthHeight);
        lv_anim_set_values(&mouth_anim, 3, 11);
        lv_anim_set_time(&mouth_anim, 280);
        lv_anim_set_playback_time(&mouth_anim, 280);
        lv_anim_set_repeat_count(&mouth_anim, LV_ANIM_REPEAT_INFINITE);
        lv_anim_set_path_cb(&mouth_anim, lv_anim_path_ease_in_out);
        lv_anim_start(&mouth_anim);
    } else if (listening) {
        // A clearly visible, relaxed smile while the device is listening.
        // Speaking mouth animation above remains unchanged.
        lv_obj_set_width(face_mouth_, 26);
        lv_obj_set_height(face_mouth_, 8);
        lv_obj_set_style_border_side(face_mouth_, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_bg_opa(face_mouth_, LV_OPA_TRANSP, 0);
        lv_obj_align(face_mouth_, LV_ALIGN_CENTER, 0, 14);

        for (int i = 0; i < 6; ++i) {
            auto* wave = listening_waves_[i];
            if (wave == nullptr) {
                continue;
            }
            lv_obj_remove_flag(wave, LV_OBJ_FLAG_HIDDEN);

            // Left and right brackets pulse together, in three steps from
            // the outer edge toward the face, then repeat.
            const uint32_t inward_delay = static_cast<uint32_t>((i / 2) * 180);
            lv_anim_t scale_anim;
            lv_anim_init(&scale_anim);
            lv_anim_set_var(&scale_anim, wave);
            lv_anim_set_exec_cb(&scale_anim, SetWaveScale);
            lv_anim_set_values(&scale_anim, 220, 330);
            lv_anim_set_time(&scale_anim, 520);
            lv_anim_set_playback_time(&scale_anim, 520);
            lv_anim_set_delay(&scale_anim, inward_delay);
            lv_anim_set_repeat_count(&scale_anim, LV_ANIM_REPEAT_INFINITE);
            lv_anim_set_path_cb(&scale_anim, lv_anim_path_ease_in_out);
            lv_anim_start(&scale_anim);

            lv_anim_t opacity_anim;
            lv_anim_init(&opacity_anim);
            lv_anim_set_var(&opacity_anim, wave);
            lv_anim_set_exec_cb(&opacity_anim, SetWaveOpacity);
            lv_anim_set_values(&opacity_anim, LV_OPA_COVER, 70);
            lv_anim_set_time(&opacity_anim, 520);
            lv_anim_set_playback_time(&opacity_anim, 520);
            lv_anim_set_delay(&opacity_anim, inward_delay);
            lv_anim_set_repeat_count(&opacity_anim, LV_ANIM_REPEAT_INFINITE);
            lv_anim_set_path_cb(&opacity_anim, lv_anim_path_ease_in_out);
            lv_anim_start(&opacity_anim);
        }
    }
}

void OledDisplay::OnMuteStateChanged(bool muted) {
    if (height_ != 64) {
        return;
    }
    // Reuse the existing centered mute glyph. When unmuted, restore the active
    // listening/speaking animation instead of accidentally leaving the face hidden.
    if (muted) {
        SetEmotion("neutral");
    } else if (speaking_screen_ || listening_screen_) {
        SetEmotion("happy");
    } else {
        SetEmotion("neutral");
    }
}

void OledDisplay::SetTheme(Theme* theme) {
    DisplayLockGuard lock(this);

    auto lvgl_theme = static_cast<LvglTheme*>(theme);
    auto text_font = lvgl_theme->text_font()->font();

    auto screen = lv_screen_active();
    lv_obj_set_style_text_font(screen, text_font, 0);
}

void OledDisplay::SetPowerSaveMode(bool on) {
    if (panel_) {
        // NVS key names are limited to 15 characters (NVS_KEY_NAME_MAX_SIZE
        // includes the null terminator), so keep the key on a constant that
        // refuses to compile if it ever outgrows the limit.
        static constexpr char kPowerSaveDisplayOffKey[] = "ps_display_off";
        static_assert(sizeof(kPowerSaveDisplayOffKey) <= NVS_KEY_NAME_MAX_SIZE,
                      "NVS key name must fit in 15 characters");
        Settings settings("wifi", false);
        if (settings.GetBool(kPowerSaveDisplayOffKey, false)) {
            esp_lcd_panel_disp_on_off(panel_, !on);
        }
    }
    LvglDisplay::SetPowerSaveMode(on);
}
// Build validation trigger for OLED clock/date spacing.
