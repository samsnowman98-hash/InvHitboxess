#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/LevelEditorLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

using namespace geode::prelude;

namespace {
    constexpr float kPi = 3.14159265358979323846f;
    constexpr int kOverlayTag = 0x49484F56; // "IHOV"

    struct ColorVert {
        float x;
        float y;
        GLubyte r;
        GLubyte g;
        GLubyte b;
        GLubyte a;
    };
    static_assert(sizeof(ColorVert) == 12, "ColorVert must be 12 bytes");

    struct TrigLUT {
        static constexpr int kCircleSegs = 24;
        static constexpr int kQuadArcSegs = 8;

        std::array<float, kCircleSegs> circleCos{};
        std::array<float, kCircleSegs> circleSin{};
        std::array<float, (kQuadArcSegs + 1) * 4> arcCos{};
        std::array<float, (kQuadArcSegs + 1) * 4> arcSin{};

        TrigLUT() {
            for (int i = 0; i < kCircleSegs; i++) {
                float a = static_cast<float>(i) / kCircleSegs * 2.f * kPi;
                circleCos[i] = std::cos(a);
                circleSin[i] = std::sin(a);
            }
            int idx = 0;
            for (int q = 0; q < 4; q++) {
                float base = q * (kPi * 0.5f);
                for (int s = 0; s <= kQuadArcSegs; s++) {
                    float a = base + (static_cast<float>(s) / kQuadArcSegs) * (kPi * 0.5f);
                    arcCos[idx] = std::cos(a);
                    arcSin[idx] = std::sin(a);
                    idx++;
                }
            }
        }
    };

    TrigLUT const& getLUT() {
        static TrigLUT const s_lut;
        return s_lut;
    }

    enum ZoneLayer : int {
        LayerInteractive = 0,
        LayerOrb         = 1,
        LayerSolidP1     = 2,
        LayerSolidP2     = 3,
        LayerHazardP1    = 4,
        LayerHazardP2    = 5,
        LayerCount       = 6
    };

    struct ModConfig {
        bool enabled = true;
        bool pauseButton = true;
        bool onlyPractice = false;
        bool showOnDeath = false;
        bool hidePlayer = true;
        int zoneOpacity = 95;
        bool zoneOutline = true;
        float outlineWidth = 0.8f;
        int outlineOpacity = 200;
        float dotSize = 1.8f;
        float pinpointRatio = 0.30f;
        bool showTrail = true;
        float trailLength = 0.65f;
        bool smoothMorph = true;
        float morphSpeed = 14.f;
        bool showSolids = true;
        bool showInteractive = true;
        bool showOrbs = true;
        float extraMargin = 120.f;

        ccColor3B hazardColor      = { 255, 40, 40 };
        ccColor3B solidColor       = { 45, 115, 255 };
        ccColor3B interactiveColor = { 50, 235, 85 };
        ccColor3B orbColor         = { 15, 145, 55 };
        ccColor3B p1DotColor       = { 255, 255, 255 };
        ccColor3B p2DotColor       = { 255, 224, 32 };
        ccColor3B p2HazardColor    = { 216, 56, 255 };
        ccColor3B p2SolidColor     = { 255, 146, 24 };

        void reload() {
            auto* mod = Mod::get();
            enabled         = mod->getSettingValue<bool>("enabled");
            pauseButton     = mod->getSettingValue<bool>("pause-button");
            onlyPractice    = mod->getSettingValue<bool>("only-practice");
            showOnDeath     = mod->getSettingValue<bool>("show-on-death");
            hidePlayer      = mod->getSettingValue<bool>("hide-player");
            zoneOpacity     = std::clamp(static_cast<int>(mod->getSettingValue<int64_t>("zone-opacity")), 0, 255);
            zoneOutline     = mod->getSettingValue<bool>("zone-outline");
            outlineWidth    = static_cast<float>(mod->getSettingValue<double>("outline-width"));
            outlineOpacity  = std::clamp(static_cast<int>(mod->getSettingValue<int64_t>("outline-opacity")), 0, 255);
            dotSize         = static_cast<float>(mod->getSettingValue<double>("dot-size"));
            pinpointRatio   = static_cast<float>(mod->getSettingValue<double>("pinpoint-ratio"));
            showTrail       = mod->getSettingValue<bool>("show-trail");
            trailLength     = static_cast<float>(mod->getSettingValue<double>("trail-length"));
            smoothMorph     = mod->getSettingValue<bool>("smooth-morph");
            morphSpeed      = static_cast<float>(mod->getSettingValue<double>("morph-speed"));
            showSolids      = mod->getSettingValue<bool>("show-solids");
            showInteractive = mod->getSettingValue<bool>("show-interactive");
            showOrbs        = mod->getSettingValue<bool>("show-orbs");
            extraMargin     = static_cast<float>(mod->getSettingValue<double>("extra-margin"));

            hazardColor      = mod->getSettingValue<ccColor3B>("hazard-color");
            solidColor       = mod->getSettingValue<ccColor3B>("solid-color");
            interactiveColor = mod->getSettingValue<ccColor3B>("interactive-color");
            orbColor         = mod->getSettingValue<ccColor3B>("orb-color");
            p1DotColor       = mod->getSettingValue<ccColor3B>("p1-dot-color");
            p2DotColor       = mod->getSettingValue<ccColor3B>("p2-dot-color");
            p2HazardColor    = mod->getSettingValue<ccColor3B>("p2-hazard-color");
            p2SolidColor     = mod->getSettingValue<ccColor3B>("p2-solid-color");
        }
    };

    struct TrailSample {
        CCPoint pos;
        float time = 0.f;
        bool breakBefore = false;
    };

    struct SavedEditorTrail {
        bool pendingRestore = false;
        std::vector<TrailSample> p1;
        std::vector<TrailSample> p2;
    };
    SavedEditorTrail g_savedTrail;

    // -----------------------------------------------------------------
    // Безопасные хелперы для чтения полей GD 2.2091
    // -----------------------------------------------------------------

    template <typename T>
    bool checkPassable(T* obj) {
        if constexpr (requires { obj->m_isPassable; }) {
            if (obj->m_isPassable) return true;
        }
        return false;
    }

    template <typename T>
    bool checkNoTouch(T* obj) {
        if constexpr (requires { obj->m_isNoTouch; }) {
            if (obj->m_isNoTouch) return true;
        }
        return false;
    }

    template <typename T>
    bool checkSlopeHazard(T* obj) {
        if constexpr (requires { obj->m_slopeIsHazard; }) {
            if (obj->m_slopeIsHazard) return true;
        }
        return false;
    }

    template <typename T>
    bool checkIsTrigger(T* obj) {
        if constexpr (requires { obj->m_isTrigger; }) {
            if (obj->m_isTrigger) return true;
        }
        return typeinfo_cast<EffectGameObject*>(obj) != nullptr;
    }

