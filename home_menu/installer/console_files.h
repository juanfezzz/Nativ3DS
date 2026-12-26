#pragma once
// Where the files of the user's own console are: Azahar's or AzaharPlus' folder, looked for without asking, or the
// one chosen in Windows' own dialogs. It only looks at which titles are there; it reads and changes nothing.
#include <windows.h>

#include <commctrl.h>
#include <shlobj.h>

#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <optional>
#include <string>

struct ConsoleFiles {
    std::filesystem::path titles; // <nand>/00000000000000000000000000000000/title
    std::string from;             // "Azahar", "AzaharPlus", or nothing: chosen by hand
    bool has(const wchar_t *category, std::initializer_list<const wchar_t *> ids) const { // any region's
        std::error_code e;
        for (const wchar_t *id : ids)
            for (const auto &f : std::filesystem::directory_iterator(titles / category / id / "content", e))
                if (f.path().extension() == ".app") return true;
        return false;
    }
    // the American console's: the HOME Menu this knows
    bool menu() const { return has(L"00040030", {L"00008f02"}); }
    bool settings() const { return has(L"00040010", {L"00021000"}); }
    bool mii() const { return has(L"00040010", {L"00021700"}); }
    bool font() const { return has(L"0004009b", {L"00014002"}); }
    bool applets() const { return has(L"00040030", {L"0000c802"}) && has(L"00040030", {L"0000c502"}); }
    bool another_region() const { return has(L"00040030", {L"00009802", L"00008202", L"0000a902", L"0000b102"}); }
    std::filesystem::path keys() const { // the emulator's file of them, beside its console
        std::error_code e;
        std::filesystem::path f = titles;
        for (int i = 0; i < 4 && f.has_relative_path(); ++i, f = f.parent_path())
            for (const wchar_t *name : {L"sysdata/aes_keys.txt", L"aes_keys.txt"})
                if (std::filesystem::is_regular_file(f / name, e)) return f / name;
        return {};
    }
    bool encrypted() const { // as they come from a console
        std::error_code e;
        for (const auto &f : std::filesystem::directory_iterator(titles / L"00040030/00008f02/content", e)) {
            unsigned char head[0x200] = {};
            if (f.path().extension() == ".app" && std::ifstream(f.path(), std::ios::binary).read(reinterpret_cast<char *>(head), sizeof head) && !(head[0x18F] & 4)) return true;
        }
        return false;
    }
    enum Problem { NONE, NOT_THERE, REGION, INCOMPLETE, KEYS };
    Problem problem() const {
        if (!menu()) return another_region() ? REGION : NOT_THERE;
        if (!settings() || !font()) return INCOMPLETE;
        return encrypted() && keys().empty() ? KEYS : NONE;
    }
};

inline std::optional<ConsoleFiles> console_files_in(const std::filesystem::path &folder, const std::string &from = {}) {
    for (const wchar_t *inside : {L"", L"nand", L"user/nand"})
        for (const wchar_t *id : {L"00000000000000000000000000000000/title", L"title"})
            if (ConsoleFiles f{folder / inside / id, from}; f.menu() || f.another_region()) return f;
    return {};
}

inline std::optional<ConsoleFiles> find_console_files() {
    const wchar_t *data = _wgetenv(L"APPDATA");
    if (data)
        for (const char *name : {"AzaharPlus", "Azahar"})
            if (auto f = console_files_in(std::filesystem::path(data) / name, name); f && !f->problem()) return f;
    return {};
}

