#include "misc.hpp"

#include "global_context.hpp"
#include "storage/settings.hpp"
#include "wifi/wifi.hpp"
#include "misc/display/menu.hpp"

extern "C" {
#include <hal/gpio_types.h>
#include <driver/gpio.h>
#include <driver/sigmadelta.h>
#include <esp_log.h>

#include <driver/rmt.h>
#include "led_strip/led_strip.h"
#include "iot_button.h"
#include "button_gpio.h"

#include <freertos/task.h>
}

static gpio_num_t led_gpio{};
static gpio_num_t btn_gpio{};

// Button event callback functions
static void button_single_click_cb(void* arg, void* usr_data) {
    // If menu is active, handle menu selection
    if (g_menu_system && g_menu_system->is_in_menu()) {
        g_menu_system->handle_select();
        return;
    }
    
    // Otherwise handle logging control
    gctx.logger_control.active = !gctx.logger_control.active;

    if (gctx.settings_manager->Get("wifi_stop_act") > 0.5) {
        if (gctx.logger_control.active) {
            wifi_stop();
        } else {
            wifi_start();
        }
    }
}

static void button_double_click_cb(void* arg, void* usr_data) {
    // Double click navigates down in menu
    if (g_menu_system && g_menu_system->is_in_menu()) {
        g_menu_system->handle_down();
    }
}

static void button_long_press_cb(void *arg, void *usr_data) {
    // If menu is active, go back/exit
    if (g_menu_system && g_menu_system->is_in_menu()) {
        g_menu_system->handle_back();
    } else {
        // Enter menu mode
        if (g_menu_system) {
            g_menu_system->set_menu_mode(true);
        }
    }
}

void led_task(void* params) {
    led_gpio = static_cast<gpio_num_t>(gctx.settings_manager->Get("led_pin"));

    if (led_gpio < 0) {
        vTaskDelete(nullptr);
        return;
    }

    sigmadelta_config_t sigmadelta_cfg = {
        .channel = SIGMADELTA_CHANNEL_0,
        .sigmadelta_duty = -128,
        .sigmadelta_prescale = 80,
        .sigmadelta_gpio = static_cast<uint8_t>(led_gpio),
    };
    sigmadelta_config(&sigmadelta_cfg);
    gpio_set_drive_capability(led_gpio, GPIO_DRIVE_CAP_0);

    int duty = 0;
    bool dir = false;

    while (true) {
        if (gctx.logger_control.busy &&
            (esp_timer_get_time() - gctx.logger_control.last_block_time_us <= 2000000ULL) &&
            !gctx.logger_control.storage_failure) {
            sigmadelta_set_duty(SIGMADELTA_CHANNEL_0, 127);
            vTaskDelay(100 / portTICK_PERIOD_MS);
            sigmadelta_set_duty(SIGMADELTA_CHANNEL_0, -128);
            vTaskDelay(100 / portTICK_PERIOD_MS);
            sigmadelta_set_duty(SIGMADELTA_CHANNEL_0, 127);
            vTaskDelay(100 / portTICK_PERIOD_MS);
            sigmadelta_set_duty(SIGMADELTA_CHANNEL_0, -128);
            vTaskDelay(800 / portTICK_PERIOD_MS);
            duty = 0;
        } else {
            vTaskDelay(10 / portTICK_PERIOD_MS);
            sigmadelta_set_duty(SIGMADELTA_CHANNEL_0, duty - 128);
        duty_retry:
            duty += dir ? -4 : 4;
            if (duty > 255) {
                dir = true;
                goto duty_retry;
            } else if (duty < 0) {
                dir = false;
                goto duty_retry;
            }
        }
    }
}