    template <typename T>
    bool checkTouchTriggered(T* obj) {
        if (auto* eff = typeinfo_cast<EffectGameObject*>(obj)) {
            if constexpr (requires { eff->m_isTouchTriggered; }) {
                return eff->m_isTouchTriggered;
            }
        }
        return false;
    }

    template <typename T>
    bool checkEditorPlaying(T* editor) {
        if (!editor) return false;
        if constexpr (requires { editor->m_playbackMode; }) {
            return editor->m_playbackMode != PlaybackMode::Not;
        }
        return true;
    }

    template <typename T>
    bool checkIsOriented(T* obj) {
        if constexpr (requires { obj->m_isOriented; }) {
            return obj->m_isOriented;
        }
        return false;
    }

    template <typename T>
    void markObjectRectDirty(T* obj) {
        if constexpr (requires { obj->m_isObjectRectDirty; }) {
            obj->m_isObjectRectDirty = true;
        }
    }

    template <typename T>
    bool extractOBBCorners(T* obb, CCPoint out[4]) {
        if (!obb) return false;
        if constexpr (requires { obb->m_p1_1; obb->m_p1_2; obb->m_p1_3; obb->m_p1_4; }) {
            out[0] = obb->m_p1_1;
            out[1] = obb->m_p1_2;
            out[2] = obb->m_p1_3;
            out[3] = obb->m_p1_4;
            return true;
        } else if constexpr (requires { obb->m_corners; }) {
            for (int i = 0; i < 4; i++) out[i] = obb->m_corners[i];
            return true;
        }
        return false;
    }

    template <typename T>
    bool tryGetObjectOBBCorners(T* obj, CCPoint out[4]) {
        if constexpr (requires { obj->getOrientedBox(); }) {
            if (auto* obb = obj->getOrientedBox()) {
                return extractOBBCorners(obb, out);
            }
        }
        return false;
    }

    // -----------------------------------------------------------------
    // ГЕОМЕТРИЯ: точный хитбокс с учётом любых поворотов и Rotate Trigger
    // -----------------------------------------------------------------

    float normalizeAngle360(float deg) {
        float a = std::fmod(deg, 360.f);
        if (a < 0.f) a += 360.f;
        return a;
    }

    // true, если объект не скошен и повёрнут строго на угол, кратный 90° (0/90/180/270)
    bool isExactRightAngle(float rotX, float rotY) {
        float nx = normalizeAngle360(rotX);
        float ny = normalizeAngle360(rotY);
        float diff = std::abs(nx - ny);
        if (diff > 180.f) diff = 360.f - diff;
        if (diff > 0.05f) return false;

        float mod90 = std::fmod(nx, 90.f);
        return (mod90 < 0.05f) || (90.f - mod90 < 0.05f);
    }

    bool isValidQuad(CCPoint const q[4]) {
        float minX = std::min({ q[0].x, q[1].x, q[2].x, q[3].x });
        float maxX = std::max({ q[0].x, q[1].x, q[2].x, q[3].x });
        float minY = std::min({ q[0].y, q[1].y, q[2].y, q[3].y });
        float maxY = std::max({ q[0].y, q[1].y, q[2].y, q[3].y });
        return (maxX - minX) > 0.01f || (maxY - minY) > 0.01f;
    }

    // Поворот/перекос точки вокруг pivot по конвенции Cocos2d-x (rot > 0 = по часовой)
    CCPoint rotatePointAroundCW(CCPoint pt, CCPoint pivot, float rotXDeg, float rotYDeg) {
        float radX = rotXDeg * kPi / 180.f;
        float radY = rotYDeg * kPi / 180.f;
        float dx = pt.x - pivot.x;
        float dy = pt.y - pivot.y;
        return ccp(
            pivot.x + dx * std::cos(radY) + dy * std::sin(radX),
            pivot.y - dx * std::sin(radY) + dy * std::cos(radX)
        );
    }

    // Фоллбэк на случай, если OBB2D недоступен для повёрнутого объекта
    CCRect getUnrotatedRectFallback(GameObject* obj) {
        float savedRX = obj->getRotationX();
        float savedRY = obj->getRotationY();
        if (std::abs(savedRX) < 0.001f && std::abs(savedRY) < 0.001f) {
            return obj->getObjectRect();
        }
        obj->setRotation(0.f);
        markObjectRectDirty(obj);
        CCRect r = obj->getObjectRect();
        if (std::abs(savedRX - savedRY) < 0.001f) {
            obj->setRotation(savedRX);
        } else {
            obj->setRotationX(savedRX);
            obj->setRotationY(savedRY);
        }
        markObjectRectDirty(obj);
        return r;
    }

    // Возвращает 4 точных угла хитбокса в локальном порядке [BL, BR, TR, TL],
    // перенесённые в мировые координаты с учётом поворота и Rotate Trigger.
    void getObjectHitboxCorners(GameObject* obj, CCPoint out[4]) {
        float rotX = obj->getRotationX();
        float rotY = obj->getRotationY();

        // 1. Углы, кратные 90° (и не oriented): getObjectRect() в GD уже точен
        if (!checkIsOriented(obj) && isExactRightAngle(rotX, rotY)) {
            CCRect r = obj->getObjectRect();
            CCPoint bl = ccp(r.getMinX(), r.getMinY());
            CCPoint br = ccp(r.getMaxX(), r.getMinY());
            CCPoint tr = ccp(r.getMaxX(), r.getMaxY());
            CCPoint tl = ccp(r.getMinX(), r.getMaxY());

            int steps = static_cast<int>(std::lround(normalizeAngle360(rotX) / 90.f)) & 3;
            switch (steps) {
                case 0: out[0] = bl; out[1] = br; out[2] = tr; out[3] = tl; break;
                case 1: out[0] = tl; out[1] = bl; out[2] = br; out[3] = tr; break;
                case 2: out[0] = tr; out[1] = tl; out[2] = bl; out[3] = br; break;
                case 3: out[0] = br; out[1] = tr; out[2] = tl; out[3] = bl; break;
            }
            return;
        }

        // 2. Произвольный угол / Rotate Trigger / oriented: берём реальный OBB2D из GD
        CCPoint obbCorners[4];
        if (tryGetObjectOBBCorners(obj, obbCorners) && isValidQuad(obbCorners)) {
            for (int i = 0; i < 4; i++) out[i] = obbCorners[i];
            return;
        }

        // 3. Безопасный фоллбэк
        CCRect r = getUnrotatedRectFallback(obj);
        out[0] = ccp(r.getMinX(), r.getMinY());
        out[1] = ccp(r.getMaxX(), r.getMinY());
        out[2] = ccp(r.getMaxX(), r.getMaxY());
        out[3] = ccp(r.getMinX(), r.getMaxY());

        if (std::abs(rotX) >= 0.05f || std::abs(rotY) >= 0.05f) {
            CCPoint pivot = obj->getPosition();
            for (int i = 0; i < 4; i++) {
                out[i] = rotatePointAroundCW(out[i], pivot, rotX, rotY);
            }
        }
    }

