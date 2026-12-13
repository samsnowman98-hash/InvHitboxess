#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <algorithm>
#include <cmath>
#include <vector>

using namespace geode::prelude;

namespace {
    constexpr float kPi = 3.14159265358979323846f;

    bool isHazard(GameObject* obj) {
        return obj->m_objectType == GameObjectType::Hazard ||
               obj->m_objectType == GameObjectType::AnimatedHazard;
    }

    bool isSolid(GameObject* obj) {
        return obj->m_objectType == GameObjectType::Solid ||
               obj->m_objectType == GameObjectType::Slope;
    }

    bool isDeadly(GameObject* obj) {
        if (!obj) return false;
        return isHazard(obj) || isSolid(obj);
    }

    CCRect inflateRect(CCRect const& r, float hw, float hh) {
        return CCRect(
            r.origin.x - hw,
            r.origin.y - hh,
            r.size.width + hw * 2.f,
            r.size.height + hh * 2.f
        );
    }

    void drawCirclePoly(CCDrawNode* node, CCPoint center, float radius, ccColor4F color, int segments = 20) {
        std::vector<CCPoint> pts(segments);
        for (int i = 0; i < segments; i++) {
            float t = static_cast<float>(i) / segments * 2.f * kPi;
            pts[i] = ccp(center.x + std::cos(t) * radius, center.y + std::sin(t) * radius);
        }
        node->drawPolygon(pts.data(), segments, color, 0.f, ccColor4F{0.f, 0.f, 0.f, 0.f});
    }

    void drawWorldPolygon(
        CCDrawNode* node,
        CCNode* objectLayer,
        std::vector<CCPoint>& pts,
        ccColor4F color
    ) {
        for (auto& p : pts) {
            p = objectLayer->convertToWorldSpace(p);
        }
        node->drawPolygon(pts.data(), pts.size(), color, 0.f, ccColor4F{0.f, 0.f, 0.f, 0.f});
    }

    void drawConvexHull(
        CCDrawNode* node,
        CCNode* objectLayer,
        std::vector<CCPoint>& pts,
        ccColor4F color
    ) {
        if (pts.size() < 3) return;
        std::sort(pts.begin(), pts.end(), [](CCPoint const& a, CCPoint const& b) {
            return a.x < b.x || (a.x == b.x && a.y < b.y);
        });
        auto cross = [](CCPoint const& o, CCPoint const& a, CCPoint const& b) {
            return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
        };

        std::vector<CCPoint> hull(pts.size() * 2);
        size_t k = 0;
        for (size_t i = 0; i < pts.size(); i++) {
            while (k >= 2 && cross(hull[k - 2], hull[k - 1], pts[i]) <= 0.f) k--;
            hull[k++] = pts[i];
        }
        for (size_t i = pts.size() - 1, t = k + 1; i > 0; i--) {
            while (k >= t && cross(hull[k - 2], hull[k - 1], pts[i - 1]) <= 0.f) k--;
            hull[k++] = pts[i - 1];
        }
        hull.resize(k - 1);

        if (hull.size() >= 3) {
            drawWorldPolygon(node, objectLayer, hull, color);
        }
    }

    void addMinkowskiZone(
        CCDrawNode* node,
        CCNode* objectLayer,
        GameObject* obj,
        float hw,
        float hh,
        ccColor4F color
    ) {
        auto rect = obj->getObjectRect();
        float cx = rect.getMidX();
        float cy = rect.getMidY();

        // 1. Круглые объекты (пилы и круглые хазарды)
        float R = obj->getObjectRadius();
        if (R > 0.f) {
            constexpr int N = 16;
            std::vector<CCPoint> pts;
            pts.reserve(N * 4);
            for (int i = 0; i < N; i++) {
                float t = static_cast<float>(i) / N * 2.f * kPi;
                float px = cx + std::cos(t) * R;
                float py = cy + std::sin(t) * R;
                pts.push_back({ px - hw, py - hh });
                pts.push_back({ px + hw, py - hh });
                pts.push_back({ px + hw, py + hh });
                pts.push_back({ px - hw, py + hh });
            }
            drawConvexHull(node, objectLayer, pts, color);
            return;
        }

        // 2. Прямоугольник без поворота (или поворот кратен 90°)
        float rot = obj->getRotation();
        if (std::abs(std::fmod(rot, 90.f)) < 0.01f) {
            auto r = inflateRect(rect, hw, hh);
            std::vector<CCPoint> v = {
                { r.getMinX(), r.getMinY() },
                { r.getMaxX(), r.getMinY() },
                { r.getMaxX(), r.getMaxY() },
                { r.getMinX(), r.getMaxY() }
            };
            drawWorldPolygon(node, objectLayer, v, color);
            return;
        }

        // 3. Повёрнутый прямоугольник (шипы/блоки под углом)
        float rx = rect.size.width * 0.5f;
        float ry = rect.size.height * 0.5f;
        float a = -rot * kPi / 180.f;
        float ca = std::cos(a);
        float sa = std::sin(a);

        CCPoint corners[4] = {
            { -rx, -ry }, { rx, -ry }, { rx, ry }, { -rx, ry }
        };

        std::vector<CCPoint> pts;
        pts.reserve(16);
        for (auto const& c : corners) {
            float px = cx + (c.x * ca - c.y * sa);
            float py = cy + (c.x * sa + c.y * ca);
            pts.push_back({ px - hw, py - hh });
            pts.push_back({ px + hw, py - hh });
            pts.push_back({ px + hw, py + hh });
            pts.push_back({ px - hw, py + hh });
        }
        drawConvexHull(node, objectLayer, pts, color);
    }
}

