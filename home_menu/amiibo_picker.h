#pragma once
// The amiibo picker (the host, F6, or by itself when a program starts looking for an amiibo; see
// nfc.cpp): a small window with the user's amiibo (<data>/amiibo/*.bin) and, to make new ones, the
// list of dist/amiibo-list.txt (tools/amiibo_list.py). A new one is written as a real dump with the
// console's keys (amiibo.cpp), like an app that writes a blank tag; Wumiibo does the same on a console.
#include "amiibo.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cwctype>
#include <fstream>
#include <string>
#include <vector>

namespace amiibo_picker {

struct Choice {
    enum Kind { Cancel, Remove, Place } kind = Cancel;
    std::string path; // UTF-8, for Place
    std::string note; // what happened, for the log
};

namespace detail {

inline std::wstring wide(const std::string &s) {
    if (s.empty()) return {};
    std::wstring w(size_t(MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), int(w.size()));
    return w;
}

inline std::wstring lower(std::wstring s) {
    for (auto &c : s) c = wchar_t(std::towlower(c));
    return s;
}

struct Entry {
    std::wstring label;
    std::filesystem::path file; // an amiibo of the user's
    uint64_t id = 0;            // or one to make
    std::wstring name;
};

struct State {
    std::vector<Entry> all;
    std::vector<size_t> shown; // indices into all, as the list shows them
    std::filesystem::path current;
    Choice choice;
};

constexpr int ID_SEARCH = 100, ID_LIST = 101, ID_REMOVE = 103, ID_NOTE = 104;

inline void fill(HWND dlg, State &st) {
    wchar_t text[256] = {};
    GetDlgItemTextW(dlg, ID_SEARCH, text, 256);
    const std::wstring needle = lower(text);
    HWND list = GetDlgItem(dlg, ID_LIST);
    SendMessageW(list, WM_SETREDRAW, FALSE, 0);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    st.shown.clear();
    for (size_t i = 0; i < st.all.size(); i++) {
        if (!needle.empty() && lower(st.all[i].label).find(needle) == std::wstring::npos) continue;
        st.shown.push_back(i);
        SendMessageW(list, LB_ADDSTRING, 0, LPARAM(st.all[i].label.c_str()));
    }
    if (!st.shown.empty()) SendMessageW(list, LB_SETCURSEL, 0, 0);
    SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(list, nullptr, TRUE);
}

inline std::filesystem::path new_file(const std::wstring &name) {
    std::wstring base;
    for (wchar_t c : name) base += wcschr(L"\\/:*?\"<>|", c) ? L'_' : c;
    if (base.empty()) base = L"amiibo";
    const auto dir = amiibo::folder();
    std::filesystem::path p = dir / (base + L".bin");
    for (int n = 2; std::filesystem::exists(p); n++) p = dir / (base + L" " + std::to_wstring(n) + L".bin");
    return p;
}

inline bool take(HWND dlg, State &st) {
    const LRESULT sel = SendDlgItemMessageW(dlg, ID_LIST, LB_GETCURSEL, 0, 0);
    if (sel == LB_ERR || size_t(sel) >= st.shown.size()) return false;
    const Entry &e = st.all[st.shown[size_t(sel)]];
    std::filesystem::path file = e.file;
    if (file.empty()) { // a new one
        std::string why;
        if (!amiibo::keys_ready(&why)) {
            MessageBoxW(dlg, (L"No se puede crear: " + wide(why)).c_str(), L"amiibo", MB_ICONWARNING);
            return false;
        }
        file = new_file(e.name);
        if (!amiibo::save(file, amiibo::blank(e.id), why)) {
            MessageBoxW(dlg, (L"No se ha podido crear: " + wide(why)).c_str(), L"amiibo", MB_ICONWARNING);
            return false;
        }
        st.choice.note = "made " + amiibo::utf8(file.filename());
    }
    st.choice.kind = Choice::Place;
    st.choice.path = amiibo::utf8(file);
    return true;
}

inline INT_PTR CALLBACK proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    State *st = reinterpret_cast<State *>(GetWindowLongPtrW(dlg, DWLP_USER));
    switch (msg) {
    case WM_INITDIALOG:
        SetWindowLongPtrW(dlg, DWLP_USER, lp);
        st = reinterpret_cast<State *>(lp);
        fill(dlg, *st);
        EnableWindow(GetDlgItem(dlg, ID_REMOVE), !st->current.empty());
        SetDlgItemTextW(dlg, ID_NOTE, st->current.empty() ? L"No hay ningún amiibo en el lector."
                                                          : (L"En el lector: " + st->current.stem().wstring()).c_str());
        SetFocus(GetDlgItem(dlg, ID_SEARCH));
        return FALSE;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_SEARCH:
            if (HIWORD(wp) == EN_CHANGE) fill(dlg, *st);
            return TRUE;
        case ID_LIST:
            if (HIWORD(wp) == LBN_DBLCLK && take(dlg, *st)) EndDialog(dlg, 1);
            return TRUE;
        case IDOK:
            if (take(dlg, *st)) EndDialog(dlg, 1);
            return TRUE;
        case ID_REMOVE:
            st->choice.kind = Choice::Remove;
            EndDialog(dlg, 1);
            return TRUE;
        case IDCANCEL:
            EndDialog(dlg, 0);
            return TRUE;
        }
        break;
    case WM_CLOSE:
        EndDialog(dlg, 0);
        return TRUE;
    }
    return FALSE;
}