    // Точные 3 вершины уклона (Slope) с учётом flipX/flipY и любых поворотов
    void getSlopeTriangle(GameObject* obj, CCPoint out[3]) {
        CCPoint corners[4]; // локальные [BL, BR, TR, TL] в мировых координатах
        getObjectHitboxCorners(obj, corners);

        bool fx = obj->isFlipX() ^ (obj->getScaleX() < 0.f);
        bool fy = obj->isFlipY() ^ (obj->getScaleY() < 0.f);

        CCPoint const& bl = corners[0];
        CCPoint const& br = corners[1];
        CCPoint const& tr = corners[2];
        CCPoint const& tl = corners[3];

        // Базовый уклон: /| (низ плоский, стенка справа)
        if (!fx && !fy)      { out[0] = bl; out[1] = br; out[2] = tr; }
        else if (fx && !fy)  { out[0] = bl; out[1] = br; out[2] = tl; }
        else if (!fx && fy)  { out[0] = tl; out[1] = tr; out[2] = br; }
        else                 { out[0] = tl; out[1] = tr; out[2] = bl; }
    }

    // -----------------------------------------------------------------
    // Классификация объектов GD
    // -----------------------------------------------------------------

    enum class ObjKind {
        None,
        Hazard,
        Solid,
        SlopeHazard,
        SlopeSolid,
        Orb,
        Interactive,
        EditorTriggerBox
    };

    bool isSpeedPortalID(int id) {
        return id == 200 || id == 201 || id == 202 || id == 203 || id == 1334;
    }

    bool isSpecialModifierBlockID(int id) {
        return id == 1755 || id == 1813 || id == 1829 || id == 1859 || id == 2866;
    }

    ObjKind classifyObject(GameObject* obj, bool isEditor, bool isWave, ModConfig const& cfg) {
        int id = obj->m_objectID;
        int type = static_cast<int>(obj->m_objectType);

        if (isSpeedPortalID(id)) {
            return cfg.showInteractive ? ObjKind::Interactive : ObjKind::None;
        }

        if (type == 7) return ObjKind::None;
        if (checkNoTouch(obj)) return ObjKind::None;

        switch (type) {
            case 2:
            case 47:
                return ObjKind::Hazard;

            case 25:
                if (checkSlopeHazard(obj)) return ObjKind::SlopeHazard;
                if (!cfg.showSolids || checkPassable(obj)) return ObjKind::None;
                return ObjKind::SlopeSolid;

            case 0:
                if (!cfg.showSolids || checkPassable(obj)) return ObjKind::None;
                return ObjKind::Solid;

            case 20:
                if (!isWave || !cfg.showSolids || checkPassable(obj)) return ObjKind::None;
                return ObjKind::Solid;

            case 11: case 12: case 29: case 32: case 35:
            case 36: case 37: case 38: case 43: case 46:
                return cfg.showOrbs ? ObjKind::Orb : ObjKind::None;

            case 3:  case 4:  case 5:  case 6:  case 8:  case 9:
            case 10: case 13: case 14: case 15: case 16: case 17:
            case 18: case 22: case 23: case 24: case 26: case 27:
            case 28: case 30: case 31: case 33: case 34: case 41:
            case 42: case 44:
                return cfg.showInteractive ? ObjKind::Interactive : ObjKind::None;

            case 19: case 39: case 40: case 45:
                if (!isEditor || !cfg.showInteractive) return ObjKind::None;
                if (isSpecialModifierBlockID(id) || checkTouchTriggered(obj)) {
                    return ObjKind::Interactive;
                }
                return ObjKind::EditorTriggerBox;

            default:
                if (isEditor && cfg.showInteractive && checkIsTrigger(obj)) {
                    return checkTouchTriggered(obj) ? ObjKind::Interactive : ObjKind::EditorTriggerBox;
                }
                return ObjKind::None;
        }
    }

    // -----------------------------------------------------------------
    // Построение геометрии суммы Минковского
    // -----------------------------------------------------------------

    inline void pushTriangle(
        std::vector<ColorVert>& buf,
        CCPoint const& a, CCPoint const& b, CCPoint const& c,
        ccColor4B col
    ) {
        buf.push_back({ a.x, a.y, col.r, col.g, col.b, col.a });
        buf.push_back({ b.x, b.y, col.r, col.g, col.b, col.a });
        buf.push_back({ c.x, c.y, col.r, col.g, col.b, col.a });
    }

    inline void pushQuad(
        std::vector<ColorVert>& buf,
        float minX, float minY, float maxX, float maxY,
        ccColor4B col
    ) {
        if (maxX <= minX || maxY <= minY) return;
        buf.push_back({ minX, minY, col.r, col.g, col.b, col.a });
        buf.push_back({ maxX, minY, col.r, col.g, col.b, col.a });
        buf.push_back({ maxX, maxY, col.r, col.g, col.b, col.a });

        buf.push_back({ minX, minY, col.r, col.g, col.b, col.a });
        buf.push_back({ maxX, maxY, col.r, col.g, col.b, col.a });
        buf.push_back({ minX, maxY, col.r, col.g, col.b, col.a });
    }

    inline void pushConvexFan(
        std::vector<ColorVert>& buf,
        CCPoint const* poly, int count,
        ccColor4B col
    ) {
        for (int i = 1; i + 1 < count; i++) {
            pushTriangle(buf, poly[0], poly[i], poly[i + 1], col);
        }
    }

    void emitRoundedRectMinkowski(
        std::vector<ColorVert>& buf,
        float cx, float cy, float R, float hw, float hh,
        ccColor4B col
    ) {
        if (R <= 0.f && (hw <= 0.f || hh <= 0.f)) return;
        auto const& lut = getLUT();
        constexpr int kPerQuad = TrigLUT::kQuadArcSegs + 1;
        CCPoint poly[kPerQuad * 4];

        float cornerX[4] = { cx + hw, cx - hw, cx - hw, cx + hw };
        float cornerY[4] = { cy + hh, cy + hh, cy - hh, cy - hh };

        int idx = 0;
        for (int q = 0; q < 4; q++) {
            for (int s = 0; s <= TrigLUT::kQuadArcSegs; s++) {
                int lutIdx = q * kPerQuad + s;
                poly[idx++] = ccp(
                    cornerX[q] + lut.arcCos[lutIdx] * R,
                    cornerY[q] + lut.arcSin[lutIdx] * R
                );
            }
        }
        pushConvexFan(buf, poly, idx, col);
    }

