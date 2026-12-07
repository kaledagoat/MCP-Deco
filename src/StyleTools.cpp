// The style library: learn decoration styles from finished levels (.gdlvl / .gmd files, or the level that's
// open), keep them with tags ("hell", "space"), and decorate blocks with one style or a mix of several.
//
// Files:
//   <geode config>/starryprojection-dev.deco-mcp/styles/      level files to learn from, and tags.json
//   <geode save>/starryprojection-dev.deco-mcp/learned-styles/ one JSON per learned style
#include "EditorShared.hpp"
#include "LevelData.hpp"
#include "ObjectString.hpp"
#include "Style.hpp"

#include <Geode/Geode.hpp>
#include <asp/fs/std.hpp>
#include <fmt/ranges.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <unordered_map>

using namespace geode::prelude;

namespace dm {
    namespace {
        using namespace ed;
        namespace fs = std::filesystem;

        constexpr size_t kDefaultLimit = 2000;
        constexpr size_t kMaxLimit = 4000;

        // ------------------------------------------------------------------ names and paths

        std::string utf8(fs::path const& p) {
            auto s = p.u8string();
            return std::string(s.begin(), s.end());
        }
        fs::path pathOf(std::string const& s) {
            return fs::path(std::u8string(s.begin(), s.end()));
        }

        fs::path modDir(asp::fs::Path const& dir, char const* sub) {
            auto base = dir.toStdPath();
            fs::path out = base ? (*base / sub) : fs::path(sub);
            std::error_code ec;
            fs::create_directories(out, ec);
            return out;
        }
        fs::path stylesDir() {
            return modDir(Mod::get()->getConfigDir(), "styles");
        }
        fs::path learnedDir() {
            return modDir(Mod::get()->getSaveDir(), "learned-styles");
        }
        fs::path tagsFile() {
            return stylesDir() / "tags.json";
        }

        // "GRIEF_2", "Grief 2" and "grief-2" all become "grief2".
        std::string normal(std::string_view s) {
            std::string out;
            for (unsigned char c : s) {
                if (std::isalnum(c)) out += static_cast<char>(std::tolower(c));
                else if (c >= 0x80) out += static_cast<char>(c);
            }
            return out;
        }
        // A file name for a style: "KOCMOC UNLEASHED 2" -> "kocmoc-unleashed-2".
        std::string slugOf(std::string_view s) {
            std::string out;
            bool dash = false;
            for (unsigned char c : s) {
                if (std::isalnum(c)) {
                    if (dash && !out.empty()) out += '-';
                    out += static_cast<char>(std::tolower(c));
                    dash = false;
                } else {
                    dash = true;
                }
            }
            if (out.empty()) out = "style";
            if (out.size() > 60) out.resize(60);
            return out;
        }
        std::string lower(std::string s) {
            for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return s;
        }
        std::string unescapeXml(std::string s) {
            static std::pair<char const*, char const*> const entities[] = {
                { "&amp;", "&" }, { "&lt;", "<" }, { "&gt;", ">" }, { "&quot;", "\"" }, { "&apos;", "'" }
            };
            for (auto const& [from, to] : entities) {
                for (size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + 1)) s.replace(at, std::strlen(from), to);
            }
            return s;
        }
        std::string hexColor(int r, int g, int b) {
            return fmt::format("#{:02x}{:02x}{:02x}", r, g, b);
        }
        bool isLevelFile(fs::path const& p) {
            auto ext = lower(utf8(p.extension()));
            return ext == ".gdlvl" || ext == ".gmd" || ext == ".txt";
        }

        std::vector<std::string> stringList(matjson::Value const& v) {
            std::vector<std::string> out;
            if (v.isString()) {
                if (auto s = v.asString().unwrapOr(""); !s.empty()) out.push_back(s);
            } else if (v.isArray()) {
                for (auto const& e : v) {
                    if (auto s = e.asString().unwrapOr(""); !s.empty()) out.push_back(s);
                }
            }
            return out;
        }
        matjson::Value jsonList(std::vector<std::string> const& list) {
            auto a = matjson::Value::array();
            for (auto const& s : list) a.push(s);
            return a;
        }
        void addUnique(std::vector<std::string>& list, std::string const& s) {
            auto n = normal(s);
            for (auto const& e : list) {
                if (normal(e) == n) return;
            }
            list.push_back(s);
        }

        bool writeFile(fs::path const& path, std::string const& data) {
            auto tmp = path;
            tmp += ".tmp";
            {
                std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                if (!out) return false;
                out.write(data.data(), static_cast<std::streamsize>(data.size()));
                if (!out) return false;
            }
            std::error_code ec;
            fs::rename(tmp, path, ec);
            if (ec) {
                fs::remove(path, ec);
                fs::rename(tmp, path, ec);
            }
            return !ec;
        }
        std::optional<std::string> readFile(fs::path const& path) {
            std::ifstream in(path, std::ios::binary);
            if (!in) return std::nullopt;
            std::stringstream ss;
            ss << in.rdbuf();
            return ss.str();
        }

        // ------------------------------------------------------------------ tags.json

        // Level file name (or level name) -> tags and a description, written by the person (or by tag_style).
        struct TagEntry {
            std::vector<std::string> tags;
            std::string description;
        };

        std::mutex& tagsMutex() {
            static std::mutex m;
            return m;
        }

        matjson::Value readTagsJson() {
            auto text = readFile(tagsFile());
            if (!text) return matjson::Value::object();
            auto parsed = matjson::parse(*text);
            if (!parsed || !parsed.unwrap().isObject()) return matjson::Value::object();
            return parsed.unwrap();
        }

        std::optional<TagEntry> tagsFor(matjson::Value const& manifest, std::vector<std::string> const& keys) {
            for (auto const& field : manifest) {
                auto key = field.getKey();
                if (!key || key->starts_with("_")) continue;
                auto n = normal(*key);
                if (n.empty()) continue;
                bool match = false;
                for (auto const& k : keys) match = match || (!k.empty() && normal(k) == n);
                if (!match) continue;
                TagEntry e;
                if (field.isObject()) {
                    e.tags = stringList(field["tags"]);
                    e.description = field["description"].asString().unwrapOr("");
                } else {
                    e.tags = stringList(field);
                }
                return e;
            }
            return std::nullopt;
        }

        void writeTagsEntry(std::string const& key, TagEntry const& entry) {
            std::lock_guard lock(tagsMutex());
            auto manifest = readTagsJson();
            std::string useKey = key;
            for (auto const& field : manifest) {
                if (auto k = field.getKey(); k && normal(*k) == normal(key)) useKey = *k;
            }
            auto e = matjson::Value::object();
            e["tags"] = jsonList(entry.tags);
            if (!entry.description.empty()) e["description"] = entry.description;
            manifest[useKey] = e;
            writeFile(tagsFile(), manifest.dump(4));
        }

        void ensureTagsTemplate() {
            std::lock_guard lock(tagsMutex());
            if (fs::exists(tagsFile())) return;
            auto manifest = matjson::Value::object();
            manifest["_help"] = "Level file name (without .gdlvl) or level name -> its tags and a short description. "
                                "learn_style reads this; tag_style updates it.";
            auto example = matjson::Value::object();
            example["tags"] = jsonList({ "hell", "red", "dark" });
            example["description"] = "dark red hell deco with fire and spikes";
            manifest["Example Level 2"] = example;
            writeFile(tagsFile(), manifest.dump(4));
        }

        // ------------------------------------------------------------------ the learned-style library

        struct Entry {
            fs::file_time_type time;
            uintmax_t size = 0;
            std::shared_ptr<Style const> style;
        };
        std::mutex& libraryMutex() {
            static std::mutex m;
            return m;
        }
        std::map<std::string, Entry>& libraryCache() {
            static std::map<std::string, Entry> cache;
            return cache;
        }

        // Every learned style, (re)loading files that changed. Sorted by name.
        std::vector<std::shared_ptr<Style const>> allStyles() {
            std::lock_guard lock(libraryMutex());
            auto& cache = libraryCache();
            std::set<std::string> seen;
            std::error_code ec;
            for (auto const& item : fs::directory_iterator(learnedDir(), ec)) {
                if (!item.is_regular_file() || lower(utf8(item.path().extension())) != ".json") continue;
                auto key = utf8(item.path());
                seen.insert(key);
                auto time = item.last_write_time(ec);
                auto size = item.file_size(ec);
                auto it = cache.find(key);
                if (it != cache.end() && it->second.time == time && it->second.size == size) continue;
                auto text = readFile(item.path());
                if (!text) continue;
                auto parsed = matjson::parse(*text);
                if (!parsed) continue;
                auto style = std::make_shared<Style>();
                if (!styleFromJson(parsed.unwrap(), *style)) continue;
                cache[key] = { time, size, style };
            }
            for (auto it = cache.begin(); it != cache.end();) {
                it = seen.contains(it->first) ? std::next(it) : cache.erase(it);
            }
            std::vector<std::shared_ptr<Style const>> out;
            for (auto const& [_, e] : cache) out.push_back(e.style);
            std::sort(out.begin(), out.end(), [](auto const& a, auto const& b) { return lower(a->name) < lower(b->name); });
            return out;
        }

        fs::path styleFileFor(Style const& s) {
            return learnedDir() / (slugOf(s.name) + ".json");
        }

        bool saveStyle(Style const& s) {
            bool ok = writeFile(styleFileFor(s), styleToJson(s).dump(0));
            std::lock_guard lock(libraryMutex());
            libraryCache().erase(utf8(styleFileFor(s))); // reload next time
            return ok;
        }

        std::vector<std::string> styleNames(std::vector<std::shared_ptr<Style const>> const& all) {
            std::vector<std::string> names;
            for (auto const& s : all) names.push_back(s->name);
            return names;
        }

        // By name: exact (ignoring case, spaces and punctuation), else the one style whose name contains it.
        std::shared_ptr<Style const> findStyle(std::vector<std::shared_ptr<Style const>> const& all, std::string const& query, std::string& error) {
            auto q = normal(query);
            if (q.empty()) {
                error = "no style name given";
                return nullptr;
            }
            for (auto const& s : all) {
                if (normal(s->name) == q || normal(slugOf(s->name)) == q) return s;
            }
            std::vector<std::shared_ptr<Style const>> partial;
            for (auto const& s : all) {
                if (normal(s->name).find(q) != std::string::npos) partial.push_back(s);
            }
            if (partial.size() == 1) return partial[0];
            if (partial.empty()) {
                error = fmt::format("No learned style called \"{}\". Learned styles: {}", query,
                    all.empty() ? std::string("none yet (use learn_style)") : fmt::format("{}", fmt::join(styleNames(all), ", ")));
            } else {
                error = fmt::format("\"{}\" matches several styles: {}", query, fmt::join(styleNames(partial), ", "));
            }
            return nullptr;
        }

        bool hasTag(Style const& s, std::string const& tag) {
            auto t = normal(tag);
            for (auto const& own : s.tags) {
                if (normal(own) == t) return true;
            }
            return false;
        }

        matjson::Value styleBrief(Style const& s) {
            auto o = matjson::Value::object();
            o["name"] = s.name;
            o["tags"] = jsonList(s.tags);
            if (!s.description.empty()) o["description"] = s.description;
            o["source_level"] = s.sourceLevel;
            o["objects_in_level"] = s.objectCount;
            auto motifs = matjson::Value::object();
            motifs["top_edges"] = static_cast<int>(s.top.motifs.size());
            motifs["side_edges"] = static_cast<int>(s.side.motifs.size());
            motifs["bottom_edges"] = static_cast<int>(s.bottom.motifs.size());
            motifs["outer_corners"] = static_cast<int>(s.corner.motifs.size());
            motifs["on_blocks"] = static_cast<int>(s.interior.motifs.size());
            motifs["background"] = static_cast<int>(s.background.motifs.size());
            auto shapes = matjson::Value::object();
            for (auto const& [key, set] : s.shapes) shapes[key] = static_cast<int>(set.motifs.size());
            motifs["slopes_and_shapes"] = shapes;
            o["motifs"] = motifs;
            o["block_fill"] = s.blockFill.id ? matjson::Value(s.blockFill.id) : matjson::Value();
            o["slope_and_shape_fills"] = static_cast<int>(s.shapeFills.size());
            o["palette_channels"] = static_cast<int>(s.palette.size());
            return o;
        }

        // ------------------------------------------------------------------ reading level files

        std::string trimmed(std::string_view s) {
            size_t a = 0, b = s.size();
            while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
            while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
            return std::string(s.substr(a, b - a));
        }
        bool looksCompressed(std::string_view s) {
            return s.starts_with("H4sI") || s.starts_with("eJ");
        }
        std::string inflate(std::string const& data) {
            return ZipUtils::decompressString(data, false, 0);
        }

        // A .gdlvl (compressed .gmd), a .gmd (plist) or a plain level string. Fills `name` from the file if it has one.
        std::optional<LevelData> readLevelFile(fs::path const& file, std::string& name, std::string& error) {
            auto raw = readFile(file);
            if (!raw) {
                error = "can't read " + utf8(file);
                return std::nullopt;
            }
            auto text = trimmed(*raw);
            if (looksCompressed(text)) {
                text = inflate(text);
                if (text.empty()) {
                    error = "couldn't decompress " + utf8(file.filename());
                    return std::nullopt;
                }
            }
            std::string levelString;
            if (text.find("<k>k4</k>") != std::string::npos || text.find("<plist") != std::string::npos) {
                std::string compressed;
                if (!extractPlistLevel(text, name, compressed)) {
                    error = utf8(file.filename()) + " has no level data in it (no k4 key)";
                    return std::nullopt;
                }
                name = unescapeXml(name);
                levelString = trimmed(compressed);
                if (looksCompressed(levelString)) levelString = inflate(levelString);
            } else {
                levelString = std::move(text);
            }
            if (levelString.find(';') == std::string::npos) {
                error = utf8(file.filename()) + " doesn't look like a Geometry Dash level";
                return std::nullopt;
            }
            auto level = parseLevelString(levelString);
            if (level.objects.empty()) {
                error = utf8(file.filename()) + " has no objects";
                return std::nullopt;
            }
            level.name = name;
            return level;
        }

        // What each object id is (block, hazard, decoration) and its size: the game's own table, copied once on the
        // main thread so learning can run on the server's thread.
        // onMain: the caller is already on the main thread (a tool run there): build it right here, since waiting
        // for the main thread from the main thread would only time out.
        std::shared_ptr<std::unordered_map<int, ObjInfo> const> objectInfo(std::string& error, bool onMain = false) {
            static std::mutex mutex;
            static std::shared_ptr<std::unordered_map<int, ObjInfo> const> table;
            std::lock_guard lock(mutex);
            if (table) return table;
            auto built = std::make_shared<std::unordered_map<int, ObjInfo>>();
            auto build = [built] {
                for (auto const& e : catalog()) (*built)[e.id] = { kindEnum(e.kind), e.w > 0 ? e.w : 30.0, e.h > 0 ? e.h : 30.0, e.slope, e.defColor, e.defDetail };
                return ok(matjson::Value());
            };
            auto result = onMain ? build() : onMainThread(build);
            if (result.isError) {
                error = result.text;
                return nullptr;
            }
            table = built;
            return table;
        }

        InfoFn infoFn(std::shared_ptr<std::unordered_map<int, ObjInfo> const> table) {
            return [table](int id) -> ObjInfo {
                if (isTriggerId(id)) return { Kind::Trigger, 30, 30 };
                auto it = table->find(id);
                return it == table->end() ? ObjInfo { Kind::Other, 30, 30 } : it->second;
            };
        }

        struct LearnInput {
            std::string fileName;  // "" when learning the open level
            std::string levelName; // from the file / editor
            std::string fallbackName;
        };

