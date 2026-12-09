// MODS: each folder in the mods folder is a mod laid out like the game's files, in its files folder when it has one,
// and files straight in the mods folder come after every mod. Every file the game reads goes through File_Find, so a
// mod's file is handed over as a loose file on the mods drive, ahead of the packfiles and the disc. When two mods hold
// the same file the one first by name wins. A mod's strings can outgrow the game's fixed strings pool, so what the
// pool cannot hold comes from system memory
#include "common/mods.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

#include "app/app.h"
#include "core/log.h"
#include "xdk/hle.h"

namespace fs = std::filesystem;
using namespace kernel;

namespace {

// File_Find's record of where a file comes from, as it fills it for a loose file
constexpr uint32_t kRecordSource = 0x0;
constexpr uint32_t kRecordSourceData = 0x4;
constexpr uint32_t kRecordPath = 0x8;
constexpr uint32_t kRecordSize = 0x108;
constexpr uint32_t kRecordPackfile = 0x10C;
constexpr uint32_t kSourceLoose = 0;
constexpr size_t kPathMax = 0xFF;  // the record path's room, terminator included
constexpr size_t kNameMax = 0x100;  // the open's copy of the name

constexpr char kDrive[] = "mods:";

// the strings table: its text, then its buckets and their count
constexpr uint32_t kStringsText = 0x0;
constexpr uint32_t kStringsBuckets = 0x8;
constexpr uint32_t kStringsBucketCount = 0xC;
constexpr uint32_t kBucketSize = 8;

struct ModFile {
    std::string path;  // on the mods drive
    uint32_t size;
};

// by path from the game's root, upper case
std::unordered_map<std::string, ModFile> g_files;

std::string Upper(std::string s) {
    for (char& c : s) c = char(std::toupper(uint8_t(c)));
    return s;
}

// a name the game reads as a path from its root, upper case; empty on another drive
std::string GamePath(std::string name) {
    std::replace(name.begin(), name.end(), '/', '\\');
    size_t colon = name.find(':');
    if (colon == std::string::npos) return Upper(name);
    std::string drive = Upper(name.substr(0, colon));
    if (drive != "D" && drive != "GAME") return {};
    size_t start = name.find_first_not_of('\\', colon + 1);
    return start == std::string::npos ? std::string() : Upper(name.substr(start));
}

// a file under a mod's files folder, unless an earlier mod has it
bool AddFile(const fs::path& mods, const fs::path& files, const fs::path& file) {
    std::error_code ec;
    std::string path = std::string(kDrive) + "\\" + fs::relative(file, mods, ec).string();
    if (path.size() >= kPathMax) {
        LOGE("mods: %s is too long a path for the game", path.c_str());
        return false;
    }
    std::string key = Upper(fs::relative(file, files, ec).string());
    return g_files.try_emplace(key, ModFile{path, uint32_t(fs::file_size(file, ec))}).second;
}

void IndexMod(const fs::path& mods, const fs::path& mod) {
    std::error_code ec;
    fs::path files = fs::is_directory(mod / "files", ec) ? mod / "files" : mod;
    int count = 0;
    for (const fs::directory_entry& e : fs::recursive_directory_iterator(files, ec))
        if (e.is_regular_file(ec)) count += AddFile(mods, files, e.path());
    LOGR("mods: %s, %d files", mod.filename().string().c_str(), count);
}

}  // namespace

namespace sr {

void LoadMods() {
    fs::path mods = app::ExeDir() / "mods";
    MountFolder("\\Device\\Mods", mods.string());
    CreateSymbolicLink(std::string("\\??\\") + kDrive, "\\Device\\Mods");
    std::error_code ec;
    std::vector<fs::path> folders;
    for (const fs::directory_entry& e : fs::directory_iterator(mods, ec))
        if (e.is_directory(ec)) folders.push_back(e.path());
    std::sort(folders.begin(), folders.end());
    for (const fs::path& mod : folders) IndexMod(mods, mod);
    int loose = 0;
    for (const fs::directory_entry& e : fs::directory_iterator(mods, ec))
        if (e.is_regular_file(ec)) loose += AddFile(mods, mods, e.path());
    if (loose) LOGR("mods: %d loose files", loose);
}

}  // namespace sr

PPC_EXTERN_FUNC(GUEST_ORIG(File_Find));

// (record, name), 1 when found
PPC_FUNC(GUEST(File_Find)) {
    auto it = g_files.find(GamePath(ReadCString(uint32_t(ctx.r[4]), kNameMax)));
    if (it == g_files.end()) {
        GUEST_ORIG(File_Find)(ctx, base);
        return;
    }
    uint32_t record = uint32_t(ctx.r[3]);
    const std::string& path = it->second.path;
    W32(record + kRecordSource, kSourceLoose);
    W32(record + kRecordSourceData, 0);
    for (size_t i = 0; i <= path.size(); i++) W8(record + kRecordPath + uint32_t(i), uint8_t(path.c_str()[i]));
    W32(record + kRecordSize, it->second.size);
    W32(record + kRecordPackfile, 0);
    ctx.r[3] = 1;
}

// (table, size) the strings text's room
PPC_EXTERN_FUNC(GUEST_ORIG(Strings_AllocText));

PPC_FUNC(GUEST(Strings_AllocText)) {
    uint32_t table = uint32_t(ctx.r[3]);
    uint32_t size = uint32_t(ctx.r[4]) + 1;
    GUEST_ORIG(Strings_AllocText)(ctx, base);
    if (R32(table + kStringsText)) return;
    W32(table + kStringsText, mem::AllocSystem(size));
    LOGR("mods: strings text past the game's pool, %u bytes", size);
}

// (table, count) the strings buckets, the count's next prime past twice it
PPC_EXTERN_FUNC(GUEST_ORIG(Strings_AllocBuckets));

PPC_FUNC(GUEST(Strings_AllocBuckets)) {
    uint32_t table = uint32_t(ctx.r[3]);
    GUEST_ORIG(Strings_AllocBuckets)(ctx, base);
    if (!table || R32(table + kStringsBuckets)) return;
    uint32_t bytes = R32(table + kStringsBucketCount) * kBucketSize;
    W32(table + kStringsBuckets, mem::AllocSystem(bytes));
    LOGR("mods: strings buckets past the game's pool, %u bytes", bytes);
}
