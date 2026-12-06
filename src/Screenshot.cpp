#include "Screenshot.hpp"

#include "Base64.hpp"

#include <Geode/Geode.hpp>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#define STBI_WRITE_NO_STDIO
#include <stb_image_write.h>

#include <algorithm>
#include <vector>

using namespace geode::prelude;

namespace dm {
    std::string captureEditorJpeg(LevelEditorLayer* editor, int maxWidth, std::string& error) {
        ShotOptions o;
        o.maxWidth = maxWidth;
        return captureEditorJpeg(editor, o, error);
    }

    std::string captureEditorJpeg(LevelEditorLayer* editor, ShotOptions const& options, std::string& error) {
        int const maxWidth = options.maxWidth;
        if (!editor) {
            error = "the editor isn't open";
            return {};
        }
        auto win = CCDirector::get()->getWinSize();
        auto rt = CCRenderTexture::create(static_cast<int>(win.width), static_cast<int>(win.height), kCCTexture2DPixelFormat_RGBA8888);
        if (!rt) {
            error = "couldn't create a render texture";
            return {};
        }

        // Frame an area: move the editor camera onto it for this one picture, then put it back.
        auto layer = editor->m_objectLayer;
        auto const oldPos = layer->getPosition();
        float const oldScale = layer->getScale();
        bool moved = false;
        if (options.area && options.area->valid()) {
            auto const& a = *options.area;
            float const s = std::clamp(0.94f * std::min(win.width / static_cast<float>(a.maxX - a.minX),
                win.height / static_cast<float>(a.maxY - a.minY)), 0.05f, 12.f);
            layer->setScale(s);
            CCPoint const centre { static_cast<float>((a.minX + a.maxX) / 2), static_cast<float>((a.minY + a.maxY) / 2) };
            auto const at = layer->convertToWorldSpace(centre);
            layer->setPosition(layer->getPosition() + (CCPoint { win.width / 2, win.height / 2 } - at));
            editor->updateVisibility(0.f); // load the objects that are on screen now
            moved = true;
        }

        // Only some objects: the rest hidden (or faded behind them) for this picture.
        std::vector<std::pair<GameObject*, bool>> hidden;
        std::vector<std::pair<GameObject*, GLubyte>> faded;
        if (options.only && options.objects) {
            for (auto obj : *options.objects) {
                if (!obj || options.only->contains(obj->m_uniqueID)) continue;
                if (options.context) {
                    faded.push_back({ obj, obj->getOpacity() });
                    obj->setOpacity(static_cast<GLubyte>(obj->getOpacity() / 5));
                }
                else {
                    hidden.push_back({ obj, obj->isVisible() });
                    obj->setVisible(false);
                }
            }
        }

        // The level as the player sees it, minus the editor's own buttons and menus.
        auto ui = editor->m_editorUI;
        bool const uiVisible = ui && ui->isVisible();
        if (ui) ui->setVisible(false);
        rt->beginWithClear(0.f, 0.f, 0.f, 1.f);
        editor->visit();
        rt->end();
        if (ui) ui->setVisible(uiVisible);

        for (auto const& [obj, was] : hidden) obj->setVisible(was);
        for (auto const& [obj, was] : faded) obj->setOpacity(was);
        if (moved) {
            layer->setScale(oldScale);
            layer->setPosition(oldPos);
            editor->updateVisibility(0.f);
        }

        CCImage* image = rt->newCCImage(true);
        if (!image || !image->getData()) {
            if (image) image->release();
            error = "couldn't read the picture back";
            return {};
        }
        int const w = image->getWidth(), h = image->getHeight();
        unsigned char const* src = image->getData();

        // Shrink (box filter) to at most maxWidth wide, dropping alpha.
        int const factor = std::max(1, (w + maxWidth - 1) / std::max(1, maxWidth));
        int const ow = std::max(1, w / factor), oh = std::max(1, h / factor);
        std::vector<uint8_t> rgb(static_cast<size_t>(ow) * oh * 3);
        for (int y = 0; y < oh; ++y) {
            for (int x = 0; x < ow; ++x) {
                unsigned sum[3] = { 0, 0, 0 };
                for (int dy = 0; dy < factor; ++dy) {
                    for (int dx = 0; dx < factor; ++dx) {
                        size_t i = (static_cast<size_t>(y * factor + dy) * w + (x * factor + dx)) * 4;
                        sum[0] += src[i];
                        sum[1] += src[i + 1];
                        sum[2] += src[i + 2];
                    }
                }
                size_t o = (static_cast<size_t>(y) * ow + x) * 3;
                for (int c = 0; c < 3; ++c) rgb[o + c] = static_cast<uint8_t>(sum[c] / (factor * factor));
            }
        }
        image->release();

        std::vector<uint8_t> jpeg;
        auto sink = [](void* ctx, void* data, int size) {
            auto out = static_cast<std::vector<uint8_t>*>(ctx);
            auto bytes = static_cast<uint8_t const*>(data);
            out->insert(out->end(), bytes, bytes + size);
        };
        if (!stbi_write_jpg_to_func(sink, &jpeg, ow, oh, 3, rgb.data(), 85) || jpeg.empty()) {
            error = "couldn't encode the picture";
            return {};
        }
        return base64Encode(jpeg);
    }
}