    void emitPolygonMinkowski(
        std::vector<ColorVert>& buf,
        CCPoint const* baseVerts, int baseCount,
        float hw, float hh,
        ccColor4B col
    ) {
        CCPoint pts[16];
        int n = 0;
        if (hw <= 0.001f && hh <= 0.001f) {
            for (int i = 0; i < baseCount && n < 16; i++) {
                pts[n++] = baseVerts[i];
            }
        } else {
            for (int i = 0; i < baseCount && n + 4 <= 16; i++) {
                float px = baseVerts[i].x;
                float py = baseVerts[i].y;
                pts[n++] = ccp(px - hw, py - hh);
                pts[n++] = ccp(px + hw, py - hh);
                pts[n++] = ccp(px + hw, py + hh);
                pts[n++] = ccp(px - hw, py + hh);
            }
        }

        std::sort(pts, pts + n, [](CCPoint const& a, CCPoint const& b) {
            return a.x < b.x || (a.x == b.x && a.y < b.y);
        });

        auto cross = [](CCPoint const& o, CCPoint const& a, CCPoint const& b) {
            return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
        };

        CCPoint hull[32];
        int k = 0;
        for (int i = 0; i < n; i++) {
            while (k >= 2 && cross(hull[k - 2], hull[k - 1], pts[i]) <= 0.f) k--;
            hull[k++] = pts[i];
        }
        for (int i = n - 1, t = k + 1; i > 0; i--) {
            while (k >= t && cross(hull[k - 2], hull[k - 1], pts[i - 1]) <= 0.f) k--;
            hull[k++] = pts[i - 1];
        }
        k--;
        if (k >= 3) {
            pushConvexFan(buf, hull, k, col);
        }
    }

    void emitFilledCircle(
        std::vector<ColorVert>& buf,
        CCPoint center, float radius,
        ccColor4B col
    ) {
        auto const& lut = getLUT();
        constexpr int N = TrigLUT::kCircleSegs;
        for (int i = 0; i < N; i++) {
            int j = (i + 1) % N;
            CCPoint p1 = ccp(center.x + lut.circleCos[i] * radius, center.y + lut.circleSin[i] * radius);
            CCPoint p2 = ccp(center.x + lut.circleCos[j] * radius, center.y + lut.circleSin[j] * radius);
            pushTriangle(buf, center, p1, p2, col);
        }
    }

    // -----------------------------------------------------------------
    // Состояние анимации хитбокса и следа для каждого игрока
    // -----------------------------------------------------------------

    struct PlayerMorphState {
        bool initialized = false;
        float hazardHW = 15.f, hazardHH = 15.f;
        float solidHW  = 4.5f, solidHH  = 4.5f;
        float interHW  = 15.f, interHH  = 15.f;

        float trailClock = 0.f;
        std::vector<TrailSample> trail;
        size_t trailHead = 0;

        void reset() {
            initialized = false;
            trailClock = 0.f;
            trail.clear();
            trailHead = 0;
        }

        void step(
            PlayerObject* p,
            float dt,
            bool smooth,
            float speed,
            bool recordTrail,
            bool unlimitedTrail,
            float maxHistory
        ) {
            if (!p) return;

            float vSize = (p->m_vehicleSize > 0.05f) ? p->m_vehicleSize : 1.f;
            auto pr = p->getObjectRect();

            float rawW = (pr.size.width > 0.1f) ? pr.size.width : (30.f * vSize);
            float rawH = (pr.size.height > 0.1f) ? pr.size.height : (30.f * vSize);

            bool alreadyWaveShrunk = p->m_isDart && (rawW < 20.f * vSize);
            float fullHW = alreadyWaveShrunk ? (15.f * vSize) : (rawW * 0.5f);
            float fullHH = alreadyWaveShrunk ? (15.f * vSize) : (rawH * 0.5f);

            // Хазарды: полный бокс у всех форм, у волны — внутренний маленький (0.3x)
            float targetHazHW   = p->m_isDart ? (fullHW * 0.3f) : fullHW;
            float targetHazHH   = p->m_isDart ? (fullHH * 0.3f) : fullHH;
            // Твёрдые блоки: смертельная зона определяется внутренним (синим) хитбоксом игрока (0.3x)
            float targetSolidHW = fullHW * 0.3f;
            float targetSolidHH = fullHH * 0.3f;
            // Интерактив (орбы, порталы, пады): полный бокс
            float targetInterHW = fullHW;
            float targetInterHH = fullHH;

            if (!initialized || !smooth || dt <= 0.f) {
                hazardHW = targetHazHW; hazardHH = targetHazHH;
                solidHW  = targetSolidHW; solidHH = targetSolidHH;
                interHW  = targetInterHW; interHH = targetInterHH;
                initialized = true;
            } else {
                float k = 1.f - std::exp(-speed * dt);
                hazardHW += (targetHazHW - hazardHW) * k;
                hazardHH += (targetHazHH - hazardHH) * k;
                solidHW  += (targetSolidHW - solidHW) * k;
                solidHH  += (targetSolidHH - solidHH) * k;
                interHW  += (targetInterHW - interHW) * k;
                interHH  += (targetInterHH - interHH) * k;
            }

            if (recordTrail && pr.size.width > 0.f) {
                trailClock += dt;
                CCPoint center = ccp(pr.getMidX(), pr.getMidY());
                bool needBreak = false;

                if (trailHead < trail.size()) {
                    float dx = center.x - trail.back().pos.x;
                    float dy = center.y - trail.back().pos.y;
                    if (dx * dx + dy * dy > 160.f * 160.f) {
                        needBreak = true;
                    }
                }

                if (needBreak || trailHead >= trail.size() || ccpDistanceSQ(center, trail.back().pos) > 0.20f) {
                    if (!unlimitedTrail || trail.size() < 200000) {
                        trail.push_back({ center, trailClock, needBreak });
                    }
                }

                if (!unlimitedTrail) {
                    while (trailHead < trail.size() && (trailClock - trail[trailHead].time) > maxHistory) {
                        trailHead++;
                    }
                    if (trailHead > 512 && trailHead * 2 > trail.size()) {
                        trail.erase(trail.begin(), trail.begin() + static_cast<std::ptrdiff_t>(trailHead));
                        trailHead = 0;
                    }
                }
            }
        }
    };

    // -----------------------------------------------------------------
    // IHOverlayNode
    // -----------------------------------------------------------------

    class IHOverlayNode : public CCNode {
    public:
        GJBaseGameLayer* m_gameLayer = nullptr;
        ModConfig m_cfg;
        PlayerMorphState m_p1State;
        PlayerMorphState m_p2State;
        bool m_playersHiddenByMod = false;
        bool m_wasEditorPlaying = false;

        std::array<std::vector<ColorVert>, LayerCount> m_fillVerts;
        std::array<std::vector<ColorVert>, LayerCount> m_outlineVerts;
        std::vector<ColorVert> m_fgVerts;

        static IHOverlayNode* create(GJBaseGameLayer* layer) {
            auto* ret = new IHOverlayNode();
            if (ret && ret->initWithLayer(layer)) {
                ret->autorelease();
                return ret;
            }
            CC_SAFE_DELETE(ret);
            return nullptr;
        }

