#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <cmath>
#include <algorithm>
#include <vector>

using namespace geode::prelude;

// ---------------------------------------------------------------------
// Вспомогательные функции
// ---------------------------------------------------------------------

static bool isHazard(GameObject* obj) {
    return obj->m_objectType == GameObjectType::Hazard ||
           obj->m_objectType == GameObjectType::AnimatedHazard;
}

static bool isSolid(GameObject* obj) {
    return obj->m_objectType == GameObjectType::Solid ||
           obj->m_objectType == GameObjectType::Slope;
}

static bool isDeadly(GameObject* obj) {
    if (!obj) return false;
    return isHazard(obj) || isSolid(obj);
}

static CCRect inflate(CCRect const& r, float hw, float hh) {
    return CCRect(
        r.origin.x - hw,
        r.origin.y - hh,
        r.size.width + hw * 2.f,
        r.size.height + hh * 2.f
    );
}

static void drawCirclePoly(CCDrawNode* node, CCPoint center, float radius, ccColor4F color, int segments = 20) {
    std::vector<CCPoint> pts(segments);
    for (int i = 0; i < segments; i++) {
        float t = static_cast<float>(i) / segments * 2.f * static_cast<float>(M_PI);
        pts[i] = ccp(center.x + std::cos(t) * radius, center.y + std::sin(t) * radius);
    }
    node->drawPolygon(pts.data(), segments, color, 0.f, ccColor4F{0, 0, 0, 0});
}

static void addRect(CCDrawNode* node, CCRect const& r, ccColor4F color) {
    CCPoint v[4] = {
        { r.getMinX(), r.getMinY() },
        { r.getMaxX(), r.getMinY() },
        { r.getMaxX(), r.getMaxY() },
        { r.getMinX(), r.getMaxY() }
    };
    node->drawPolygon(v, 4, color, 0.f, ccColor4F{0, 0, 0, 0});
}

static void drawConvexHull(CCDrawNode* node, std::vector<CCPoint>& pts, ccColor4F color) {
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
        while (k >= 2 && cross(hull[k - 2], hull[k - 1], pts[i]) <= 0) k--;
        hull[k++] = pts[i];
    }
    for (size_t i = pts.size() - 1, t = k + 1; i > 0; i--) {
        while (k >= t && cross(hull[k - 2], hull[k - 1], pts[i - 1]) <= 0) k--;
        hull[k++] = pts[i - 1];
    }
    hull.resize(k - 1);
    if (hull.size() >= 3) {
        node->drawPolygon(hull.data(), hull.size(), color, 0.f, ccColor4F{0, 0, 0, 0});
    }
}

static void addMinkowskiZone(
    CCDrawNode* node, GameObject* obj, float hw, float hh, ccColor4F color
) {
    auto rect = obj->getObjectRect();
    float cx = rect.getMidX();
    float cy = rect.getMidY();

    // 1. Круглые объекты (пилы и круглые хазарды): m_objectRadius > 0
    if (obj->m_objectRadius > 0.f) {
        float R = obj->m_objectRadius;
        constexpr int N = 16;
        std::vector<CCPoint> pts;
        pts.reserve(N * 4);
        for (int i = 0; i < N; i++) {
            float t = static_cast<float>(i) / N * 2.f * static_cast<float>(M_PI);
            float px = cx + std::cos(t) * R;
            float py = cy + std::sin(t) * R;
            pts.push_back({ px - hw, py - hh });
            pts.push_back({ px + hw, py - hh });
            pts.push_back({ px + hw, py + hh });
            pts.push_back({ px - hw, py + hh });
        }
        drawConvexHull(node, pts, color);
        return;
    }

    // 2. Обычный прямоугольник без поворота (или поворот кратен 90°)
    float rot = obj->getRotation();
    if (std::abs(std::fmod(rot, 90.f)) < 0.01f) {
        addRect(node, inflate(rect, hw, hh), color);
        return;
    }

    // 3. Повёрнутый прямоугольник: берём 4 реальных угла и поворачиваем на -rot
    float rx = rect.size.width * 0.5f;
    float ry = rect.size.height * 0.5f;
    float a = -rot * static_cast<float>(M_PI) / 180.f; // в Cocos2d-x поворот по часовой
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
    drawConvexHull(node, pts, color);
}

// ---------------------------------------------------------------------
// PlayLayer: слой для рисования
// ---------------------------------------------------------------------

class $modify(IHPlayLayer, PlayLayer) {
    struct Fields {
        CCDrawNode* zoneNode = nullptr;
        CCDrawNode* dotNode = nullptr;
    };

    void setupHasCompleted() {
        PlayLayer::setupHasCompleted();

        auto f = m_fields.self();
        f->zoneNode = CCDrawNode::create();
        f->dotNode = CCDrawNode::create();
        m_objectLayer->addChild(f->zoneNode, 1000);
        m_objectLayer->addChild(f->dotNode, 1001);
    }

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        auto f = m_fields.self();
        if (!f->zoneNode || !f->dotNode) return;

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

        if (!enabled) return;

        int opacity = mod->getSettingValue<int64_t>("zone-opacity");
        float dotSize = mod->getSettingValue<double>("dot-size");
        float margin = mod->getSettingValue<double>("extra-margin");

        ccColor4F red = { 1.f, 0.f, 0.f, opacity / 255.f };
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

        // Рисуем белые круглые точки для каждого игрока
        for (auto* player : players) {
            auto pr = player->getObjectRect();
            drawCirclePoly(f->dotNode, { pr.getMidX(), pr.getMidY() }, dotSize, white);
        }

        // Рисуем зоны (в dual-режиме избегаем двойной отрисовки, если размеры совпадают)
        for (size_t idx = 0; idx < players.size(); idx++) {
            auto* player = players[idx];
            auto pr = player->getObjectRect();
            float hw = pr.size.width * 0.5f;
            float hh = pr.size.height * 0.5f;

            if (idx == 1) {
                auto pr0 = players[0]->getObjectRect();
                if (std::abs(pr.size.width - pr0.size.width) < 0.01f &&
                    std::abs(pr.size.height - pr0.size.height) < 0.01f &&
                    player->m_isDart == players[0]->m_isDart) {
                    continue;
                }
            }

            // Для Solid-блоков опасен только внутренний хитбокс (~30% от игрока),
            // кроме режима Волны (m_isDart), где убивает внешний хитбокс.
            float solidFactor = player->m_isDart ? 1.f : 0.3f;

            for (auto* obj : CCArrayExt<GameObject*>(m_objects)) {
                if (!obj || !isDeadly(obj)) continue;
                if (obj->m_isGroupDisabled) continue;
                if (!obj->isVisible() && obj->m_isHide) continue;

                float useW = isSolid(obj) ? hw * solidFactor : hw;
                float useH = isSolid(obj) ? hh * solidFactor : hh;

                auto r = obj->getObjectRect();
                if (!view.intersectsRect(inflate(r, useW, useH))) continue;

                addMinkowskiZone(f->zoneNode, obj, useW, useH, red);
            }
        }
    }
};
