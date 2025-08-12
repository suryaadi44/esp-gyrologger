#include "display.hpp"
#include "menu.hpp"

extern "C" {
#include "u8g2.h"
#include "u8x8.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "rom/ets_sys.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "iot_button.h"
#include "button_gpio.h"
#include <driver/gpio.h>
}

#include "bus/aux_i2c.hpp"
#include "filters/gyro_ring.hpp"
#include "global_context.hpp"
#include "storage/storage_fat.hpp"
#include "wifi/wifi.hpp"

#include <string>

#include "icons.hpp"

// U8G2 callback functions
static uint8_t u8x8_gpio_and_delay_esplog(u8x8_t* u8x8, uint8_t msg, uint8_t arg_int, void* arg_ptr) {
    switch (msg) {
    case U8X8_MSG_DELAY_NANO:
        ets_delay_us(arg_int / 1000);
        break;
    case U8X8_MSG_DELAY_100NANO:
        ets_delay_us(arg_int / 10);
        break;
    case U8X8_MSG_DELAY_10MICRO:
        ets_delay_us(arg_int * 10);
        break;
    case U8X8_MSG_DELAY_MILLI:
        vTaskDelay(arg_int / portTICK_PERIOD_MS);
        break;
    default:
        u8x8_SetGPIOResult(u8x8, 1);
        break;
    }
    return 1;
}

static uint8_t u8x8_byte_esplog(u8x8_t* u8x8, uint8_t msg, uint8_t arg_int, void* arg_ptr) {
    static aux_i2c_msg_t buf;
    uint8_t* data;

    switch (msg) {
    case U8X8_MSG_BYTE_SEND:
        data = (uint8_t*)arg_ptr;
        while (arg_int > 0) {
            if (buf.len >= 32) break;
            buf.buf[buf.len++] = *data;
            data++;
            arg_int--;
        }
        break;
    case U8X8_MSG_BYTE_INIT:
        break;
    case U8X8_MSG_BYTE_SET_DC:
        break;
    case U8X8_MSG_BYTE_START_TRANSFER:
        buf.len = 0;
        buf.buf[buf.len++] = u8x8_GetI2CAddress(u8x8);
        break;
    case U8X8_MSG_BYTE_END_TRANSFER:
        if (buf.len) {
            aux_i2c_send_blocking(&buf);
            buf.len = 0;
        }
        break;
    default:
        return 0;
    }
    return 1;
}

// Global display variables
static bool display_on = false;
static u8g2_t u8g2;
static SemaphoreHandle_t display_mtx;

// Loading screen state
static bool loading_screen_active = false;
static int loading_progress = 0;
static char loading_text[32] = "Initializing...";
static SemaphoreHandle_t loading_mtx;

// Button event callbacks - consolidated all button handling here
static void button_main_short_cb(void* arg, void* usr_data) {
    // Short press: only toggle logging when NOT in menu
    if (g_menu_system && g_menu_system->is_in_menu()) {
        // In menu: handle select
        g_menu_system->handle_select();
    } else {
        // Not in menu: toggle logging
        gctx.logger_control.active = !gctx.logger_control.active;

        if (gctx.settings_manager->Get("wifi_stop_act") > 0.5 && gctx.settings_manager->Get("wifi_enable") > 0.5) {
            if (gctx.logger_control.active) {
                wifi_stop();
            } else {
                wifi_start();
            }
        }
    }
}

static void button_main_long_cb(void* arg, void* usr_data) {
    // Long press: enter/exit menu
    if (g_menu_system) {
        if (g_menu_system->is_in_menu()) {
            // In menu: go back/exit
            g_menu_system->handle_back();
        } else {
            // Not in menu: enter menu
            g_menu_system->set_menu_mode(true);
        }
    }
}

static void button_up_cb(void* arg, void* usr_data) {
    if (g_menu_system && g_menu_system->is_in_menu()) {
        g_menu_system->handle_up();
    }
}