        bool initWithLayer(GJBaseGameLayer* layer) {
            if (!CCNode::init()) return false;
            m_gameLayer = layer;
            m_cfg.reload();
            for (int i = 0; i < LayerCount; i++) {
                m_fillVerts[i].reserve(4096);
                m_outlineVerts[i].reserve(4096);
            }
            m_fgVerts.reserve(2048);

            // Восстанавливаем трейл при переходе PlayLayer -> Edit Level
            if (typeinfo_cast<LevelEditorLayer*>(layer) && g_savedTrail.pendingRestore) {
                m_p1State.trail = std::move(g_savedTrail.p1);
                m_p1State.trailHead = 0;
                m_p2State.trail = std::move(g_savedTrail.p2);
                m_p2State.trailHead = 0;
                g_savedTrail.pendingRestore = false;
            }

            this->scheduleUpdate();
            return true;
        }

        void onResetLevel() {
            m_p1State.reset();
            m_p2State.reset();
        }

        void setPlayerVisibility(PlayerObject* p, bool hide) {
            if (!p) return;
            GLubyte alpha = hide ? 0 : 255;
            p->setOpacity(alpha);
            if (p->m_iconSprite) p->m_iconSprite->setOpacity(alpha);
            if (p->m_iconSpriteSecondary) p->m_iconSpriteSecondary->setOpacity(alpha);
            if (p->m_iconSpriteWhitener) p->m_iconSpriteWhitener->setOpacity(alpha);
            if (p->m_iconGlow) p->m_iconGlow->setOpacity(alpha);
            if (p->m_vehicleSprite) p->m_vehicleSprite->setOpacity(alpha);
            if (p->m_vehicleSpriteSecondary) p->m_vehicleSpriteSecondary->setOpacity(alpha);
            if (p->m_vehicleGlow) p->m_vehicleGlow->setOpacity(alpha);
            if (p->m_robotSprite) p->m_robotSprite->setOpacity(alpha);
            if (p->m_spiderSprite) p->m_spiderSprite->setOpacity(alpha);
        }

        void syncPlayerOpacity(bool shouldHide) {
            if (!m_gameLayer) return;
            if (shouldHide) {
                setPlayerVisibility(m_gameLayer->m_player1, true);
                if (m_gameLayer->m_player2) setPlayerVisibility(m_gameLayer->m_player2, true);
                m_playersHiddenByMod = true;
            } else if (m_playersHiddenByMod) {
                setPlayerVisibility(m_gameLayer->m_player1, false);
                if (m_gameLayer->m_player2) setPlayerVisibility(m_gameLayer->m_player2, false);
                m_playersHiddenByMod = false;
            }
        }

        bool shouldRenderZones(bool isEditor, bool isEditMode) const {
            if (!m_cfg.enabled || !m_gameLayer) return false;

            if (m_cfg.onlyPractice && !isEditor) {
                if (auto* pl = typeinfo_cast<PlayLayer*>(m_gameLayer)) {
                    if (!pl->m_isPracticeMode && !pl->m_isTestMode) {
                        return false;
                    }
                }
            }

            if (m_cfg.showOnDeath && !isEditMode) {
                bool p1Dead = m_gameLayer->m_player1 && m_gameLayer->m_player1->m_isDead;
                bool p2Dead = m_gameLayer->m_gameState.m_isDualMode &&
                              m_gameLayer->m_player2 && m_gameLayer->m_player2->m_isDead;
                if (!p1Dead && !p2Dead) {
                    return false;
                }
            }
            return true;
        }

        void update(float dt) override {
            if (!m_gameLayer) return;

            float safeDt = std::clamp(dt, 0.f, 0.05f);

            auto* editor = typeinfo_cast<LevelEditorLayer*>(m_gameLayer);
            bool isEditor = (editor != nullptr);
            bool isEditMode = isEditor && !checkEditorPlaying(editor);

            if (isEditor) {
                bool isPlaying = !isEditMode;
                if (isPlaying && !m_wasEditorPlaying) {
                    m_p1State.reset();
                    m_p2State.reset();
                }
                m_wasEditorPlaying = isPlaying;
            }

            bool active = shouldRenderZones(isEditor, isEditMode);
            syncPlayerOpacity(active && m_cfg.hidePlayer && !isEditMode);

            bool recordTrail = m_cfg.enabled && m_cfg.showTrail && !isEditMode;
            if (m_gameLayer->m_player1) {
                bool dead = m_gameLayer->m_player1->m_isDead;
                m_p1State.step(
                    m_gameLayer->m_player1,
                    dead ? 0.f : safeDt,
                    m_cfg.smoothMorph && !isEditMode,
                    m_cfg.morphSpeed,
                    recordTrail && !dead,
                    isEditor,
                    m_cfg.trailLength
                );
            }
            if (m_gameLayer->m_gameState.m_isDualMode && m_gameLayer->m_player2) {
                bool dead = m_gameLayer->m_player2->m_isDead;
                m_p2State.step(
                    m_gameLayer->m_player2,
                    dead ? 0.f : safeDt,
                    m_cfg.smoothMorph && !isEditMode,
                    m_cfg.morphSpeed,
                    recordTrail && !dead,
                    isEditor,
                    m_cfg.trailLength
                );
            } else if (!isEditMode) {
                m_p2State.trail.clear();
                m_p2State.trailHead = 0;
            }
        }

        void appendObjectZone(
            GameObject* obj,
            ObjKind kind,
            ZoneLayer layer,
            float hw, float hh,
            ccColor4B fillCol,
            ccColor4B outCol
        ) {
            auto& fillBuf = m_fillVerts[layer];
            auto& outBuf  = m_outlineVerts[layer];
            bool doOut = m_cfg.zoneOutline && m_cfg.outlineOpacity > 0 && m_cfg.outlineWidth > 0.01f;
            float ow = doOut ? m_cfg.outlineWidth : 0.f;

            // Заливка сдвинута внутрь: внешний край обводки = точная граница смерти
            float fillHW = std::max(0.f, hw - ow);
            float fillHH = std::max(0.f, hh - ow);

            // 1. Треугольные уклоны (Slope) — точные 3 вершины с учётом flip и любого поворота
            if (kind == ObjKind::SlopeHazard || kind == ObjKind::SlopeSolid) {
                CCPoint tri[3];
                getSlopeTriangle(obj, tri);
                if (doOut) {
                    emitPolygonMinkowski(fillBuf, tri, 3, fillHW, fillHH, fillCol);
                    emitPolygonMinkowski(outBuf, tri, 3, hw, hh, outCol);
                } else {
                    emitPolygonMinkowski(fillBuf, tri, 3, hw, hh, fillCol);
                }
                return;
            }

            // 2. Круглые объекты (пилы) — поворот не влияет на круг
            float R = obj->getObjectRadius();
            if (R > 0.f) {
                CCRect rect = obj->getObjectRect();
                float cx = rect.getMidX();
                float cy = rect.getMidY();
                if (doOut) {
                    float fillR = std::max(0.f, R - ow);
                    emitRoundedRectMinkowski(fillBuf, cx, cy, fillR, hw, hh, fillCol);
                    emitRoundedRectMinkowski(outBuf, cx, cy, R, hw, hh, outCol);
                } else {
                    emitRoundedRectMinkowski(fillBuf, cx, cy, R, hw, hh, fillCol);
                }
                return;
            }

            // 3. Осевой хитбокс (0°/90°/180°/270° без перекоса и !m_isOriented):
            // getObjectRect() в GD уже содержит точный повёрнутый хитбокс
            float rotX = obj->getRotationX();
            float rotY = obj->getRotationY();
            if (!checkIsOriented(obj) && isExactRightAngle(rotX, rotY)) {
                CCRect rect = obj->getObjectRect();
                if (doOut) {
                    pushQuad(
                        fillBuf,
                        rect.getMinX() - fillHW, rect.getMinY() - fillHH,
                        rect.getMaxX() + fillHW, rect.getMaxY() + fillHH,
                        fillCol
                    );
                    pushQuad(
                        outBuf,
                        rect.getMinX() - hw, rect.getMinY() - hh,
                        rect.getMaxX() + hw, rect.getMaxY() + hh,
                        outCol
                    );
                } else {
                    pushQuad(
                        fillBuf,
                        rect.getMinX() - hw, rect.getMinY() - hh,
                        rect.getMaxX() + hw, rect.getMaxY() + hh,
                        fillCol
                    );
                }
                return;
            }

            // 4. Повёрнутый на произвольный угол / Rotate Trigger / oriented объект:
            // берём реальный OBB2D хитбокса и строим сумму Минковского
            CCPoint corners[4];
            getObjectHitboxCorners(obj, corners);

            if (doOut) {
                emitPolygonMinkowski(fillBuf, corners, 4, fillHW, fillHH, fillCol);
                emitPolygonMinkowski(outBuf, corners, 4, hw, hh, outCol);
            } else {
                emitPolygonMinkowski(fillBuf, corners, 4, hw, hh, fillCol);
            }
        }

