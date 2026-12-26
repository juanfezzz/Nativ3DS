#pragma once
// Which button of the taskbar a window belongs to. Without this Windows goes by the program's file, and gives every
// window of Nativ3DS.exe the icon of whichever shortcut of it it finds first (a game's, on the desktop).
#include <windows.h>
#include <propidl.h>
#include <propsys.h>
#include <shlobj.h>

#include <string>

namespace app_id {
inline const std::wstring LAUNCHER = L"Nativ3DS.Launcher", MENU = L"Nativ3DS.HomeMenu";
inline std::wstring game(const std::wstring &id) { return L"Nativ3DS.Game." + id; } // 16 figures

inline void of_this(const std::wstring &id) { SetCurrentProcessExplicitAppUserModelID(id.c_str()); }
inline void of_shortcut(IShellLinkW *link, const std::wstring &id) {
    static const GUID store_id = {0x886D8EEB, 0x8CF2, 0x4446, {0x8D, 0x02, 0xCD, 0xBA, 0x1D, 0xBD, 0xCF, 0x99}}; // IPropertyStore
    static const PROPERTYKEY key = {{0x9F4C2855, 0x9F79, 0x4B39, {0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3}}, 5}; // System.AppUserModel.ID
    IPropertyStore *store = nullptr;
    if (FAILED(link->QueryInterface(store_id, reinterpret_cast<void **>(&store)))) return;
    PROPVARIANT v{};
    v.vt = VT_LPWSTR, v.pwszVal = const_cast<wchar_t *>(id.c_str());
    if (SUCCEEDED(store->SetValue(key, v))) store->Commit();
    store->Release();
}
// the program's own icon (resource 1), in the window's title bar and in the taskbar
inline void icon(HWND window) {
    static const HICON big = HICON(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0));
    static const HICON small_ = HICON(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
    if (window && big) SendMessageW(window, WM_SETICON, ICON_BIG, LPARAM(big));
    if (window && small_) SendMessageW(window, WM_SETICON, ICON_SMALL, LPARAM(small_));
}
} // namespace app_id
