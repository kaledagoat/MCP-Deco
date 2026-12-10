#include "EditorTools.hpp"

#include "DecoPlanner.hpp"
#include "EditorShared.hpp"
#include "LevelData.hpp"
#include "ObjectString.hpp"
#include "Screenshot.hpp"

#include <Geode/Geode.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <future>
#include <map>
#include <optional>
#include <unordered_map>

using namespace geode::prelude;

namespace dm {
    namespace ed {
        constexpr size_t kMaxPlace = 1000;
        constexpr size_t kMaxFill = 1500;
        constexpr size_t kMaxRead = 2000;
        constexpr int kScreenshotWidth = 1280;

        ToolResult ok(matjson::Value const& value) {
            return { value.dump(0), false };
        }
        ToolResult fail(std::string message) {
            return { std::move(message), true };
        }

        // ------------------------------------------------------------------ helpers

        // The level string stores y without the ground's 90 units; the editor (and every tool) adds them.
        constexpr double kGroundOffset = 90.0;

        std::string kindOf(GameObject* obj) {
            // The game's own getType() and id/sprite checks, not raw member fields: those offsets can be wrong in the
            // bindings, which left every object as "other" (no blocks, no deco, so styles learned nothing).
            if (isTriggerId(obj->m_objectID)) return "trigger";
            {
                auto const& keys = ObjectToolbox::sharedState()->m_allKeys;
                auto it = keys.find(obj->m_objectID);
                if (it != keys.end() && it->second.starts_with("edit_e")) return "trigger";
            }
            switch (obj->getType()) {
                case GameObjectType::Solid:
                case GameObjectType::Breakable:
                case GameObjectType::Slope: return "solid";
                case GameObjectType::Hazard:
                case GameObjectType::AnimatedHazard: return "hazard";
                case GameObjectType::Decoration: return "deco";
                default: return "other";
            }
        }


        // customSetup on an object outside a level: a few object classes expect a running level there. A fault is
        // caught (SEH, no C++ objects in this frame) and the object is left out rather than crashing the game.
        bool safeCustomSetup(GameObject* obj) {
#ifdef GEODE_IS_WINDOWS
            __try {
                obj->customSetup();
                return true;
            } __except (1 /* EXCEPTION_EXECUTE_HANDLER */) {
                return false;
            }
#else
            obj->customSetup();
            return true;
#endif
        }

        // Every object the game has, with its sprite name, kind and size. Built once, the first time it's needed.
        std::vector<CatalogEntry> const& catalog() {
            static std::vector<CatalogEntry> entries;
            static bool built = false;
            if (built) return entries;
            built = true;
            for (auto const& [id, frame] : ObjectToolbox::sharedState()->m_allKeys) {
                if (frame.empty() || frame.starts_with("edit_e")) continue; // triggers
                auto obj = GameObject::createWithKey(id);
                if (!obj) continue;
                // createWithKey leaves m_objectType at its default (Solid); customSetup is where the game gives each
                // object its real type (deco, hazard, ...), as it does for objects placed in a level.
                // Effect objects (orbs, pads, portals, collectibles, triggers) are gameplay, and their customSetup
                // needs a running level (it crashed here outside one), so skip it for them.
                if (typeinfo_cast<EffectGameObject*>(obj)) {
                    auto size = obj->getContentSize();
                    entries.push_back({ id, frame, "other", size.width, size.height });
                    continue;
                }
                if (!safeCustomSetup(obj)) {
                    auto size = obj->getContentSize();
                    entries.push_back({ id, frame, "other", size.width, size.height });
                    continue;
                }
                auto size = obj->getContentSize();
                entries.push_back({ id, frame, kindOf(obj), size.width, size.height, obj->getType() == GameObjectType::Slope,
                    obj->m_baseColor ? obj->m_baseColor->m_defaultColorID : 0, obj->m_detailColor ? obj->m_detailColor->m_defaultColorID : 0 });
            }
            return entries;
        }

        std::unordered_map<int, CatalogEntry const*> const& catalogById() {
            static std::unordered_map<int, CatalogEntry const*> map;
            if (map.empty()) {
                for (auto const& e : catalog()) map[e.id] = &e;
            }
            return map;
        }

        // Objects the tools may place: decoration, blocks and hazards (never triggers or gameplay objects).
        std::optional<std::string> checkPlaceable(int id) {
            auto const& map = catalogById();
            auto it = map.find(id);
            if (it == map.end()) return fmt::format("object id {} doesn't exist (or is a trigger)", id);
            auto const& kind = it->second->kind;
            if (kind != "deco" && kind != "solid" && kind != "hazard") {
                return fmt::format("object id {} ({}) is a gameplay object, not decoration", id, it->second->frame);
            }
            return std::nullopt;
        }

        LevelEditorLayer* editorFor(bool editing, std::string& error) {
            auto editor = LevelEditorLayer::get();
            if (!editor || !editor->m_editorUI) {
                error = "The level editor isn't open. Open a level in the editor first.";
                return nullptr;
            }
            if (editing && editor->m_playbackMode != PlaybackMode::Not) {
                error = "A playtest is running in the editor; stop it first.";
                return nullptr;
            }
            return editor;
        }

        std::vector<GameObject*> allObjects(LevelEditorLayer* editor) {
            std::vector<GameObject*> out;
            if (!editor->m_objects) return out;
            for (auto obj : CCArrayExt<GameObject*>(editor->m_objects)) out.push_back(obj);
            return out;
        }

        std::vector<GameObject*> selectedObjects(LevelEditorLayer* editor) {
            std::vector<GameObject*> out;
            if (auto sel = editor->m_editorUI->getSelectedObjects()) {
                for (auto obj : CCArrayExt<GameObject*>(sel)) out.push_back(obj);
            }
            return out;
        }

        Rect toRect(CCRect const& r) {
            return { r.getMinX(), r.getMinY(), r.getMaxX(), r.getMaxY() };
        }

        // What part of the level is on screen (level units). Below the toolbar if asked.
        Rect viewRect(LevelEditorLayer* editor, bool aboveToolbar) {
            auto win = CCDirector::get()->getWinSize();
            float bottom = aboveToolbar ? editor->m_editorUI->m_toolbarHeight : 0.f;
            auto a = editor->m_objectLayer->convertToNodeSpace({ 0.f, bottom });
            auto b = editor->m_objectLayer->convertToNodeSpace({ win.width, win.height });
            return { std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y) };
        }

        std::optional<Rect> boundsOf(std::vector<GameObject*> const& objs) {
            if (objs.empty()) return std::nullopt;
            Rect r = toRect(objs[0]->boundingBox());
            for (auto obj : objs) {
                auto b = toRect(obj->boundingBox());
                r.minX = std::min(r.minX, b.minX);
                r.minY = std::min(r.minY, b.minY);
                r.maxX = std::max(r.maxX, b.maxX);
                r.maxY = std::max(r.maxY, b.maxY);
            }
            return r;
        }

