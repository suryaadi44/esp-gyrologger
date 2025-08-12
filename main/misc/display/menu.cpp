#include "menu.hpp"
#include "global_context.hpp"
#include "storage/settings.hpp"
#include "wifi/wifi.hpp"
#include <algorithm>
#include <sstream>
#include <cstring>

extern "C" {
#include "esp_log.h"
#include "u8x8.h"
}

MenuSystem* g_menu_system = nullptr;

MenuSystem::MenuSystem(u8g2_t* display) : u8g2(display) {
    // Don't build menu structure in constructor to save stack space
    menu_stack.push_back(&root_menu);
    selection_stack.push_back(0);
    breadcrumb_stack.push_back("Menu");  // Initialize root breadcrumb
}

void MenuSystem::init() {
    // Build menu structure when actually initializing
    if (root_menu.empty()) {
        build_menu_structure();
    }
}

void MenuSystem::build_menu_structure() {
    root_menu = {
        MenuItem("Logger", std::vector<MenuItem>{
            MenuItem("Record (", MenuItemType::ACTION, []() {
                gctx.logger_control.active = !gctx.logger_control.active;
            },
            []() -> std::string {
                return gctx.logger_control.active ? "Stop)" : "Start)";
            }
        ),
            MenuItem("Loop Mode", "loop_mode", 0.0, 1.0),
            MenuItem("File Epoch", "file_epoch", 0.0, 675.0),
            MenuItem("Back", MenuItemType::BACK)
        }),

        MenuItem("Sensor", std::vector<MenuItem>{
            MenuItem("Accel Offset X", "accel_ofs_x", -1.0, 1.0, 0.01),
            MenuItem("Accel Offset Y", "accel_ofs_y", -1.0, 1.0, 0.01),
            MenuItem("Accel Offset Z", "accel_ofs_z", -1.0, 1.0, 0.01),
            MenuItem("IMU Orient.", "imu_orientation"),
            MenuItem("Back", MenuItemType::BACK)
        }),

        MenuItem("Filters", std::vector<MenuItem>{
            MenuItem("Fixed QP", "fixed_qp", 8.0, 20.0),
            MenuItem("PT Count", "pt_count", 0.0, 3.0),
            MenuItem("PT Cutoff", "pt_cutoff", 25.0, 500.0),
            MenuItem("Accel PT Count", "acc_pt_count", 0.0, 3.0),
            MenuItem("Accel PT Cutoff", "acc_pt_cutoff", 0.1, 500.0, 0.1),
            MenuItem("Back", MenuItemType::BACK)
        }),

        MenuItem("WiFi", std::vector<MenuItem>{
            MenuItem("Turn WiFi ", MenuItemType::ACTION,
                []() {
                    gctx.settings_manager->Set("wifi_enable", gctx.wifi_active ? 0.0 : 1.0);
                    if (gctx.wifi_active) {
                        wifi_stop();
                    } else {
                        wifi_start();
                    }
                },
                []() -> std::string {
                    return gctx.wifi_active ? "Off" : "On";
                }
            ),
            MenuItem("WiFi Power", "wifi_dbm", 2.0, 20.0),
            MenuItem("Stop on Log", "wifi_stop_act", 0.0, 1.0),
            MenuItem("Timeout", "wifi_timeout", 0.0, 3600.0),
            MenuItem("Password", "wifi_password"),
            MenuItem("STA SSID", "sta_ssid"),
            MenuItem("STA Password", "sta_pwd"),
            MenuItem("Back", MenuItemType::BACK)
        }),

        MenuItem("Display", std::vector<MenuItem>{
            MenuItem("Display Type", "display_type", 0.0, 10.0),
            MenuItem("LED Brightness", "led_bright", 0.0, 100.0),
            MenuItem("LED Type", "led_type", 0.0, 1.0),
            MenuItem("Back", MenuItemType::BACK)
        }),

        MenuItem("Camera", std::vector<MenuItem>{
            MenuItem("Cam Ctrl Type", "cam_ctrl_type", 0.0, 3.0),
            MenuItem("RC UART Baud", "rc_uart_baud", 0.0, 1000000.0, 9600.0),
            MenuItem("Back", MenuItemType::BACK)
        }),

        MenuItem("System", std::vector<MenuItem>{
            MenuItem("Reset Settings", MenuItemType::ACTION, []() {
                gctx.settings_manager->Reset();
            }),
            MenuItem("Extra CSV", "gcsv_extra"),
            MenuItem("Back", MenuItemType::BACK)
        }),

        MenuItem("Exit Menu", MenuItemType::ACTION, []() {
            if (g_menu_system) {
                g_menu_system->set_menu_mode(false);
            }
        })
    };
}

