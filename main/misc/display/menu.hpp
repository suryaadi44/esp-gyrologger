#pragma once

#include <vector>
#include <string>
#include <functional>

extern "C" {
#include "u8g2.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
}

enum class MenuItemType {
    ACTION,
    SETTING_DOUBLE,
    SETTING_STRING,
    SUBMENU,
    BACK
};

struct MenuItem {
    std::string name;
    MenuItemType type;
    std::function<void()> action;
    const char* setting_key = nullptr;
    double min_value = 0.0;
    double max_value = 100.0;
    double step = 1.0;
    std::vector<MenuItem> submenu_items;
    
    MenuItem(const std::string& n, MenuItemType t, std::function<void()> a = nullptr)
        : name(n), type(t), action(a) {}
    
    MenuItem(const std::string& n, const char* key, double min_val, double max_val, double step_val = 1.0)
        : name(n), type(MenuItemType::SETTING_DOUBLE), setting_key(key), 
          min_value(min_val), max_value(max_val), step(step_val) {}
    
    MenuItem(const std::string& n, const char* key)
        : name(n), type(MenuItemType::SETTING_STRING), setting_key(key) {}
    
    MenuItem(const std::string& n, std::vector<MenuItem> items)
        : name(n), type(MenuItemType::SUBMENU), submenu_items(std::move(items)) {}
};

class MenuSystem {
public:
    MenuSystem(u8g2_t* display);
    void init();
    void handle_up();
    void handle_down();
    void handle_select();
    void handle_back();
    void draw();
    bool is_in_menu() const { return in_menu_mode; }
    void set_menu_mode(bool enabled) { in_menu_mode = enabled; }

private:
    void build_menu_structure();
    void draw_menu_items(const std::vector<MenuItem>& items, int selected_index);
    void draw_setting_editor(const MenuItem& item);
    void execute_menu_item(const MenuItem& item);
    void navigate_back();
    
    u8g2_t* u8g2;
    std::vector<MenuItem> root_menu;
    std::vector<std::vector<MenuItem>*> menu_stack;
    std::vector<int> selection_stack;
    bool in_menu_mode = false;
    bool editing_setting = false;
    MenuItem* current_editing_item = nullptr;
    std::string string_buffer;
    int string_cursor_pos = 0;
};

extern MenuSystem* g_menu_system;