// Windows' own notice and folder dialog, until the folder is right or the user gives up
inline std::optional<ConsoleFiles> ask_for_console_files(int language) {
    struct Words { const wchar_t *title, *text, *choose, *wrong, *wrong_text, *again, *region, *incomplete, *keys; };
    static const Words all[] = {
        {L"Selecciona tus archivos de Nintendo 3DS", L"No se han encontrado en este PC. Elige la carpeta donde los tienes, por ejemplo la de Azahar o AzaharPlus.", L"Seleccionar carpeta", L"Los archivos no están en esa carpeta", L"Debe contener el menú HOME de tu Nintendo 3DS.", L"Elegir otra carpeta",
            L"Son de otra región. De momento hacen falta los de una Nintendo 3DS americana.", L"Están incompletos: falta la Configuración de la consola o su letra.", L"Están cifrados y falta el archivo aes_keys.txt junto a ellos, en la carpeta sysdata."},
        {L"Select your Nintendo 3DS files", L"They were not found on this PC. Choose the folder they are in, for example Azahar's or AzaharPlus'.", L"Select folder", L"The files are not in that folder", L"It must contain the HOME Menu of your Nintendo 3DS.", L"Choose another folder",
            L"They are from another region. For now, those of an American Nintendo 3DS are needed.", L"They are incomplete: System Settings or the system's font is missing.", L"They are encrypted, and aes_keys.txt is missing beside them, in the sysdata folder."},
        {L"Sélectionnez vos fichiers Nintendo 3DS", L"Ils sont introuvables sur ce PC. Choisissez leur dossier, par exemple celui d'Azahar ou d'AzaharPlus.", L"Sélectionner un dossier", L"Les fichiers ne sont pas dans ce dossier", L"Il doit contenir le menu HOME de votre Nintendo 3DS.", L"Choisir un autre dossier",
            L"Ils viennent d'une autre région. Pour l'instant, il faut ceux d'une Nintendo 3DS américaine.", L"Ils sont incomplets : il manque les Paramètres de la console ou sa police.", L"Ils sont chiffrés et il manque aes_keys.txt à côté, dans le dossier sysdata."},
        {L"Selecione seus arquivos do Nintendo 3DS", L"Eles não foram encontrados neste PC. Escolha a pasta onde estão, por exemplo a do Azahar ou do AzaharPlus.", L"Selecionar pasta", L"Os arquivos não estão nessa pasta", L"Ela deve conter o menu HOME do seu Nintendo 3DS.", L"Escolher outra pasta",
            L"São de outra região. Por enquanto, são necessários os de um Nintendo 3DS americano.", L"Estão incompletos: faltam as Configurações do console ou a fonte.", L"Estão criptografados e falta o arquivo aes_keys.txt junto deles, na pasta sysdata."}};
    const Words &w = all[language];
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    for (ConsoleFiles::Problem wrong = ConsoleFiles::NONE;;) {
        const TASKDIALOG_BUTTON button{IDOK, wrong ? w.again : w.choose};
        TASKDIALOGCONFIG c{};
        c.cbSize = sizeof c, c.hInstance = GetModuleHandleW(nullptr), c.pszWindowTitle = L"Nativ3DS";
        c.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION;
        c.pszMainIcon = wrong ? TD_WARNING_ICON : TD_INFORMATION_ICON;
        c.pszMainInstruction = wrong > ConsoleFiles::NOT_THERE ? w.title : wrong ? w.wrong : w.title;
        c.pszContent = wrong == ConsoleFiles::REGION ? w.region : wrong == ConsoleFiles::INCOMPLETE ? w.incomplete : wrong == ConsoleFiles::KEYS ? w.keys : wrong ? w.wrong_text : w.text;
        c.pButtons = &button, c.cButtons = 1, c.dwCommonButtons = TDCBF_CANCEL_BUTTON, c.nDefaultButton = IDOK;
        int pressed = 0;
        if (FAILED(TaskDialogIndirect(&c, &pressed, nullptr, nullptr)) || pressed != IDOK) return {};
        IFileOpenDialog *d = nullptr;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) return {};
        DWORD options = 0;
        d->GetOptions(&options), d->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM), d->SetTitle(w.title);
        IShellItem *item = nullptr;
        if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_RoamingAppData, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&item)))) d->SetDefaultFolder(item), item->Release();
        std::filesystem::path chosen;
        if (SUCCEEDED(d->Show(nullptr)) && SUCCEEDED(d->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) chosen = path, CoTaskMemFree(path);
            item->Release();
        }
        d->Release();
        wrong = ConsoleFiles::NONE;
        if (chosen.empty()) continue; // the folder dialog was closed: the notice again
        const auto f = console_files_in(chosen);
        wrong = f ? f->problem() : ConsoleFiles::NOT_THERE;
        if (!wrong) return f;
    }
}

inline int windows_language() { // of the installer's four
    switch (PRIMARYLANGID(GetUserDefaultUILanguage())) {
    case LANG_SPANISH: return 0;
    case LANG_FRENCH: return 2;
    case LANG_PORTUGUESE: return 3;
    default: return 1;
    }
}