void led_strip_task(void* params) {
    led_gpio = static_cast<gpio_num_t>(gctx.settings_manager->Get("led_pin"));

    if (led_gpio < 0) {
        vTaskDelete(nullptr);
        return;
    }

    rmt_config_t config = RMT_DEFAULT_CONFIG_TX(led_gpio, RMT_CHANNEL_0);
    config.clk_div = 2;
    ESP_ERROR_CHECK(rmt_config(&config));
    ESP_ERROR_CHECK(rmt_driver_install(config.channel, 0, 0));
    led_strip_config_t strip_config = LED_STRIP_DEFAULT_CONFIG(2, (led_strip_dev_t)config.channel);
    led_strip_t* strip = led_strip_new_rmt_ws2812(&strip_config);
    if (!strip) {
        ESP_LOGE("led_strip_task", "install WS2812 driver failed");
        vTaskDelete(nullptr);
        return;
    }
    ESP_ERROR_CHECK(strip->clear(strip, 100));

    uint32_t duty{};
    uint8_t k = gctx.settings_manager->Get("led_bright");

    while (true) {
        if (gctx.logger_control.busy &&
            (esp_timer_get_time() - gctx.logger_control.last_block_time_us <= 2000000ULL) &&
            !gctx.logger_control.storage_failure) {
            ESP_ERROR_CHECK(strip->set_pixel(strip, 0, k, 0, 0));
            ESP_ERROR_CHECK(strip->refresh(strip, 100));
            vTaskDelay(100 / portTICK_PERIOD_MS);
            ESP_ERROR_CHECK(strip->set_pixel(strip, 0, 0, 0, 0));
            ESP_ERROR_CHECK(strip->refresh(strip, 100));
            vTaskDelay(100 / portTICK_PERIOD_MS);
            ESP_ERROR_CHECK(strip->set_pixel(strip, 0, k, 0, 0));
            ESP_ERROR_CHECK(strip->refresh(strip, 100));
            vTaskDelay(100 / portTICK_PERIOD_MS);
            ESP_ERROR_CHECK(strip->set_pixel(strip, 0, 0, 0, 0));
            ESP_ERROR_CHECK(strip->refresh(strip, 100));
            vTaskDelay(800 / portTICK_PERIOD_MS);
            duty = 0;

        } else {
            // uint8_t v = (duty % 512 >= 256 ? 511 - duty : duty) * k / 100;
            // ESP_ERROR_CHECK(strip->set_pixel(strip, 0, 0, v, 0));
            // ESP_ERROR_CHECK(strip->refresh(strip, 100));
            // duty = (duty + 4) % 512;

            // uint32_t r, g, b;
            // led_strip_hsv2rgb(duty, 100, k, &r, &g, &b);
            // ESP_ERROR_CHECK(strip->set_pixel(strip, 0, r, g, b));
            // duty = (duty + 1) % 360;
            // ESP_ERROR_CHECK(strip->refresh(strip, 100));
            // vTaskDelay(10 / portTICK_PERIOD_MS);

            ESP_ERROR_CHECK(strip->set_pixel(strip, 0, 0, duty >= 10 ? k : 0, 0));
            ESP_ERROR_CHECK(strip->refresh(strip, 100));
            duty = (duty + 1) % 20;
            vTaskDelay(50 / portTICK_PERIOD_MS);
        }
    }
}

void button_task(void* params) {
    if (gctx.settings_manager->Get("loop_mode") > 0.5) {
        gctx.logger_control.active = true;
    }

    btn_gpio = static_cast<gpio_num_t>(gctx.settings_manager->Get("btn_pin"));

    if (btn_gpio < 0) {
        vTaskDelete(nullptr);
        return;
    }

    // Configure button using espressif/button component
    button_config_t btn_cfg = {
        .long_press_time = 2000,    // 2 seconds for long press (reduced from 3)
        .short_press_time = 50,     // 50ms for short press
    };

    button_gpio_config_t gpio_cfg = {
        .gpio_num = btn_gpio,
        .active_level = 0,          // Active low (button pressed = GPIO low)
        .enable_power_save = false, // Disable power save for this application
        .disable_pull = false,      // Enable internal pull-up
    };

    button_handle_t btn_handle;
    esp_err_t ret = iot_button_new_gpio_device(&btn_cfg, &gpio_cfg, &btn_handle);
    if (ret != ESP_OK) {
        ESP_LOGE("button", "Failed to create button device: %s", esp_err_to_name(ret));
        vTaskDelete(nullptr);
        return;
    }

    // Register callbacks for different button events
    ret = iot_button_register_cb(btn_handle, BUTTON_SINGLE_CLICK, NULL, button_single_click_cb, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE("button", "Failed to register single click callback: %s", esp_err_to_name(ret));
    }

    ret = iot_button_register_cb(btn_handle, BUTTON_LONG_PRESS_START, NULL, button_long_press_cb, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE("button", "Failed to register long press callback: %s", esp_err_to_name(ret));
    }

    ret = iot_button_register_cb(btn_handle, BUTTON_DOUBLE_CLICK, NULL, button_double_click_cb, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE("button", "Failed to register double click callback: %s", esp_err_to_name(ret));
    }

    ESP_LOGI("button", "Button task initialized on GPIO %d", btn_gpio);

    // The button component handles all the button logic internally
    // This task can now be minimal - just keep the task alive
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}