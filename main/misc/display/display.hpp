#pragma once
#include <cstdint>

void display_setup();
void display_task(void* params);
void button_task(void* params);  // Renamed from display_button_task - handles all buttons

// Loading screen functions
void display_show_loading_screen();
void display_hide_loading_screen();
void display_set_loading_progress(int progress, const char* text = nullptr);

// Screen capture functions
void oled_capture(uint8_t *out);
int oled_get_width();
int oled_get_height();