        matjson::Value rectJson(Rect const& r) {
            auto v = matjson::Value::object();
            v["x1"] = std::round(r.minX * 10) / 10;
            v["y1"] = std::round(r.minY * 10) / 10;
            v["x2"] = std::round(r.maxX * 10) / 10;
            v["y2"] = std::round(r.maxY * 10) / 10;
            return v;
        }

        std::optional<Rect> areaArg(matjson::Value const& args) {
            if (!args.contains("area")) return std::nullopt;
            auto const& a = args["area"];
            auto x1 = a["x1"].asDouble(), y1 = a["y1"].asDouble(), x2 = a["x2"].asDouble(), y2 = a["y2"].asDouble();
            if (!x1 || !y1 || !x2 || !y2) return std::nullopt;
            Rect r { std::min(*x1, *x2), std::min(*y1, *y2), std::max(*x1, *x2), std::max(*y1, *y2) };
            if (!r.valid()) return std::nullopt;
            return r;
        }

        int intArg(matjson::Value const& args, char const* key, int def) {
            return args.contains(key) ? static_cast<int>(args[key].asInt().unwrapOr(def)) : def;
        }
        double numArg(matjson::Value const& args, char const* key, double def) {
            return args.contains(key) ? args[key].asDouble().unwrapOr(def) : def;
        }
        bool boolArg(matjson::Value const& args, char const* key, bool def) {
            return args.contains(key) ? args[key].asBool().unwrapOr(def) : def;
        }
        std::string strArg(matjson::Value const& args, char const* key, std::string const& def) {
            return args.contains(key) ? args[key].asString().unwrapOr(def) : def;
        }

        // The shared look properties of the placing tools.
        std::optional<std::string> readStyle(matjson::Value const& args, PieceLook& style) {
            double const scale = numArg(args, "scale", 1.0);
            style.scaleX = numArg(args, "scale_x", scale);
            style.scaleY = numArg(args, "scale_y", scale);
            style.flipX = boolArg(args, "flip_x", false);
            style.flipY = boolArg(args, "flip_y", false);
            style.noTouch = boolArg(args, "no_touch", false);
            style.color = intArg(args, "color", 0);
            style.detailColor = intArg(args, "detail_color", 0);
            if (args.contains("z_layer")) {
                auto name = strArg(args, "z_layer", "default");
                if (!zLayerFromName(name, style.zLayer)) return fmt::format("unknown z_layer \"{}\"", name);
            }
            if (args.contains("z_order")) {
                style.zOrder = intArg(args, "z_order", 0);
                style.hasZOrder = true;
            }
            if (args.contains("groups") && args["groups"].isArray()) {
                for (auto const& g : args["groups"]) {
                    int id = static_cast<int>(g.asInt().unwrapOr(0));
                    if (id < 1 || id > 9999) return fmt::format("group {} is out of range (1-9999)", id);
                    style.groups.push_back(id);
                }
            }
            if (style.scaleX <= 0 || style.scaleY <= 0 || style.scaleX > 64 || style.scaleY > 64) return std::string("scale must be between 0 and 64");
            return std::nullopt;
        }

        // Create objects in one go: one undo step, and they end up selected.
        ToolResult placeBatch(LevelEditorLayer* editor, std::vector<PlaceSpec> specs, char const* what, matjson::Value const& extra) {
            if (specs.empty()) return fail(fmt::format("Nothing to place: {}", what));
            std::string text;
            for (auto& spec : specs) {
                // Pulse triggers the deco tools build themselves (with their settings) are allowed; nothing else that
                // isn't decoration.
                bool const ownPulse = spec.id == 1006 && !spec.keys.empty();
                if (!ownPulse) {
                    if (auto err = checkPlaceable(spec.id)) return fail(*err);
                }
                if (spec.editorLayer < 0 && editor->m_currentLayer >= 0) spec.editorLayer = editor->m_currentLayer;
                // Tools work in the editor's coordinates (ground top at y = 90); the level string keeps y without the
                // ground's 90 units, so take them off here.
                PlaceSpec saved = spec;
                saved.y -= kGroundOffset;
                text += buildObjectString(saved);
                text += ';';
            }
            auto created = editor->createObjectsFromString(text, true, true);   // noLimit: the editor's object-limit warning would otherwise make it create nothing past 80k
            if (!created || created->count() == 0) return fail("The game didn't create any objects (object limit reached?)");
            editor->addToUndoList(UndoObject::createWithArray(created, UndoCommand::Paste), false);
            auto ui = editor->m_editorUI;
            ui->deselectAll();
            ui->selectObjects(created, true);
            ui->updateButtons();

            auto uids = matjson::Value::array();
            size_t listed = 0;
            for (auto obj : CCArrayExt<GameObject*>(created)) {
                if (listed++ >= 300) break;
                uids.push(obj->m_uniqueID);
            }
            auto out = matjson::Value::object();
            out["placed"] = static_cast<int>(created->count());
            out["uids"] = uids;
            out["note"] = "One undo step (Ctrl+Z, or the undo tool). The new objects are selected.";
            if (created->count() < specs.size()) out["warning"] = fmt::format("{} of {} could not be created", specs.size() - created->count(), specs.size());
            for (auto const& field : extra) {
                if (auto key = field.getKey()) out[*key] = field;
            }
            return ok(out);
        }

        std::vector<Rect> solidRects(std::vector<GameObject*> const& objs) {
            // Blocks only: a solid with No Touch (key 121) is decoration, not something to decorate. Read from the
            // save string, like get_objects, rather than from a member field.
            std::vector<Rect> out;
            auto editor = LevelEditorLayer::get();
            for (auto obj : objs) {
                if (kindOf(obj) != "solid") continue;
                if (editor) {
                    auto kv = parseObjectString(obj->getSaveString(editor));
                    if (auto it = kv.find(121); it != kv.end() && it->second == "1") continue;
                }
                out.push_back(toRect(obj->getObjectRect()));
            }
            return out;
        }