        void emitTrailRibbon(
            PlayerMorphState const& st,
            ccColor3B color,
            float thickness,
            bool unlimited,
            CCRect const& view
        ) {
            if (st.trail.size() <= st.trailHead + 1) return;
            if (!unlimited && m_cfg.trailLength <= 0.01f) return;

            float vMinX = view.getMinX();
            float vMaxX = view.getMaxX();
            float vMinY = view.getMinY();
            float vMaxY = view.getMaxY();

            for (size_t i = st.trailHead; i + 1 < st.trail.size(); i++) {
                auto const& s1 = st.trail[i];
                auto const& s2 = st.trail[i + 1];
                if (s2.breakBefore) continue;

                CCPoint p1 = s1.pos;
                CCPoint p2 = s2.pos;

                if (std::max(p1.x, p2.x) < vMinX || std::min(p1.x, p2.x) > vMaxX ||
                    std::max(p1.y, p2.y) < vMinY || std::min(p1.y, p2.y) > vMaxY) {
                    continue;
                }

                float t1 = 1.f;
                float t2 = 1.f;
                if (!unlimited) {
                    float age1 = st.trailClock - s1.time;
                    float age2 = st.trailClock - s2.time;
                    t1 = std::clamp(1.f - age1 / m_cfg.trailLength, 0.f, 1.f);
                    t2 = std::clamp(1.f - age2 / m_cfg.trailLength, 0.f, 1.f);
                    if (t1 <= 0.f && t2 <= 0.f) continue;
                }

                float dx = p2.x - p1.x;
                float dy = p2.y - p1.y;
                float len = std::sqrt(dx * dx + dy * dy);
                if (len < 0.001f) continue;

                float nx = -dy / len;
                float ny =  dx / len;
                float w1 = unlimited ? thickness : (thickness * (0.35f + 0.65f * t1));
                float w2 = unlimited ? thickness : (thickness * (0.35f + 0.65f * t2));

                ccColor4B c1 = { color.r, color.g, color.b, static_cast<GLubyte>(195.f * t1) };
                ccColor4B c2 = { color.r, color.g, color.b, static_cast<GLubyte>(195.f * t2) };

                ColorVert v1a = { p1.x + nx * w1, p1.y + ny * w1, c1.r, c1.g, c1.b, c1.a };
                ColorVert v1b = { p1.x - nx * w1, p1.y - ny * w1, c1.r, c1.g, c1.b, c1.a };
                ColorVert v2a = { p2.x + nx * w2, p2.y + ny * w2, c2.r, c2.g, c2.b, c2.a };
                ColorVert v2b = { p2.x - nx * w2, p2.y - ny * w2, c2.r, c2.g, c2.b, c2.a };

                m_fgVerts.push_back(v1a); m_fgVerts.push_back(v1b); m_fgVerts.push_back(v2a);
                m_fgVerts.push_back(v1b); m_fgVerts.push_back(v2b); m_fgVerts.push_back(v2a);
            }
        }

        void emitPlayerPinpointDot(PlayerObject* p, ccColor3B outerColor, float cameraScale) {
            if (!p) return;
            auto pr = p->getObjectRect();
            if (pr.size.width <= 0.f || pr.size.height <= 0.f) return;

            CCPoint center = ccp(pr.getMidX(), pr.getMidY());

            float scaleBoost = (cameraScale < 0.6f && cameraScale > 0.02f) ? (0.6f / cameraScale) : 1.f;
            float outerR = m_cfg.dotSize * scaleBoost;
            float haloR  = outerR + (0.35f * scaleBoost);
            float innerR = std::max(0.25f * scaleBoost, outerR * m_cfg.pinpointRatio);

            int luma = (outerColor.r * 299 + outerColor.g * 587 + outerColor.b * 114) / 1000;
            ccColor4B innerCol = (luma > 110)
                ? ccColor4B{ 15, 15, 20, 255 }
                : ccColor4B{ 255, 255, 255, 255 };

            emitFilledCircle(m_fgVerts, center, haloR, ccColor4B{ 0, 0, 0, 175 });
            emitFilledCircle(m_fgVerts, center, outerR, ccColor4B{ outerColor.r, outerColor.g, outerColor.b, 255 });
            emitFilledCircle(m_fgVerts, center, innerR, innerCol);
        }