// ---------------------------------------------------------------------
// GJBaseGameLayer: работает и в обычной игре, и в редакторе уровней
// ---------------------------------------------------------------------

class $modify(IHGameLayer, GJBaseGameLayer) {
    struct Fields {
        Ref<CCDrawNode> zoneNode = nullptr;
        CCDrawNode* dotNode = nullptr;
        CCRenderTexture* renderTex = nullptr;
        CCSize lastWinSize = CCSizeZero;
    };

    void ensureNodes() {
        auto f = m_fields.self();
        if (!m_objectLayer) return;

        if (!f->zoneNode) {
            f->zoneNode = CCDrawNode::create();
        }
        if (!f->dotNode) {
            f->dotNode = CCDrawNode::create();
            this->addChild(f->dotNode, 6);
        }

        auto winSize = CCDirector::sharedDirector()->getWinSize();
        if (!f->renderTex || !f->lastWinSize.equals(winSize)) {
            if (f->renderTex) {
                f->renderTex->removeFromParent();
            }
            f->renderTex = CCRenderTexture::create(
                static_cast<int>(winSize.width),
                static_cast<int>(winSize.height)
            );
            f->renderTex->setPosition(winSize * 0.5f);
            this->addChild(f->renderTex, 5);
            f->lastWinSize = winSize;
        }
    }

    void update(float dt) {
        GJBaseGameLayer::update(dt);

        ensureNodes();
        auto f = m_fields.self();
        if (!f->zoneNode || !f->dotNode || !f->renderTex || !m_objectLayer) return;

        f->zoneNode->clear();
        f->dotNode->clear();

        auto mod = Mod::get();
        bool enabled = mod->getSettingValue<bool>("enabled");
        bool hidePlayer = enabled && mod->getSettingValue<bool>("hide-player");

        auto setPlayerAlpha = [&](PlayerObject* p, GLubyte alpha) {
            if (!p) return;
            p->setOpacity(alpha);
            if (p->m_iconSprite) p->m_iconSprite->setOpacity(alpha);
            if (p->m_vehicleSprite) p->m_vehicleSprite->setOpacity(alpha);
        };

        setPlayerAlpha(m_player1, hidePlayer ? 0 : 255);
        if (m_player2) setPlayerAlpha(m_player2, hidePlayer ? 0 : 255);

        if (!enabled) {
            f->renderTex->setVisible(false);
            return;
        }
        f->renderTex->setVisible(true);

        int opacity = static_cast<int>(mod->getSettingValue<int64_t>("zone-opacity"));
        float dotSize = static_cast<float>(mod->getSettingValue<double>("dot-size"));
        float margin = static_cast<float>(mod->getSettingValue<double>("extra-margin"));

        ccColor4F solidRed = { 1.f, 0.f, 0.f, 1.f };
        ccColor4F white = { 1.f, 1.f, 1.f, 1.f };

        auto winSize = CCDirector::sharedDirector()->getWinSize();
        auto bl = m_objectLayer->convertToNodeSpace(CCPointZero);
        auto tr = m_objectLayer->convertToNodeSpace({ winSize.width, winSize.height });
        CCRect view(
            bl.x - margin, bl.y - margin,
            (tr.x - bl.x) + margin * 2.f,
            (tr.y - bl.y) + margin * 2.f
        );

        std::vector<PlayerObject*> players;
        if (m_player1) players.push_back(m_player1);
        if (m_gameState.m_isDualMode && m_player2) players.push_back(m_player2);

        // Рисуем белые круглые точки поверх красных зон (в экранных координатах)
        for (auto* player : players) {
            auto pr = player->getObjectRect();
            if (pr.size.width > 0.f && pr.size.height > 0.f) {
                auto worldCenter = m_objectLayer->convertToWorldSpace({ pr.getMidX(), pr.getMidY() });
                drawCirclePoly(f->dotNode, worldCenter, dotSize, white);
            }
        }

        if (players.empty()) {
            f->renderTex->beginWithClear(0.f, 0.f, 0.f, 0.f);
            f->renderTex->end();
            return;
        }

        // Рисуем смертельные зоны в буфер без склеек
        for (size_t idx = 0; idx < players.size(); idx++) {
            auto* player = players[idx];
            auto pr = player->getObjectRect();
            float hw = (pr.size.width > 0.f ? pr.size.width : 30.f) * 0.5f;
            float hh = (pr.size.height > 0.f ? pr.size.height : 30.f) * 0.5f;

            if (idx == 1) {
                auto pr0 = players[0]->getObjectRect();
                if (std::abs(pr.size.width - pr0.size.width) < 0.01f &&
                    std::abs(pr.size.height - pr0.size.height) < 0.01f &&
                    player->m_isDart == players[0]->m_isDart) {
                    continue;
                }
            }

            float solidFactor = player->m_isDart ? 1.f : 0.3f;

            for (auto* obj : CCArrayExt<GameObject*>(m_objects)) {
                if (!obj || !isDeadly(obj)) continue;
                if (obj->m_isGroupDisabled) continue;
                if (!obj->isVisible() && obj->m_isHide) continue;

                float useW = isSolid(obj) ? hw * solidFactor : hw;
                float useH = isSolid(obj) ? hh * solidFactor : hh;

                auto r = obj->getObjectRect();
                if (!view.intersectsRect(inflateRect(r, useW, useH))) continue;

                addMinkowskiZone(f->zoneNode, m_objectLayer, obj, useW, useH, solidRed);
            }
        }

        f->renderTex->beginWithClear(0.f, 0.f, 0.f, 0.f);
        f->zoneNode->visit();
        f->renderTex->end();
        f->renderTex->getSprite()->setOpacity(static_cast<GLubyte>(std::clamp(opacity, 0, 255)));
    }
};