        void splitSolids(std::vector<GameObject*> const& objs, std::vector<Rect>& gridRects, std::vector<ShapeAnchor>& anchors,
            std::vector<GameObject*>* structure, std::vector<Rect>* strokes, std::vector<PlaceSpec>* spikes,
            std::vector<PlaceSpec>* strokeSpecs) {
            auto editor = LevelEditorLayer::get();
            auto const& byId = catalogById();
            for (auto obj : objs) {
                auto const kind = kindOf(obj);
                // Spikes (hazards, or deco spikes the player put on the structure): decorated as spikes, then hidden.
                if (spikes && (kind == "hazard" || kind == "deco")) {
                    auto it = byId.find(obj->m_objectID);
                    std::string f = it == byId.end() ? std::string() : it->second->frame;
                    for (auto& c : f) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    // A glow version of a spike (gdh_spike_01_g, ...glow...) is glow deco, not a spike of the structure.
                    bool const glowSprite = f.find("glow") != std::string::npos || (f.ends_with("_g_001.png") || f.ends_with("_g2_001.png") || f.ends_with("_g3_001.png")) || f.ends_with("_g.png");
                    if (!glowSprite && (f.find("spike") != std::string::npos || f.find("thorn") != std::string::npos)) {
                        auto kvs = editor ? parseObjectString(obj->getSaveString(editor)) : std::map<int, std::string> {};
                        auto num = [&](int key, double def) { auto v = kvs.find(key); return v == kvs.end() || v->second.empty() ? def : std::atof(v->second.c_str()); };
                        PlaceSpec sp;
                        sp.id = obj->m_objectID;
                        sp.x = obj->getPositionX();
                        sp.y = obj->getPositionY();
                        sp.rotation = num(6, 0);
                        double const legacy = num(32, 1);
                        sp.scaleX = num(128, legacy);
                        sp.scaleY = num(129, legacy);
                        sp.flipX = num(4, 0) > 0.5;
                        sp.flipY = num(5, 0) > 0.5;
                        spikes->push_back(sp);
                        if (structure) structure->push_back(obj);
                        continue;
                    }
                }
                if (kind == "deco") {
                    // A block-like deco piece filling a whole grid cell (e.g. square_05) is part of the structure.
                    auto it = byId.find(obj->m_objectID);
                    if (it == byId.end() || std::fabs(it->second->w - 30) > 1 || std::fabs(it->second->h - 30) > 1) continue;
                    auto const& f = it->second->frame;
                    if (!f.starts_with("square_") && !f.starts_with("block") && !f.starts_with("lightsquare")) continue;
                    auto kvd = editor ? parseObjectString(obj->getSaveString(editor)) : std::map<int, std::string> {};
                    auto num = [&](int key, double def) { auto v = kvd.find(key); return v == kvd.end() || v->second.empty() ? def : std::atof(v->second.c_str()); };
                    double const legacy = num(32, 1);
                    if (std::fabs(num(128, legacy) - 1) > 0.01 || std::fabs(num(129, legacy) - 1) > 0.01) continue;
                    if (std::fmod(std::fabs(num(6, 0)), 90.0) > 0.5) continue;
                    double const x = obj->getPositionX(), y = obj->getPositionY();
                    if (std::fabs(std::fmod(x - 15, 30)) > 1 || std::fabs(std::fmod(y - 15, 30)) > 1) continue;
                    gridRects.push_back({ x - 15, y - 15, x + 15, y + 15 });
                    if (structure) structure->push_back(obj);
                    continue;
                }
                if (kind != "solid") continue;
                std::map<int, std::string> kv;
                if (editor) kv = parseObjectString(obj->getSaveString(editor));
                auto get = [&](int key) -> std::string { auto it = kv.find(key); return it == kv.end() ? std::string() : it->second; };
                if (get(121) == "1") continue; // No Touch: decoration, not a block
                auto num = [&](int key, double def) { auto v = get(key); return v.empty() ? def : std::atof(v.c_str()); };
                double const legacy = num(32, 1);
                double const sx = num(128, legacy), sy = num(129, legacy);
                auto it = byId.find(obj->m_objectID);
                double const w = (it == byId.end() ? 30.0 : it->second->w) * std::fabs(sx);
                double const h = (it == byId.end() ? 30.0 : it->second->h) * std::fabs(sy);
                bool const slope = obj->getType() == GameObjectType::Slope;
                if (isStroke(slope, w, h)) {
                    // An outline stroke: not a block itself, but it walls in the cells it outlines.
                    if (strokes) strokes->push_back(toRect(obj->getObjectRect()));
                    if (strokeSpecs) {
                        PlaceSpec sp;
                        sp.id = obj->m_objectID;
                        sp.x = obj->getPositionX();
                        sp.y = obj->getPositionY();
                        sp.rotation = num(6, 0);
                        sp.scaleX = sx;
                        sp.scaleY = sy;
                        sp.flipX = get(4) == "1";
                        sp.flipY = get(5) == "1";
                        strokeSpecs->push_back(sp);
                    }
                    if (strokes && structure) structure->push_back(obj);
                    continue;
                }
                if (structure) structure->push_back(obj);
                if (isGridBlock(slope, w, h)) {
                    gridRects.push_back(toRect(obj->getObjectRect()));
                    // An outline block (a corner piece...) can be an eye's outline: offered like a stroke.
                    if (strokeSpecs && it != byId.end() && it->second->frame.find("utline") != std::string::npos) {
                        PlaceSpec sp;
                        sp.id = obj->m_objectID;
                        sp.x = obj->getPositionX();
                        sp.y = obj->getPositionY();
                        sp.rotation = num(6, 0);
                        sp.scaleX = sx;
                        sp.scaleY = sy;
                        sp.flipX = get(4) == "1";
                        sp.flipY = get(5) == "1";
                        strokeSpecs->push_back(sp);
                    }
                    continue;
                }
                ShapeAnchor a;
                a.shape = shapeKey(slope, w, h);
                a.x = obj->getPositionX();
                a.y = obj->getPositionY();
                a.rot = num(6, 0);
                a.fx = get(4) == "1";
                a.fy = get(5) == "1";
                a.hw = w / 2;
                a.hh = h / 2;
                a.id = obj->m_objectID;
                a.sx = sx;
                a.sy = sy;
                anchors.push_back(std::move(a));
            }
        }

        std::vector<GameObject*> objectsIn(LevelEditorLayer* editor, Rect const& area) {
            std::vector<GameObject*> out;
            for (auto obj : allObjects(editor)) {
                if (toRect(obj->boundingBox()).intersects(area)) out.push_back(obj);
            }
            return out;
        }

        bool validChannel(int ch) {
            return (ch >= 1 && ch <= 999) || ch == 1000 || ch == 1001 || ch == 1002 || ch == 1003 || ch == 1004 || ch == 1009 ||
                ch == 1013 || ch == 1014;
        }

