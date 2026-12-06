// Learns a style from each decoded level string given on the command line and reports timing and sizes.
// (Native stand-in for the game's object table: a rough list of common block ids; the mod uses the real one.)
// usage: learn_levels out_dir level1.txt level2.txt ...
#include "LevelData.hpp"
#include "Style.hpp"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <set>
#include <sstream>

using namespace dm;

int main(int argc, char** argv) {
    if (argc < 3) return 1;
    std::set<int> blocks = { 1, 2, 3, 4, 5, 6, 7, 40, 83, 467, 468, 469, 470, 471, 1203, 1204, 1205, 1206, 1338, 1339 };
    InfoFn info = [&](int id) -> ObjInfo {
        if (isTriggerId(id)) return { Kind::Trigger, 30, 30 };
        if (blocks.contains(id)) return { Kind::Solid, 30, 30 };
        if (id == 8 || id == 39 || id == 103) return { Kind::Hazard, 30, 30 };
        return { Kind::Deco, 30, 30 };
    };
    for (int i = 2; i < argc; ++i) {
        std::ifstream in(argv[i], std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        auto text = ss.str();
        auto t0 = std::chrono::steady_clock::now();
        auto level = parseLevelString(text);
        auto t1 = std::chrono::steady_clock::now();
        std::string name = argv[i];
        name = name.substr(name.find_last_of('/') + 1);
        name = name.substr(0, name.find('.'));
        auto style = learnStyle(level, info, name, {});
        auto t2 = std::chrono::steady_clock::now();
        auto json = styleToJson(style).dump(0);
        std::ofstream(std::string(argv[1]) + "/" + name + ".json") << json;
        auto ms = [](auto a, auto b) { return std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count(); };
        std::printf("%-20s %7zu objects: parse %5lld ms, learn %5lld ms; motifs top %zu side %zu bottom %zu corner %zu on-block %zu bg %zu; "
                    "rates top %.2f side %.2f corner %.2f bg %.2f; json %zu KB\n",
            name.c_str(), level.objects.size(), static_cast<long long>(ms(t0, t1)), static_cast<long long>(ms(t1, t2)),
            style.top.motifs.size(), style.side.motifs.size(), style.bottom.motifs.size(), style.corner.motifs.size(),
            style.interior.motifs.size(), style.background.motifs.size(), style.top.rate(), style.side.rate(),
            style.corner.rate(), style.background.rate(), json.size() / 1024);
    }
}