        // Learns, applies tags (arguments first, then tags.json), saves. Returns a short report.
        matjson::Value learnOne(LevelData const& level, LearnInput const& in, matjson::Value const& args, bool single,
            InfoFn const& info, std::string& error) {
            auto t0 = std::chrono::steady_clock::now();
            std::string name = single ? strArg(args, "name", "") : "";
            auto fileStem = in.fileName.empty() ? std::string() : utf8(pathOf(in.fileName).stem());
            auto manifest = [&] {
                std::lock_guard lock(tagsMutex());
                return readTagsJson();
            }();
            auto entry = tagsFor(manifest, { name, in.levelName, fileStem });
            if (name.empty()) name = !in.levelName.empty() ? in.levelName : (!fileStem.empty() ? fileStem : in.fallbackName);

            std::vector<std::string> tags = single ? stringList(args["tags"]) : std::vector<std::string>();
            if (tags.empty() && entry) tags = entry->tags;
            auto style = learnStyle(level, info, name, tags);
            style.description = single ? strArg(args, "description", "") : "";
            if (style.description.empty() && entry) style.description = entry->description;
            style.sourceFile = in.fileName;
            if (style.sourceLevel.empty()) style.sourceLevel = in.levelName;

            if (!saveStyle(style)) {
                error = "couldn't save the learned style to " + utf8(styleFileFor(style));
                return matjson::Value();
            }
            // Keep tags.json in step when the tags came from the arguments.
            if (single && (args.contains("tags") || args.contains("description")) && !in.fileName.empty()) {
                writeTagsEntry(fileStem, { style.tags, style.description });
            }
            auto out = styleBrief(style);
            out["learned_in_ms"] = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
            if (style.tags.empty()) out["note"] = "No tags yet: add some with tag_style so themed requests can find it.";
            return out;
        }

        // ------------------------------------------------------------------ palette import

        struct ColorKey {
            int r = 255, g = 255, b = 255;
            bool blending = false;
            double opacity = 1;
            bool operator==(ColorKey const& o) const {
                return r == o.r && g == o.g && b == o.b && blending == o.blending && std::abs(opacity - o.opacity) < 0.02;
            }
        };

        // The colour a style's channel had (following copies), or white when the level never set it.
        ColorKey styleColor(Style const& s, int channel, int& playerColor) {
            playerColor = 0;
            ColorKey key;
            int ch = channel;
            bool first = true;
            for (int depth = 0; depth < 6; ++depth) {
                ColorChannel const* found = nullptr;
                for (auto const& c : s.palette) {
                    if (c.channel == ch) found = &c;
                }
                if (!found) return key;
                if (first) {
                    key.blending = found->blending;
                    key.opacity = found->opacity;
                    first = false;
                }
                if (found->playerColor == 1 || found->playerColor == 2) {
                    playerColor = found->playerColor;
                    return key;
                }
                if (found->copyOf > 0 && found->copyOf != ch) {
                    ch = found->copyOf;
                    continue;
                }
                key.r = found->r;
                key.g = found->g;
                key.b = found->b;
                return key;
            }
            return key;
        }