        bool setChannelColor(LevelEditorLayer* editor, int ch, ccColor3B color, bool blending, float opacity) {
            auto apply = [&](GJEffectManager* manager) -> ColorAction* {
                if (!manager) return nullptr;
                auto action = manager->getColorAction(ch);
                if (!action) {
                    manager->setColorAction(ColorAction::create(color, blending, 0), ch);
                    action = manager->getColorAction(ch);
                    if (!action) return nullptr;
                }
                action->m_color = action->m_fromColor = action->m_toColor = color;
                action->m_blending = blending;
                action->m_currentOpacity = action->m_fromOpacity = action->m_toOpacity = opacity;
                action->m_playerColor = 0;
                action->m_copyID = 0;
                return action;
            };
            // The level's saved start colours, and the colours the editor is showing right now.
            bool saved = apply(editor->m_levelSettings ? editor->m_levelSettings->m_effectManager : nullptr) != nullptr;
            if (auto live = apply(editor->m_effectManager)) editor->m_effectManager->colorActionChanged(live);
            return saved;
        }

        std::set<int> usedChannels(LevelEditorLayer* editor) {
            std::set<int> used;
            for (auto obj : allObjects(editor)) {
                if (obj->m_baseColor && obj->m_baseColor->m_colorID > 0) used.insert(obj->m_baseColor->m_colorID);
                if (obj->m_detailColor && obj->m_detailColor->m_colorID > 0) used.insert(obj->m_detailColor->m_colorID);
            }
            if (auto manager = editor->m_levelSettings ? editor->m_levelSettings->m_effectManager : nullptr) {
                for (auto a : manager->m_colorActionVector) {
                    if (!a || a->m_colorID <= 0) continue;
                    bool plainWhite = a->m_fromColor.r == 255 && a->m_fromColor.g == 255 && a->m_fromColor.b == 255 &&
                        !a->m_blending && a->m_fromOpacity > 0.999f && !a->m_copyID && !a->m_playerColor;
                    if (!plainWhite) used.insert(a->m_colorID);
                }
            }
            return used;
        }

        ToolResult onMainThread(std::function<ToolResult()> fn) {
            auto promise = std::make_shared<std::promise<ToolResult>>();
            auto future = promise->get_future();
            queueInMainThread([promise, fn = std::move(fn)] { promise->set_value(fn()); });
            if (future.wait_for(std::chrono::seconds(30)) != std::future_status::ready) {
                return fail("The game didn't answer within 30 seconds (is it frozen or still loading?)");
            }
            return future.get();
        }

        std::string spriteOf(int id) {
            auto const& keys = ObjectToolbox::sharedState()->m_allKeys;
            auto it = keys.find(id);
            return it == keys.end() ? std::string() : it->second;
        }

