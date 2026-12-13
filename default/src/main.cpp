#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>

using namespace geode::prelude;

// ---------------------------------------------------------------------
// Вспомогательные функции
// ---------------------------------------------------------------------

static bool isDeadly(GameObject* obj) {
    if (!obj) return false;
    switch (obj->m_objectType) {
        case GameObjectType::Hazard:
        case GameObjectType::Solid:
        case GameObjectType::AnimatedHazard:
        case GameObjectType::Slope:   // уклоны упрощаются до bbox, см. примечание
            return true;
        default:
            return false;
    }
}

// Расширяем прямоугольник объекта на половину хитбокса игрока (сумма Минковского).
static CCRect inflate(CCRect const& r, float hw, float hh) {
    return CCRect(
        r.origin.x - hw,
        r.origin.y - hh,
        r.size.width + hw * 2.f,
        r.size.height + hh * 2.f
    );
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

// Для повёрнутых объектов (шипы с поворотом, пилы) берём реальные вершины
// хитбокса и строим выпуклую оболочку, расширенную на хитбокс игрока.
static void addRotatedZone(
    CCDrawNode* node, GameObject* obj, float hw, float hh, ccColor4F color
) {
    auto rect = obj->getObjectRect();
    float rot = obj->getRotation();
    if (std::abs(std::fmod(rot, 90.f)) < 0.01f) {
        addRect(node, inflate(rect, hw, hh), color);
        return;
    }

    // Круглые объекты (пилы): круг + прямоугольник игрока ≈ скруглённый прямоугольник.
    // Упрощение: рисуем многоугольник с 24 вершинами.
    float cx = rect.getMidX();
    float cy = rect.getMidY();
    float rx = rect.size.width * 0.5f;
    float ry = rect.size.height * 0.5f;
    float a = rot * M_PI / 180.f;

    constexpr int N = 24;
    std::vector<CCPoint> pts;
    pts.reserve(N * 4);
    for (int i = 0; i < N; i++) {
        float t = (float)i / N * 2.f * M_PI;
        float px = std::cos(t) * rx;
        float py = std::sin(t) * ry;
        float rxp = px * std::cos(a) - py * std::sin(a);
        float ryp = px * std::sin(a) + py * std::cos(a);
        // 4 угла прямоугольника игрока вокруг каждой точки контура
        pts.push_back({ cx + rxp - hw, cy + ryp - hh });
        pts.push_back({ cx + rxp + hw, cy + ryp - hh });
        pts.push_back({ cx + rxp + hw, cy + ryp + hh });
        pts.push_back({ cx + rxp - hw, cy + ryp + hh });
    }

    // Выпуклая оболочка (алгоритм Эндрю)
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
        // Рисуем в objectLayer, чтобы координаты совпадали с мировыми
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
        if (!mod->getSettingValue<bool>("enabled")) return;

        int opacity = mod->getSettingValue<int64_t>("zone-opacity");
        float dotSize = mod->getSettingValue<double>("dot-size");
        float margin = mod->getSettingValue<double>("extra-margin");
        bool hidePlayer = mod->getSettingValue<bool>("hide-player");

        ccColor4F red = { 1.f, 0.f, 0.f, opacity / 255.f };
        ccColor4F dotColor = { 0.f, 1.f, 0.f, 1.f };

        // Видимая область в координатах objectLayer
        auto winSize = CCDirector::sharedDirector()->getWinSize();
        auto bl = m_objectLayer->convertToNodeSpace(CCPointZero);
        auto tr = m_objectLayer->convertToNodeSpace({ winSize.width, winSize.height });
        CCRect view(
            bl.x - margin, bl.y - margin,
            (tr.x - bl.x) + margin * 2.f,
            (tr.y - bl.y) + margin * 2.f
        );

        // Игроки (точки + размеры хитбоксов)
        std::vector<PlayerObject*> players;
        if (m_player1) players.push_back(m_player1);
        if (m_gameState.m_isDualMode && m_player2) players.push_back(m_player2);

        // Для зон берём хитбокс первого игрока (размер у обоих одинаковый
        // в большинстве режимов; при mini/разных формах считаем отдельно).
        for (auto* player : players) {
            if (hidePlayer) {
                player->setOpacity(0);
                if (player->m_iconSprite) player->m_iconSprite->setOpacity(0);
                if (player->m_vehicleSprite) player->m_vehicleSprite->setOpacity(0);
            }

            auto pr = player->getObjectRect();
            float hw = pr.size.width * 0.5f;
            float hh = pr.size.height * 0.5f;

            // Центр игрока (визуализация)
            f->dotNode->drawDot(
                { pr.getMidX(), pr.getMidY() }, dotSize, dotColor
            );

            // Смертельные зоны
            for (auto* obj : CCArrayExt<GameObject*>(m_objects)) {
                if (!obj || !isDeadly(obj)) continue;
                if (!obj->isVisible() && obj->m_isHide) continue;

                auto r = obj->getObjectRect();
                // Быстрая отсечка по видимой области
                if (!view.intersectsRect(inflate(r, hw, hh))) continue;

                addRotatedZone(f->zoneNode, obj, hw, hh, red);
            }
        }
    }
};
