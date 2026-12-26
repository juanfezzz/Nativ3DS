# melonDS's FAT card, made from the console's SD card (a copy of FATStorage.cpp in the build folder):
# - what only a 3DS uses stays out of it: with it the card would be gigabytes, copied when it is made;
# - no file on it is replaced by the program that starts;
# - it is made again, bigger, when the games no longer fit (melonDS keeps the first size for ever).
file(READ "${MELONDS}/src/FATStorage.cpp" fat)
function(change from to)
    string(FIND "${fat}" "${from}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "FATStorage.cpp is not the one known: ${from}")
    endif()
    string(REPLACE "${from}" "${to}" fat "${fat}")
    set(fat "${fat}" PARENT_SCOPE)
endfunction()
change("bool FATStorage::ImportDirectory(const std::string& sourcedir)
{" "// what a DS has no use for, in the first folder of the console's SD card
static bool OnlyFor3DS(const fs::directory_entry& entry)
{
    std::string name = entry.path().filename().u8string();
    for (char& c : name) c = tolower((unsigned char)c);
    if (entry.is_directory())
    {
        for (const char* skip : {\"nintendo 3ds\", \"3ds\", \"cias\", \"luma\", \"dcim\", \"screenshots\", \"themes\", \"splashes\", \"badges\", \"fbi\", \"gm9\", \"private\"})
            if (name == skip) return true;
        return false;
    }
    for (const char* skip : {\".cia\", \".3ds\", \".cci\", \".cxi\", \".3dsx\", \".3gx\", \".firm\", \".7z\", \".zip\", \".rar\"})
        if (name.size() > strlen(skip) && name.compare(name.size() - strlen(skip), std::string::npos, skip) == 0) return true;
    return entry.is_regular_file() && entry.file_size() > 0x20000000ULL; // more than the largest DS card
}

bool FATStorage::ImportDirectory(const std::string& sourcedir)
{")
change("    for (auto& entry : fs::recursive_directory_iterator(fs::u8path(sourcedir)))
    {
" "    for (auto it = fs::recursive_directory_iterator(fs::u8path(sourcedir), fs::directory_options::skip_permission_denied); it != fs::recursive_directory_iterator(); ++it)
    {
        const auto& entry = *it;
        if (OnlyFor3DS(entry)) { if (it.depth() == 0 || !entry.is_directory()) { it.disable_recursion_pending(); continue; } }
")
change("    for (auto& entry : fs::recursive_directory_iterator(sourcedir))
    {
" "    for (auto it = fs::recursive_directory_iterator(sourcedir, fs::directory_options::skip_permission_denied); it != fs::recursive_directory_iterator(); ++it)
    {
        const auto& entry = *it;
        if (OnlyFor3DS(entry)) { if (it.depth() == 0 || !entry.is_directory()) { it.disable_recursion_pending(); continue; } }
")
change("u64 FATStorage::GetDirectorySize(" "static bool OnlyFor3DS(const fs::directory_entry& entry);
u64 FATStorage::GetDirectorySize(")
change("        else if (size > 0 && size != FileSize)
        {
            needformat = true;
        }" "        else if (size > 0 && size != FileSize)
        {
            needformat = true;
        }
        else if (hasdir && GetDirectorySize(fs::u8path(*sourcedir)) + 0x2000000ULL > FileSize)
        {
            needformat = true;
        }")
# the program that starts is already on the card: melonDS wrote its own copy, changed, over the person's file
change("    prefixedPath += path;
    FF_FIL file;
    res = f_open(&file, prefixedPath.c_str(), FA_CREATE_ALWAYS | FA_WRITE);" "    prefixedPath += path;
    FF_FILINFO there;
    if (f_stat(prefixedPath.c_str(), &there) == FR_OK)
    {
        f_unmount(\"0:\");
        ff_disk_close();
        return true;
    }
    FF_FIL file;
    res = f_open(&file, prefixedPath.c_str(), FA_CREATE_ALWAYS | FA_WRITE);")
file(WRITE "${CMAKE_BINARY_DIR}/FATStorage.cpp" "${fat}")
get_target_property(sources core SOURCES)
list(REMOVE_ITEM sources FATStorage.cpp)
set_target_properties(core PROPERTIES SOURCES "${sources}")
target_sources(core PRIVATE "${CMAKE_BINARY_DIR}/FATStorage.cpp")
target_include_directories(core PRIVATE "${MELONDS}/src")
