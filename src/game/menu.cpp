#include "menu.h"

#include <windows.h>

#include "cod2.h"

namespace menu {

bool readPtr(const void* addr, void** out) {
    __try {
        *out = *(void* const*)addr;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool readInt(const void* addr, int* out) {
    __try {
        *out = *(const int*)addr;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static const char* readStr(const void* addr) {
    void* p = nullptr;
    if (!readPtr(addr, &p) || !p) return nullptr;
    __try {
        volatile char c = *(const char*)p;  // probe
        (void)c;
        return (const char*)p;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

char* displayContext() {
    void* dc = nullptr;
    readPtr((void*)cod2::VAR_UI_DISPLAYCONTEXT, &dc);
    return (char*)dc;
}

int menuCount(char* dc) {
    int n = 0;
    if (!dc || !readInt(dc + DC_MENUCOUNT, &n) || n < 0 || n > MAX_MENUS) return 0;
    return n;
}

int openMenus(char* dc, char** out, int max) {
    int n = 0;
    if (!dc || !readInt(dc + DC_OPENCOUNT, &n) || n < 0 || n > MAX_OPEN_MENUS) return 0;
    if (n > max) n = max;
    for (int i = 0; i < n; i++)
        if (!readPtr(dc + DC_OPENMENUS + i * 4, (void**)&out[i]) || !out[i]) return i;
    return n;
}

const char* menuName(char* menuDef) { return readStr(menuDef + WINDOW_NAME); }
const char* itemName(char* item) { return readStr(item + WINDOW_NAME); }
const char* itemDvar(char* item) { return readStr(item + ITEM_DVAR); }

void setItemDvar(char* item, const char* dvarName) { *(const char**)(item + ITEM_DVAR) = dvarName; }

}  // namespace menu