        void buildFrameGeometry() {
            for (int i = 0; i < LayerCount; i++) {
                m_fillVerts[i].clear();
                m_outlineVerts[i].clear();
            }
            m_fgVerts.clear();

            if (!m_gameLayer || !m_gameLayer->m_objectLayer) return;

            if (CCDirector::sharedDirector()->getTotalFrames() % 15 == 0) {
                m_cfg.reload();
            }

            auto* editor = typeinfo_cast<LevelEditorLayer*>(m_gameLayer);
            bool isEditor = (editor != nullptr);
            bool isEditMode = isEditor && !checkEditorPlaying(editor);

            bool drawZones = shouldRenderZones(isEditor, isEditMode);
            syncPlayerOpacity(drawZones && m_cfg.hidePlayer && !isEditMode);
            if (!drawZones) return;

            auto* objLayer = m_gameLayer->m_objectLayer;
            auto winSize = CCDirector::sharedDirector()->getWinSize();

            CCPoint scr[4] = {
                objLayer->convertToNodeSpace(ccp(0.f, 0.f)),
                objLayer->convertToNodeSpace(ccp(winSize.width, 0.f)),
                objLayer->convertToNodeSpace(ccp(winSize.width, winSize.height)),
                objLayer->convertToNodeSpace(ccp(0.f, winSize.height))
            };
            float minX = std::min({ scr[0].x, scr[1].x, scr[2].x, scr[3].x }) - m_cfg.extraMargin;
            float maxX = std::max({ scr[0].x, scr[1].x, scr[2].x, scr[3].x }) + m_cfg.extraMargin;
            float minY = std::min({ scr[0].y, scr[1].y, scr[2].y, scr[3].y }) - m_cfg.extraMargin;
            float maxY = std::max({ scr[0].y, scr[1].y, scr[2].y, scr[3].y }) + m_cfg.extraMargin;
            CCRect view(minX, minY, maxX - minX, maxY - minY);

            float camScale = std::abs(objLayer->getScaleX());
            if (camScale < 0.001f) camScale = 1.f;

            if (isEditMode && !m_p1State.initialized) {
                m_p1State.hazardHW = 15.f; m_p1State.hazardHH = 15.f;
                m_p1State.solidHW  = 4.5f; m_p1State.solidHH  = 4.5f;
                m_p1State.interHW  = 15.f; m_p1State.interHH  = 15.f;
                m_p1State.initialized = true;
            }

            bool hasDual = m_gameLayer->m_gameState.m_isDualMode && m_gameLayer->m_player2 && !isEditMode;
            bool p1Wave = m_gameLayer->m_player1 && m_gameLayer->m_player1->m_isDart;
            bool p2Wave = hasDual && m_gameLayer->m_player2->m_isDart;

            bool asymHazard = hasDual && (
                std::abs(m_p1State.hazardHW - m_p2State.hazardHW) > 0.25f ||
                std::abs(m_p1State.hazardHH - m_p2State.hazardHH) > 0.25f
            );
            bool asymSolid = hasDual && (
                std::abs(m_p1State.solidHW - m_p2State.solidHW) > 0.25f ||
                std::abs(m_p1State.solidHH - m_p2State.solidHH) > 0.25f ||
                (p1Wave != p2Wave)
            );

            GLubyte fillA = static_cast<GLubyte>(m_cfg.zoneOpacity);
            GLubyte outA  = static_cast<GLubyte>(m_cfg.outlineOpacity);

            auto makeCol = [](ccColor3B c, GLubyte a) -> ccColor4B {
                return { c.r, c.g, c.b, a };
            };
            auto brighten = [](ccColor3B c, GLubyte a) -> ccColor4B {
                return {
                    static_cast<GLubyte>(std::min(255, c.r + 55)),
                    static_cast<GLubyte>(std::min(255, c.g + 55)),
                    static_cast<GLubyte>(std::min(255, c.b + 55)),
                    a
                };
            };

            ccColor4B hazFill1 = makeCol(m_cfg.hazardColor, fillA);
            ccColor4B hazOut1  = brighten(m_cfg.hazardColor, outA);
            ccColor4B solFill1 = makeCol(m_cfg.solidColor, fillA);
            ccColor4B solOut1  = brighten(m_cfg.solidColor, outA);
            ccColor4B intFill  = makeCol(m_cfg.interactiveColor, fillA);
            ccColor4B intOut   = brighten(m_cfg.interactiveColor, outA);
            ccColor4B orbFill  = makeCol(m_cfg.orbColor, fillA);
            ccColor4B orbOut   = brighten(m_cfg.orbColor, outA);

            ccColor4B hazFill2 = makeCol(m_cfg.p2HazardColor, fillA);
            ccColor4B hazOut2  = brighten(m_cfg.p2HazardColor, outA);
            ccColor4B solFill2 = makeCol(m_cfg.p2SolidColor, fillA);
            ccColor4B solOut2  = brighten(m_cfg.p2SolidColor, outA);

            constexpr float kBroadPad = 260.f;
            float broadMinX = minX - kBroadPad;
            float broadMaxX = maxX + kBroadPad;
            float broadMinY = minY - kBroadPad;
            float broadMaxY = maxY + kBroadPad;

            float maxInflate = std::max({
                m_p1State.hazardHW, m_p1State.solidHW, m_p1State.interHW,
                m_p2State.solidHW, 20.f
            });

            if (m_gameLayer->m_objects && (fillA > 0 || (m_cfg.zoneOutline && outA > 0))) {
                for (auto* obj : CCArrayExt<GameObject*>(m_gameLayer->m_objects)) {
                    if (!obj) continue;
                    if (static_cast<int>(obj->m_objectType) == 7) continue;

                    float px = obj->getPositionX();
                    float py = obj->getPositionY();
                    if (px < broadMinX || px > broadMaxX || py < broadMinY || py > broadMaxY) {
                        continue;
                    }

                    if (obj == m_gameLayer->m_player1 || obj == m_gameLayer->m_player2) continue;
                    if (!isEditMode && obj->m_isGroupDisabled) continue;

                    ObjKind kind = classifyObject(obj, isEditor, p1Wave || p2Wave, m_cfg);
                    if (kind == ObjKind::None) continue;

                    auto r = obj->getObjectRect();
                    CCRect expanded(
                        r.origin.x - maxInflate, r.origin.y - maxInflate,
                        r.size.width + maxInflate * 2.f, r.size.height + maxInflate * 2.f
                    );
                    if (!view.intersectsRect(expanded)) continue;

                    switch (kind) {
                        case ObjKind::Hazard:
                        case ObjKind::SlopeHazard:
                            appendObjectZone(
                                obj, kind, LayerHazardP1,
                                m_p1State.hazardHW, m_p1State.hazardHH,
                                hazFill1, hazOut1
                            );
                            if (asymHazard) {
                                appendObjectZone(
                                    obj, kind, LayerHazardP2,
                                    m_p2State.hazardHW, m_p2State.hazardHH,
                                    hazFill2, hazOut2
                                );
                            }
                            break;

                        case ObjKind::Solid:
                        case ObjKind::SlopeSolid: {
                            bool isBreakable = (static_cast<int>(obj->m_objectType) == 20);
                            if (!isBreakable || p1Wave) {
                                appendObjectZone(
                                    obj, kind, LayerSolidP1,
                                    m_p1State.solidHW, m_p1State.solidHH,
                                    solFill1, solOut1
                                );
                            }
                            if (asymSolid && (!isBreakable || p2Wave)) {
                                appendObjectZone(
                                    obj, kind, LayerSolidP2,
                                    m_p2State.solidHW, m_p2State.solidHH,
                                    solFill2, solOut2
                                );
                            }
                            break;
                        }

                        case ObjKind::Orb:
                            appendObjectZone(
                                obj, kind, LayerOrb,
                                m_p1State.interHW, m_p1State.interHH,
                                orbFill, orbOut
                            );
                            break;

                        case ObjKind::Interactive:
                            appendObjectZone(
                                obj, kind, LayerInteractive,
                                m_p1State.interHW, m_p1State.interHH,
                                intFill, intOut
                            );
                            break;

                        case ObjKind::EditorTriggerBox:
                            appendObjectZone(
                                obj, kind, LayerInteractive,
                                0.f, 0.f,
                                intFill, intOut
                            );
                            break;

                        default:
                            break;
                    }
                }
            }

            if (m_cfg.showTrail) {
                float trailWidth = std::max(0.35f, m_cfg.dotSize * 0.35f);
                emitTrailRibbon(m_p1State, m_cfg.p1DotColor, trailWidth, isEditor, view);
                if (hasDual || (isEditMode && m_p2State.trail.size() > m_p2State.trailHead + 1)) {
                    emitTrailRibbon(m_p2State, m_cfg.p2DotColor, trailWidth, isEditor, view);
                }
            }

            if (!isEditMode) {
                emitPlayerPinpointDot(m_gameLayer->m_player1, m_cfg.p1DotColor, camScale);
                if (hasDual) {
                    emitPlayerPinpointDot(m_gameLayer->m_player2, m_cfg.p2DotColor, camScale);
                }
            }
        }