void MenuSystem::handle_up() {
    if (!in_menu_mode) return;

    // Ensure menu structure is built
    if (root_menu.empty()) {
        build_menu_structure();
    }

    if (editing_setting && current_editing_item) {
        if (current_editing_item->type == MenuItemType::SETTING_DOUBLE) {
            double current = gctx.settings_manager->Get(current_editing_item->setting_key);
            double new_value = std::min(current + current_editing_item->step, current_editing_item->max_value);
            gctx.settings_manager->Set(current_editing_item->setting_key, new_value);
        } else if (current_editing_item->type == MenuItemType::SETTING_STRING) {
            // Handle string editing - move cursor up in character selection
        }
        return;
    }

    int& current_selection = selection_stack.back();
    std::vector<MenuItem>* current_menu = menu_stack.back();
    if (current_selection > 0) {
        current_selection--;
    } else {
        current_selection = current_menu->size() - 1;
    }
}

void MenuSystem::handle_down() {
    if (!in_menu_mode) return;

    // Ensure menu structure is built
    if (root_menu.empty()) {
        build_menu_structure();
    }

    if (editing_setting && current_editing_item) {
        if (current_editing_item->type == MenuItemType::SETTING_DOUBLE) {
            double current = gctx.settings_manager->Get(current_editing_item->setting_key);
            double new_value = std::max(current - current_editing_item->step, current_editing_item->min_value);
            gctx.settings_manager->Set(current_editing_item->setting_key, new_value);
        } else if (current_editing_item->type == MenuItemType::SETTING_STRING) {
            // Handle string editing - move cursor down in character selection
        }
        return;
    }

    int& current_selection = selection_stack.back();
    std::vector<MenuItem>* current_menu = menu_stack.back();
    if (current_selection < static_cast<int>(current_menu->size()) - 1) {
        current_selection++;
    } else {
        current_selection = 0;
    }
}

void MenuSystem::handle_select() {
    if (!in_menu_mode) return;

    // Ensure menu structure is built
    if (root_menu.empty()) {
        build_menu_structure();
    }

    if (editing_setting) {
        editing_setting = false;
        current_editing_item = nullptr;
        return;
    }

    std::vector<MenuItem>* current_menu = menu_stack.back();
    int current_selection = selection_stack.back();

    if (current_selection < static_cast<int>(current_menu->size())) {
        execute_menu_item((*current_menu)[current_selection]);
    }
}

void MenuSystem::handle_back() {
    if (!in_menu_mode) return;

    if (editing_setting) {
        editing_setting = false;
        current_editing_item = nullptr;
        return;
    }

    navigate_back();
}

void MenuSystem::execute_menu_item(const MenuItem& item) {
    switch (item.type) {
    case MenuItemType::ACTION:
        if (item.action) {
            item.action();
        }
        break;

    case MenuItemType::SETTING_DOUBLE:
    case MenuItemType::SETTING_STRING:
        editing_setting = true;
        current_editing_item = const_cast<MenuItem*>(&item);
        break;

    case MenuItemType::SUBMENU:
        menu_stack.push_back(const_cast<std::vector<MenuItem>*>(&item.submenu_items));
        selection_stack.push_back(0);
        breadcrumb_stack.push_back(item.name);  // Add submenu name to breadcrumbs
        break;

    case MenuItemType::BACK:
        navigate_back();
        break;
    }
}

void MenuSystem::navigate_back() {
    if (menu_stack.size() > 1) {
        menu_stack.pop_back();
        selection_stack.pop_back();
        breadcrumb_stack.pop_back();  // Remove breadcrumb entry
    } else {
        in_menu_mode = false;
        // Reset breadcrumb to root when exiting menu
        breadcrumb_stack.clear();
        breadcrumb_stack.push_back("Menu");
    }
}

