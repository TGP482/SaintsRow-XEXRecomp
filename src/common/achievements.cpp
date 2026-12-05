#include "common/achievements.h"

#include <algorithm>
#include <cstdio>
#include <iterator>

#include "xam/xam.h"

namespace sr::achievements {

namespace {

using options::Row;

// left off, the port has no Xbox Live: the TrueSkill ranks, the multiplayer wardrobe, co-op and ranked matches
constexpr uint16_t kOnlineIds[] = {5, 6, 7, 8, 18, 34, 36, 47, 48, 49, 50, 51};

std::vector<xam::Achievement> g_list;  // the SPA's order, single player only

const xam::Achievement* Find(const Row& row) {
    if (row.kind != Row::Value) return nullptr;
    for (const xam::Achievement& a : g_list) {
        if (a.id == row.id) return &a;
    }
    return nullptr;
}

bool Online(const xam::Achievement& a) {
    return std::find(std::begin(kOnlineIds), std::end(kOnlineIds), a.id) != std::end(kOnlineIds);
}

}  // namespace

void Refresh() {
    g_list = xam::Achievements();
    std::erase_if(g_list, Online);
}

std::vector<Row> Rows() {
    std::vector<Row> rows{{Row::Heading, 0, "SINGLE PLAYER"}};
    std::vector<const xam::Achievement*> list;
    for (const xam::Achievement& a : g_list) list.push_back(&a);
    std::stable_partition(list.begin(), list.end(), [](const xam::Achievement* a) { return a->unlocked != 0; });
    for (const xam::Achievement* a : list) rows.push_back({Row::Value, a->id, a->name.c_str()});
    return rows;
}

std::string Value(const Row& row) {
    if (const xam::Achievement* a = Find(row)) return a->unlocked ? "UNLOCKED" : "LOCKED";
    int earned = 0;
    int total = int(g_list.size());
    for (const xam::Achievement& a : g_list) {
        if (a.unlocked) earned++;
    }
    char text[32];
    std::snprintf(text, sizeof(text), "%d / %d (%d%%)", earned, total, total ? earned * 100 / total : 0);
    return text;
}

std::string Description(const Row& row) {
    const xam::Achievement* a = Find(row);
    if (!a) return {};
    bool hidden = !a->unlocked && !a->locked_description.empty();
    return hidden ? a->locked_description : a->description;
}

uint32_t Image(const Row& row) {
    const xam::Achievement* a = Find(row);
    return a ? a->image : 0;
}

bool Locked(const Row& row) {
    const xam::Achievement* a = Find(row);
    return a && !a->unlocked;
}

void Reset() {
    xam::ResetAchievements();
    Refresh();
}

}  // namespace sr::achievements