static void button_down_cb(void* arg, void* usr_data) {
    if (g_menu_system && g_menu_system->is_in_menu()) {
        g_menu_system->handle_down();
    }
}

// Display helper functions
static void check_log_start() {
    static bool prev_busy = false;
    if (prev_busy != gctx.logger_control.busy) {
        u8g2_SendF(&u8g2, "c", 0xa7);
        vTaskDelay(200 / portTICK_PERIOD_MS);
        u8g2_SendF(&u8g2, "c", 0xa6);
        prev_busy = gctx.logger_control.busy;
    }
}

// Loading screen functions
void display_set_loading_progress(int progress, const char* text) {
    if (!loading_mtx) return;

    ESP_LOGI("LoadingScreen", "Setting progress: %d%% - %s", progress, text ? text : "null");

    if (xSemaphoreTake(loading_mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        loading_progress = std::min(100, std::max(0, progress));
        if (text) {
            strncpy(loading_text, text, sizeof(loading_text) - 1);
            loading_text[sizeof(loading_text) - 1] = '\0';
        }
        xSemaphoreGive(loading_mtx);
    }
}

void display_show_loading_screen() {
    if (!loading_mtx) return;

    ESP_LOGI("LoadingScreen", "Showing loading screen");

    if (xSemaphoreTake(loading_mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        loading_screen_active = true;
        loading_progress = 0;
        strcpy(loading_text, "Initializing...");
        xSemaphoreGive(loading_mtx);
    }
}

void display_hide_loading_screen() {
    if (!loading_mtx || !display_on) return;

    if (xSemaphoreTake(loading_mtx, pdMS_TO_TICKS(100)) == pdTRUE) {
        loading_screen_active = false;
        xSemaphoreGive(loading_mtx);
    }
}

static void draw_loading_screen(bool is_large_display = false) {
    if (!loading_screen_active) return;

    xSemaphoreTake(loading_mtx, portMAX_DELAY);
    int progress = loading_progress;
    char text[32];
    strncpy(text, loading_text, sizeof(text));
    text[sizeof(text) - 1] = '\0';
    xSemaphoreGive(loading_mtx);

    ESP_LOGI("LoadingScreen", "Drawing: %d%% - %s", progress, text);

    xSemaphoreTake(display_mtx, portMAX_DELAY);
    u8g2_ClearBuffer(&u8g2);

    if (is_large_display) {
        // 128x64 display
        // Show logo at top
        u8g2_DrawXBM(&u8g2, 32, 4, 64, 26, logo_64_26);

        // Loading text (smaller font, moved down a bit)
        u8g2_SetFont(&u8g2, u8g2_font_5x7_tf);  // Smaller font
        u8g2_SetFontRefHeightText(&u8g2);
        u8g2_SetFontPosTop(&u8g2);
        int text_width = u8g2_GetStrWidth(&u8g2, text);
        u8g2_DrawStr(&u8g2, (128 - text_width) / 2, 35, text);  // Moved down from 32 to 35

        // Progress bar (centered better)
        int bar_width = 80;
        int bar_height = 8;
        int bar_x = 10;
        int bar_y = 48;  // Moved down from 45 to 48

        // Progress bar border
        u8g2_DrawFrame(&u8g2, bar_x - 1, bar_y - 1, bar_width + 2, bar_height + 2);

        // Progress bar fill
        int fill_width = (progress * bar_width) / 100;
        if (fill_width > 0) {
            u8g2_DrawBox(&u8g2, bar_x, bar_y, fill_width, bar_height);
        }

        // Progress percentage (smaller font, to the right of progress bar)
        char progress_str[8];
        snprintf(progress_str, sizeof(progress_str), "%d%%", progress);
        u8g2_SetFont(&u8g2, u8g2_font_5x7_tf);  // Smaller font to match text
        u8g2_SetFontRefHeightText(&u8g2);
        u8g2_SetFontPosTop(&u8g2);
        u8g2_DrawStr(&u8g2, bar_x + bar_width + 5, bar_y + 1, progress_str);  // Slightly offset vertically

    } else {
        // 64x32 display
        // Show smaller logo
        u8g2_DrawXBM(&u8g2, 0, 0, 64, 26, logo_64_26);

        // Progress bar
        int bar_width = 60;
        int bar_height = 4;
        int bar_x = 2;
        int bar_y = 27;

        // Progress bar border
        u8g2_DrawFrame(&u8g2, bar_x - 1, bar_y - 1, bar_width + 2, bar_height + 2);

        // Progress bar fill
        int fill_width = (progress * bar_width) / 100;
        if (fill_width > 0) {
            u8g2_DrawBox(&u8g2, bar_x, bar_y, fill_width, bar_height);
        }

        // Progress percentage (small font) - place it at the end of the progress bar
        char progress_str[8];
        snprintf(progress_str, sizeof(progress_str), "%d%%", progress);
        u8g2_SetFont(&u8g2, u8g2_font_3x5im_tr);
        u8g2_SetFontRefHeightText(&u8g2);
        u8g2_SetFontPosTop(&u8g2);
        u8g2_DrawStr(&u8g2, 62 - u8g2_GetStrWidth(&u8g2, progress_str), 26, progress_str);
    }

    u8g2_SendBuffer(&u8g2);
    xSemaphoreGive(display_mtx);
}

static void draw_status_info(bool is_large_display = false) {
    static int total_time_s = 0;
    static std::string fname = "IDLE";
    static std::string last_fname = "";  // Track last recorded file name
    static bool was_busy = false;        // Track previous busy state

    if (xSemaphoreTake(gctx.logger_control.mutex, portMAX_DELAY)) {
        if (gctx.logger_control.busy && gctx.logger_control.file_name) {
            total_time_s = (uint64_t)gctx.logger_control.total_samples_written *
                (uint64_t)gctx.gyro_ring->GetInterval() / 1000000ULL;
            std::string full_fname = std::string(gctx.logger_control.file_name).substr(10);
            fname = full_fname.substr(1, 7);

            // When starting to record, save the filename
            if (!was_busy) {
                last_fname = fname;
                was_busy = true;
            }
        } else if (!gctx.logger_control.busy) {
            // When stopping recording, keep the last filename for display
            if (was_busy) {
                was_busy = false;
            }
            fname = "IDLE";
        }
        xSemaphoreGive(gctx.logger_control.mutex);
    }

    auto df_info = get_free_space_kb();
    char storage_buf[16];
    if (df_info.first < 10000) {
        snprintf(storage_buf, 16, "%.1fM", df_info.first / 1e3);
    } else {
        snprintf(storage_buf, 16, "%.1fG", df_info.first / 1e6);
    }

    if (is_large_display) {
        // 128x64 display layout
        u8g2_SetFont(&u8g2, u8g2_font_9x15_tf);
        u8g2_SetFontRefHeightText(&u8g2);
        u8g2_SetFontPosTop(&u8g2);

        // Highlight filename if logging
        if (gctx.logger_control.busy) {
            u8g2_DrawBox(&u8g2, 0, 0, 128, 13);
            u8g2_SetDrawColor(&u8g2, 0);
            u8g2_DrawStr(&u8g2, 0, 0, fname.c_str());
        } else {
            // When idle, show "IDLE" and last filename on the same line
            u8g2_DrawStr(&u8g2, 0, 0, fname.c_str()); // "IDLE"

            // Show last file name on the right side in smaller font
            if (!last_fname.empty()) {
                u8g2_SetFont(&u8g2, u8g2_font_5x7_tf);  // Smaller font for last file
                u8g2_SetFontRefHeightText(&u8g2);
                u8g2_SetFontPosTop(&u8g2);
                std::string last_text = "Last:" + last_fname;
                int text_width = u8g2_GetStrWidth(&u8g2, last_text.c_str());
                u8g2_DrawStr(&u8g2, 100 - text_width, 4, last_text.c_str()); // Right-aligned, slightly down

                // Reset font for WiFi indicator
                u8g2_SetFont(&u8g2, u8g2_font_9x15_tf);
                u8g2_SetFontRefHeightText(&u8g2);
                u8g2_SetFontPosTop(&u8g2);
            }
        }

        u8g2_DrawStr(&u8g2, 118, 0, gctx.wifi_active ? "!" : " ");

        if (gctx.logger_control.busy) {
            u8g2_SetDrawColor(&u8g2, 1);
        }

        u8g2_DrawLine(&u8g2, 0, 13, 127, 13);
        u8g2_DrawLine(&u8g2, 0, 15, 127, 15);

        // Time and storage info (back to original position)
        char time_buf[18];
        snprintf(time_buf, 18, "R:%02d:%02d:%02d",
            total_time_s / 3600, (total_time_s / 60) % 60, total_time_s % 60);

        u8g2_SetFont(&u8g2, u8g2_font_mozart_nbp_tr);
        u8g2_SetFontRefHeightText(&u8g2);
        u8g2_SetFontPosTop(&u8g2);
        u8g2_DrawStr(&u8g2, 0, 16, time_buf);
        u8g2_DrawStr(&u8g2, 98, 16, storage_buf);

    } else {
        // 64x32 display layout
        u8g2_SetFont(&u8g2, u8g2_font_9x15_tf);
        u8g2_SetFontRefHeightText(&u8g2);
        u8g2_SetFontPosTop(&u8g2);

        if (!gctx.logger_control.busy && !last_fname.empty()) {
            // Show "IDLE" on left and last file on right in same line
            u8g2_DrawStr(&u8g2, 0, 0, fname.c_str()); // "IDLE"

            u8g2_SetFont(&u8g2, u8g2_font_4x6_tf);  // Very small font for 64x32
            u8g2_SetFontRefHeightText(&u8g2);
            u8g2_SetFontPosTop(&u8g2);
            std::string last_text = "L:" + last_fname;
            int text_width = u8g2_GetStrWidth(&u8g2, last_text.c_str());
            u8g2_DrawStr(&u8g2, 64 - text_width, 2, last_text.c_str()); // Right-aligned
        } else {
            u8g2_DrawStr(&u8g2, 0, 0, fname.c_str());
        }

        char info_buf[32];
        snprintf(info_buf, 32, "%02d:%02d %s%c",
            total_time_s / 60, total_time_s % 60,
            storage_buf, gctx.wifi_active ? '!' : ' ');

        u8g2_SetFont(&u8g2, u8g2_font_mozart_nbp_tr);
        u8g2_SetFontRefHeightText(&u8g2);
        u8g2_SetFontPosTop(&u8g2);
        u8g2_DrawStr(&u8g2, 0, 13, info_buf);
    }
}

static void draw_gyro_data(bool is_large_display = false) {
    xSemaphoreTake(gctx.logger_control.accel_raw_mtx, portMAX_DELAY);
    int gx = gctx.logger_control.gyro_raw[0] * 10;
    int gy = gctx.logger_control.gyro_raw[1] * 10;
    int gz = gctx.logger_control.gyro_raw[2] * 10;
    int ax = gctx.logger_control.accel_raw[0] * 8;
    int ay = gctx.logger_control.accel_raw[1] * 8;
    int az = gctx.logger_control.accel_raw[2] * 8;
    xSemaphoreGive(gctx.logger_control.accel_raw_mtx);

    if (is_large_display) {
        // 128x64 display - bottom area for gyro data
        u8g2_SetDrawColor(&u8g2, 0);
        u8g2_DrawBox(&u8g2, 4, 60, 123, 4);
        u8g2_SetDrawColor(&u8g2, 1);

        // Axis labels
        u8g2_SetFont(&u8g2, u8g2_font_3x5im_tr);
        u8g2_DrawStr(&u8g2, 0, 53, "G");
        u8g2_DrawStr(&u8g2, 0, 59, "A");
        u8g2_DrawStr(&u8g2, 19, 53, "X");
        u8g2_DrawStr(&u8g2, 59, 53, "Y");
        u8g2_DrawStr(&u8g2, 99, 53, "Z");

        // Center lines and data visualization
        u8g2_DrawLine(&u8g2, 20, 60, 20, 63);
        u8g2_DrawLine(&u8g2, 60, 60, 60, 63);
        u8g2_DrawLine(&u8g2, 100, 60, 100, 63);

        u8g2_DrawLine(&u8g2, 20, 61, std::min(std::max(20 + gx, 10), 50), 61);
        u8g2_DrawLine(&u8g2, 60, 61, std::min(std::max(60 + gy, 50), 80), 61);
        u8g2_DrawLine(&u8g2, 100, 61, std::min(std::max(100 + gz, 80), 120), 61);

        u8g2_DrawLine(&u8g2, 20, 63, std::min(std::max(20 + ax, 10), 50), 63);
        u8g2_DrawLine(&u8g2, 60, 63, std::min(std::max(60 + ay, 50), 80), 63);
        u8g2_DrawLine(&u8g2, 100, 63, std::min(std::max(100 + az, 80), 120), 63);

    } else {
        // 64x32 display - bottom area
        u8g2_SetDrawColor(&u8g2, 0);
        u8g2_DrawBox(&u8g2, 0, 24, 64, 8);
        u8g2_SetDrawColor(&u8g2, 1);

        // Activity indicator when logging
        if (gctx.logger_control.busy) {
            static int pos = 0;
            for (int i = 0; i <= 64; i += 16) {
                u8g2_DrawBox(&u8g2, (pos + i) % (64 + 16) - 8, 24, 8, 3);
            }
            pos += 4;
        }

        // Gyro visualization
        u8g2_DrawLine(&u8g2, 10, 28, std::min(std::max(10 + gx, 0), 20), 28);
        u8g2_DrawLine(&u8g2, 10, 28, 10, 31);
        u8g2_DrawLine(&u8g2, 30, 28, std::min(std::max(30 + gy, 20), 40), 28);
        u8g2_DrawLine(&u8g2, 30, 28, 30, 31);
        u8g2_DrawLine(&u8g2, 50, 28, std::min(std::max(50 + gz, 40), 60), 28);
        u8g2_DrawLine(&u8g2, 50, 28, 50, 31);

        // Accel visualization
        u8g2_DrawLine(&u8g2, 10, 30, std::min(std::max(10 + ax, 0), 20), 30);
        u8g2_DrawLine(&u8g2, 10, 30, 10, 31);
        u8g2_DrawLine(&u8g2, 30, 30, std::min(std::max(30 + ay, 20), 40), 30);
        u8g2_DrawLine(&u8g2, 30, 30, 30, 31);
        u8g2_DrawLine(&u8g2, 50, 30, std::min(std::max(50 + az, 40), 60), 30);
        u8g2_DrawLine(&u8g2, 50, 30, 50, 31);
    }
}

static void display_main_screen(bool is_large_display = false) {
    xSemaphoreTake(display_mtx, portMAX_DELAY);
    u8g2_ClearBuffer(&u8g2);
    draw_status_info(is_large_display);
    xSemaphoreGive(display_mtx);
}

static void display_update_gyro(bool is_large_display = false) {
    xSemaphoreTake(display_mtx, portMAX_DELAY);
    draw_gyro_data(is_large_display);
    xSemaphoreGive(display_mtx);
}

void work_64x32() {
    // Show logo on startup
    u8g2_ClearBuffer(&u8g2);
    u8g2_DrawXBM(&u8g2, 0, 3, 64, 26, logo_64_26);
    u8g2_SendBuffer(&u8g2);
    vTaskDelay(2000 / portTICK_PERIOD_MS);

    auto last_redraw = esp_timer_get_time();
    auto last_full_redraw = esp_timer_get_time();

    while (true) {
        check_log_start();

        // Check if loading screen should be shown
        if (loading_screen_active) {
            draw_loading_screen(false);
            vTaskDelay(100 / portTICK_PERIOD_MS);
            continue;
        }

        // Handle menu display
        if (g_menu_system && g_menu_system->is_in_menu()) {
            xSemaphoreTake(display_mtx, portMAX_DELAY);
            g_menu_system->draw();
            u8g2_SendBuffer(&u8g2);
            xSemaphoreGive(display_mtx);
            vTaskDelay(50 / portTICK_PERIOD_MS);
            continue;
        }

        // Normal display mode
        display_main_screen(false);
        display_update_gyro(false);
        u8g2_SendBuffer(&u8g2);
        last_full_redraw = esp_timer_get_time();

        // Fast gyro updates
        for (int i = 0; i < 10; ++i) {
            while (esp_timer_get_time() - last_redraw < 100000) {
                vTaskDelay(10 / portTICK_PERIOD_MS);
                check_log_start();
            }

            if (g_menu_system && g_menu_system->is_in_menu()) break;

            check_log_start();
            display_update_gyro(false);
            u8g2_UpdateDisplayArea(&u8g2, 0, 3, 8, 1);
            last_redraw = esp_timer_get_time();

            if (last_redraw - last_full_redraw > 900000) break;
        }
    }
}

void work_128x64() {
    static int total_all_record_s = 0;
    static bool last_busy_state = false;

    auto last_redraw = esp_timer_get_time();
    auto last_full_redraw = esp_timer_get_time();

    while (true) {
        check_log_start();

        // Check if loading screen should be shown
        if (loading_screen_active) {
            draw_loading_screen(true);
            vTaskDelay(100 / portTICK_PERIOD_MS);
            continue;
        }

        // Handle menu display
        if (g_menu_system && g_menu_system->is_in_menu()) {
            xSemaphoreTake(display_mtx, portMAX_DELAY);
            g_menu_system->draw();
            u8g2_SendBuffer(&u8g2);
            xSemaphoreGive(display_mtx);
            vTaskDelay(50 / portTICK_PERIOD_MS);
            continue;
        }

        // Update total recording time
        if (xSemaphoreTake(gctx.logger_control.mutex, portMAX_DELAY)) {
            if (gctx.logger_control.busy != last_busy_state) {
                if (!gctx.logger_control.busy && last_busy_state) {
                    // Just stopped logging, add to total
                    int session_time = (uint64_t)gctx.logger_control.total_samples_written *
                        (uint64_t)gctx.gyro_ring->GetInterval() / 1000000ULL;
                    total_all_record_s += session_time;
                }
                last_busy_state = gctx.logger_control.busy;
            }
            xSemaphoreGive(gctx.logger_control.mutex);
        }

        // Normal display mode
        display_main_screen(true);

        // Draw total time
        xSemaphoreTake(display_mtx, portMAX_DELAY);
        char total_time_buf[18];
        snprintf(total_time_buf, 18, "T:%02d:%02d:%02d",
            total_all_record_s / 3600, (total_all_record_s / 60) % 60, total_all_record_s % 60);
        u8g2_SetFont(&u8g2, u8g2_font_mozart_nbp_tr);
        u8g2_DrawStr(&u8g2, 0, 24, total_time_buf);
        u8g2_DrawLine(&u8g2, 0, 52, 127, 52);
        xSemaphoreGive(display_mtx);

        display_update_gyro(true);
        u8g2_SendBuffer(&u8g2);
        last_full_redraw = esp_timer_get_time();

        // Fast gyro updates
        for (int i = 0; i < 10; ++i) {
            while (esp_timer_get_time() - last_redraw < 100000) {
                vTaskDelay(10 / portTICK_PERIOD_MS);
                check_log_start();
            }

            if (g_menu_system && g_menu_system->is_in_menu()) break;

            check_log_start();
            display_update_gyro(true);
            u8g2_UpdateDisplayArea(&u8g2, 0, 7, 16, 1);
            last_redraw = esp_timer_get_time();

            if (last_redraw - last_full_redraw > 900000) break;
        }
    }
}

// Comprehensive button handler task - handles all buttons for the device
void button_task(void* params) {
    // Handle loop mode auto-start
    if (gctx.settings_manager->Get("loop_mode") > 0.5) {
        gctx.logger_control.active = true;
    }

    gpio_num_t up_pin = static_cast<gpio_num_t>(gctx.settings_manager->Get("up_pin"));
    gpio_num_t down_pin = static_cast<gpio_num_t>(gctx.settings_manager->Get("down_pin"));
    gpio_num_t btn_pin = static_cast<gpio_num_t>(gctx.settings_manager->Get("btn_pin"));

    if (btn_pin < 0) {
        ESP_LOGE("Display", "Main button pin not configured");
        vTaskDelete(nullptr);
        return;
    }

    button_config_t btn_cfg = {
        .long_press_time = 1000,    // 1 seconds for menu entry
        .short_press_time = 50,     // 50ms for short press
    };

    // Initialize main button (always required)
    button_gpio_config_t gpio_cfg = {
        .gpio_num = btn_pin,
        .active_level = 0,
        .enable_power_save = false,
        .disable_pull = false,
    };

    button_handle_t btn_handle;
    esp_err_t ret = iot_button_new_gpio_device(&btn_cfg, &gpio_cfg, &btn_handle);
    if (ret != ESP_OK) {
        ESP_LOGE("Display", "Failed to create main button device: %s", esp_err_to_name(ret));
        vTaskDelete(nullptr);
        return;
    }

    // Register main button callbacks
    iot_button_register_cb(btn_handle, BUTTON_SINGLE_CLICK, NULL, button_main_short_cb, NULL);
    iot_button_register_cb(btn_handle, BUTTON_LONG_PRESS_START, NULL, button_main_long_cb, NULL);

    // Initialize up/down buttons if configured and different from main button
    button_handle_t up_btn_handle = nullptr;
    button_handle_t down_btn_handle = nullptr;

    if (up_pin >= 0 && up_pin != btn_pin) {
        gpio_cfg.gpio_num = up_pin;
        ret = iot_button_new_gpio_device(&btn_cfg, &gpio_cfg, &up_btn_handle);
        if (ret == ESP_OK) {
            iot_button_register_cb(up_btn_handle, BUTTON_SINGLE_CLICK, NULL, button_up_cb, NULL);
            ESP_LOGI("Display", "Up button initialized on GPIO %d", up_pin);
        }
    }

    if (down_pin >= 0 && down_pin != btn_pin) {
        gpio_cfg.gpio_num = down_pin;
        ret = iot_button_new_gpio_device(&btn_cfg, &gpio_cfg, &down_btn_handle);
        if (ret == ESP_OK) {
            iot_button_register_cb(down_btn_handle, BUTTON_SINGLE_CLICK, NULL, button_down_cb, NULL);
            ESP_LOGI("Display", "Down button initialized on GPIO %d", down_pin);
        }
    }

    ESP_LOGI("Display", "All buttons initialized - Main: GPIO %d, Up: GPIO %d, Down: GPIO %d",
        btn_pin, up_pin, down_pin);

    // Keep task alive
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void display_setup() {
    display_mtx = xSemaphoreCreateMutex();
    loading_mtx = xSemaphoreCreateMutex();
}

void display_task(void* params) {
    int display_type = gctx.settings_manager->Get("display_type");
    ESP_LOGI("Display", "Display type: %d", display_type);

    bool is_large_display = false;

    // Show loading screen immediately, even before display initialization
    display_show_loading_screen();

    switch (display_type) {
    case 0:
        vTaskDelete(nullptr);
        break;

    case 1: // SSD1306 64x32
        u8g2_Setup_ssd1306_i2c_64x32_1f_f(&u8g2, U8G2_R0, u8x8_byte_esplog, u8x8_gpio_and_delay_esplog);
        u8g2_SetI2CAddress(&u8g2, 0x78);
        u8g2_InitDisplay(&u8g2);
        u8g2_SetPowerSave(&u8g2, 0);
        display_on = true;
        is_large_display = false;
        break;

    case 2: // ESP32-C3-0.42LCD (72x40)
        u8g2_Setup_ssd1306_i2c_72x40_er_f(&u8g2, U8G2_R0, u8x8_byte_esplog, u8x8_gpio_and_delay_esplog);
        u8g2_SetI2CAddress(&u8g2, 0x78);
        u8g2_InitDisplay(&u8g2);
        u8g2_SetPowerSave(&u8g2, 0);
        display_on = true;
        is_large_display = false;
        break;

    case 3: // SH1106 128x64
        u8g2_Setup_sh1106_i2c_128x64_noname_f(&u8g2, U8G2_R0, u8x8_byte_esplog, u8x8_gpio_and_delay_esplog);
        u8g2_SetI2CAddress(&u8g2, 0x78);
        u8g2_InitDisplay(&u8g2);
        u8g2_SetPowerSave(&u8g2, 0);
        display_on = true;
        is_large_display = true;
        break;
    }

    if (display_type == 0) return;

    // Display is now initialized, start showing loading progress immediately
    ESP_LOGI("Display", "Display initialized, starting loading screen loop");

    // Keep showing loading screen until it's explicitly hidden
    while (loading_screen_active) {
        if (display_on) {  // Only draw if display is ready
            draw_loading_screen(is_large_display);
        }
        vTaskDelay(50 / portTICK_PERIOD_MS);  // Faster updates for smoother progress
    }

    // Initialize menu system after loading is complete
    if (!g_menu_system) {
        g_menu_system = new MenuSystem(&u8g2);
        if (g_menu_system) {
            g_menu_system->init();
        }
    }

    // Initialize button task
    xTaskCreate(button_task, "button-task", 4096, nullptr, 5, nullptr);

    // Start display work loops based on display type
    if (is_large_display) {
        work_128x64();
    } else {
        work_64x32();
    }
}

// Utility functions for screen capture and dimensions
void oled_capture(uint8_t* out) {
    if (!display_on) return;
    xSemaphoreTake(display_mtx, portMAX_DELAY);
    uint8_t* buf = u8g2_GetBufferPtr(&u8g2);
    uint8_t buf_w = u8g2_GetBufferTileWidth(&u8g2);
    uint8_t buf_h = u8g2_GetBufferTileHeight(&u8g2);

    int width_px = u8g2_GetDisplayWidth(&u8g2);
    int height_px = u8g2_GetDisplayHeight(&u8g2);

    for (int x = 0; x < width_px; ++x) {
        for (int y = 0; y < height_px; ++y) {
            int idx = x + width_px * y;
            if (u8x8_capture_get_pixel_1(x, y, buf, buf_w)) {
                out[(idx / 8) | 0] |= 1 << (idx % 8);
            } else {
                out[(idx / 8) | 0] &= ~(1 << (idx % 8));
            }
        }
    }
    xSemaphoreGive(display_mtx);
}

int oled_get_width() {
    if (!display_on) return 64;
    return u8g2_GetDisplayWidth(&u8g2);
}

int oled_get_height() {
    if (!display_on) return 32;
    return u8g2_GetDisplayHeight(&u8g2);
}