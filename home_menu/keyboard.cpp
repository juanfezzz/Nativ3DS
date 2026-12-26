// The software keyboard (library applet 0x401) of the programs run here: a small Windows dialog with
// the program's hint, in place of the console's keyboard applet. HOME_KEYBOARD_TEXT answers it without
// a dialog (unattended tests). APT's StartLibraryApplet (home_menu/prepare_runtime.py, services())
// writes the text where the program reads it.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace hle {
namespace {

constexpr int ID_HINT = 100, ID_TEXT = 101;

struct Prompt {
    std::wstring hint, text;
    unsigned max_length = 0;
};

// a dialog template in memory: DLGTEMPLATE, then its items, each DWORD-aligned
class Template {
public:
    void dialog(DWORD style, short items, short w, short h, const wchar_t *title) {
        align(4);
        DLGTEMPLATE t{style, 0, WORD(items), 0, 0, w, h};
        put(&t, sizeof t);
        word(0), word(0); // no menu, the default class
        text(title);
        word(9), text(L"Segoe UI"); // DS_SETFONT
    }
    void item(DWORD style, short x, short y, short w, short h, WORD id, WORD cls, const wchar_t *caption) {
        align(4);
        DLGITEMTEMPLATE t{style | WS_CHILD | WS_VISIBLE, 0, x, y, w, h, id};
        put(&t, sizeof t);
        word(0xFFFF), word(cls); // a predefined class: 0x80 button, 0x81 edit, 0x82 static
        text(caption);
        word(0); // no creation data
    }
    const DLGTEMPLATE *get() const { return reinterpret_cast<const DLGTEMPLATE *>(bytes.data()); }

private:
    std::vector<WORD> bytes;
    void align(size_t to) {
        while ((bytes.size() * sizeof(WORD)) % to) bytes.push_back(0);
    }
    void put(const void *p, size_t n) {
        const WORD *w = static_cast<const WORD *>(p);
        bytes.insert(bytes.end(), w, w + n / sizeof(WORD));
    }
    void word(WORD w) { bytes.push_back(w); }
    void text(const wchar_t *s) {
        for (; *s; s++) bytes.push_back(WORD(*s));
        bytes.push_back(0);
    }
};

INT_PTR CALLBACK proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    Prompt *p = reinterpret_cast<Prompt *>(GetWindowLongPtrW(dlg, DWLP_USER));
    switch (msg) {
    case WM_INITDIALOG:
        p = reinterpret_cast<Prompt *>(lp);
        SetWindowLongPtrW(dlg, DWLP_USER, lp);
        SetDlgItemTextW(dlg, ID_HINT, p->hint.empty() ? L"Escribe el texto:" : p->hint.c_str());
        SetDlgItemTextW(dlg, ID_TEXT, p->text.c_str());
        if (p->max_length) SendDlgItemMessageW(dlg, ID_TEXT, EM_LIMITTEXT, p->max_length, 0);
        SendDlgItemMessageW(dlg, ID_TEXT, EM_SETSEL, 0, -1);
        SetWindowPos(dlg, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        SetForegroundWindow(dlg);
        SetFocus(GetDlgItem(dlg, ID_TEXT));
        return FALSE; // the focus is set
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK) {
            wchar_t buffer[512] = {};
            GetDlgItemTextW(dlg, ID_TEXT, buffer, 512);
            p->text = buffer;
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if (LOWORD(wp) == IDCANCEL) {
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

std::wstring widen(const std::u16string &s) { return std::wstring(s.begin(), s.end()); }

} // namespace

// The text typed for a program's keyboard (UTF-16); false: cancelled
bool keyboard_text(const std::u16string &hint, const std::u16string &initial, unsigned max_length, std::u16string &text) {
    if (const char *env = std::getenv("HOME_KEYBOARD_TEXT")) {
        int n = MultiByteToWideChar(CP_UTF8, 0, env, -1, nullptr, 0);
        std::wstring w(size_t(n > 0 ? n - 1 : 0), L'\0');
        if (n > 1) MultiByteToWideChar(CP_UTF8, 0, env, -1, w.data(), n);
        if (max_length && w.size() > max_length) w.resize(max_length);
        text.assign(w.begin(), w.end());
        return true;
    }
    Prompt p{widen(hint), widen(initial), max_length};
    Template t;
    t.dialog(DS_MODALFRAME | DS_CENTER | DS_SETFONT | WS_POPUP | WS_CAPTION | WS_SYSMENU, 4, 220, 66, L"Teclado");
    t.item(SS_LEFT, 8, 7, 204, 18, ID_HINT, 0x82, L"");
    t.item(ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 8, 26, 204, 13, ID_TEXT, 0x81, L"");
    t.item(BS_DEFPUSHBUTTON | WS_TABSTOP, 106, 46, 50, 14, IDOK, 0x80, L"Aceptar");
    t.item(BS_PUSHBUTTON | WS_TABSTOP, 162, 46, 50, 14, IDCANCEL, 0x80, L"Cancelar");
    if (DialogBoxIndirectParamW(GetModuleHandleW(nullptr), t.get(), nullptr, proc, reinterpret_cast<LPARAM>(&p)) != IDOK)
        return false;
    text.assign(p.text.begin(), p.text.end());
    return true;
}

} // namespace hle