        void drawBuffer(std::vector<ColorVert> const& verts) {
            if (verts.empty()) return;
            glVertexAttribPointer(
                kCCVertexAttrib_Position, 2, GL_FLOAT, GL_FALSE,
                sizeof(ColorVert), &verts[0].x
            );
            glVertexAttribPointer(
                kCCVertexAttrib_Color, 4, GL_UNSIGNED_BYTE, GL_TRUE,
                sizeof(ColorVert), &verts[0].r
            );
            glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(verts.size()));
        }

        void draw() override {
            buildFrameGeometry();

            bool anyZone = false;
            for (int i = 0; i < LayerCount; i++) {
                if (!m_fillVerts[i].empty() || !m_outlineVerts[i].empty()) {
                    anyZone = true;
                    break;
                }
            }
            if (!anyZone && m_fgVerts.empty()) return;

            auto* shader = CCShaderCache::sharedShaderCache()->programForKey(kCCShader_PositionColor);
            if (!shader) return;

            shader->use();
            shader->setUniformsForBuiltins();

            glBindBuffer(GL_ARRAY_BUFFER, 0);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
            ccGLEnableVertexAttribs(kCCVertexAttribFlag_Position | kCCVertexAttribFlag_Color);
            ccGLBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

            if (anyZone) {
                static GLint s_stencilBits = -1;
                if (s_stencilBits < 0) {
                    glGetIntegerv(GL_STENCIL_BITS, &s_stencilBits);
                }
                GLboolean wasStencil = glIsEnabled(GL_STENCIL_TEST);

                if (s_stencilBits > 0) {
                    glEnable(GL_STENCIL_TEST);
                    glStencilMask(0xFF);
                    glClearStencil(0);
                    glClear(GL_STENCIL_BUFFER_BIT);

                    for (int i = 0; i < LayerCount; i++) {
                        if (m_fillVerts[i].empty() && m_outlineVerts[i].empty()) continue;
                        GLint refVal = i + 1;

                        glStencilFunc(GL_NOTEQUAL, refVal, 0xFF);
                        glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
                        drawBuffer(m_fillVerts[i]);
                        drawBuffer(m_outlineVerts[i]);
                    }

                    if (!wasStencil) {
                        glDisable(GL_STENCIL_TEST);
                    }
                } else {
                    for (int i = 0; i < LayerCount; i++) {
                        drawBuffer(m_fillVerts[i]);
                        drawBuffer(m_outlineVerts[i]);
                    }
                }
            }

            drawBuffer(m_fgVerts);
        }
    };

    IHOverlayNode* ensureOverlay(GJBaseGameLayer* layer) {
        if (!layer || !layer->m_objectLayer) return nullptr;
        if (auto* existing = static_cast<IHOverlayNode*>(layer->m_objectLayer->getChildByTag(kOverlayTag))) {
            return existing;
        }
        auto* node = IHOverlayNode::create(layer);
        if (!node) return nullptr;
        node->setTag(kOverlayTag);
        layer->m_objectLayer->addChild(node, 99999);
        return node;
    }
}

// ---------------------------------------------------------------------
// Хуки слоёв игры, редактора и меню паузы
// ---------------------------------------------------------------------

class $modify(IHBaseGameLayer, GJBaseGameLayer) {
    void update(float dt) {
        GJBaseGameLayer::update(dt);
        ensureOverlay(this);
    }
};

class $modify(IHEditorLayer, LevelEditorLayer) {
    void updateVisibility(float dt) {
        LevelEditorLayer::updateVisibility(dt);
        ensureOverlay(this);
    }
};

class $modify(IHPlayLayer, PlayLayer) {
    void resetLevel() {
        PlayLayer::resetLevel();
        if (auto* ov = ensureOverlay(this)) {
            ov->onResetLevel();
        }
    }
};

class $modify(IHPauseLayer, PauseLayer) {
    void onEdit(CCObject* sender) {
        if (auto* pl = PlayLayer::get()) {
            if (auto* ov = ensureOverlay(pl)) {
                g_savedTrail.p1 = ov->m_p1State.trail;
                g_savedTrail.p2 = ov->m_p2State.trail;
                g_savedTrail.pendingRestore = true;
            }
        }
        PauseLayer::onEdit(sender);
    }

    void onToggleIH(CCObject* sender) {
        auto* mod = Mod::get();
        bool next = !mod->getSettingValue<bool>("enabled");
        mod->setSettingValue<bool>("enabled", next);

        if (auto* item = typeinfo_cast<CCMenuItemSpriteExtra*>(sender)) {
            if (auto* spr = ButtonSprite::create(
                "IH", "bigFont.fnt",
                next ? "GJ_button_01.png" : "GJ_button_06.png",
                0.8f
            )) {
                spr->setScale(0.65f);
                item->setNormalImage(spr);
            }
        }

        if (auto* pl = PlayLayer::get()) {
            if (auto* ov = ensureOverlay(pl)) {
                ov->m_cfg.reload();
                if (!next) {
                    ov->syncPlayerOpacity(false);
                }
            }
        }
    }

    void customSetup() {
        PauseLayer::customSetup();
        if (!Mod::get()->getSettingValue<bool>("pause-button")) return;

        CCNode* menu = this->getChildByID("left-button-menu");
        if (!menu) menu = this->getChildByID("right-button-menu");
        if (!menu) return;

        bool en = Mod::get()->getSettingValue<bool>("enabled");
        auto* spr = ButtonSprite::create(
            "IH", "bigFont.fnt",
            en ? "GJ_button_01.png" : "GJ_button_06.png",
            0.8f
        );
        if (!spr) return;
        spr->setScale(0.65f);

        auto* btn = CCMenuItemSpriteExtra::create(
            spr, this, menu_selector(IHPauseLayer::onToggleIH)
        );
        btn->setID("toggle-inversive-hitbox"_spr);
        menu->addChild(btn);
        menu->updateLayout();
    }
};