        Kind kindEnum(std::string const& kind) {
            if (kind == "solid") return Kind::Solid;
            if (kind == "hazard") return Kind::Hazard;
            if (kind == "deco") return Kind::Deco;
            if (kind == "trigger") return Kind::Trigger;
            return Kind::Other;
        }
    }

    namespace {
        using namespace ed;

        // ------------------------------------------------------------------ tools

        ToolResult getEditorState(matjson::Value const& args) {
            std::string error;
            auto editor = editorFor(false, error);
            if (!editor) {
                auto out = matjson::Value::object();
                out["editor_open"] = false;
                out["message"] = error;
                return ok(out);
            }
            auto sel = selectedObjects(editor);
            auto out = matjson::Value::object();
            out["editor_open"] = true;
            out["level"] = editor->m_level ? std::string(editor->m_level->m_levelName) : std::string();
            out["object_count"] = editor->m_objects ? static_cast<int>(editor->m_objects->count()) : 0;
            out["view"] = rectJson(viewRect(editor, true));
            out["zoom"] = editor->m_objectLayer->getScale();
            out["editor_layer"] = editor->m_currentLayer < 0 ? matjson::Value("all") : matjson::Value(static_cast<int>(editor->m_currentLayer));
            out["playtesting"] = editor->m_playbackMode != PlaybackMode::Not;
            auto selJson = matjson::Value::object();
            selJson["count"] = static_cast<int>(sel.size());
            if (auto b = boundsOf(sel)) selJson["bounds"] = rectJson(*b);
            out["selection"] = selJson;
            out["grid"] = "30 units per block; ground top at y=90";

            ToolResult result = ok(out);
            if (boolArg(args, "screenshot", true)) {
                std::string shotError;
                result.imageBase64 = captureEditorJpeg(editor, kScreenshotWidth, shotError);
                if (result.imageBase64.empty()) {
                    out["screenshot_error"] = shotError;
                    result.text = out.dump(0);
                }
            }
            return result;
        }

        ToolResult screenshot(matjson::Value const& args) {
            std::string error;
            auto editor = editorFor(false, error);
            if (!editor) return fail(error);
            ShotOptions o;
            o.maxWidth = std::clamp(intArg(args, "width", kScreenshotWidth), 320, 2048);
            o.context = boolArg(args, "context", false);
            auto all = allObjects(editor);
            if (args.contains("uids") && args["uids"].isArray()) {
                std::set<int> uids;
                for (auto const& u : args["uids"]) uids.insert(static_cast<int>(u.asInt().unwrapOr(0)));
                std::vector<GameObject*> picked;
                for (auto obj : all) {
                    if (uids.contains(obj->m_uniqueID)) picked.push_back(obj);
                }
                if (picked.empty()) return fail("None of those uids are in the level (uids change when the editor reopens: get_objects again).");
                o.only = std::move(uids);
                o.objects = &all;
                if (auto b = boundsOf(picked)) {
                    double const pad = std::max(15.0, 0.15 * std::max(b->maxX - b->minX, b->maxY - b->minY));
                    o.area = Rect { b->minX - pad, b->minY - pad, b->maxX + pad, b->maxY + pad };
                }
            }
            if (auto a = areaArg(args)) o.area = *a;
            ToolResult result;
            result.imageBase64 = captureEditorJpeg(editor, o, error);
            if (result.imageBase64.empty()) return fail("Couldn't take a screenshot: " + error);
            if (o.area) {
                result.text = fmt::format("Area x {:.0f} to {:.0f}, y {:.0f} to {:.0f}{}.", o.area->minX, o.area->maxX, o.area->minY, o.area->maxY,
                    o.only ? (o.context ? ", those objects with the rest faded" : ", only those objects") : "");
            }
            else {
                auto view = viewRect(editor, true);
                result.text = fmt::format("Editor view, level x {:.0f} to {:.0f}, y {:.0f} to {:.0f}.", view.minX, view.maxX, view.minY, view.maxY);
            }
            return result;
        }

        ToolResult getObjects(matjson::Value const& args) {
            std::string error;
            auto editor = editorFor(false, error);
            if (!editor) return fail(error);
            auto source = strArg(args, "source", "selection");
            bool const triggers = boolArg(args, "include_triggers", false);
            size_t const limit = static_cast<size_t>(std::clamp(intArg(args, "limit", 300), 1, static_cast<int>(kMaxRead)));

            std::vector<GameObject*> objs;
            if (source == "selection") objs = selectedObjects(editor);
            else if (source == "view") objs = objectsIn(editor, viewRect(editor, true));
            else if (source == "area") {
                auto area = areaArg(args);
                if (!area) return fail("source \"area\" needs area {x1, y1, x2, y2}");
                objs = objectsIn(editor, *area);
            }
            else return fail("source must be selection, view or area");

            auto const& frames = ObjectToolbox::sharedState()->m_allKeys;
            auto list = matjson::Value::array();
            size_t total = 0;
            for (auto obj : objs) {
                auto kind = kindOf(obj);
                if (!triggers && kind == "trigger") continue;
                if (total++ >= limit) continue;
                auto kv = parseObjectString(obj->getSaveString(editor));
                auto get = [&](int key) -> std::string { auto it = kv.find(key); return it == kv.end() ? std::string() : it->second; };
                auto num = [&](int key, double def) { auto s = get(key); return s.empty() ? def : std::atof(s.c_str()); };

                auto o = matjson::Value::object();
                o["uid"] = obj->m_uniqueID;
                o["id"] = obj->m_objectID;
                auto f = frames.find(obj->m_objectID);
                o["sprite"] = f == frames.end() ? std::string() : f->second;
                o["kind"] = kind;
                if (get(121) == "1") o["no_touch"] = true;
                o["x"] = num(2, obj->getPositionX());
                o["y"] = num(3, obj->getPositionY() - kGroundOffset) + kGroundOffset;
                auto box = obj->boundingBox();
                o["w"] = std::round(box.size.width * 10) / 10;
                o["h"] = std::round(box.size.height * 10) / 10;
                if (double rot = num(6, 0); rot != 0) o["rotation"] = rot;
                double const legacyScale = num(32, 1);
                if (double sx = num(128, legacyScale); sx != 1) o["scale_x"] = sx;
                if (double sy = num(129, legacyScale); sy != 1) o["scale_y"] = sy;
                if (get(4) == "1") o["flip_x"] = true;
                if (get(5) == "1") o["flip_y"] = true;
                if (auto c = get(21); !c.empty()) o["color"] = std::atoi(c.c_str());
                if (auto c = get(22); !c.empty()) o["detail_color"] = std::atoi(c.c_str());
                if (auto z = get(24); !z.empty()) o["z_layer"] = zLayerName(std::atoi(z.c_str()));
                if (auto z = get(25); !z.empty()) o["z_order"] = std::atoi(z.c_str());
                if (auto g = get(57); !g.empty()) {
                    auto groups = matjson::Value::array();
                    size_t pos = 0;
                    while (pos <= g.size()) {
                        size_t dot = g.find('.', pos);
                        auto part = g.substr(pos, dot == std::string::npos ? std::string::npos : dot - pos);
                        if (!part.empty()) groups.push(std::atoi(part.c_str()));
                        if (dot == std::string::npos) break;
                        pos = dot + 1;
                    }
                    o["groups"] = groups;
                }
                if (auto l = get(20); !l.empty() && l != "0") o["editor_layer"] = std::atoi(l.c_str());
                list.push(o);
            }
            auto out = matjson::Value::object();
            out["source"] = source;
            out["total"] = static_cast<int>(total);
            out["returned"] = static_cast<int>(list.size());
            out["objects"] = list;
            return ok(out);
        }

        ToolResult searchObjects(matjson::Value const& args) {
            std::string error;
            if (!editorFor(false, error)) return fail(error);
            auto query = strArg(args, "query", "");
            auto kind = strArg(args, "kind", "any");
            size_t const limit = static_cast<size_t>(std::clamp(intArg(args, "limit", 60), 1, 300));

            std::vector<std::string> words;
            {
                std::string word;
                for (char c : query + " ") {
                    if (std::isspace(static_cast<unsigned char>(c)) || c == ',') {
                        if (!word.empty()) words.push_back(word);
                        word.clear();
                    }
                    else word += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                }
            }

            auto list = matjson::Value::array();
            size_t matches = 0;
            for (auto const& e : catalog()) {
                if (e.kind != "deco" && e.kind != "solid" && e.kind != "hazard") continue;
                if (kind != "any" && e.kind != kind) continue;
                std::string lower = e.frame;
                for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                bool all = true;
                for (auto const& w : words) {
                    if (lower.find(w) == std::string::npos && std::to_string(e.id) != w) {
                        all = false;
                        break;
                    }
                }
                if (!all) continue;
                if (matches++ >= limit) continue;
                auto o = matjson::Value::object();
                o["id"] = e.id;
                o["sprite"] = e.frame;
                o["kind"] = e.kind;
                o["w"] = std::round(e.w * 10) / 10;
                o["h"] = std::round(e.h * 10) / 10;
                list.push(o);
            }
            auto out = matjson::Value::object();
            out["matches"] = static_cast<int>(matches);
            out["returned"] = static_cast<int>(list.size());
            out["objects"] = list;
            return ok(out);
        }

        ToolResult placeObjects(matjson::Value const& args) {
            std::string error;
            auto editor = editorFor(true, error);
            if (!editor) return fail(error);
            if (!args.contains("objects") || !args["objects"].isArray()) return fail("objects must be a list");
            auto const& objects = args["objects"];
            if (objects.size() > kMaxPlace) return fail(fmt::format("At most {} objects per call", kMaxPlace));

            std::vector<PlaceSpec> specs;
            for (auto const& item : objects) {
                PieceLook style;
                if (auto err = readStyle(item, style)) return fail(*err);
                auto x = item["x"].asDouble(), y = item["y"].asDouble();
                int id = static_cast<int>(item["id"].asInt().unwrapOr(0));
                if (!x || !y || id <= 0) return fail("every object needs id, x and y");
                specs.push_back(style.apply(id, *x, *y, item["rotation"].asDouble().unwrapOr(0.0)));
            }
            return placeBatch(editor, std::move(specs), "no objects given");
        }

        ToolResult traceEdgesTool(matjson::Value const& args) {
            std::string error;
            auto editor = editorFor(true, error);
            if (!editor) return fail(error);
            EdgeOptions o;
            o.objectId = intArg(args, "object_id", 0);
            if (o.objectId <= 0) return fail("object_id is required");
            if (auto err = readStyle(args, o.style)) return fail(*err);
            if (args.contains("sides") && args["sides"].isArray()) {
                o.top = o.bottom = o.left = o.right = false;
                for (auto const& s : args["sides"]) {
                    auto side = s.asString().unwrapOr("");
                    if (side == "top") o.top = true;
                    else if (side == "bottom") o.bottom = true;
                    else if (side == "left") o.left = true;
                    else if (side == "right") o.right = true;
                    else return fail(fmt::format("unknown side \"{}\"", side));
                }
            }
            o.offset = numArg(args, "offset", 0);
            o.rotationOffset = numArg(args, "rotation_offset", 0);
            o.step = std::max(1, intArg(args, "step", 1));
            o.cornerObjectId = intArg(args, "corner_object_id", 0);
            o.cornerRotationOffset = numArg(args, "corner_rotation_offset", 0);

            auto source = strArg(args, "source", "selection");
            std::vector<Rect> solids;
            if (source == "selection") solids = solidRects(selectedObjects(editor));
            else if (source == "area") {
                auto area = areaArg(args);
                if (!area) return fail("source \"area\" needs area {x1, y1, x2, y2}");
                solids = solidRects(objectsIn(editor, *area));
            }
            else return fail("source must be selection or area");
            if (solids.empty()) return fail("No blocks found: select some blocks (solid objects) first, or give an area that has blocks");

            auto specs = traceEdges(SolidGrid(solids), o);
            if (specs.size() > kMaxFill) return fail(fmt::format("That would place {} objects; trace fewer blocks or use step", specs.size()));
            return placeBatch(editor, std::move(specs), "no exposed edges");
        }

        ToolResult fillAreaTool(matjson::Value const& args) {
            std::string error;
            auto editor = editorFor(true, error);
            if (!editor) return fail(error);
            FillOptions o;
            if (!args.contains("object_ids") || !args["object_ids"].isArray() || args["object_ids"].size() == 0) return fail("object_ids is required");
            for (auto const& v : args["object_ids"]) o.objectIds.push_back(static_cast<int>(v.asInt().unwrapOr(0)));
            if (auto err = readStyle(args, o.style)) return fail(*err);

            auto source = strArg(args, "source", "selection");
            if (source == "selection") {
                auto b = boundsOf(selectedObjects(editor));
                if (!b) return fail("Nothing is selected; select objects first, or use source \"view\" or \"area\"");
                o.area = *b;
            }
            else if (source == "view") o.area = viewRect(editor, true);
            else if (source == "area") {
                auto area = areaArg(args);
                if (!area) return fail("source \"area\" needs area {x1, y1, x2, y2}");
                o.area = *area;
            }
            else return fail("source must be selection, view or area");

            o.spacingX = std::max(2.0, numArg(args, "spacing_x", 30));
            o.spacingY = std::max(2.0, numArg(args, "spacing_y", 30));
            o.density = numArg(args, "density", 1);
            o.jitter = numArg(args, "jitter", 0);
            if (!whereFromName(strArg(args, "where", "any"), o.where)) return fail("where must be any, empty, solid, above_solid or below_solid");
            o.xOffset = numArg(args, "x_offset", 0);
            o.yOffset = numArg(args, "y_offset", 0);
            o.rotation = numArg(args, "rotation", 0);
            if (args.contains("rotation_choices") && args["rotation_choices"].isArray()) {
                for (auto const& v : args["rotation_choices"]) o.rotationChoices.push_back(v.asDouble().unwrapOr(0));
            }
            o.rotationJitter = numArg(args, "rotation_jitter", 0);
            o.scaleMin = numArg(args, "scale_min", 1);
            o.scaleMax = numArg(args, "scale_max", o.scaleMin);
            o.seed = static_cast<uint32_t>(intArg(args, "seed", 1));

            double const spots = (o.area.width() / o.spacingX) * (o.area.height() / o.spacingY);
            if (spots > 200000) return fail("That area is far too big for this spacing");

            Rect around = o.area;
            around.minX -= kGrid; around.minY -= kGrid; around.maxX += kGrid; around.maxY += kGrid;
            SolidGrid grid(solidRects(objectsIn(editor, around)));
            auto specs = fillArea(grid, o, kMaxFill + 1);
            if (specs.size() > kMaxFill) return fail(fmt::format("That would place more than {} objects; use a smaller area, bigger spacing or lower density", kMaxFill));
            return placeBatch(editor, std::move(specs), "no spots matched (check where / density)");
        }

        ToolResult setColorChannel(matjson::Value const& args) {
            std::string error;
            auto editor = editorFor(true, error);
            if (!editor) return fail(error);
            int const ch = intArg(args, "channel", 0);
            if (!validChannel(ch)) return fail("channel must be 1-999 or one of 1000 1001 1002 1003 1004 1009 1013 1014");
            auto hex = strArg(args, "color", "");
            if (!hex.empty() && hex[0] == '#') hex.erase(0, 1);
            if (hex.size() != 6 || hex.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return fail("color must be #RRGGBB");
            unsigned long v = std::strtoul(hex.c_str(), nullptr, 16);
            ccColor3B const color { static_cast<GLubyte>((v >> 16) & 255), static_cast<GLubyte>((v >> 8) & 255), static_cast<GLubyte>(v & 255) };
            bool const blending = boolArg(args, "blending", false);
            float const opacity = static_cast<float>(std::clamp(numArg(args, "opacity", 1.0), 0.0, 1.0));

            bool saved = setChannelColor(editor, ch, color, blending, opacity);
            if (editor->m_objects) editor->updateObjectColors(editor->m_objects);
            if (!saved) return fail("Couldn't reach the level's color settings");

            auto out = matjson::Value::object();
            out["channel"] = ch;
            out["color"] = "#" + hex;
            out["blending"] = blending;
            out["opacity"] = opacity;
            out["note"] = "Not part of the editor's undo; set it back with set_color_channel if needed.";
            return ok(out);
        }

        ToolResult getColorChannels(matjson::Value const&) {
            std::string error;
            auto editor = editorFor(false, error);
            if (!editor) return fail(error);
            auto manager = editor->m_levelSettings ? editor->m_levelSettings->m_effectManager : nullptr;
            if (!manager) return fail("Couldn't reach the level's color settings");
            auto list = matjson::Value::array();
            auto const& actions = manager->m_colorActionVector;
            for (size_t i = 0; i < actions.size(); ++i) {
                auto a = actions[i];
                if (!a) continue;
                int ch = a->m_colorID > 0 ? a->m_colorID : static_cast<int>(i);
                if (!validChannel(ch)) continue;
                auto o = matjson::Value::object();
                o["channel"] = ch;
                o["color"] = fmt::format("#{:02X}{:02X}{:02X}", a->m_fromColor.r, a->m_fromColor.g, a->m_fromColor.b);
                if (a->m_blending) o["blending"] = true;
                if (a->m_fromOpacity < 0.999f) o["opacity"] = a->m_fromOpacity;
                if (a->m_playerColor) o["player_color"] = a->m_playerColor;
                if (a->m_copyID) o["copies_channel"] = a->m_copyID;
                list.push(o);
            }
            auto out = matjson::Value::object();
            out["channels"] = list;
            out["special"] = "1000 BG, 1001 G1, 1002 Line, 1003 3DL, 1004 Obj, 1009 G2, 1013 MG, 1014 MG2";
            return ok(out);
        }

        std::vector<GameObject*> objectsByUid(LevelEditorLayer* editor, matjson::Value const& uids) {
            std::unordered_map<int, GameObject*> byUid;
            for (auto obj : allObjects(editor)) byUid[obj->m_uniqueID] = obj;
            std::vector<GameObject*> out;
            if (!uids.isArray()) return out;
            for (auto const& v : uids) {
                auto it = byUid.find(static_cast<int>(v.asInt().unwrapOr(-1)));
                if (it != byUid.end()) out.push_back(it->second);
            }
            return out;
        }

        ToolResult deleteObjects(matjson::Value const& args) {
            std::string error;
            auto editor = editorFor(true, error);
            if (!editor) return fail(error);
            auto objs = objectsByUid(editor, args["uids"]);
            if (objs.empty()) return fail("None of those uids exist (anymore)");
            auto arr = CCArray::create();
            for (auto obj : objs) arr->addObject(obj);
            auto ui = editor->m_editorUI;
            ui->deselectAll();
            ui->selectObjects(arr, true);
            ui->onDeleteSelected(nullptr);
            ui->updateButtons();
            auto out = matjson::Value::object();
            out["deleted"] = static_cast<int>(objs.size());
            out["note"] = "One undo step.";
            return ok(out);
        }

        ToolResult selectObjectsTool(matjson::Value const& args) {
            std::string error;
            auto editor = editorFor(true, error);
            if (!editor) return fail(error);
            auto objs = objectsByUid(editor, args["uids"]);
            auto arr = CCArray::create();
            for (auto obj : objs) arr->addObject(obj);
            auto ui = editor->m_editorUI;
            ui->deselectAll();
            if (arr->count()) ui->selectObjects(arr, true);
            ui->updateButtons();
            auto out = matjson::Value::object();
            out["selected"] = static_cast<int>(objs.size());
            return ok(out);
        }

        ToolResult setHiddenTool(matjson::Value const& args) {
            std::string error;
            auto editor = editorFor(true, error);
            if (!editor) return fail(error);
            auto objs = objectsByUid(editor, args["uids"]);
            bool const hidden = boolArg(args, "hidden", true);
            for (auto obj : objs) obj->m_isHide = hidden;
            auto out = matjson::Value::object();
            out["changed"] = static_cast<int>(objs.size());
            out["hidden"] = hidden;
            return ok(out);
        }

        // Moves objects from some colour channels to others (main and detail colour), so colour families can be merged
        // and channels freed. Each changed object is rebuilt from its own save string with the new channel (groups,
        // layers and every other setting kept), then the old one is removed.
        ToolResult recolorObjectsTool(matjson::Value const& args) {
            std::string error;
            auto editor = editorFor(true, error);
            if (!editor) return fail(error);
            std::map<std::string, std::string> remap;
            if (args["map"].isObject()) {
                for (auto const& [k, v] : args["map"]) {
                    auto const to = v.asInt();
                    if (!to) continue;
                    remap[std::to_string(std::atoi(k.c_str()))] = std::to_string(to.unwrap());
                }
            }
            // hsv: {"h": shift, "s": x, "v": x, "s_add": bool, "v_add": bool, "detail": bool}: also turns on the objects'
            // own HSV for their main (or detail) colour. With hsv, map may be empty (then every object given is changed).
            std::string hsv;
            bool hsvDetail = false;
            if (args["hsv"].isObject()) {
                auto const& h = args["hsv"];
                hsv = fmt::format("{}a{}a{}a{}a{}", h["h"].asDouble().unwrapOr(0), h["s"].asDouble().unwrapOr(1), h["v"].asDouble().unwrapOr(1),
                                  h["s_add"].asBool().unwrapOr(false) ? 1 : 0, h["v_add"].asBool().unwrapOr(false) ? 1 : 0);
                hsvDetail = h["detail"].asBool().unwrapOr(false);
            }
            if (remap.empty() && hsv.empty()) return fail("map: give {\"old channel\": new channel, ...} (or hsv)");
            if (remap.empty() && !args["uids"].isArray()) return fail("hsv without map needs uids");
            std::vector<GameObject*> pool;
            if (args["uids"].isArray()) pool = objectsByUid(editor, args["uids"]);
            else
                for (auto obj : CCArrayExt<GameObject*>(editor->m_objects)) pool.push_back(obj);
            std::string text;
            auto old = CCArray::create();
            int changed = 0;
            for (auto obj : pool) {
                if (!obj) continue;
                auto kv = parseObjectString(obj->getSaveString(editor));
                bool hit = false;
                for (int key : { 21, 22 }) {
                    if (auto it = kv.find(key); it != kv.end()) {
                        auto const ch = std::to_string(std::atoi(it->second.c_str()));
                        if (auto m = remap.find(ch); m != remap.end()) {
                            it->second = m->second;
                            hit = true;
                        }
                    }
                }
                if (!hsv.empty() && (hit || remap.empty())) {
                    // main colour HSV: 41 on, 43 values; detail: 42 on, 44 values
                    kv[hsvDetail ? 42 : 41] = "1";
                    kv[hsvDetail ? 44 : 43] = hsv;
                    hit = true;
                }
                if (!hit) continue;
                for (auto const& [k, v] : kv) text += fmt::format("{},{},", k, v);
                if (!text.empty() && text.back() == ',') text.pop_back();
                text += ';';
                old->addObject(obj);
                ++changed;
            }
            auto out = matjson::Value::object();
            out["changed"] = changed;
            if (!changed) return ok(out);
            auto created = editor->createObjectsFromString(text, true, true);   // noLimit: the editor's object-limit warning would otherwise make it create nothing past 80k
            if (!created || static_cast<int>(created->count()) != changed) {
                if (created && created->count()) {
                    auto ui = editor->m_editorUI;
                    ui->deselectAll();
                    ui->selectObjects(created, true);
                    ui->onDeleteSelected(nullptr);
                }
                return fail("The game didn't rebuild every object (object limit?); nothing changed");
            }
            editor->addToUndoList(UndoObject::createWithArray(created, UndoCommand::Paste), false);
            // remove exactly the rebuilt objects: deleting a selection would also take objects linked to them
            auto ui = editor->m_editorUI;
            ui->deselectAll();
            editor->addToUndoList(UndoObject::createWithArray(old, UndoCommand::Delete), false);
            for (auto obj : CCArrayExt<GameObject*>(old)) editor->removeObject(obj, true);
            ui->updateButtons();
            out["note"] = "Objects were rebuilt with the new channels (new uids); two undo steps.";
            return ok(out);
        }

        // Puts objects back exactly as saved (raw level-string objects, e.g. from a backup): any kind, every setting.
        ToolResult pasteObjectsTool(matjson::Value const& args) {
            std::string error;
            auto editor = editorFor(true, error);
            if (!editor) return fail(error);
            std::string text;
            int n = 0;
            if (args["objects"].isArray()) {
                for (auto const& v : args["objects"]) {
                    auto s = v.asString().unwrapOr("");
                    while (!s.empty() && (s.back() == ';' || s.back() == ',')) s.pop_back();
                    if (s.rfind("1,", 0) != 0) continue; // an object string starts with its id
                    text += s + ";";
                    ++n;
                }
            }
            if (!n) return fail("objects: a list of saved object strings (\"1,id,2,x,3,y,...\")");
            auto created = editor->createObjectsFromString(text, true, true);   // noLimit: the editor's object-limit warning would otherwise make it create nothing past 80k
            if (!created || created->count() == 0) return fail("The game didn't create any objects");
            editor->addToUndoList(UndoObject::createWithArray(created, UndoCommand::Paste), false);
            auto ui = editor->m_editorUI;
            ui->deselectAll();
            ui->selectObjects(created, true);
            ui->updateButtons();
            auto uids = matjson::Value::array();
            for (auto obj : CCArrayExt<GameObject*>(created)) uids.push(obj->m_uniqueID);
            auto out = matjson::Value::object();
            out["placed"] = static_cast<int>(created->count());
            out["uids"] = uids;
            return ok(out);
        }

        // Opens one of the player's own (created) levels in the editor, by name. Two steps, because the game moves
        // between screens with transitions: the first call goes to the level's page, the next one (on that page)
        // enters the editor. With the editor already open it leaves only when told how: save_current true saves that
        // level first (the player's call); otherwise it refuses, so nothing unsaved is ever thrown away.
        ToolResult openLevelTool(matjson::Value const& args) {
            auto low = [](std::string s) {
                for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                return s;
            };
            auto const want = low(strArg(args, "name", ""));
            auto out = matjson::Value::object();
            if (auto editor = LevelEditorLayer::get()) {
                std::string current = editor->m_level ? std::string(editor->m_level->m_levelName) : "";
                if (!want.empty() && low(current) == want) {
                    out["opened"] = current;
                    out["note"] = "That level is already open in the editor.";
                    return ok(out);
                }
                if (!boolArg(args, "save_current", false)) {
                    return fail(fmt::format("The editor has \"{}\" open. Leaving it needs the player's say: save_current true saves it "
                        "and exits (or they exit it themselves), then call open_level again.", current));
                }
                if (editor->m_playbackMode != PlaybackMode::Not) return fail("A playtest is running in the editor; stop it first.");
                auto pause = EditorPauseLayer::create(editor);
                pause->onSaveAndExit(nullptr);
                out["saved_and_left"] = current;
                out["next"] = "Call open_level again in a second or two (the game is moving to the level's page).";
                return ok(out);
            }
            auto llm = LocalLevelManager::get();
            if (!llm || !llm->m_localLevels) return fail("The game's created levels aren't loaded yet.");
            std::vector<GJGameLevel*> levels;
            for (auto level : CCArrayExt<GJGameLevel*>(llm->m_localLevels)) {
                if (level) levels.push_back(level);
            }
            if (want.empty()) {
                auto names = matjson::Value::array();
                for (auto level : levels) names.push(std::string(level->m_levelName));
                out["levels"] = names;
                return ok(out);
            }
            GJGameLevel* found = nullptr;
            for (auto level : levels) {
                if (low(std::string(level->m_levelName)) == want) { found = level; break; }
            }
            if (!found) {
                std::vector<GJGameLevel*> partial;
                for (auto level : levels) {
                    if (low(std::string(level->m_levelName)).find(want) != std::string::npos) partial.push_back(level);
                }
                if (partial.size() == 1) found = partial[0];
                else {
                    auto names = matjson::Value::array();
                    for (auto level : partial.empty() ? levels : partial) names.push(std::string(level->m_levelName));
                    out["error"] = partial.empty() ? "No created level with that name." : "More than one level matches; give the full name.";
                    out["levels"] = names;
                    return ToolResult { out.dump(), true };
                }
            }
            auto scene = CCDirector::get()->getRunningScene();
            if (scene) {
                if (auto page = scene->getChildByType<EditLevelLayer>(0); page && page->m_level == found) {
                    page->onEdit(nullptr);
                    out["opened"] = std::string(found->m_levelName);
                    out["note"] = "Entering the editor (wait a second before using the other tools).";
                    return ok(out);
                }
            }
            CCDirector::get()->replaceScene(CCTransitionFade::create(0.5f, EditLevelLayer::scene(found)));
            out["page"] = std::string(found->m_levelName);
            out["next"] = "On the level's page now: call open_level again with the same name to enter the editor.";
            return ok(out);
        }

        ToolResult undoTool(matjson::Value const&) {
            std::string error;
            auto editor = editorFor(true, error);
            if (!editor) return fail(error);
            editor->m_editorUI->undoLastAction(nullptr);
            auto out = matjson::Value::object();
            out["undone"] = true;
            return ok(out);
        }

        ToolResult runTool(std::string const& name, matjson::Value const& args) {
            if (name == "get_editor_state") return getEditorState(args);
            if (name == "screenshot") return screenshot(args);
            if (name == "get_objects") return getObjects(args);
            if (name == "search_objects") return searchObjects(args);
            if (name == "place_objects") return placeObjects(args);
            if (name == "trace_edges") return traceEdgesTool(args);
            if (name == "fill_area") return fillAreaTool(args);
            if (name == "set_color_channel") return setColorChannel(args);
            if (name == "get_color_channels") return getColorChannels(args);
            if (name == "delete_objects") return deleteObjects(args);
            if (name == "select_objects") return selectObjectsTool(args);
            if (name == "set_hidden") return setHiddenTool(args);
            if (name == "recolor_objects") return recolorObjectsTool(args);
            if (name == "paste_objects") return pasteObjectsTool(args);
            if (name == "undo") return undoTool(args);
            if (name == "get_style") return getStyleTool(args);
            if (name == "decorate_with_style") return decorateWithStyleTool(args);
            if (name == "plan_deco") return planDecoTool(args);
            if (name == "learn_reference") return learnReferenceTool(args);
            if (name == "open_styles_folder") return openStylesFolderTool(args);
            if (name == "make_background") return makeBackgroundTool(args);
            if (name == "open_level") return openLevelTool(args);
            return fail("unknown tool " + name);
        }
    }

    ToolResult runToolOnMainThread(std::string const& name, matjson::Value const& args) {
        // Learning reads and analyses a whole level: that runs here, off the game's thread, so the game keeps going.
        if (name == "learn_style") return learnStyleTool(args);
        if (name == "list_styles") return listStylesTool(args);
        if (name == "tag_style") return tagStyleTool(args);
        return onMainThread([name, args] { return runTool(name, args); });
    }
}