// a dialog template in memory (DLGTEMPLATE and its items, WORD-aligned, items DWORD-aligned)
struct Template {
    std::vector<WORD> w;
    void dword(DWORD v) { w.push_back(LOWORD(v)), w.push_back(HIWORD(v)); }
    void text(const wchar_t *s) {
        for (; *s; s++) w.push_back(WORD(*s));
        w.push_back(0);
    }
    void align() {
        if (w.size() % 2) w.push_back(0);
    }
    void item(DWORD style, short x, short y, short cx, short cy, WORD id, WORD cls, const wchar_t *title) {
        align();
        dword(style | WS_CHILD | WS_VISIBLE), dword(0);
        w.push_back(WORD(x)), w.push_back(WORD(y)), w.push_back(WORD(cx)), w.push_back(WORD(cy));
        w.push_back(id);
        w.push_back(0xFFFF), w.push_back(cls);
        text(title);
        w.push_back(0);
    }
};

} // namespace detail

// current: the amiibo on the reader now (UTF-8 path, or empty); list: dist/amiibo-list.txt
inline Choice pick(HWND owner, const std::string &current, const std::filesystem::path &list) {
    using namespace detail;
    State st;
    st.current = std::filesystem::u8path(current);
    std::error_code ec;
    std::vector<Entry> mine;
    for (const auto &f : std::filesystem::directory_iterator(amiibo::folder(), ec)) {
        if (f.path().extension() != ".bin") continue;
        Entry e;
        e.file = f.path();
        e.label = f.path().stem().wstring();
        if (!st.current.empty() && std::filesystem::equivalent(f.path(), st.current, ec)) e.label += L"   (en el lector)";
        mine.push_back(e);
    }
    std::sort(mine.begin(), mine.end(), [](const Entry &a, const Entry &b) { return lower(a.label) < lower(b.label); });
    st.all = mine;
    std::ifstream in(list);
    for (std::string line; std::getline(in, line);) {
        const auto t1 = line.find('\t'), t2 = line.find('\t', t1 + 1);
        if (t1 != 16 || t2 == std::string::npos) continue;
        Entry e;
        e.id = std::stoull(line.substr(0, 16), nullptr, 16);
        e.name = wide(line.substr(t1 + 1, t2 - t1 - 1));
        const std::wstring series = wide(line.substr(t2 + 1));
        e.label = L"Nuevo: " + e.name + (series.empty() ? L"" : L"  —  " + series);
        st.all.push_back(e);
    }

    Template t;
    t.dword(DS_MODALFRAME | DS_CENTER | DS_SETFONT | WS_POPUP | WS_CAPTION | WS_SYSMENU), t.dword(0);
    t.w.push_back(7); // items
    t.w.push_back(0), t.w.push_back(0), t.w.push_back(300), t.w.push_back(232);
    t.w.push_back(0), t.w.push_back(0);
    t.text(L"amiibo — lector NFC");
    t.w.push_back(9);
    t.text(L"Segoe UI");
    t.item(SS_LEFT, 7, 8, 30, 10, 0xFFFF, 0x0082, L"Buscar:");
    t.item(ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP, 38, 6, 255, 13, ID_SEARCH, 0x0081, L"");
    t.item(LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_BORDER | WS_TABSTOP, 7, 24, 286, 170, ID_LIST, 0x0083, L"");
    t.item(SS_LEFT | SS_ENDELLIPSIS, 7, 198, 286, 10, ID_NOTE, 0x0082, L"");
    t.item(BS_PUSHBUTTON | WS_TABSTOP, 7, 211, 70, 15, ID_REMOVE, 0x0080, L"Quitar amiibo");
    t.item(BS_DEFPUSHBUTTON | WS_TABSTOP, 145, 211, 80, 15, IDOK, 0x0080, L"Poner en el lector");
    t.item(BS_PUSHBUTTON | WS_TABSTOP, 230, 211, 63, 15, IDCANCEL, 0x0080, L"Cancelar");
    t.align();
    DialogBoxIndirectParamW(GetModuleHandleW(nullptr), reinterpret_cast<LPCDLGTEMPLATEW>(t.w.data()), owner, proc, LPARAM(&st));
    return st.choice;
}

} // namespace amiibo_picker
