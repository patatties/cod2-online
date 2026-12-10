#pragma once
// Read/modify the loaded UI menus (menuDef/itemDef of the Quake 3 UI, CoD2 1.3 layout).
// Offsets verified on the 1.3 client; every access is guarded against bad pointers.
#include <stdint.h>

namespace menu {

constexpr int DC_MENUS        = 0x2C;   // menuDef_t* menus[128]
constexpr int DC_MENUCOUNT    = 0x22C;  // int
constexpr int MENU_ITEMCOUNT  = 0x218;  // int
constexpr int MENU_ITEMS      = 0x27C;  // itemDef_t** items
constexpr int WINDOW_NAME     = 0xC0;   // const char* name (menuDef and itemDef start with windowDef)
constexpr int ITEM_DVAR       = 0x2C0;  // const char* dvar
constexpr int MAX_MENUS       = 128;
constexpr int DC_OPENMENUS    = 0x230;  // menuDef_t* menuStack[16], bottom first (runtime 2026-12-10)
constexpr int DC_OPENCOUNT    = 0x270;  // int openMenuCount
constexpr int MAX_OPEN_MENUS  = 16;

char* displayContext();                  // UI display context, NULL before the UI is up
int menuCount(char* dc);
int openMenus(char* dc, char** out, int max);  // the open-menu stack (bottom first); returns the count
const char* menuName(char* menuDef);
const char* itemName(char* item);
const char* itemDvar(char* item);
void setItemDvar(char* item, const char* dvarName);  // pointer must stay valid forever

// Calls fn(menuDef, item) for every item of every loaded menu.
template <typename Fn>
void forEachItem(char* dc, Fn fn);

// ---- implementation helpers
bool readPtr(const void* addr, void** out);
bool readInt(const void* addr, int* out);

template <typename Fn>
void forEachItem(char* dc, Fn fn) {
    int count = menuCount(dc);
    for (int m = 0; m < count && m < MAX_MENUS; m++) {
        char* menuDef = nullptr;
        if (!readPtr(dc + DC_MENUS + m * 4, (void**)&menuDef) || !menuDef) continue;
        int items = 0;
        char** list = nullptr;
        if (!readInt(menuDef + MENU_ITEMCOUNT, &items) || !readPtr(menuDef + MENU_ITEMS, (void**)&list) || !list)
            continue;
        for (int i = 0; i < items && i < 512; i++) {
            char* item = nullptr;
            if (readPtr(list + i, (void**)&item) && item) fn(menuDef, item);
        }
    }
}

}  // namespace menu
