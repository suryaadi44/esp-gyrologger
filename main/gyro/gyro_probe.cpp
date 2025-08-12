#include "gyro.hpp"

extern "C" {
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_log.h>
#include "bus/mini_i2c.h"
}

#include "global_context.hpp"
#include "misc/display/display.hpp"

#include <cstdint>
#include <initializer_list>

void gyro_probe_and_start_task() {
    struct probe_entry {
        uint8_t i2c_addr;
        bool (*probe_ptr)(uint8_t);
        void (*task_ptr)(void*);
    };
    static const std::initializer_list<probe_entry> probe_list = {
        {0x68, probe_bmi160, gyro_bmi160_task},     {0x69, probe_bmi160, gyro_bmi160_task},
        {0x6a, probe_lsm6, gyro_lsm6_task},         {0x6b, probe_lsm6, gyro_lsm6_task},
        {0x69, probe_mpu6050, gyro_mpu6050_task},   {0x68, probe_mpu6050, gyro_mpu6050_task},
        {0x68, probe_icm42688, gyro_icm42688_task}, {0x69, probe_icm42688, gyro_icm42688_task}};

    display_set_loading_progress(82, "Probing Gyro...");
    
    int probe_count = 0;
    for (auto& entry : probe_list) {
        mini_i2c_hw_fsm_reset();
        for (int i = 0; i < 3; ++i) {
            ESP_LOGI("gyro-prober", "Probing %02X", entry.i2c_addr);
            
            // Update progress based on probe attempt
            int progress = 82 + (probe_count * 6) / probe_list.size();
            char progress_text[32];
            snprintf(progress_text, sizeof(progress_text), "Probing 0x%02X...", entry.i2c_addr);
            display_set_loading_progress(progress, progress_text);
            
            if (entry.probe_ptr(entry.i2c_addr)) {
                gctx.gyro_i2c_adr = entry.i2c_addr;
                
                // Update progress to show successful detection
                snprintf(progress_text, sizeof(progress_text), "Gyro Found: 0x%02X", entry.i2c_addr);
                display_set_loading_progress(88, progress_text);
                
                xTaskCreate(entry.task_ptr, "gyro-task", 4096, NULL, configMAX_PRIORITIES - 1, NULL);
                return;
            }
            vTaskDelay(50 / portTICK_PERIOD_MS);
        }
        probe_count++;
    }
    ESP_LOGE("gyro_probe", "No gyro found!");
    display_set_loading_progress(88, "No Gyro Found!");
}