std::string MenuSystem::build_breadcrumb_path() const {
    if (breadcrumb_stack.empty()) {
        return "Menu";
    }
    
    std::string path;
    for (size_t i = 0; i < breadcrumb_stack.size(); ++i) {
        if (i > 0) {
            path += " > ";
        }
        path += breadcrumb_stack[i];
    }
    
    // Truncate if too long for display (assuming 6px font width and some padding)
    int display_width = u8g2_GetDisplayWidth(u8g2);
    int max_chars = (display_width - 4) / 6;  // Rough estimation for 6x10 font
    
    if (static_cast<int>(path.length()) > max_chars && max_chars > 6) {
        path = "..." + path.substr(path.length() - max_chars + 3);
    }
    
    return path;
}

void MenuSystem::draw() {
    if (!in_menu_mode) return;

    // Ensure menu structure is built
    if (root_menu.empty()) {
        build_menu_structure();
    }

    std::vector<MenuItem>* current_menu = menu_stack.back();
    int current_selection = selection_stack.back();

    if (editing_setting && current_editing_item) {
        draw_setting_editor(*current_editing_item);
    } else {
        draw_menu_items(*current_menu, current_selection);
    }
}

void MenuSystem::draw_menu_items(const std::vector<MenuItem>& items, int selected_index) {
    u8g2_ClearBuffer(u8g2);

    u8g2_SetFont(u8g2, u8g2_font_6x10_tr);
    u8g2_SetFontRefHeightText(u8g2);
    u8g2_SetFontPosTop(u8g2);

    int display_height = u8g2_GetDisplayHeight(u8g2);
    int font_height = u8g2_GetMaxCharHeight(u8g2) + 1;
    int max_visible_items = (display_height - 10) / font_height;

    // Calculate scroll offset
    int scroll_offset = 0;
    if (selected_index >= max_visible_items) {
        scroll_offset = selected_index - max_visible_items + 1;
    }

    // Draw title bar
    u8g2_DrawBox(u8g2, 0, 0, u8g2_GetDisplayWidth(u8g2), font_height);
    u8g2_SetDrawColor(u8g2, 0);
    std::string breadcrumb = build_breadcrumb_path();
    u8g2_DrawStr(u8g2, 2, 1, breadcrumb.c_str());
    u8g2_SetDrawColor(u8g2, 1);

    // Draw menu items
    for (int i = 0; i < max_visible_items && (i + scroll_offset) < static_cast<int>(items.size()); i++) {
        int item_index = i + scroll_offset;
        int y_pos = 13 + i * font_height;

        if (item_index == selected_index) {
            u8g2_DrawBox(u8g2, 0, y_pos - 1, u8g2_GetDisplayWidth(u8g2), font_height);
            u8g2_SetDrawColor(u8g2, 0);
        }

        const MenuItem& item = items[item_index];

        // Use static buffer to avoid repeated string allocations on stack
        static char display_buffer[64];
        strncpy(display_buffer, item.name.c_str(), sizeof(display_buffer) - 1);
        display_buffer[sizeof(display_buffer) - 1] = '\0';

        // Add value display for settings
        if (item.type == MenuItemType::SETTING_DOUBLE && item.setting_key) {
            double value = gctx.settings_manager->Get(item.setting_key);
            char value_str[16];
            snprintf(value_str, sizeof(value_str), ": %.2f", value);
            strncat(display_buffer, value_str, sizeof(display_buffer) - strlen(display_buffer) - 1);
        } else if (item.type == MenuItemType::SETTING_STRING && item.setting_key) {
            std::string value = gctx.settings_manager->GetString(item.setting_key);
            if (value.length() > 0 && (strlen(display_buffer) + value.length() + 3) < sizeof(display_buffer)) {
                strcat(display_buffer, ": ");
                strncat(display_buffer, value.c_str(), sizeof(display_buffer) - strlen(display_buffer) - 1);
            }
        } else if (item.type == MenuItemType::ACTION && item.display_text_callback) {
            // Use display_text_callback for dynamic action text display
            std::string dynamic_text = item.display_text_callback();
            strncat(display_buffer, dynamic_text.c_str(), sizeof(display_buffer) - strlen(display_buffer) - 1);
        }

        u8g2_DrawStr(u8g2, 2, y_pos, display_buffer);

        if (item_index == selected_index) {
            u8g2_SetDrawColor(u8g2, 1);
        }
    }

    // Draw scroll indicator if needed
    if (items.size() > max_visible_items) {
        int scroll_bar_height = display_height - 13;
        int scroll_thumb_height = std::max(4, scroll_bar_height * max_visible_items / static_cast<int>(items.size()));
        int scroll_thumb_pos = 13 + (scroll_bar_height - scroll_thumb_height) * scroll_offset /
            std::max(1, static_cast<int>(items.size()) - max_visible_items);

        u8g2_DrawLine(u8g2, u8g2_GetDisplayWidth(u8g2) - 2, 13,
            u8g2_GetDisplayWidth(u8g2) - 2, display_height - 1);
        u8g2_DrawBox(u8g2, u8g2_GetDisplayWidth(u8g2) - 3, scroll_thumb_pos, 2, scroll_thumb_height);
    }
}