        // Colours this level already gives its channels 1-999 (only channels in use).
        std::map<int, ColorKey> levelColors(LevelEditorLayer* editor, std::set<int> const& used) {
            std::map<int, ColorKey> out;
            for (int ch : used) {
                if (ch >= 1 && ch <= 999) out[ch] = ColorKey {};
            }
            auto manager = editor->m_levelSettings ? editor->m_levelSettings->m_effectManager : nullptr;
            if (!manager) return out;
            for (auto a : manager->m_colorActionVector) {
                if (!a || !out.contains(a->m_colorID)) continue;
                if (a->m_copyID || a->m_playerColor) {
                    out.erase(a->m_colorID); // follows something else: never reuse it
                    continue;
                }
                out[a->m_colorID] = { a->m_fromColor.r, a->m_fromColor.g, a->m_fromColor.b, a->m_blending, a->m_fromOpacity };
            }
            return out;
        }
    }

    // ====================================================================== tools

    ToolResult listStylesTool(matjson::Value const& args) {
        auto all = allStyles();
        auto tagFilter = strArg(args, "tag", "");
        auto styles = matjson::Value::array();
        std::map<std::string, std::vector<std::string>> byTag;
        std::set<std::string> learnedFiles;
        for (auto const& s : all) {
            if (!s->sourceFile.empty()) learnedFiles.insert(normal(s->sourceFile));
            for (auto const& t : s->tags) byTag[lower(t)].push_back(s->name);
            if (!tagFilter.empty() && !hasTag(*s, tagFilter)) continue;
            styles.push(styleBrief(*s));
        }
        auto tags = matjson::Value::object();
        for (auto const& [t, names] : byTag) tags[t] = jsonList(names);

        auto waiting = matjson::Value::array();
        std::error_code ec;
        for (auto const& item : fs::directory_iterator(stylesDir(), ec)) {
            if (!item.is_regular_file() || !isLevelFile(item.path())) continue;
            auto file = utf8(item.path().filename());
            if (!learnedFiles.contains(normal(file))) waiting.push(file);
        }

        auto out = matjson::Value::object();
        out["styles"] = styles;
        out["tags"] = tags;
        out["level_files_not_learned_yet"] = waiting;
        out["styles_folder"] = utf8(stylesDir());
        out["tags_file"] = utf8(tagsFile());
        if (all.empty()) {
            out["note"] = "No styles learned yet. Put .gdlvl/.gmd level files in the styles folder (open_styles_folder) "
                          "and call learn_style with all=true, or learn from the open level with from_open_level=true.";
        } else if (!tagFilter.empty() && styles.size() == 0) {
            out["note"] = fmt::format("No style is tagged \"{}\"; see `tags` for the tags there are.", tagFilter);
        }
        return ok(out);
    }

    ToolResult learnStyleTool(matjson::Value const& args) {
        static std::mutex learning;
        std::unique_lock busy(learning, std::try_to_lock);
        if (!busy.owns_lock()) return fail("Already learning a style; wait for that to finish.");

        std::string error;
        auto table = objectInfo(error);
        if (!table) return fail("Couldn't read the game's object table: " + error);
        auto info = infoFn(table);

        auto results = matjson::Value::array();
        auto problems = matjson::Value::array();

        // ---- the level open in the editor
        if (boolArg(args, "from_open_level", false)) {
            struct Open {
                std::string text, name;
            };
            auto open = std::make_shared<Open>();
            auto got = onMainThread([open] {
                std::string err;
                auto editor = editorFor(false, err);
                if (!editor) return fail(err);
                open->text = editor->getLevelString();
                if (editor->m_level) open->name = editor->m_level->m_levelName;
                return ok(matjson::Value());
            });
            if (got.isError) return got;
            auto level = parseLevelString(open->text);
            if (level.objects.empty()) return fail("The open level has no objects to learn from.");
            level.name = open->name;
            auto report = learnOne(level, { "", open->name, "Open level" }, args, true, info, error);
            if (!error.empty()) return fail(error);
            results.push(report);
        } else {
            // ---- level files
            std::vector<fs::path> files;
            bool const all = boolArg(args, "all", false) || args.contains("folder");
            bool const relearn = boolArg(args, "relearn", false);
            if (all) {
                auto folder = args.contains("folder") ? pathOf(strArg(args, "folder", "")) : stylesDir();
                std::error_code ec;
                if (!fs::is_directory(folder, ec)) return fail("Not a folder: " + utf8(folder));
                std::set<std::string> learned;
                if (!relearn) {
                    for (auto const& s : allStyles()) {
                        if (!s->sourceFile.empty()) learned.insert(normal(s->sourceFile));
                    }
                }
                for (auto const& item : fs::directory_iterator(folder, ec)) {
                    if (!item.is_regular_file() || !isLevelFile(item.path())) continue;
                    if (learned.contains(normal(utf8(item.path().filename())))) continue;
                    files.push_back(item.path());
                }
                std::sort(files.begin(), files.end());
                if (files.empty()) {
                    auto note = matjson::Value::object();
                    note["note"] = fmt::format(
                        "Nothing new to learn in {} (every level file there is learned already; pass relearn=true to redo them).", utf8(folder));
                    return ok(note);
                }
            } else {
                auto file = strArg(args, "file", "");
                if (file.empty()) return fail("Say what to learn from: file, all=true, folder, or from_open_level=true.");
                auto path = pathOf(file);
                std::error_code ec;
                if (!path.is_absolute() || !fs::exists(path, ec)) {
                    // A name in the styles folder, with or without its extension, roughly spelled.
                    path.clear();
                    auto want = normal(utf8(pathOf(file).stem()));
                    std::vector<fs::path> partial;
                    for (auto const& item : fs::directory_iterator(stylesDir(), ec)) {
                        if (!item.is_regular_file() || !isLevelFile(item.path())) continue;
                        auto stem = normal(utf8(item.path().stem()));
                        if (stem == want) path = item.path();
                        else if (stem.find(want) != std::string::npos) partial.push_back(item.path());
                    }
                    if (path.empty() && partial.size() == 1) path = partial[0];
                    if (path.empty()) {
                        return fail(fmt::format("No level file \"{}\" in {} (call list_styles to see the files there).", file, utf8(stylesDir())));
                    }
                }
                files.push_back(path);
            }

            bool const single = files.size() == 1 && !all;
            for (auto const& file : files) {
                std::string name, err;
                auto level = readLevelFile(file, name, err);
                if (!level) {
                    problems.push(err);
                    continue;
                }
                auto report = learnOne(*level, { utf8(file.filename()), name, utf8(file.stem()) }, args, single, info, err);
                if (!err.empty()) {
                    problems.push(err);
                    continue;
                }
                report["file"] = utf8(file.filename());
                results.push(report);
            }
        }

        auto out = matjson::Value::object();
        out["learned"] = results;
        if (problems.size()) out["problems"] = problems;
        out["next"] = "get_style shows a style's palette, pieces and animation habits; decorate_with_style uses it.";
        if (results.size() == 0) return { out.dump(0), true };
        return ok(out);
    }

    ToolResult getStyleTool(matjson::Value const& args) {
        auto all = allStyles();
        std::string error;
        auto style = findStyle(all, strArg(args, "name", ""), error);
        if (!style) return fail(error);
        int examples = std::clamp(intArg(args, "examples", 3), 0, 10);
        return ok(styleSummary(*style, [](int id) { return spriteOf(id); }, examples));
    }

    ToolResult tagStyleTool(matjson::Value const& args) {
        auto all = allStyles();
        std::string error;
        auto found = findStyle(all, strArg(args, "name", ""), error);
        if (!found) return fail(error);
        Style style = *found;
        if (args.contains("tags")) style.tags.clear();
        for (auto const& t : stringList(args["tags"])) addUnique(style.tags, lower(t));
        for (auto const& t : stringList(args["add_tags"])) addUnique(style.tags, lower(t));
        for (auto const& t : stringList(args["remove_tags"])) {
            std::erase_if(style.tags, [&](std::string const& own) { return normal(own) == normal(t); });
        }
        if (args.contains("description")) style.description = strArg(args, "description", "");
        if (!saveStyle(style)) return fail("couldn't save the style");
        auto key = style.sourceFile.empty() ? style.name : utf8(pathOf(style.sourceFile).stem());
        writeTagsEntry(key, { style.tags, style.description });
        return ok(styleBrief(style));
    }

    ToolResult openStylesFolderTool(matjson::Value const&) {
        ensureTagsTemplate();
        auto dir = stylesDir();
        bool opened = utils::file::openFolder(asp::fs::Path(utf8(dir)));
        auto files = matjson::Value::array();
        std::error_code ec;
        for (auto const& item : fs::directory_iterator(dir, ec)) {
            if (item.is_regular_file()) files.push(utf8(item.path().filename()));
        }
        auto out = matjson::Value::object();
        out["styles_folder"] = utf8(dir);
        out["opened_in_explorer"] = opened;
        out["files"] = files;
        out["tags_file"] = utf8(tagsFile());
        out["how"] = "Put .gdlvl or .gmd level files here (GDShare exports), write their tags in tags.json, then call "
                     "learn_style with all=true.";
        return ok(out);
    }

    namespace {
        // Cells walled in on all four sides by the structure (blocks, outline strokes, shapes) count as solid: a body
        // drawn as an outline is decorated (and read as a reference) as one solid body. Cells under a shape stay its.
        void encloseCells(CellSet& solids, std::vector<Rect> const& rects, std::vector<Rect> const& strokes, std::vector<ShapeAnchor> const& anchors) {
    {
        std::vector<Rect> walls = rects;
        walls.insert(walls.end(), strokes.begin(), strokes.end());
        std::vector<Rect> shapeBoxes;
        for (auto const& a : anchors) {
            bool const turned = std::fmod(std::fabs(a.rot), 180.0) > 45 && std::fmod(std::fabs(a.rot), 180.0) < 135;
            double const hw = turned ? a.hh : a.hw, hh = turned ? a.hw : a.hh;
            shapeBoxes.push_back({ a.x - hw, a.y - hh, a.x + hw, a.y + hh });
        }
        walls.insert(walls.end(), shapeBoxes.begin(), shapeBoxes.end());
        if (!walls.empty()) {
            Rect box = walls[0];
            for (auto const& w : walls) {
                box.minX = std::min(box.minX, w.minX);
                box.minY = std::min(box.minY, w.minY);
                box.maxX = std::max(box.maxX, w.maxX);
                box.maxY = std::max(box.maxY, w.maxY);
            }
            int const c0 = static_cast<int>(std::floor(box.minX / 30)), c1 = static_cast<int>(std::floor((box.maxX - 0.01) / 30));
            int const r0 = static_cast<int>(std::floor(box.minY / 30)), r1 = static_cast<int>(std::floor((box.maxY - 0.01) / 30));
            if ((c1 - c0 + 1) * static_cast<long long>(r1 - r0 + 1) <= 40000) {
                for (int cy = r0; cy <= r1; ++cy) {
                    for (int cx = c0; cx <= c1; ++cx) {
                        if (solids.has(cx, cy)) continue;
                        double const px = cx * 30 + 15, py = cy * 30 + 15;
                        bool underShape = false;
                        for (auto const& b : shapeBoxes) underShape = underShape || b.contains(px, py);
                        if (underShape) continue;
                        bool l = false, r = false, d = false, u = false;
                        for (auto const& w : walls) {
                            if (py >= w.minY && py <= w.maxY) {
                                if (w.minX < px) l = true;
                                if (w.maxX > px) r = true;
                            }
                            if (px >= w.minX && px <= w.maxX) {
                                if (w.minY < py) d = true;
                                if (w.maxY > py) u = true;
                            }
                        }
                        if (l && r && d && u) solids.add(cx, cy);
                    }
                }
            }
        }
    }

        }
    }

    namespace {
        struct PlannedColor {
            int r = 255, g = 255, b = 255;
            bool blending = false;
            float opacity = 1;
            int copyOf = 0;
            std::string role;
        };
        cocos2d::ccColor3B hexToColor(std::string h, cocos2d::ccColor3B def) {
            if (!h.empty() && h[0] == '#') h = h.substr(1);
            if (h.size() != 6) return def;
            auto v = std::strtoul(h.c_str(), nullptr, 16);
            return { static_cast<GLubyte>((v >> 16) & 255), static_cast<GLubyte>((v >> 8) & 255), static_cast<GLubyte>(v & 255) };
        }
        ToolResult decorateImpl(matjson::Value const& args, bool plan);
    }
    std::optional<matjson::Value> loadReference(std::string const& name);

    ToolResult decorateWithStyleTool(matjson::Value const& args) { return decorateImpl(args, false); }
    ToolResult planDecoTool(matjson::Value const& args) { return decorateImpl(args, true); }

    namespace {
    ToolResult decorateImpl(matjson::Value const& argsIn, bool plan) {
        // The player's words as tags: "grief" is the hell styles (with the grief castle look below); "injury" is the
        // same GRIEF look in deep blue (unless the brief names colours).
        matjson::Value args = argsIn;
        bool injury = false;
        if (args["tags"].isArray()) {
            auto tags = matjson::Value::array();
            for (auto const& t : args["tags"]) {
                auto const tag = lower(t.asString().unwrapOr(""));
                if (tag == "injury") injury = true;
                // what the player says it is: "monster" or "structure" (not a style tag)
                if (tag == "monster" || tag == "structure") {
                    args["what"] = tag;
                    continue;
                }
                // a learned reference's name as the request word ("tsunami day"): use that reference, and its style tags
                if (tag != "grief" && tag != "injury" && tag != "hell" && strArg(args, "reference", "").empty()) {
                    if (auto ref = loadReference(tag)) {
                        args["reference"] = tag;
                        if ((*ref)["style_tags"].isArray()) {
                            for (auto const& st : (*ref)["style_tags"]) tags.push(st);
                        } else {
                            tags.push(matjson::Value("water"));
                        }
                        continue;
                    }
                }
                tags.push(tag == "grief" || tag == "injury" ? matjson::Value("hell") : t);
            }
            args["tags"] = tags;
        }
        if (injury) {
            auto b = args["brief"].isObject() ? args["brief"] : matjson::Value::object();
            auto c = b["colors"].isObject() ? b["colors"] : matjson::Value::object();
            if (!c.contains("base")) c["base"] = "#0010D1";
            if (!c.contains("fill")) c["fill"] = "#00061C";
            if (!c.contains("hot")) c["hot"] = "#FFFFFF";
            b["colors"] = c;
            args["brief"] = b;
        }
        matjson::Value brief = args["brief"].isObject() ? args["brief"] : matjson::Value::object();
        // A learned reference (learn_reference): its glows, colours, pulses and mirror are the defaults under the brief.
        std::optional<matjson::Value> reference;
        auto refName = strArg(args, "reference", "");
        // "grief" / hell without a reference: the player's GRIEF look (inside glow, inside details, spike glow), from the
        // "grief castle" reference when it exists. reference "none" turns this off.
        if (refName.empty() && args["tags"].isArray()) {
            for (auto const& t : args["tags"]) {
                auto const tag = lower(t.asString().unwrapOr(""));
                if ((tag == "grief" || tag == "hell") && loadReference("grief castle")) refName = "grief castle";
            }
        }
        if (refName == "none") refName.clear();
        if (!refName.empty()) {
            reference = loadReference(refName);
            if (!reference) return fail(fmt::format("No reference called \"{}\" (learn one with learn_reference).", refName));
            auto bc = brief["colors"].isObject() ? brief["colors"] : matjson::Value::object();
            if ((*reference)["colors"].isObject()) {
                for (auto const& field : (*reference)["colors"]) {
                    if (auto key = field.getKey(); key && !bc.contains(*key)) bc[*key] = field;
                }
            }
            brief["colors"] = bc;
            if (!brief.contains("pulses") && (*reference)["pulses"].isArray() && (*reference)["pulses"].size()) brief["pulses"] = (*reference)["pulses"];
            auto bg = brief["glows"].isObject() ? brief["glows"] : matjson::Value::object();
            if ((*reference)["glows"].isObject()) {
                for (auto const& field : (*reference)["glows"]) {
                    if (auto key = field.getKey(); key && !bg.contains(*key)) bg[*key] = field;
                }
            }
            brief["glows"] = bg;
        }
        // pulses_only: add just the brief's pulse triggers (targets as channel numbers) to deco that's already there.
        bool const pulsesOnly = !plan && boolArg(args, "pulses_only", false);
        bool const dry = plan || pulsesOnly;
        // Every colour this run sets: applied at once, or (plan) only written into the brief.
        std::map<int, PlannedColor> planned;
        auto setColor = [&](LevelEditorLayer* ed, int ch, cocos2d::ccColor3B c, bool blending, float opacity, int copyOf = 0, std::string role = "") {
            planned[ch] = { c.r, c.g, c.b, blending, opacity, copyOf, role };
            if (dry) return;
            setChannelColor(ed, ch, c, blending, opacity);
            if (!copyOf) return;
            for (auto m : { ed->m_levelSettings ? ed->m_levelSettings->m_effectManager : nullptr, ed->m_effectManager }) {
                if (!m) continue;
                if (auto act = m->getColorAction(ch)) {
                    act->m_copyID = copyOf;
                    if (m == ed->m_effectManager) m->colorActionChanged(act);
                }
            }
        };
        auto const t0 = std::chrono::steady_clock::now();
        auto msSince = [t0] { return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count()); };
        auto timings = matjson::Value::object();
        std::string error;
        auto editor = editorFor(true, error);
        if (!editor) return fail(error);

        // ---- which styles
        auto all = allStyles();
        if (all.empty()) return fail("No styles learned yet. Use learn_style first (list_styles shows what's there).");
        std::vector<std::shared_ptr<Style const>> chosen;
        auto addStyle = [&](std::shared_ptr<Style const> const& s) {
            if (std::find(chosen.begin(), chosen.end(), s) == chosen.end()) chosen.push_back(s);
        };
        for (auto const& name : stringList(args["styles"])) {
            auto s = findStyle(all, name, error);
            if (!s) return fail(error);
            addStyle(s);
        }
        auto tags = stringList(args["tags"]);
        for (auto const& tag : tags) {
            bool any = false;
            for (auto const& s : all) {
                if (hasTag(*s, tag)) {
                    addStyle(s);
                    any = true;
                }
            }
            if (!any) {
                std::set<std::string> known;
                for (auto const& s : all) {
                    for (auto const& t : s->tags) known.insert(lower(t));
                }
                return fail(fmt::format("No style is tagged \"{}\". Tags: {}", tag,
                    known.empty() ? std::string("none (tag styles with tag_style)") : fmt::format("{}", fmt::join(known, ", "))));
            }
        }
        if (chosen.empty()) return fail("Name the styles to use (styles) or a theme (tags).");
        if (chosen.size() > 6) chosen.resize(6);
        std::vector<Style const*> styles;
        for (auto const& s : chosen) styles.push_back(s.get());

        // ---- which blocks
        auto target = strArg(args, "target", "");
        auto area = areaArg(args);
        auto selected = selectedObjects(editor);
        if (target.empty()) target = area ? "area" : (selected.empty() ? "view" : "selection");
        std::vector<GameObject*> objs;
        Rect region;
        if (target == "selection") {
            objs = selected;
        } else if (target == "area") {
            if (!area) return fail("target \"area\" needs an area {x1,y1,x2,y2}");
            region = *area;
            objs = objectsIn(editor, region);
        } else if (target == "view") {
            region = viewRect(editor, true);
            objs = objectsIn(editor, region);
        } else {
            return fail("target must be selection, area or view");
        }
        std::vector<Rect> rects;
        std::vector<ShapeAnchor> anchors;
        std::vector<GameObject*> structure;
        std::vector<Rect> strokes;
        std::vector<PlaceSpec> spikes, strokeSpecs;
        splitSolids(objs, rects, anchors, &structure, &strokes, &spikes, &strokeSpecs);
        // The structure's own block grid: its blocks may sit on the half grid (centres at 30n instead of 15 + 30n).
        // Decorate in a frame shifted onto the standard grid, then shift every placed piece back (gridDX/gridDY).
        double gridDX = 0, gridDY = 0;
        {
            std::map<int, int> vx, vy;
            for (auto const& r : rects) {
                double const w = r.maxX - r.minX, h = r.maxY - r.minY;
                if (std::fabs(w - 30) > 2 || std::fabs(h - 30) > 2) continue;
                vx[((static_cast<int>(std::lround((r.minX + r.maxX) / 2 - 15)) % 30) + 30) % 30]++;
                vy[((static_cast<int>(std::lround((r.minY + r.maxY) / 2 - 15)) % 30) + 30) % 30]++;
            }
            auto most = [](std::map<int, int> const& m) {
                int best = 0, n = -1;
                for (auto const& [k, c] : m) if (c > n) best = k, n = c;
                return best;
            };
            int ox = most(vx), oy = most(vy);
            if (ox > 15) ox -= 30;
            if (oy > 15) oy -= 30;
            gridDX = ox, gridDY = oy;
            if (gridDX != 0 || gridDY != 0) {
                for (auto& r : rects) r.minX -= gridDX, r.maxX -= gridDX, r.minY -= gridDY, r.maxY -= gridDY;
                for (auto& r : strokes) r.minX -= gridDX, r.maxX -= gridDX, r.minY -= gridDY, r.maxY -= gridDY;
                for (auto& a : anchors) a.x -= gridDX, a.y -= gridDY;
                for (auto& s : spikes) s.x -= gridDX, s.y -= gridDY;
                for (auto& s : strokeSpecs) s.x -= gridDX, s.y -= gridDY;
            }
        }
        auto solids = CellSet::fromRects(rects);
        encloseCells(solids, rects, strokes, anchors);
        if (solids.size() == 0 && anchors.empty()) {
            return fail(fmt::format("There are no blocks in the {} to decorate. Select the blocks (or give an area with blocks in it).", target));
        }
        if (target == "selection") {
            auto b = boundsOf(objs);
            region = { b->minX - 30, b->minY - 90, b->maxX + 30, b->maxY + 270 };
        }
        Rect bg = area ? *area : region;
        bg.minY = std::max(0.0, bg.minY);

        // ---- decorate
        ApplyOptions o;
        auto parts = args["parts"];
        auto part = [&](char const* key, bool def) { return parts.isObject() && parts.contains(key) ? parts[key].asBool().unwrapOr(def) : def; };
        o.edges = part("edges", true);
        o.corners = part("corners", true);
        o.interior = part("on_blocks", false);
        o.background = part("background", true);
        o.shapes = part("slopes", true);
        o.density = std::clamp(numArg(args, "density", 1.0), 0.05, 3.0);
        o.consistent = boolArg(args, "consistent", true);
        o.layered = boolArg(args, "layered", true);
        o.pieceKind = [](int id) {
            auto f = spriteOf(id);
            for (auto& c : f) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (f.find("gradient") != std::string::npos || f.find("glow") != std::string::npos || f.find("shine") != std::string::npos ||
                f.find("spiral") != std::string::npos || (f.ends_with("_g_001.png") || f.ends_with("_g2_001.png") || f.ends_with("_g3_001.png")) || f.find("emptyframe") != std::string::npos ||
                f.find("small_ball") != std::string::npos) return 2;
            if (f.find("outline") != std::string::npos || f.find("line") != std::string::npos) return 1;
            return 0;
        };
        o.isSpike = [](int id) {
            auto f = spriteOf(id);
            for (auto& c : f) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (f.find("glow") != std::string::npos || (f.ends_with("_g_001.png") || f.ends_with("_g2_001.png") || f.ends_with("_g3_001.png"))) return false;
            return f.find("spike") != std::string::npos || f.find("thorn") != std::string::npos;
        };
        o.fill = part("fill", true);
        // The player's own fill pieces (styles/fills.json) and glow pieces per part (styles/glows.json; a part can
        // be a list: a stack of glows on the same spot).
        auto pieceOf = [](matjson::Value const& field) {
            MotifPiece p;
            p.id = static_cast<int>(field["id"].asInt().unwrapOr(0));
            p.rot = field["rotation"].asDouble().unwrapOr(0);
            p.u = field["u"].asDouble().unwrapOr(0);
            p.v = field["v"].asDouble().unwrapOr(0);
            p.fx = field["flip_x"].asBool().unwrapOr(false);
            p.fy = field["flip_y"].asBool().unwrapOr(false);
            p.sx = field["scale_x"].asDouble().unwrapOr(field["scale"].asDouble().unwrapOr(1));
            p.sy = field["scale_y"].asDouble().unwrapOr(field["scale"].asDouble().unwrapOr(1));
            p.color = static_cast<int>(field["color"].asInt().unwrapOr(0));
            p.detail = static_cast<int>(field["detail_color"].asInt().unwrapOr(0));
            p.hot = field["hot"].asBool().unwrapOr(false);
            p.band = field["band"].asBool().unwrapOr(false);
            p.asDetail = field["detail"].isBool() && field["detail"].asBool().unwrapOr(false);
            if (field.contains("z_layer")) zLayerFromName(field["z_layer"].asString().unwrapOr("default"), p.zLayer);
            if (field.contains("z_order")) {
                p.zOrder = static_cast<int>(field["z_order"].asInt().unwrapOr(0));
                p.hasZOrder = true;
            }
            return p;
        };
        auto readJson = [](char const* file) -> std::optional<matjson::Value> {
            auto text = readFile(stylesDir() / file);
            if (!text) return std::nullopt;
            auto parsed = matjson::parse(*text);
            if (!parsed || !parsed.unwrap().isObject()) return std::nullopt;
            return parsed.unwrap();
        };
        if (auto json = readJson("fills.json")) {
            for (auto const& field : *json) {
                auto key = field.getKey();
                if (!key || key->starts_with("_") || !field.isObject()) continue;
                auto p = pieceOf(field);
                if (p.id > 0) o.userFills[*key] = p;
            }
        }
        if (auto json = readJson("glows.json")) {
            for (auto const& field : *json) {
                auto key = field.getKey();
                if (!key || key->starts_with("_")) continue;
                std::vector<MotifPiece> stack;
                if (field.isObject()) {
                    if (auto p = pieceOf(field); p.id > 0) stack.push_back(p);
                } else if (field.isArray()) {
                    for (auto const& item : field) {
                        if (!item.isObject()) continue;
                        if (auto p = pieceOf(item); p.id > 0) stack.push_back(p);
                    }
                }
                o.userGlows[*key] = stack; // an empty list turns that part's glow off
            }
        }
        // The brief's glows (same format as glows.json) win over the file.
        if (brief["glows"].isObject()) {
            for (auto const& field : brief["glows"]) {
                auto key = field.getKey();
                if (!key || key->starts_with("_")) continue;
                std::vector<MotifPiece> stack;
                if (field.isObject()) {
                    if (auto p = pieceOf(field); p.id > 0) stack.push_back(p);
                } else if (field.isArray()) {
                    for (auto const& item : field) {
                        if (item.isObject()) {
                            if (auto p = pieceOf(item); p.id > 0) stack.push_back(p);
                        }
                    }
                }
                o.userGlows[*key] = stack;
            }
        }
        o.mirror = boolArg(args, "mirror", reference ? (*reference)["mirror"].asBool().unwrapOr(true) : true);
        o.spikes = spikes;
        o.strokes = strokeSpecs;
        {
            auto selfFrom = [&](matjson::Value const& g) {
                if (!g.isObject() || !g["spike_self"].isObject()) return false;
                o.spikeSelfSx = g["spike_self"]["scale_x"].asDouble().unwrapOr(1);
                o.spikeSelfSy = g["spike_self"]["scale_y"].asDouble().unwrapOr(1);
                o.spikeSeenId = static_cast<int>(g["spike_self"]["id_seen"].asInt().unwrapOr(0));
                return true;
            };
            if (!selfFrom(brief["glows"])) {
                if (auto json = readJson("glows.json")) selfFrom(*json);
            }
        }
        // Drawn shapes: the brief's list (or false), else the reference's, else styles/shapes.json.
        {
            auto names = [](matjson::Value const& v) {
                std::vector<std::string> out;
                if (v.isArray()) {
                    for (auto const& e : v) {
                        if (e.isString()) out.push_back(e.asString().unwrapOr(""));
                    }
                }
                return out;
            };
            if (brief.contains("shapes")) o.drawShapes = names(brief["shapes"]);
            else if (reference && (*reference).contains("shapes")) o.drawShapes = names((*reference)["shapes"]);
            else if (auto json = readJson("shapes.json")) o.drawShapes = names((*json)["shapes"]);
        }
        if (reference && part("inside", true) && (*reference)["inside"].isArray()) {
            for (auto const& d : (*reference)["inside"]) {
                ApplyOptions::InsideDetail det;
                det.piece = pieceOf(d);
                if (det.piece.id <= 0) continue;
                det.nx = d["nx"].asDouble().unwrapOr(0);
                det.ny = d["ny"].asDouble().unwrapOr(0);
                det.outline = d["outline"].asBool().unwrapOr(false);
                det.glow = d["glow"].asBool().unwrapOr(false);
                o.inside.push_back(det);
            }
        }
        if (auto what = strArg(args, "what", ""); what == "monster" || what == "structure") o.monster = what == "monster" ? 1 : 0;
        if (reference && (*reference)["glow_inside"].isArray()) {
            for (auto const& v : (*reference)["glow_inside"]) {
                if (auto i = v.asInt()) o.glowInside.insert(static_cast<int>(i.unwrap()));
            }
        }
        if (reference && (*reference)["edge_to_texture"].isArray()) {
            for (auto const& v : (*reference)["edge_to_texture"]) {
                if (auto i = v.asInt()) o.edgeToTexture.insert(static_cast<int>(i.unwrap()));
            }
        }
        // Layout by rules, with the creator's single ornaments as units.
        if (reference && (*reference)["layout"].isString()) {
            o.layout = (*reference)["layout"].asString().unwrapOr("");
            if ((*reference)["units"].isObject()) {
                for (auto const& u : (*reference)["units"]) {
                    auto key = u.getKey();
                    if (!key || !u.isArray()) continue;
                    std::vector<MotifPiece> pieces;
                    for (auto const& f : u) {
                        MotifPiece mp = pieceOf(f);
                        if (mp.id <= 0) continue;
                        auto const tint = f["tint"].asString().unwrapOr("accent");
                        mp.color = tint == "glow" ? 2 : tint == "hot" ? 3 : tint == "white" ? 4 : tint == "own" ? 5 : tint == "fill" ? 6 : tint == "pink" ? 7 : 1;
                        mp.detail = 0;
                        pieces.push_back(mp);
                    }
                    o.units[*key] = pieces;
                }
            }
        }
        // Ornament templates from the reference (the creator's real pieces for each ornament).
        if (reference && part("ornaments", true) && (*reference)["ornaments"].isArray()) {
            for (auto const& d : (*reference)["ornaments"]) {
                ApplyOptions::Ornament orn;
                orn.name = d["name"].asString().unwrapOr("");
                orn.place = d["place"].asString().unwrapOr("center");
                orn.w = d["w"].asDouble().unwrapOr(30);
                orn.h = d["h"].asDouble().unwrapOr(30);
                if (d["pieces"].isArray()) {
                    for (auto const& f : d["pieces"]) {
                        MotifPiece mp = pieceOf(f);
                        if (mp.id <= 0) continue;
                        auto const tint = f["tint"].asString().unwrapOr("accent");
                        mp.color = tint == "second" ? 2 : tint == "fill" ? 3 : 1;
                        mp.detail = 0;
                        orn.pieces.push_back(mp);
                    }
                }
                if (!orn.pieces.empty()) o.ornaments.push_back(std::move(orn));
            }
        }
        o.beams = part("beams", true);
        if (!boolArg(args, "inset", true) || (reference && (*reference)["inset"].isBool() && !(*reference)["inset"].asBool().unwrapOr(true)))
            o.insetDepths.clear();
        {
            std::string infoError;
            auto info = objectInfo(infoError, true);
            o.spriteHeight = [info](int id) {
                if (info) {
                    if (auto it = info->find(id); it != info->end()) return it->second.h;
                }
                return 30.0;
            };
            o.spriteLength = [info](int id) {
                if (info) {
                    if (auto it = info->find(id); it != info->end()) return it->second.w;
                }
                return 30.0;
            };
        }
        o.seed = static_cast<uint32_t>(intArg(args, "seed", static_cast<int>(std::random_device {}() & 0x7fffffff)));
        o.area = bg;
        o.limit = static_cast<size_t>(std::clamp(intArg(args, "limit", static_cast<int>(kDefaultLimit)), 1, static_cast<int>(kMaxLimit)));
        timings["prepared"] = msSince();
        auto applied = applyStyles(styles, solids, anchors, o);
        // back onto the structure's own grid
        if (gridDX != 0 || gridDY != 0) {
            for (auto& sp : applied.specs) sp.x += gridDX, sp.y += gridDY;
        }
        timings["styled"] = msSince();

        // Pieces the editor can't place here (never expected, but a style file could be edited by hand).
        std::map<int, bool> placeable;
        std::set<int> skippedIds;
        std::vector<PlaceSpec> specs;
        std::vector<int> styleOf;
        std::vector<uint8_t> roles;
        for (size_t i = 0; i < applied.specs.size(); ++i) {
            int id = applied.specs[i].id;
            if (!placeable.contains(id)) placeable[id] = !checkPlaceable(id).has_value();
            if (!placeable[id]) {
                skippedIds.insert(id);
                continue;
            }
            specs.push_back(applied.specs[i]);
            styleOf.push_back(applied.styleOf[i]);
            roles.push_back(applied.roleOf[i]);
        }
        if (specs.empty()) {
            return fail("The styles had nothing to put on these blocks (try a higher density, more parts, or other blocks).");
        }

        // ---- groups for later animation
        std::vector<int> groups;
        if (args["groups"].isArray()) {
            for (auto const& g : args["groups"]) {
                int id = static_cast<int>(g.asInt().unwrapOr(0));
                if (id < 1 || id > 9999) return fail(fmt::format("group {} is out of range (1-9999)", id));
                groups.push_back(id);
            }
        }
        // One shared group for the whole piece (like Cherry Team's), so it can be pulsed or moved as one: the first
        // group id no object in the level uses, unless groups were given.
        int sharedGroup = 0;
        if (groups.empty() && boolArg(args, "group", true)) {
            std::set<int> usedGroups;
            for (auto obj : allObjects(editor)) {
                auto kv = parseObjectString(obj->getSaveString(editor));
                auto it = kv.find(57);
                if (it == kv.end()) continue;
                size_t pos = 0;
                auto const& g = it->second;
                while (pos <= g.size()) {
                    size_t dot = g.find('.', pos);
                    auto part = g.substr(pos, dot == std::string::npos ? std::string::npos : dot - pos);
                    if (!part.empty()) usedGroups.insert(std::atoi(part.c_str()));
                    if (dot == std::string::npos) break;
                    pos = dot + 1;
                }
            }
            for (int g = 1; g <= 9999 && !sharedGroup; ++g) {
                if (!usedGroups.contains(g)) sharedGroup = g;
            }
            if (sharedGroup) groups.push_back(sharedGroup);
        }
        for (auto& s : specs) s.groups = groups;
        timings["grouped"] = msSince();

        // ---- colours
        auto palette = strArg(args, "palette", "import");
        auto channels = matjson::Value::array();
        if (palette == "none") {
            for (auto& s : specs) s.color = s.detailColor = 0;
        } else if (palette == "import") {
            auto used = usedChannels(editor);
            auto existing = levelColors(editor, used);
            std::set<int> taken = used;
            std::map<std::pair<int, int>, int> mapping; // (style, its channel) -> channel here
            std::vector<std::pair<std::pair<int, int>, size_t>> order;
            for (size_t i = 0; i < specs.size(); ++i) {
                for (int ch : { specs[i].color, specs[i].detailColor }) {
                    if (ch >= 1 && ch <= 999 && !mapping.contains({ styleOf[i], ch })) {
                        mapping[{ styleOf[i], ch }] = 0;
                        order.push_back({ { styleOf[i], ch }, i });
                    }
                }
            }
            for (auto const& [key, _] : order) {
                auto const& style = *styles[key.first];
                int player = 0;
                auto color = styleColor(style, key.second, player);
                int target = 0;
                std::string how;
                if (player) {
                    target = player == 1 ? 1005 : 1006;
                    how = player == 1 ? "player colour 1" : "player colour 2";
                } else {
                    for (auto const& [ch, c] : existing) {
                        if (c == color) {
                            target = ch;
                            how = "same colour already in this level";
                            break;
                        }
                    }
                    if (!target) {
                        target = !taken.contains(key.second) ? key.second : 0;
                        for (int ch = 1; !target && ch <= 999; ++ch) {
                            if (!taken.contains(ch)) target = ch;
                        }
                        if (!target) return fail("Every colour channel 1-999 is already used in this level.");
                        setColor(editor, target, { static_cast<GLubyte>(color.r), static_cast<GLubyte>(color.g), static_cast<GLubyte>(color.b) },
                            color.blending, static_cast<float>(color.opacity));
                        taken.insert(target);
                        existing[target] = color;
                        how = "new channel set to the style's colour";
                    }
                }
                mapping[key] = target;
                auto c = matjson::Value::object();
                c["style"] = style.name;
                c["style_channel"] = key.second;
                c["channel"] = target;
                c["color"] = hexColor(color.r, color.g, color.b);
                if (color.blending) c["blending"] = true;
                if (color.opacity < 0.999) c["opacity"] = std::round(color.opacity * 100) / 100;
                c["how"] = how;
                channels.push(c);
            }
            for (size_t i = 0; i < specs.size(); ++i) {
                if (auto it = mapping.find({ styleOf[i], specs[i].color }); it != mapping.end()) specs[i].color = it->second;
                if (auto it = mapping.find({ styleOf[i], specs[i].detailColor }); it != mapping.end()) specs[i].detailColor = it->second;
            }
            if (!dry && editor->m_objects) editor->updateObjectColors(editor->m_objects);
        } else if (palette != "keep") {
            return fail("palette must be import, keep or none");
        }

        auto extra = matjson::Value::object();
        auto names = matjson::Value::array();
        for (auto s : styles) names.push(s->name);
        extra["styles"] = names;
        extra["target"] = target;
        auto counts = matjson::Value::object();
        counts["edges"] = applied.edgesDecorated;
        counts["corners"] = applied.cornersDecorated;
        counts["on_blocks"] = applied.cellsDecorated;
        counts["background_patches"] = applied.patchesDecorated;
        counts["slopes_and_shapes"] = applied.shapesDecorated;
        counts["blocks_filled"] = applied.blocksFilled;
        counts["slopes_and_shapes_filled"] = applied.shapesFilled;
        if (!applied.shapesWithoutFill.empty()) extra["shapes_without_fill"] = fmt::format("{}", fmt::join(applied.shapesWithoutFill, ", "));
        if (!applied.shapesWithoutMotifs.empty()) {
            extra["shapes_without_style_motifs"] = fmt::format("{} (none of these styles decorated a solid of that shape)", fmt::join(applied.shapesWithoutMotifs, ", "));
        }
        extra["decorated"] = counts;
        extra["seed"] = static_cast<int>(o.seed);
        if (channels.size()) extra["colour_channels"] = channels;

        // Scene colours: the background, ground, middleground and line colours of the first style that set them, so
        // the deco is seen against what its creator drew it on (hell: black shapes, additive red glow on black).
        // The old colours are in the answer so they can be put back with set_color_channel.
        if (boolArg(args, "scene_colors", false)) {
            auto scene = matjson::Value::array();
            auto manager = editor->m_levelSettings ? editor->m_levelSettings->m_effectManager : nullptr;
            std::vector<int> sceneChannels { 1000, 1001, 1009, 1013, 1014, 1002 };
            if (boolArg(args, "object_color", false)) sceneChannels.push_back(1004);
            for (int ch : sceneChannels) {
                Style const* from = nullptr;
                for (auto s : styles) {
                    for (auto const& c : s->palette) {
                        if (c.channel == ch) from = s;
                    }
                    if (from) break;
                }
                if (!from) continue;
                int player = 0;
                auto color = styleColor(*from, ch, player);
                if (player) continue;
                auto e = matjson::Value::object();
                e["channel"] = ch;
                e["name"] = ch == 1000 ? "background" : ch == 1001 ? "ground 1" : ch == 1009 ? "ground 2" : ch == 1002 ? "line" : ch == 1004 ? "object" : "middleground";
                if (manager) {
                    if (auto old = manager->getColorAction(ch)) {
                        e["was"] = hexColor(old->m_fromColor.r, old->m_fromColor.g, old->m_fromColor.b);
                        if (old->m_blending) e["was_blending"] = true;
                    }
                }
                setColor(editor, ch, { static_cast<GLubyte>(color.r), static_cast<GLubyte>(color.g), static_cast<GLubyte>(color.b) },
                    color.blending, static_cast<float>(color.opacity));
                e["now"] = hexColor(color.r, color.g, color.b);
                if (color.blending) e["blending"] = true;
                e["from_style"] = from->name;
                scene.push(e);
            }
            extra["scene_colours"] = scene;
        }
        if (applied.truncated) extra["truncated"] = fmt::format("Stopped at the limit of {} objects.", o.limit);
        if (!skippedIds.empty()) extra["skipped_ids"] = fmt::format("{}", fmt::join(skippedIds, ", "));
        extra["tip"] = "Take a screenshot to judge it. Not right? undo, then try another seed, a different density, or other parts.";
        // Hide the structure's own blocks (they still collide): only the decoration shows.
        if (boolArg(args, "hide_blocks", true) && o.fill) {
            auto hiddenUids = matjson::Value::array();
            for (auto obj : structure) {
                if (obj->m_isHide) continue;
                if (!dry) obj->m_isHide = true;
                hiddenUids.push(obj->m_uniqueID);
            }
            if (hiddenUids.size()) {
                extra["hidden_blocks"] = hiddenUids;
                extra["hidden_note"] = "The structure's blocks are hidden (still solid). Show them again with set_hidden {uids, hidden:false}.";
            }
        }
        if (applied.droppedOutside) extra["details_outside_left_out"] = applied.droppedOutside;
        if (applied.mirrored) extra["mirrored_about_x"] = applied.mirrorAxis;
        if (applied.ringsPlaced) extra["inset_rings"] = applied.ringsPlaced;
        if (applied.beamsPlaced) extra["beams"] = applied.beamsPlaced;
        if (applied.spikesCopied) extra["spikes_decorated"] = applied.spikesCopied;
        if (applied.features) extra["features_lit"] = applied.features;
        if (sharedGroup) extra["group"] = sharedGroup;
        if (o.layered && applied.glowsPlaced) {
            auto g = matjson::Value::object();
            for (auto const& [part, id] : applied.glowOf) g[part] = fmt::format("{} ({})", id, spriteOf(id));
            extra["glow_per_part"] = g;
        }

        int familyBase = 0, familyHot = 0;
        // Outlines and details that would be dark on a dark scene (black on black) take the style's brightest colour:
        // outlines the full accent, details a darker shade of it, so they read in front of the fill.
        if (o.layered && boolArg(args, "visible_on_dark", true)) {
            auto manager = editor->m_levelSettings ? editor->m_levelSettings->m_effectManager : nullptr;
            std::string infoError;
            auto info = objectInfo(infoError, true);
            struct Rgb {
                int r = 255, g = 255, b = 255;
                bool blending = false;
                float opacity = 1;
            };
            auto colorOf = [&](int ch) {
                Rgb c;
                if (auto pl = planned.find(ch); pl != planned.end()) {
                    return Rgb { pl->second.r, pl->second.g, pl->second.b, pl->second.blending, pl->second.opacity };
                }
                if (manager) {
                    if (auto a = manager->getColorAction(ch)) {
                        c = { a->m_fromColor.r, a->m_fromColor.g, a->m_fromColor.b, a->m_blending, a->m_fromOpacity };
                    }
                }
                return c;
            };
            auto channelOf = [&](PlaceSpec const& sp) {
                if (sp.color) return sp.color;
                if (info) {
                    if (auto it = info->find(sp.id); it != info->end() && it->second.defColor > 0) return it->second.defColor;
                }
                return 1004;
            };
            auto luma = [](Rgb const& c) { return 0.299 * c.r + 0.587 * c.g + 0.114 * c.b; };
            Rgb const bg = colorOf(1000);
            bool const darkScene = luma(bg) < 60;
            int accent = 0;
            double accentScore = 0;
            for (auto const& sp : specs) {
                int ch = channelOf(sp);
                if (ch < 1 || ch > 999) continue;
                auto c = colorOf(ch);
                double score = std::max({ c.r, c.g, c.b }) * c.opacity;
                if (score > accentScore + 1) {
                    accentScore = score;
                    accent = ch;
                }
            }
            // Glow pieces without a colour (the player's glows.json) take the accent too.
            if (accent) {
                for (size_t i = 0; i < specs.size(); ++i) {
                    if (roles[i] == 3 && !specs[i].color) specs[i].color = accent;
                }
            }
            // Colour family (Cherry Team's way): one base channel in the accent colour and copies of it for the outlines
            // (40%), details (65%), glow (additive), beams (18%) and the inset rings' light edge (15%); the fill keeps
            // its dark colour. Pulsing the base channel recolours the whole piece.
            bool familyDone = false;
            // The brief's base colour makes the family even when the style's own pieces are near-black (GRIEF).
            bool const briefBase = brief["colors"].isObject() && brief["colors"]["base"].isString();
            if (boolArg(args, "color_family", true) && ((accent && accentScore >= 20) || briefBase)) {
                auto used = usedChannels(editor);
                for (auto const& sp : specs) used.insert(sp.color);
                auto freeChannel = [&]() {
                    for (int ch = 1; ch <= 999; ++ch) {
                        if (!used.contains(ch)) {
                            used.insert(ch);
                            return ch;
                        }
                    }
                    return 0;
                };
                // The accent at full brightness (the hue the style glows in), so the family reads on a dark scene.
                Rgb a = accent ? colorOf(accent) : Rgb {};
                if (int const top = std::max({ a.r, a.g, a.b }); top > 0 && top < 255) {
                    a.r = a.r * 255 / top;
                    a.g = a.g * 255 / top;
                    a.b = a.b * 255 / top;
                }
                auto const bc = brief["colors"];
                cocos2d::ccColor3B const rgb = hexToColor(bc["base"].asString().unwrapOr(""),
                    { static_cast<GLubyte>(a.r), static_cast<GLubyte>(a.g), static_cast<GLubyte>(a.b) });
                cocos2d::ccColor3B const hotRgb = hexToColor(bc["hot"].asString().unwrapOr(""), { 255, 236, 170 });
                auto op = [&](char const* key, double def) { return static_cast<float>(std::clamp(bc[key].asDouble().unwrapOr(def), 0.0, 1.0)); };
                int const base = freeChannel();
                familyBase = base;
                auto copyOf = [&](int ch, bool blending, float opacity, char const* role) { setColor(editor, ch, rgb, blending, opacity, base, role); };
                int outline = 0, detail = 0, glow = 0, beam = 0, ring = 0, hot = 0;
                if (base && (outline = freeChannel()) && (detail = freeChannel()) && (glow = freeChannel()) && (beam = freeChannel()) &&
                    (ring = freeChannel()) && (hot = freeChannel())) {
                    // The hot core of a glow (eyes): yellow fading to white, additive, on top of the coloured glow.
                    familyHot = hot;
                    setColor(editor, hot, hotRgb, true, 1.0f, 0, "hot core (eyes)");
                    setColor(editor, base, rgb, false, 1.0f, 0, "base: pulse this to recolour everything");
                    copyOf(outline, false, op("outlines", 0.4), "outlines");
                    copyOf(detail, false, op("details", 0.65), "details + spikes");
                    copyOf(glow, true, op("glow", 1.0), "glow (additive)");
                    copyOf(beam, false, op("beams", 0.18), "beams");
                    copyOf(ring, false, op("ring_light", 0.15), "bevel light edge");
                    int const eyeOutline = freeChannel();
                    if (eyeOutline) copyOf(eyeOutline, false, op("eye_outline", 0.9), "eye outline");
                    int fillChannel = 0;
                    for (size_t i = 0; i < specs.size() && !fillChannel; ++i) {
                        if (roles[i] == 0) fillChannel = channelOf(specs[i]);
                    }
                    // The brief's fill colour (e.g. a dark red instead of the style's grey-black): its own channel.
                    bool const ownFill = bc["fill"].isString();
                    if (ownFill) {
                        if (int const f = freeChannel()) {
                            setColor(editor, f, hexToColor(bc["fill"].asString().unwrapOr(""), { 20, 0, 0 }), false, 1.0f, 0, "fill");
                            fillChannel = f;
                        }
                    }
                    int whiteCh = 0, pinkCh = 0;
                    for (size_t i = 0; i < specs.size(); ++i) {
                        auto& sp = specs[i];
                        sp.detailColor = 0;
                        switch (roles[i]) {
                        case 0: if (ownFill) sp.color = fillChannel; break;
                        case 1: sp.color = o.pieceKind(sp.id) == 1 ? outline : o.pieceKind(sp.id) == 2 ? glow : detail; break;
                        case 3: sp.color = glow; break;
                        case 4: sp.color = ring; break;
                        case 5: sp.color = fillChannel; break;
                        case 6: sp.color = beam; break;
                        case 7: sp.color = detail; break;
                        case 8: sp.color = fillChannel; break; // eyes: dark, lit by their glows
                        case 9: sp.color = hot; break;
                        case 10: sp.color = eyeOutline; break;
                        case 12: sp.color = outline; break;
                        case 13: sp.color = detail; break;
                        case 14: sp.color = hot; break; // drawn ornament lines in the second accent (cyan in Tsunami)
                        case 15: sp.color = detail; break; // ornament template: accent
                        case 16: sp.color = hot; break;    // ornament template: second accent
                        case 17: sp.color = fillChannel; break; // ornament template: fill
                        case 18: sp.color = beam; break; // ornament template: accent texture behind (dimmed copy)
                        case 19: { // layout unit: white (foam), its own channel made on first use
                            if (!whiteCh) {
                                whiteCh = freeChannel();
                                if (whiteCh) setColor(editor, whiteCh, hexToColor(bc["white"].asString().unwrapOr("#F2FBFF"), { 242, 251, 255 }), false, 1.0f, 0, "white (foam)");
                            }
                            sp.color = whiteCh;
                            break;
                        }
                        case 20: sp.color = 0; break; // layout unit: the piece's own colour (pink spikes)
                        case 21: { // layout unit: pink (the water's little spikes), its own channel made on first use
                            if (!pinkCh) {
                                pinkCh = freeChannel();
                                if (pinkCh) setColor(editor, pinkCh, hexToColor(bc["pink"].asString().unwrapOr("#FF6FC8"), { 255, 111, 200 }), false, 1.0f, 0, "pink (spikes)");
                            }
                            sp.color = pinkCh;
                            break;
                        }
                        case 11: sp.color = o.pieceKind(sp.id) == 2 ? glow : o.pieceKind(sp.id) == 1 ? outline : detail; break;
                        default: break;
                        }
                        // the hot colour through the objects' own HSV (colors.hot_hsv "h a s a v a sAdd a vAdd")
                        if ((roles[i] == 9 || roles[i] == 14 || roles[i] == 16) && bc["hot_hsv"].isString())
                            sp.keys.push_back({ 41, "1" }), sp.keys.push_back({ 43, bc["hot_hsv"].asString().unwrapOr("") });
                        // the pink pieces through their own HSV too (colors.pink_hsv)
                        if (roles[i] == 21 && bc["pink_hsv"].isString())
                            sp.keys.push_back({ 41, "1" }), sp.keys.push_back({ 43, bc["pink_hsv"].asString().unwrapOr("") });
                    }
                    auto v = matjson::Value::object();
                    v["base"] = base;
                    v["color"] = hexColor(a.r, a.g, a.b);
                    v["outlines"] = outline;
                    v["details"] = detail;
                    v["glow"] = glow;
                    v["beams"] = beam;
                    v["ring_light"] = ring;
                    v["hot_core"] = hot;
                    v["note"] = "All copy the base channel: change or pulse the base to recolour the whole piece.";
                    extra["color_family"] = v;
                    familyDone = true;
                }
            }
            if (!familyDone && darkScene && accent && accentScore >= 100) {
                Rgb const a = colorOf(accent);
                int dimChannel = 0;
                int outlines = 0, details = 0;
                for (size_t i = 0; i < specs.size(); ++i) {
                    if (roles[i] != 1) continue;
                    int const kind = o.pieceKind(specs[i].id);
                    if (kind == 2) continue;
                    auto c = colorOf(channelOf(specs[i]));
                    if (luma(c) * c.opacity >= 60 && !c.blending) continue;
                    if (c.blending && std::max({ c.r, c.g, c.b }) * c.opacity >= 100) continue; // a visible additive colour
                    if (kind == 1) {
                        specs[i].color = accent;
                        outlines++;
                    } else {
                        if (!dimChannel) {
                            auto used = usedChannels(editor);
                            for (auto const& sp : specs) used.insert(sp.color);
                            for (int ch = 1; ch <= 999 && !dimChannel; ++ch) {
                                if (!used.contains(ch)) dimChannel = ch;
                            }
                            if (!dimChannel) break;
                            setColor(editor, dimChannel,
                                { static_cast<GLubyte>(a.r * 0.6), static_cast<GLubyte>(a.g * 0.6), static_cast<GLubyte>(a.b * 0.6) }, false, 1.0f);
                        }
                        specs[i].color = dimChannel;
                        details++;
                    }
                }
                if (outlines || details) {
                    auto v = matjson::Value::object();
                    v["accent_channel"] = accent;
                    v["accent"] = hexColor(a.r, a.g, a.b);
                    v["outlines_recoloured"] = outlines;
                    if (dimChannel) v["detail_channel"] = dimChannel;
                    v["details_recoloured"] = details;
                    extra["visible_on_dark"] = v;
                }
            }
        }
        timings["coloured"] = msSince();

        // ---- pulses: pulse triggers on the colour family (the base channel recolours the whole piece), with the
        // styles' creators' timings and spacing, along the stretch where the player sees the piece. The brief's
        // pulses (a list, or false) win.
        auto pulsesOut = matjson::Value::array();
        std::vector<PlaceSpec> triggers;
        auto structBox = boundsOf(objs);
        if (!(brief.contains("pulses") && brief["pulses"].isBool() && !brief["pulses"].asBool().unwrapOr(true)) &&
            boolArg(args, "pulses", true) && structBox) {
            std::vector<matjson::Value> list;
            if (brief["pulses"].isArray()) {
                for (auto const& pl : brief["pulses"]) list.push_back(pl);
            } else if (familyBase) {
                // Defaults from the styles' habits.
                std::string fades = "0/0.05/0.2";
                std::string color;
                int every = 120;
                auto const baseHex = planned.contains(familyBase)
                    ? hexColor(planned[familyBase].r, planned[familyBase].g, planned[familyBase].b) : std::string();
                for (auto st : styles) {
                    auto const& pu = st->animation["pulse"];
                    if (!pu.isObject()) continue;
                    if (auto f = pu["fade_in_hold_fade_out"]; f.isArray() && f.size()) fades = f[0][0].asString().unwrapOr(fades);
                    if (auto c = pu["colors"]; c.isArray()) {
                        for (auto const& e : c) {
                            auto hx = e[0].asString().unwrapOr("");
                            if (hx.empty() || hx == "#000000" || lower(hx) == lower(baseHex)) continue;
                            color = hx;
                            break;
                        }
                    }
                    if (auto sp = pu["spacing_units"]; sp.isArray() && sp.size()) every = std::clamp(static_cast<int>(sp[0][0].asInt().unwrapOr(120)), 30, 600);
                    break;
                }
                if (color.empty()) color = "#FFFFFF";
                double fi = 0, ho = 0.05, fo = 0.2;
                std::sscanf(fades.c_str(), "%lf/%lf/%lf", &fi, &ho, &fo);
                if (fi + ho + fo < 0.05) fo = 0.2;
                auto beat = matjson::Value::object();
                beat["name"] = "beat";
                beat["target"] = "base";
                beat["color"] = color;
                beat["fade_in"] = fi;
                beat["hold"] = ho;
                beat["fade_out"] = fo;
                beat["from_x"] = std::floor(structBox->minX - 600);
                beat["to_x"] = std::ceil(structBox->maxX);
                beat["every"] = every;
                list.push_back(beat);
                if (familyHot) {
                    auto eyes = matjson::Value::object();
                    eyes["name"] = "eyes flicker";
                    eyes["target"] = "hot";
                    eyes["color"] = "#FFFFFF";
                    eyes["fade_in"] = 0;
                    eyes["hold"] = 0.05;
                    eyes["fade_out"] = 0.25;
                    eyes["from_x"] = std::floor(structBox->minX - 600 + every / 2.0);
                    eyes["to_x"] = std::ceil(structBox->maxX);
                    eyes["every"] = every * 2;
                    list.push_back(eyes);
                }
            }
            for (auto const& pl : list) {
                int ch = 0;
                bool toGroup = false;
                if (pl["target"].isString()) {
                    auto t = pl["target"].asString().unwrapOr("");
                    if (t.rfind("group", 0) == 0) {
                        toGroup = true; // "group N": pulse every object in group N (main and detail colour)
                        ch = std::atoi(t.c_str() + 5);
                    } else {
                        ch = t == "base" ? familyBase : t == "hot" ? familyHot : std::atoi(t.c_str());
                    }
                } else {
                    ch = static_cast<int>(pl["target"].asInt().unwrapOr(0));
                }
                if (ch <= 0) continue;
                auto c = hexToColor(pl["color"].asString().unwrapOr("#FFFFFF"), { 255, 255, 255 });
                double const fi = pl["fade_in"].asDouble().unwrapOr(0), ho = pl["hold"].asDouble().unwrapOr(0.05), fo = pl["fade_out"].asDouble().unwrapOr(0.2);
                std::vector<double> xs;
                if (pl["x"].isArray()) {
                    for (auto const& x : pl["x"]) xs.push_back(x.asDouble().unwrapOr(0));
                } else {
                    double const from = pl["from_x"].asDouble().unwrapOr(structBox->minX - 600), to = pl["to_x"].asDouble().unwrapOr(structBox->maxX);
                    double const every = std::max(15.0, pl["every"].asDouble().unwrapOr(120));
                    for (double x = from; x <= to && xs.size() < 400; x += every) xs.push_back(x);
                }
                for (double x : xs) {
                    PlaceSpec t;
                    t.id = 1006;
                    t.x = x;
                    t.y = structBox->maxY + 60;
                    t.keys = { { 51, std::to_string(ch) }, { 52, toGroup ? "1" : "0" }, { 48, "0" }, { 7, std::to_string(c.r) }, { 8, std::to_string(c.g) },
                        { 9, std::to_string(c.b) }, { 45, fmt::format("{}", fi) }, { 46, fmt::format("{}", ho) }, { 47, fmt::format("{}", fo) },
                        { 36, "1" } };
                    // HSV mode: {"h": shift, "s": x, "v": x, "s_add": bool, "v_add": bool, "copy": channel}: the pulse
                    // takes the copy channel's colour (0: the target's own) through this HSV change
                    if (pl["hsv"].isObject()) {
                        auto const& h = pl["hsv"];
                        for (auto& [k, v] : t.keys) {
                            if (k == 48) v = "1";
                        }
                        t.keys.push_back({ 49, fmt::format("{}a{}a{}a{}a{}", h["h"].asDouble().unwrapOr(0), h["s"].asDouble().unwrapOr(1),
                                                    h["v"].asDouble().unwrapOr(1), h["s_add"].asBool().unwrapOr(false) ? 1 : 0,
                                                    h["v_add"].asBool().unwrapOr(false) ? 1 : 0) });
                        t.keys.push_back({ 50, std::to_string(h["copy"].asInt().unwrapOr(0)) });
                    }
                    triggers.push_back(std::move(t));
                }
                auto shown = pl;
                shown["channel"] = ch;
                shown["triggers"] = static_cast<int>(xs.size());
                pulsesOut.push(shown);
            }
        }
        if (pulsesOut.size()) extra["pulses"] = pulsesOut;

        // ---- plan only: the brief, nothing placed or changed
        if (plan) {
            auto out = matjson::Value::object();
            out["brief_for"] = target;
            out["styles"] = names;
            auto structJson = matjson::Value::object();
            structJson["block_cells"] = static_cast<int>(solids.size());
            structJson["shapes"] = static_cast<int>(anchors.size());
            structJson["features_eyes"] = applied.features;
            structJson["spikes"] = static_cast<int>(spikes.size());
            if (applied.mirrored) structJson["mirror_axis_x"] = applied.mirrorAxis;
            if (structBox) structJson["bounds"] = fmt::format("x {:.0f}-{:.0f}, y {:.0f}-{:.0f}", structBox->minX, structBox->maxX, structBox->minY, structBox->maxY);
            out["structure"] = structJson;
            // Layers, bottom to top, with the pieces each uses.
            char const* roleName[19] = { "1 fill", "2 details/outlines", "background", "4 glow", "1b bevel light edge", "1c bevel dark panel", "1d eye beams",
                "3 spikes", "1d eyes (dark)", "4b hot glow core", "3b eye outline", "3c inside details", "3d drawn shapes", "3e spike motif details", "3f ornament lines (hot)", "5 ornament (accent)", "5 ornament (second accent)", "5 ornament (fill)", "5 ornament (dim accent texture)" };
            std::map<std::string, std::map<std::string, int>> layers;
            for (size_t i = 0; i < specs.size(); ++i) {
                auto const& sp = specs[i];
                std::string const piece = fmt::format("{} {} ch{}{}", sp.id, spriteOf(sp.id), sp.color, sp.zLayer ? fmt::format(" {}", zLayerName(sp.zLayer)) : "");
                layers[roleName[std::min<int>(roles[i], 18)]][piece]++;
            }
            auto layersJson = matjson::Value::object();
            for (auto const& [name, pieces] : layers) {
                auto pj = matjson::Value::object();
                for (auto const& [piece, n] : pieces) pj[piece] = n;
                layersJson[name] = pj;
            }
            out["layers"] = layersJson;
            auto colorsJson = matjson::Value::array();
            for (auto const& [ch, c] : planned) {
                auto cj = matjson::Value::object();
                cj["channel"] = ch;
                cj["color"] = hexColor(c.r, c.g, c.b);
                if (c.blending) cj["blending"] = true;
                if (c.opacity < 0.999f) cj["opacity"] = std::round(c.opacity * 100) / 100;
                if (c.copyOf) cj["copies"] = c.copyOf;
                if (!c.role.empty()) cj["role"] = c.role;
                colorsJson.push(cj);
            }
            out["colors"] = colorsJson;
            auto glowsJson = matjson::Value::object();
            for (auto const& [part, id] : applied.glowOf) glowsJson[part] = fmt::format("{} {}", id, spriteOf(id));
            out["glow_per_part"] = glowsJson;
            out["pulses"] = pulsesOut;
            // What to send back (edited) as `brief` to decorate_with_style.
            auto editable = matjson::Value::object();
            auto ec = matjson::Value::object();
            if (familyBase && planned.contains(familyBase)) ec["base"] = hexColor(planned[familyBase].r, planned[familyBase].g, planned[familyBase].b);
            if (familyHot && planned.contains(familyHot)) ec["hot"] = hexColor(planned[familyHot].r, planned[familyHot].g, planned[familyHot].b);
            for (auto const& [ch, c] : planned) {
                if (c.role == "fill") ec["fill"] = hexColor(c.r, c.g, c.b);
            }
            for (auto const& [ch, c] : planned) {
                if (!c.copyOf) continue;
                char const* key = c.role == "outlines" ? "outlines" : c.role == "details + spikes" ? "details" : c.role == "glow (additive)" ? "glow"
                    : c.role == "beams" ? "beams" : c.role == "bevel light edge" ? "ring_light" : c.role == "eye outline" ? "eye_outline" : nullptr;
                if (key) ec[key] = std::round(c.opacity * 100) / 100;
            }
            editable["colors"] = ec;
            editable["pulses"] = pulsesOut;
            auto shapesJson = matjson::Value::array();
            for (auto const& n : o.drawShapes) shapesJson.push(n);
            editable["shapes"] = shapesJson;
            out["editable_brief"] = editable;
            out["counts"] = fmt::format("{} pieces + {} pulse triggers", specs.size(), triggers.size());
            out["next"] = "Show this brief to the player, change what they ask for in editable_brief, then call decorate_with_style with the "
                          "same arguments plus brief = the edited editable_brief (glows can go in brief.glows, same format as glows.json).";
            return ok(out);
        }

        if (pulsesOnly) {
            if (triggers.empty()) return fail("No pulses to add: give brief.pulses with target channel numbers.");
            auto pe = matjson::Value::object();
            pe["pulses"] = pulsesOut;
            return placeBatch(editor, std::move(triggers), "pulse triggers", pe);
        }
        extra["timings_ms"] = timings;
        auto result = placeBatch(editor, std::move(specs), "styled decoration", extra);
        if (!triggers.empty() && !result.isError) {
            size_t const n = triggers.size();
            auto tr = placeBatch(editor, std::move(triggers), "pulse triggers", matjson::Value::object());
            if (auto parsed = matjson::parse(result.text); parsed) {
                auto j = parsed.unwrap();
                j["pulse_triggers"] = tr.isError ? matjson::Value(fmt::format("failed: {}", tr.text)) : matjson::Value(static_cast<int>(n));
                j["note"] = "Two undo steps: the pulse triggers, then the deco. The pulse triggers are selected.";
                result.text = j.dump();
            }
        }
        return result;
    }
    } // namespace

    // ====================================================================== learn_reference
    namespace {
        fs::path referencesDir() {
            auto d = stylesDir() / "references";
            std::error_code ec;
            fs::create_directories(d, ec);
            return d;
        }

        double wrap360(double a) {
            a = std::fmod(a, 360.0);
            if (a < 0) a += 360.0;
            if (a >= 359.5) a = 0;
            return a;
        }

        struct ResolvedColor {
            int r = 255, g = 255, b = 255;
            bool blending = false;
            float opacity = 1;
            int copyOf = 0;
        };

        // A channel's colour in this level, following copies (to the colour it really shows).
        ResolvedColor resolveColor(LevelEditorLayer* editor, int ch) {
            ResolvedColor out;
            auto manager = editor->m_levelSettings ? editor->m_levelSettings->m_effectManager : nullptr;
            if (!manager) return out;
            auto a = manager->getColorAction(ch);
            if (!a) return out;
            out = { a->m_fromColor.r, a->m_fromColor.g, a->m_fromColor.b, a->m_blending, a->m_fromOpacity, a->m_copyID };
            int hops = 0;
            int at = a->m_copyID;
            while (at > 0 && hops++ < 6) {
                auto c = manager->getColorAction(at);
                if (!c) break;
                out.r = c->m_fromColor.r;
                out.g = c->m_fromColor.g;
                out.b = c->m_fromColor.b;
                at = c->m_copyID;
            }
            return out;
        }

        // One glow seen on one part: a signature (piece, turn, size, flips, hot) and its offsets on each anchor.
        struct Seen {
            MotifPiece piece;
            std::set<std::string> anchors;
            int most = 1; // most copies on one anchor (doubled glows)
            double su = 0, sv = 0;
            int n = 0;
        };
        struct PartSeen {
            std::map<std::string, Seen> sigs;
            std::set<std::string> anchors; // anchors that had any glow
        };
    }

    ToolResult learnReferenceTool(matjson::Value const& args) {
        std::string error;
        auto editor = editorFor(true, error);
        if (!editor) return fail(error);
        auto name = strArg(args, "name", "");
        if (name.empty()) return fail("Give the reference a name (e.g. \"green creature\").");
        auto objs = selectedObjects(editor);
        if (objs.size() < 3) return fail("Select the decorated piece to learn from (its blocks and all its deco).");

        // ---- the structure inside the piece
        std::vector<Rect> rects, strokes;
        std::vector<ShapeAnchor> anchors;
        std::vector<GameObject*> structure;
        std::vector<PlaceSpec> spikes;
        splitSolids(objs, rects, anchors, &structure, &strokes, &spikes);
        auto solids = CellSet::fromRects(rects);
        encloseCells(solids, rects, strokes, anchors);
        std::set<GameObject*> inStructure(structure.begin(), structure.end());
        std::vector<std::pair<int, int>> cells;
        solids.forEach([&](int cx, int cy) { cells.push_back({ cx, cy }); });
        double midX = 0;
        for (auto const& [cx, cy] : cells) midX += cx * 30 + 15;
        if (!cells.empty()) midX /= cells.size();
        auto isFeature = [&](ShapeAnchor const& a) {
            bool const turned = std::fmod(std::fabs(a.rot), 180.0) > 45 && std::fmod(std::fabs(a.rot), 180.0) < 135;
            double const hw = turned ? a.hh : a.hw, hh = turned ? a.hw : a.hh;
            auto cell = [](double v) { return static_cast<int>(std::floor(v / 30)); };
            return solids.has(cell(a.x - hw - 15), cell(a.y)) && solids.has(cell(a.x + hw + 15), cell(a.y)) &&
                solids.has(cell(a.x), cell(a.y - hh - 15)) && solids.has(cell(a.x), cell(a.y + hh + 15));
        };
        std::vector<ShapeAnchor> features;
        for (auto const& a : anchors) {
            if (isFeature(a)) features.push_back(a);
        }
        bool const eyesFromShapes = !features.empty();

        // ---- every deco piece, read from its save string
        struct Piece {
            GameObject* obj;
            int id;
            double x, y, rot, sx, sy;
            bool fx, fy;
            int color, detail, z;
            std::vector<int> groups;
        };
        std::vector<Piece> pieces;
        std::set<int> pieceGroups;
        for (auto obj : objs) {
            if (inStructure.contains(obj)) continue;
            auto kv = parseObjectString(obj->getSaveString(editor));
            auto num = [&](int key, double def) { auto v = kv.find(key); return v == kv.end() || v->second.empty() ? def : std::atof(v->second.c_str()); };
            Piece p { obj, obj->m_objectID, obj->getPositionX(), obj->getPositionY(), num(6, 0), 1, 1, num(4, 0) > 0.5, num(5, 0) > 0.5,
                static_cast<int>(num(21, 0)), static_cast<int>(num(22, 0)), static_cast<int>(num(24, 0)), {} };
            double const legacy = num(32, 1);
            p.sx = num(128, legacy);
            p.sy = num(129, legacy);
            if (auto g = kv.find(57); g != kv.end()) {
                std::stringstream ss(g->second);
                std::string part;
                while (std::getline(ss, part, '.')) {
                    if (!part.empty()) {
                        p.groups.push_back(std::atoi(part.c_str()));
                        pieceGroups.insert(p.groups.back());
                    }
                }
            }
            pieces.push_back(std::move(p));
        }
        if (pieces.empty()) return fail("The selection has no decoration pieces (only blocks). Select the decorated piece with its deco.");

        // Eyes drawn without a shape: a stack of three or more round glows on one spot (a core inside a halo) is an eye.
        if (!eyesFromShapes) {
            std::vector<bool> used(pieces.size(), false);
            for (size_t i = 0; i < pieces.size(); ++i) {
                auto f = spriteOf(pieces[i].id);
                if (used[i] || f.find("emptyFrame") == std::string::npos) continue;
                std::vector<size_t> stack { i };
                for (size_t j = i + 1; j < pieces.size(); ++j) {
                    if (!used[j] && pieces[j].id == pieces[i].id && std::hypot(pieces[j].x - pieces[i].x, pieces[j].y - pieces[i].y) < 3) stack.push_back(j);
                }
                if (stack.size() < 3) continue;
                for (auto k : stack) used[k] = true;
                ShapeAnchor eye;
                eye.shape = "eye";
                eye.x = pieces[i].x;
                eye.y = pieces[i].y;
                eye.hw = eye.hh = 6;
                features.push_back(eye);
            }
        }

        std::string infoError;
        auto info = objectInfo(infoError, true);
        auto kindOfPiece = [](int id) {
            auto f = spriteOf(id);
            for (auto& c : f) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (f.find("gradient") != std::string::npos || f.find("glow") != std::string::npos || f.find("shine") != std::string::npos ||
                f.find("spiral") != std::string::npos || f.find("emptyframe") != std::string::npos || f.find("small_ball") != std::string::npos ||
                (f.ends_with("_g_001.png") || f.ends_with("_g2_001.png") || f.ends_with("_g3_001.png"))) return 2;
            if (f.find("outline") != std::string::npos || f.find("line") != std::string::npos) return 1;
            return 0;
        };
        auto channelOf = [&](Piece const& p) {
            if (p.color) return p.color;
            if (info) {
                if (auto it = info->find(p.id); it != info->end() && it->second.defColor > 0) return it->second.defColor;
            }
            return 1004;
        };
        auto luma = [](ResolvedColor const& c) { return 0.299 * c.r + 0.587 * c.g + 0.114 * c.b; };

        // ---- colour family: the channel the piece's channels copy most is its base
        std::map<int, int> copyTargets, glowChannels, outlineChannels, detailChannels, fillChannels;
        for (auto const& p : pieces) {
            int const ch = channelOf(p);
            auto c = resolveColor(editor, ch);
            if (c.copyOf) copyTargets[c.copyOf]++;
            int const k = kindOfPiece(p.id);
            bool const big = std::fabs(p.sx) >= 0.9 && std::fabs(p.sy) >= 0.9 && info && info->contains(p.id) &&
                info->at(p.id).w >= 28 && info->at(p.id).h >= 28 && k == 0;
            (k == 2 ? glowChannels : k == 1 ? outlineChannels : big ? fillChannels : detailChannels)[ch]++;
        }
        auto top = [](std::map<int, int> const& m) {
            int best = 0, n = 0;
            for (auto const& [ch, c] : m) {
                if (c > n) {
                    n = c;
                    best = ch;
                }
            }
            return best;
        };
        int base = top(copyTargets);
        int const glowCh = top(glowChannels);
        if (!base) base = glowCh;
        auto const baseC = resolveColor(editor, base);
        // Hot glow: a light, washed-out colour (yellow to white) unlike the base hue.
        auto isHot = [&](int ch) {
            auto c = resolveColor(editor, ch);
            int const lo = std::min({ c.r, c.g, c.b });
            return lo >= 110 && luma(c) > luma(baseC) + 40;
        };

        // ---- exposed edges and outer corners of the body
        struct Edge {
            int s;
            double x, y;
        };
        std::vector<Edge> edges;
        constexpr int dirs[4][2] = { { 0, 1 }, { 1, 0 }, { 0, -1 }, { -1, 0 } }; // top, right, bottom, left (normals)
        constexpr double tangent[4][2] = { { 1, 0 }, { 0, -1 }, { -1, 0 }, { 0, 1 } };
        constexpr double baseRot[4] = { 0, 90, 180, 270 };
        for (auto const& [cx, cy] : cells) {
            for (int s = 0; s < 4; ++s) {
                if (solids.has(cx + dirs[s][0], cy + dirs[s][1])) continue;
                edges.push_back({ s, cx * 30 + 15 + dirs[s][0] * 15.0, cy * 30 + 15 + dirs[s][1] * 15.0 });
            }
        }

        // ---- spike motif: a spike decorated on its own (no body). Everything is learned relative to the biggest spike:
        // the other spikes and non-glow pieces as details, the glows as glows, each with its own size per axis.
        if (boolArg(args, "spike_motif", cells.empty() && !spikes.empty())) {
            if (spikes.empty()) return fail("spike_motif: select a spike with its deco.");
            size_t main = 0;
            double best = -1;
            for (size_t i = 0; i < spikes.size(); ++i) {
                double const w = info && info->contains(spikes[i].id) ? info->at(spikes[i].id).w * info->at(spikes[i].id).h : 900;
                double const a = std::fabs(spikes[i].scaleX * spikes[i].scaleY) * w;
                if (a > best) {
                    best = a;
                    main = i;
                }
            }
            auto const& m = spikes[main];
            double const r = m.rotation * 3.14159265358979 / 180.0;
            double const msx = std::max(0.05, std::fabs(m.scaleX)), msy = std::max(0.05, std::fabs(m.scaleY));
            auto stack = matjson::Value::array();
            auto add = [&](int id, double x, double y, double rot, double sx, double sy, bool fx, bool fy, int z, int zo, bool detail, bool hot) {
                double const dx = x - m.x, dy = y - m.y;
                double u = (dx * std::cos(r) - dy * std::sin(r)) / msx, v = (dx * std::sin(r) + dy * std::cos(r)) / msy;
                if (m.flipX) u = -u;
                if (m.flipY) v = -v;
                auto g = matjson::Value::object();
                g["id"] = id;
                if (std::fabs(u) > 0.05) g["u"] = std::round(u * 10) / 10;
                if (std::fabs(v) > 0.05) g["v"] = std::round(v * 10) / 10;
                if (double const rr = wrap360(rot - m.rotation); rr != 0) g["rotation"] = rr;
                g["scale_x"] = std::round(sx / msx * 1000) / 1000;
                g["scale_y"] = std::round(sy / msy * 1000) / 1000;
                if (fx != m.flipX) g["flip_x"] = true;
                if (fy != m.flipY) g["flip_y"] = true;
                if (zo) g["z_order"] = zo;
                if (detail) g["detail"] = true;
                if (hot) g["hot"] = true;
                (void)z;
                stack.push(g);
            };
            for (size_t i = 0; i < spikes.size(); ++i) {
                if (i == main) continue;
                auto const& s2 = spikes[i];
                add(s2.id, s2.x, s2.y, s2.rotation, s2.scaleX, s2.scaleY, s2.flipX, s2.flipY, 0, 0, true, false);
            }
            for (auto const& p : pieces) {
                int zo = 0;
                if (auto kv = parseObjectString(p.obj->getSaveString(editor)); kv.contains(25)) zo = std::atoi(kv[25].c_str());
                bool const glow = kindOfPiece(p.id) == 2 || spriteOf(p.id).find("spikeart") != std::string::npos;
                add(p.id, p.x, p.y, p.rot, p.sx, p.sy, p.fx, p.fy, p.z, zo, !glow, glow && isHot(channelOf(p)));
            }
            auto glowsOut = matjson::Value::object();
            glowsOut["spike"] = stack;
            auto self = matjson::Value::object();
            self["scale_x"] = std::round(m.scaleX * 1000) / 1000;
            self["scale_y"] = std::round(m.scaleY * 1000) / 1000;
            self["id_seen"] = m.id;
            glowsOut["spike_self"] = self;
            auto profile = matjson::Value::object();
            profile["name"] = name;
            profile["kind"] = "spike motif";
            profile["glows"] = glowsOut;
            profile["pieces"] = static_cast<int>(stack.size());
            std::string file = lower(name);
            for (auto& c : file) {
                if (!std::isalnum(static_cast<unsigned char>(c))) c = '-';
            }
            auto path = referencesDir() / (file + ".json");
            if (!writeFile(path, profile.dump())) return fail(fmt::format("Couldn't write {}", path.string()));
            if (boolArg(args, "use_as_default", false)) {
                auto gpath = stylesDir() / "glows.json";
                matjson::Value current = matjson::Value::object();
                if (auto text = readFile(gpath)) {
                    writeFile(stylesDir() / "glows.backup.json", *text);
                    if (auto parsed = matjson::parse(*text); parsed && parsed.unwrap().isObject()) current = parsed.unwrap();
                }
                current["spike"] = stack;
                current["spike_self"] = self;
                writeFile(gpath, current.dump());
                profile["written_to_glows_json"] = true;
            }
            profile["file"] = path.string();
            return ok(profile);
        }

        // ---- which part each glow sits on, in that part's own frame
        std::map<std::string, PartSeen> parts;
        int unplaced = 0, glowCount = 0;
        std::set<GameObject*> loneGlows; // glows on no part (a core in the middle of the body...)
        auto note = [&](std::string const& part, std::string const& anchor, MotifPiece q, double u, double v) {
            char buf[160];
            std::snprintf(buf, sizeof buf, "%d|%.0f|%.2f|%.2f|%d%d|%d", q.id, wrap360(std::round(q.rot / 15) * 15), std::round(q.sx * 20) / 20,
                std::round(q.sy * 20) / 20, q.fx ? 1 : 0, q.fy ? 1 : 0, q.hot ? 1 : 0);
            auto& ps = parts[part];
            ps.anchors.insert(anchor);
            auto& seen = ps.sigs[buf];
            if (!seen.piece.id) seen.piece = q;
            if (seen.anchors.contains(anchor)) seen.most = std::max(seen.most, 2);
            seen.anchors.insert(anchor);
            seen.su += u;
            seen.sv += v;
            seen.n++;
        };
        for (auto const& p : pieces) {
            if (kindOfPiece(p.id) != 2) continue;
            ++glowCount;
            MotifPiece q;
            q.id = p.id;
            q.hot = isHot(channelOf(p));
            // 1) on a spike: in the spike's frame, relative to its size and turn
            int bestSpike = -1;
            double bestD = 1e9;
            for (size_t i = 0; i < spikes.size(); ++i) {
                double const d = std::hypot(p.x - spikes[i].x, p.y - spikes[i].y);
                if (d < 22 * std::max(std::fabs(spikes[i].scaleX), 0.5) && d < bestD) {
                    bestD = d;
                    bestSpike = static_cast<int>(i);
                }
            }
            if (bestSpike >= 0) {
                auto const& sp = spikes[bestSpike];
                double const r = sp.rotation * 3.14159265358979 / 180.0, dx = p.x - sp.x, dy = p.y - sp.y;
                double const k = std::max(0.05, std::fabs(sp.scaleX));
                double u = (dx * std::cos(r) - dy * std::sin(r)) / k, v = (dx * std::sin(r) + dy * std::cos(r)) / k;
                if (sp.flipX) u = -u;
                if (sp.flipY) v = -v;
                q.rot = wrap360(p.rot - sp.rotation);
                q.sx = p.sx / k;
                q.sy = p.sy / k;
                q.fx = p.fx != sp.flipX;
                q.fy = p.fy != sp.flipY;
                note("spike", fmt::format("s{}", bestSpike), q, u, v);
                continue;
            }
            // 2) on a feature (eye): screen offsets, u towards the body's middle, v up
            bool onFeature = false;
            for (size_t i = 0; i < features.size() && !onFeature; ++i) {
                auto const& a = features[i];
                if (std::fabs(p.x - a.x) <= std::max(a.hw, a.hh) + 8 && std::fabs(p.y - a.y) <= std::max(a.hw, a.hh) + 8) {
                    double const toMid = a.x < midX - 0.5 ? 1 : a.x > midX + 0.5 ? -1 : 0;
                    q.rot = wrap360(p.rot);
                    q.sx = p.sx;
                    q.sy = p.sy;
                    q.fx = toMid < 0 ? !p.fx : p.fx; // the right eye is the left one mirrored: one stack for both
                    q.fy = p.fy;
                    note("feature", fmt::format("f{}", i), q, (p.x - a.x) * (toMid == 0 ? 1 : toMid), p.y - a.y);
                    onFeature = true;
                }
            }
            if (onFeature) continue;
            // 3) on an edge of the body: in the edge's frame (u along it, v outward)
            int bestEdge = -1;
            double bestScore = 1e9;
            for (size_t i = 0; i < edges.size(); ++i) {
                auto const& e = edges[i];
                double const dx = p.x - e.x, dy = p.y - e.y;
                double const along = dx * tangent[e.s][0] + dy * tangent[e.s][1], out = dx * dirs[e.s][0] + dy * dirs[e.s][1];
                if (std::fabs(along) > 16 || out < -24 || out > 45) continue;
                double const score = std::fabs(along) + std::fabs(out);
                if (score < bestScore) {
                    bestScore = score;
                    bestEdge = static_cast<int>(i);
                }
            }
            if (bestEdge >= 0) {
                auto const& e = edges[bestEdge];
                double const dx = p.x - e.x, dy = p.y - e.y;
                double const out = dx * dirs[e.s][0] + dy * dirs[e.s][1];
                double const w = info && info->contains(p.id) ? info->at(p.id).w : 30.0;
                q.rot = wrap360(p.rot - baseRot[e.s]);
                q.sx = p.sx;
                q.sy = p.sy;
                q.fx = p.fx;
                q.fy = p.fy;
                q.band = std::fabs(p.sx) * w > 45; // longer than one block and a half: a band along the edge
                if (q.band) q.sx = 1;
                char const* part = e.s == 0 ? "top" : e.s == 2 ? "bottom" : "side";
                note(part, q.band ? fmt::format("run{}", e.s) : fmt::format("e{}", bestEdge), q, 0, out);
                continue;
            }
            ++unplaced;
            loneGlows.insert(p.obj);
        }

        // ---- mirror: how much of the deco has a partner mirrored about the structure's middle
        bool mirror = false;
        double mirrorShare = 0;
        if (!pieces.empty()) {
            double minX = 1e18, maxX = -1e18;
            for (auto const& p : pieces) {
                minX = std::min(minX, p.x);
                maxX = std::max(maxX, p.x);
            }
            double const axis = cells.empty() ? (minX + maxX) / 2 : midX;
            int paired = 0;
            for (auto const& p : pieces) {
                for (auto const& o2 : pieces) {
                    if (o2.id == p.id && std::fabs(o2.x - (2 * axis - p.x)) < 2.5 && std::fabs(o2.y - p.y) < 2.5) {
                        ++paired;
                        break;
                    }
                }
            }
            mirrorShare = static_cast<double>(paired) / pieces.size();
            mirror = mirrorShare >= 0.6;
        }

        // ---- details inside the body: every non-glow piece within the structure's box, away from spikes and eyes,
        // as fractions of the box's half size from its middle (only the left half when mirrored, the mirror redoes it)
        auto inside = matjson::Value::array();
        {
            double bx0 = 1e18, bx1 = -1e18, by0 = 1e18, by1 = -1e18;
            auto grow = [&](Rect const& r) {
                bx0 = std::min(bx0, r.minX);
                bx1 = std::max(bx1, r.maxX);
                by0 = std::min(by0, r.minY);
                by1 = std::max(by1, r.maxY);
            };
            for (auto const& r : rects) grow(r);
            for (auto const& r : strokes) grow(r);
            for (auto const& [cx, cy] : cells) grow({ cx * 30.0, cy * 30.0, cx * 30.0 + 30, cy * 30.0 + 30 });
            if (bx0 < bx1 && by0 < by1) {
                double const mx = (bx0 + bx1) / 2, my = (by0 + by1) / 2, hw = (bx1 - bx0) / 2, hh = (by1 - by0) / 2;
                for (auto const& p : pieces) {
                    int const k = kindOfPiece(p.id);
                    bool const glowHere = k == 2 && loneGlows.contains(p.obj);
                    if (k == 2 && !glowHere) continue;
                    if (p.x < bx0 + 2 || p.x > bx1 - 2 || p.y < by0 + 2 || p.y > by1 - 2) continue;
                    bool nearSpike = false;
                    for (auto const& sp : spikes) nearSpike = nearSpike || std::hypot(p.x - sp.x, p.y - sp.y) < 16;
                    if (nearSpike) continue;
                    // plain block-sized squares are fill, not detail
                    auto const frame = spriteOf(p.id);
                    bool const plainSquare = frame.starts_with("lightsquare") || frame.starts_with("square_");
                    if (k == 0 && plainSquare && info && info->contains(p.id) && info->at(p.id).w * std::fabs(p.sx) >= 28 &&
                        info->at(p.id).h * std::fabs(p.sy) >= 28) continue;
                    // Mirrored piece: keep the left half (the mirror redoes the right). A right-side piece with no
                    // partner on the left is kept by storing it mirrored onto the left.
                    double px = p.x, rot = p.rot;
                    bool fx = p.fx;
                    if (mirror && p.x > mx + 1) {
                        bool partner = false;
                        for (auto const& o2 : pieces) {
                            if (o2.id == p.id && std::fabs(o2.x - (2 * mx - p.x)) < 3 && std::fabs(o2.y - p.y) < 3) partner = true;
                        }
                        if (partner) continue;
                        px = 2 * mx - p.x;
                        rot = -p.rot;
                        fx = !p.fx;
                    }
                    auto d = matjson::Value::object();
                    d["id"] = p.id;
                    d["nx"] = std::round((px - mx) / hw * 1000) / 1000;
                    d["ny"] = std::round((p.y - my) / hh * 1000) / 1000;
                    if (wrap360(rot) != 0) d["rotation"] = wrap360(rot);
                    d["scale_x"] = std::round(p.sx / hw * 10000) / 10000;
                    d["scale_y"] = std::round(p.sy / hw * 10000) / 10000;
                    if (fx) d["flip_x"] = true;
                    if (p.fy) d["flip_y"] = true;
                    if (k == 1) d["outline"] = true;
                    if (glowHere) d["glow"] = true;
                    inside.push(d);
                    if (inside.size() >= 120) break;
                }
            }
        }

        // ---- the stack each part gets: glows seen on at least 30% of that part's decorated anchors
        auto glows = matjson::Value::object();
        auto partsInfo = matjson::Value::object();
        for (auto const& [part, ps] : parts) {
            auto stack = matjson::Value::array();
            size_t const need = std::max<size_t>(1, static_cast<size_t>(std::ceil(ps.anchors.size() * 0.3)));
            std::vector<Seen const*> kept;
            for (auto const& [sig, seen] : ps.sigs) {
                if (seen.anchors.size() >= need) kept.push_back(&seen);
            }
            std::sort(kept.begin(), kept.end(), [](Seen const* a, Seen const* b) { return a->piece.sx * a->piece.sy > b->piece.sx * b->piece.sy; });
            for (auto seen : kept) {
                for (int copy = 0; copy < seen->most; ++copy) {
                    auto g = matjson::Value::object();
                    g["id"] = seen->piece.id;
                    if (seen->piece.rot != 0) g["rotation"] = seen->piece.rot;
                    double const u = std::round(seen->su / seen->n), v = std::round(seen->sv / seen->n);
                    if (u != 0) g["u"] = u;
                    if (v != 0) g["v"] = v;
                    if (std::fabs(seen->piece.sx - seen->piece.sy) < 0.01) g["scale"] = std::round(seen->piece.sx * 100) / 100;
                    else {
                        g["scale_x"] = std::round(seen->piece.sx * 100) / 100;
                        g["scale_y"] = std::round(seen->piece.sy * 100) / 100;
                    }
                    if (seen->piece.fx) g["flip_x"] = true;
                    if (seen->piece.fy) g["flip_y"] = true;
                    if (seen->piece.hot) g["hot"] = true;
                    if (seen->piece.band) g["band"] = true;
                    stack.push(g);
                }
            }
            glows[part] = stack;
            auto pi = matjson::Value::object();
            pi["anchors_with_glow"] = static_cast<int>(ps.anchors.size());
            pi["kinds_of_glow"] = static_cast<int>(ps.sigs.size());
            pi["kept"] = static_cast<int>(kept.size());
            partsInfo[part] = pi;
        }
        // Parts the piece has but never lit: no glow there.
        if (!edges.empty()) {
            for (char const* part : { "top", "side", "bottom" }) {
                if (!glows.contains(part)) glows[part] = matjson::Value::array();
            }
        }
        if (!glows.contains("corner")) glows["corner"] = matjson::Value::array();

        // ---- colours, as a brief
        auto colors = matjson::Value::object();
        auto opacityOf = [&](int ch) { return std::round(resolveColor(editor, ch).opacity * 100) / 100.0; };
        if (base) {
            ResolvedColor bright = baseC;
            if (int const t = std::max({ bright.r, bright.g, bright.b }); t > 0 && t < 255) {
                bright.r = bright.r * 255 / t;
                bright.g = bright.g * 255 / t;
                bright.b = bright.b * 255 / t;
            }
            colors["base"] = hexColor(bright.r, bright.g, bright.b);
            if (luma(baseC) < 60) {
                colors["base_in_level"] = hexColor(baseC.r, baseC.g, baseC.b);
                colors["base_note"] = "dark in the editor (the level lights it with colour triggers): stored at full brightness";
            }
        }
        {
            std::map<int, int> hots;
            for (auto const& p : pieces) {
                if (kindOfPiece(p.id) == 2 && isHot(channelOf(p))) hots[channelOf(p)]++;
            }
            if (int h = top(hots)) {
                auto c = resolveColor(editor, h);
                colors["hot"] = hexColor(c.r, c.g, c.b);
            }
        }
        if (int f = top(fillChannels)) {
            auto c = resolveColor(editor, f);
            colors["fill"] = hexColor(c.r, c.g, c.b);
        }
        if (int ch = top(outlineChannels)) colors["outlines"] = opacityOf(ch);
        if (int ch = top(detailChannels)) colors["details"] = opacityOf(ch);
        if (glowCh) colors["glow"] = opacityOf(glowCh);

        // ---- pulses aimed at the piece (its channels or its groups)
        std::set<int> channels;
        for (auto const& p : pieces) {
            channels.insert(channelOf(p));
            auto c = resolveColor(editor, channelOf(p));
            if (c.copyOf) channels.insert(c.copyOf);
        }
        struct PulseKey {
            std::string target, color;
            double fi, ho, fo;
            bool operator<(PulseKey const& o) const { return std::tie(target, color, fi, ho, fo) < std::tie(o.target, o.color, o.fi, o.ho, o.fo); }
        };
        std::map<PulseKey, std::vector<double>> pulseXs;
        int hotCh = 0;
        for (auto const& p : pieces) {
            if (kindOfPiece(p.id) == 2 && isHot(channelOf(p))) hotCh = channelOf(p);
        }
        for (auto obj : allObjects(editor)) {
            if (obj->m_objectID != 1006) continue;
            auto kv = parseObjectString(obj->getSaveString(editor));
            auto num = [&](int key, double def) { auto v = kv.find(key); return v == kv.end() || v->second.empty() ? def : std::atof(v->second.c_str()); };
            int const target = static_cast<int>(num(51, 0));
            bool const toGroup = num(52, 0) > 0.5;
            if (toGroup ? !pieceGroups.contains(target) : !channels.contains(target)) continue;
            PulseKey k;
            k.target = toGroup ? fmt::format("group {}", target) : target == base ? "base" : target == hotCh ? "hot" : std::to_string(target);
            k.color = hexColor(static_cast<int>(num(7, 255)), static_cast<int>(num(8, 255)), static_cast<int>(num(9, 255)));
            k.fi = num(45, 0);
            k.ho = num(46, 0);
            k.fo = num(47, 0);
            pulseXs[k].push_back(obj->getPositionX());
        }
        std::vector<std::pair<PulseKey, std::vector<double>>> pulseList(pulseXs.begin(), pulseXs.end());
        std::erase_if(pulseList, [](auto const& e) {
            auto const& t = e.first.target;
            return t != "base" && t != "hot" && !t.starts_with("group") && e.second.size() < 3;
        });
        std::stable_sort(pulseList.begin(), pulseList.end(), [](auto const& a, auto const& b) { return a.second.size() > b.second.size(); });
        if (pulseList.size() > 4) pulseList.resize(4);
        auto pulses = matjson::Value::array();
        for (auto& [k, xs] : pulseList) {
            std::sort(xs.begin(), xs.end());
            std::vector<double> gaps;
            for (size_t i = 1; i < xs.size(); ++i) {
                if (xs[i] - xs[i - 1] > 1) gaps.push_back(xs[i] - xs[i - 1]);
            }
            std::sort(gaps.begin(), gaps.end());
            auto pj = matjson::Value::object();
            pj["target"] = k.target;
            pj["color"] = k.color;
            pj["fade_in"] = k.fi;
            pj["hold"] = k.ho;
            pj["fade_out"] = k.fo;
            pj["every"] = gaps.empty() ? 150.0 : std::round(gaps[gaps.size() / 2]);
            pj["seen"] = static_cast<int>(xs.size());
            pulses.push(pj);
        }

        // ---- the profile
        auto profile = matjson::Value::object();
        profile["name"] = name;
        if (editor->m_level) profile["level"] = std::string(editor->m_level->m_levelName);
        profile["glows"] = glows;
        profile["colors"] = colors;
        profile["pulses"] = pulses;
        profile["mirror"] = mirror;
        profile["inside"] = inside;
        auto stats = matjson::Value::object();
        stats["deco_pieces"] = static_cast<int>(pieces.size());
        stats["glow_pieces"] = glowCount;
        stats["glows_on_no_part"] = unplaced;
        stats["body_cells"] = static_cast<int>(cells.size());
        stats["eyes"] = static_cast<int>(features.size());
        stats["spikes"] = static_cast<int>(spikes.size());
        stats["inside_details"] = static_cast<int>(inside.size());
        stats["mirrored_share"] = std::round(mirrorShare * 100) / 100;
        stats["parts"] = partsInfo;
        profile["stats"] = stats;
        std::string file = lower(name);
        for (auto& c : file) {
            if (!std::isalnum(static_cast<unsigned char>(c))) c = '-';
        }
        auto path = referencesDir() / (file + ".json");
        if (!writeFile(path, profile.dump())) return fail(fmt::format("Couldn't write {}", path.string()));
        // Optionally make it the default glow for every decorate (glows.json), keeping a backup.
        if (boolArg(args, "use_as_default", false)) {
            auto gpath = stylesDir() / "glows.json";
            matjson::Value current = matjson::Value::object();
            if (auto text = readFile(gpath)) {
                writeFile(stylesDir() / "glows.backup.json", *text);
                if (auto parsed = matjson::parse(*text); parsed && parsed.unwrap().isObject()) current = parsed.unwrap();
            }
            for (auto const& field : glows) {
                if (auto key = field.getKey()) current[*key] = field;
            }
            writeFile(gpath, current.dump());
            profile["written_to_glows_json"] = true;
        }
        profile["file"] = path.string();
        profile["next"] = "Use it: decorate_with_style / plan_deco with reference = this name (its glows, colours, pulses and mirror become the "
                          "defaults; a brief still wins).";
        return ok(profile);
    }

    // A learned reference profile (styles/references/<name>.json), or null.
    std::optional<matjson::Value> loadReference(std::string const& name) {
        std::string file = lower(name);
        for (auto& c : file) {
            if (!std::isalnum(static_cast<unsigned char>(c))) c = '-';
        }
        auto text = readFile(referencesDir() / (file + ".json"));
        if (!text) return std::nullopt;
        auto parsed = matjson::parse(*text);
        if (!parsed || !parsed.unwrap().isObject()) return std::nullopt;
        return parsed.unwrap();
    }

    // ------------------------------------------------------------------ backgrounds
    // "make a grief background": a learned background reference (styles/references/<name>.json, made from a real
    // level's B4-B2 layers) rebuilt over an area. Its "bands" repeat every `period` units across the area, anchored to
    // the area's bottom, top or middle; its "chunks" (the creator's hand-placed debris, cut where it was thinnest) are
    // laid side by side in a shuffled order, some mirrored, around the middle. Colours come by role (base, hot, black,
    // accent) into free channels; "injury" uses the reference's deep-blue set.
    ToolResult makeBackgroundTool(matjson::Value const& args) {
        using namespace ed;
        std::string error;
        auto editor = editorFor(true, error);
        if (!editor) return fail(error);

        bool injury = false;
        std::string refName = strArg(args, "reference", "");
        if (args["tags"].isArray()) {
            for (auto const& t : args["tags"]) {
                auto const tag = lower(t.asString().unwrapOr(""));
                if (tag == "injury") injury = true;
                if (refName.empty() && !tag.empty() && tag != "injury" && tag != "grief" && tag != "hell") {
                    if (loadReference(tag + " background")) refName = tag + " background";
                }
            }
        }
        if (refName.empty()) refName = "grief background";
        auto ref = loadReference(refName);
        if (!ref) return fail(fmt::format("No background reference called \"{}\".", refName));
        auto const& R = *ref;

        // ---- the area: given, else the selection's bounds, else the view
        Rect area;
        if (auto a = areaArg(args)) area = *a;
        else if (auto sel = selectedObjects(editor); !sel.empty()) {
            if (auto b = boundsOf(sel)) area = *b;
        }
        if (!area.valid()) area = viewRect(editor, true);
        if (!area.valid()) return fail("No area: give area, select something, or look at the part in the editor.");
        double const midY = (area.minY + area.maxY) / 2;

        // ---- colours by role
        auto colorsIn = (injury && R["injury_colors"].isObject()) ? R["injury_colors"] : R["colors"];
        auto over = args["colors"].isObject() ? args["colors"] : matjson::Value::object();
        auto used = usedChannels(editor);
        std::map<std::string, int> chan;
        int next = intArg(args, "first_channel", 0);
        auto channelFor = [&](std::string const& role) -> int {
            if (role.empty()) return 0;
            if (role == "1010" || role == "1011" || role == "1012" || role == "1007") return std::stoi(role);
            if (auto it = chan.find(role); it != chan.end()) return it->second;
            if (next <= 0) next = 20;
            while (used.count(next) && next < 999) ++next;
            int const ch = next++;
            used.insert(ch);
            cocos2d::ccColor3B c { 255, 0, 0 };
            float opacity = 1.f;
            if (colorsIn[role].isObject()) {
                c = hexToColor(colorsIn[role]["hex"].asString().unwrapOr("#FF0000"), c);
                opacity = static_cast<float>(colorsIn[role]["opacity"].asDouble().unwrapOr(1.0));
            }
            if (over[role].isString()) c = hexToColor(over[role].asString().unwrapOr(""), c);
            setChannelColor(editor, ch, c, false, opacity);
            chan[role] = ch;
            return ch;
        };

        std::vector<PlaceSpec> specs;
        auto add = [&](matjson::Value const& p, double x, double y, bool mirror) {
            if (x < area.minX - 15 || x > area.maxX + 15) return;
            PlaceSpec s;
            s.id = static_cast<int>(p["id"].asInt().unwrapOr(1));
            s.x = x;
            s.y = y;
            double rot = p["rot"].asDouble().unwrapOr(0.0);
            s.rotation = mirror ? -rot : rot;
            s.scaleX = p["sx"].asDouble().unwrapOr(1.0);
            s.scaleY = p["sy"].asDouble().unwrapOr(1.0);
            s.flipX = (p["fx"].asInt().unwrapOr(0) != 0) != mirror;
            s.flipY = p["fy"].asInt().unwrapOr(0) != 0;
            int z = 0;
            if (zLayerFromName(p["z"].asString().unwrapOr("B3"), z)) s.zLayer = z;
            if (p.contains("zo")) {
                s.zOrder = static_cast<int>(p["zo"].asInt().unwrapOr(0));
                s.hasZOrder = true;
            }
            s.noTouch = true; // background: never a hitbox, whatever the piece is
            s.color = channelFor(p["c"].asString().unwrapOr(""));
            s.detailColor = channelFor(p["d"].asString().unwrapOr(""));
            if (int g = intArg(args, "group", 0); g > 0) s.groups.push_back(g);
            specs.push_back(std::move(s));
        };

        // ---- bands
        int bands = 0;
        if (R["bands"].isArray()) {
            for (auto const& b : R["bands"]) {
                double const period = b["period"].asDouble().unwrapOr(0.0);
                if (period < 10 || !b["pieces"].isArray()) continue;
                auto const anchor = b["anchor"].asString().unwrapOr("middle");
                double const y0 = anchor == "bottom" ? area.minY : anchor == "top" ? area.maxY : midY;
                for (double x0 = area.minX; x0 < area.maxX; x0 += period) {
                    for (auto const& p : b["pieces"]) {
                        add(p, x0 + p["u"].asDouble().unwrapOr(0.0), y0 + p["v"].asDouble().unwrapOr(0.0), false);
                    }
                }
                ++bands;
            }
        }

        // ---- chunks of debris, shuffled, some mirrored
        std::vector<matjson::Value> chunks;
        if (R["chunks"].isArray() && boolArg(args, "debris", true)) {
            for (auto const& c : R["chunks"]) {
                if (c["pieces"].isArray() && c["pieces"].size() >= 30) chunks.push_back(c);
            }
        }
        int laid = 0;
        if (!chunks.empty()) {
            std::mt19937 rng(static_cast<unsigned>(intArg(args, "seed", static_cast<int>(area.minX))));
            double const gap = numArg(args, "gap", 0.0);
            std::vector<size_t> order;
            double x = area.minX;
            int last = -1;
            while (x < area.maxX) {
                if (order.empty()) {
                    for (size_t i = 0; i < chunks.size(); ++i) order.push_back(i);
                    std::shuffle(order.begin(), order.end(), rng);
                    if (order.size() > 1 && static_cast<int>(order.back()) == last) std::swap(order.front(), order.back());
                }
                auto const i = order.back();
                order.pop_back();
                last = static_cast<int>(i);
                auto const& c = chunks[i];
                double const w = c["w"].asDouble().unwrapOr(400.0);
                bool const mirror = std::uniform_int_distribution<int>(0, 1)(rng) == 1;
                for (auto const& p : c["pieces"]) {
                    double u = p["u"].asDouble().unwrapOr(0.0);
                    if (mirror) u = w - u;
                    add(p, x + u, midY + p["v"].asDouble().unwrapOr(0.0), mirror);
                }
                x += w + gap;
                ++laid;
            }
        }
        if (specs.empty()) return fail("The background reference has nothing to place in this area.");

        auto extra = matjson::Value::object();
        extra["reference"] = refName;
        extra["area"] = rectJson(area);
        extra["bands"] = bands;
        extra["chunks"] = laid;
        auto ch = matjson::Value::object();
        for (auto const& [role, n] : chan) ch[role] = n;
        extra["channels"] = ch;
        return placeBatch(editor, std::move(specs), "background", extra);
    }
}