void MenuSystem::draw_setting_editor(const MenuItem& item) {
    u8g2_ClearBuffer(u8g2);

    u8g2_SetFont(u8g2, u8g2_font_6x10_tr);
    u8g2_SetFontRefHeightText(u8g2);
    u8g2_SetFontPosTop(u8g2);

    // Draw title with breadcrumb
    u8g2_DrawBox(u8g2, 0, 0, u8g2_GetDisplayWidth(u8g2), u8g2_GetMaxCharHeight(u8g2) + 1);
    u8g2_SetDrawColor(u8g2, 0);
    std::string breadcrumb = build_breadcrumb_path() + " > " + item.name;
    // Truncate breadcrumb if too long (using similar logic as breadcrumb_path)
    int display_width = u8g2_GetDisplayWidth(u8g2);
    int max_chars = (display_width - 4) / 6;  // Rough estimation for 6x10 font
    
    if (static_cast<int>(breadcrumb.length()) > max_chars && max_chars > 6) {
        breadcrumb = "..." + breadcrumb.substr(breadcrumb.length() - max_chars + 3);
    }
    u8g2_DrawStr(u8g2, 2, 1, breadcrumb.c_str());
    u8g2_SetDrawColor(u8g2, 1);

    if (item.type == MenuItemType::SETTING_DOUBLE) {
        double current_value = gctx.settings_manager->Get(item.setting_key);

        // Draw current value
        char value_str[32];
        snprintf(value_str, sizeof(value_str), "Value: %.3f", current_value);
        u8g2_DrawStr(u8g2, 2, 15, value_str);

        // Draw range
        char range_str[64];
        snprintf(range_str, sizeof(range_str), "Range: %.2f - %.2f", item.min_value, item.max_value);
        u8g2_DrawStr(u8g2, 2, 25, range_str);

        // Draw step
        char step_str[32];
        snprintf(step_str, sizeof(step_str), "Step: %.3f", item.step);
        u8g2_DrawStr(u8g2, 2, 35, step_str);

        // Draw instructions with smaller font
        u8g2_SetFont(u8g2, u8g2_font_4x6_tr);  // Smaller font for instructions
        u8g2_DrawStr(u8g2, 2, 48, "Up/Down: Change");
        u8g2_DrawStr(u8g2, 2, 56, "Select: Confirm");
        u8g2_SetFont(u8g2, u8g2_font_6x10_tr);  // Restore normal font

    } else if (item.type == MenuItemType::SETTING_STRING) {
        // Use a static buffer to avoid large string operations on stack
        static char current_value_buffer[64];
        std::string current_value = gctx.settings_manager->GetString(item.setting_key);
        strncpy(current_value_buffer, current_value.c_str(), sizeof(current_value_buffer) - 1);
        current_value_buffer[sizeof(current_value_buffer) - 1] = '\0';

        // Draw current value
        u8g2_DrawStr(u8g2, 2, 15, "Value:");
        u8g2_DrawStr(u8g2, 2, 25, current_value_buffer);

        // Draw instructions with smaller font
        u8g2_SetFont(u8g2, u8g2_font_4x6_tr);  // Smaller font for instructions
        u8g2_DrawStr(u8g2, 2, 40, "Edit not impl.");
        u8g2_DrawStr(u8g2, 2, 48, "Select: Confirm");
        u8g2_SetFont(u8g2, u8g2_font_6x10_tr);  // Restore normal font
    }
}
