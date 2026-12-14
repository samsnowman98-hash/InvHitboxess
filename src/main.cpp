#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/LevelEditorLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace geode::prelude;

namespace {
    constexpr float kPi = 3.14159265358979323846f;
    constexpr int kOverlayTag = 0x49484F56;

    std::atomic<uint32_t> g_settingsGeneration{ 1 };
    bool g_hasSettingListener = false;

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
        static constexpr int kSegSmall = 12;
        static constexpr int kSegMed   = 16;
        static constexpr int kSegLarge = 24;

        std::array<float, kSegSmall + 1> cos12{};
        std::array<float, kSegSmall + 1> sin12{};
        std::array<float, kSegMed + 1>   cos16{};
        std::array<float, kSegMed + 1>   sin16{};
        std::array<float, kSegLarge + 1> cos24{};
        std::array<float, kSegLarge + 1> sin24{};

        TrigLUT() {
            auto fill = [](float* c, float* s, int n) {
                for (int i = 0; i <= n; i++) {
                    float a = (i == n) ? 0.f : (static_cast<float>(i) / n * 2.f * kPi);
                    c[i] = std::cos(a);
                    s[i] = std::sin(a);
                }
            };
            fill(cos12.data(), sin12.data(), kSegSmall);
            fill(cos16.data(), sin16.data(), kSegMed);
            fill(cos24.data(), sin24.data(), kSegLarge);
        }
    };

    enum ZoneLayer : int {
        LayerInteractive = 0,
        LayerOrb         = 1,
        LayerSolidP1     = 2,
        LayerSolidP2     = 3,
        LayerHazardP1    = 4,
        LayerHazardP2    = 5,
        LayerCount       = 6
    };

    enum class ObjKind : uint8_t {
        None = 0,
        Hazard = 1,
        Solid = 2,
        SlopeHazard = 3,
        SlopeSolid = 4,
        Orb = 5,
        Interactive = 6,
        EditorTriggerBox = 7
    };

    enum class ShapeType : uint8_t {
        Rect = 0,
        Circle = 1,
        OBB = 2,
        Slope = 3
    };

    struct ZonePalette {
        ccColor4B fill;
        ccColor4B out;
        ccColor3B lethalRGB;
        ccColor3B walkRGB;
    };

    struct TrailSample {
        CCPoint pos;
        float time = 0.f;
        bool breakBefore = false;
    };

    struct SavedEditorTrail {
        bool pendingRestore = false;
        float p1Clock = 0.f;
        float p2Clock = 0.f;
        std::vector<TrailSample> p1;
        std::vector<TrailSample> p2;
    };

    struct HullCacheSlot {
        float exHW = -1.f;
        float exHH = -1.f;
        float ow = -1.f;
        bool hasInner = false;
        uint8_t nOuter = 0;
        uint8_t nInner = 0;
        CCPoint outer[16];
        CCPoint inner[16];
    };

    struct StaticPolyEntry {
        CCPoint base[4];
        uint8_t nBase = 0;
        HullCacheSlot slots[2]; // [0] = P1, [1] = P2 (асимметричный дуал)
    };

    struct StaticSpatialItem {
        GameObject* obj = nullptr;
        float minX = 0.f, minY = 0.f, maxX = 0.f, maxY = 0.f;
        float cx = 0.f, cy = 0.f;
        float radius = 0.f;
        ObjKind kind = ObjKind::None;
        ShapeType shape = ShapeType::Rect;
        uint32_t polyIdx = 0;
    };

    struct WaveSolidItem {
        GameObject* obj = nullptr;
        ObjKind kind = ObjKind::Solid;
        ShapeType shape = ShapeType::Rect;
        float minX = 0.f, minY = 0.f, maxX = 0.f, maxY = 0.f;
        float cx = 0.f, cy = 0.f;
        float radius = 0.f;
        CCPoint poly[4]{};
        uint8_t nPoly = 0;
        bool isAxisRect = true;
        bool stacked = false;
        int32_t staticPolyIdx = -1;
    };

    struct DynamicItem {
        GameObject* obj = nullptr;
        ObjKind kind = ObjKind::None;
    };

    inline TrigLUT const& getLUT() {
        static TrigLUT const s_lut;
        return s_lut;
    }

    inline bool isFinitePoint(CCPoint const& p) {
        return std::isfinite(p.x) && std::isfinite(p.y);
    }

    bool hasSettingSafe(Mod* mod, char const* key) {
        if (!mod || !key) return false;
        if constexpr (requires { mod->hasSetting(key); }) {
            if (!mod->hasSetting(key)) return false;
        }
        if constexpr (requires { static_cast<bool>(mod->getSetting(key)); }) {
            if (!static_cast<bool>(mod->getSetting(key))) return false;
        }
        return true;
    }

    template <typename S>
    double tryGetSettingMax(S* s) {
        if constexpr (requires { s->getMaxValue().has_value(); *s->getMaxValue(); }) {
            if (auto mx = s->getMaxValue(); mx.has_value()) {
                return static_cast<double>(*mx);
            }
        } else if constexpr (requires { s->getMaxValue(); }) {
            return static_cast<double>(s->getMaxValue());
        }
        return -1.0;
    }

    template <typename SettingT = BoolSettingV3>
    bool getBoolSettingSafe(Mod* mod, char const* key, bool fallback) {
        if (!mod || !key || !hasSettingSafe(mod, key)) return fallback;
        auto s = mod->getSetting(key);
        if (!s) return fallback;
        if constexpr (requires { dynamic_cast<SettingT*>(s.get())->getValue(); }) {
            if (auto* bs = dynamic_cast<SettingT*>(s.get())) {
                return static_cast<bool>(bs->getValue());
            }
        }
        return mod->getSettingValue<bool>(key);
    }

    template <typename FloatT = FloatSettingV3, typename IntT = IntSettingV3>
    double getDoubleSettingSafe(Mod* mod, char const* key, double fallback) {
        if (!mod || !key || !hasSettingSafe(mod, key)) return fallback;
        auto s = mod->getSetting(key);
        if (!s) return fallback;
        if constexpr (requires { dynamic_cast<FloatT*>(s.get())->getValue(); }) {
            if (auto* fs = dynamic_cast<FloatT*>(s.get())) {
                return static_cast<double>(fs->getValue());
            }
        }
        if constexpr (requires { dynamic_cast<IntT*>(s.get())->getValue(); }) {
            if (auto* is = dynamic_cast<IntT*>(s.get())) {
                return static_cast<double>(is->getValue());
            }
        }
        return mod->getSettingValue<double>(key);
    }

    template <typename IntT = IntSettingV3, typename FloatT = FloatSettingV3>
    int getOpacity255SettingSafe(Mod* mod, char const* key, int fallback) {
        if (!mod || !key || !hasSettingSafe(mod, key)) return fallback;
        auto s = mod->getSetting(key);
        if (!s) return fallback;
        if constexpr (requires { dynamic_cast<IntT*>(s.get())->getValue(); }) {
            if (auto* is = dynamic_cast<IntT*>(s.get())) {
                double val = static_cast<double>(is->getValue());
                double mx = tryGetSettingMax(is);
                if (mx > 1.0 && mx <= 100.01) {
                    val = val * (255.0 / mx);
                }
                return std::clamp(static_cast<int>(std::lround(val)), 0, 255);
            }
        }
        if constexpr (requires { dynamic_cast<FloatT*>(s.get())->getValue(); }) {
            if (auto* fs = dynamic_cast<FloatT*>(s.get())) {
                double val = static_cast<double>(fs->getValue());
                double mx = tryGetSettingMax(fs);
                if (mx > 0.0 && mx <= 1.01) {
                    val *= 255.0;
                } else if (mx > 1.01 && mx <= 100.01) {
                    val = val * (255.0 / mx);
                } else if (mx < 0.0 && val > 0.0 && val <= 1.0) {
                    val *= 255.0;
                }
                return std::clamp(static_cast<int>(std::lround(val)), 0, 255);
            }
        }
        return std::clamp(static_cast<int>(mod->getSettingValue<int64_t>(key)), 0, 255);
    }

    template <typename FloatT = FloatSettingV3, typename IntT = IntSettingV3>
    float getNormalizedOpacitySettingSafe(Mod* mod, char const* key, float fallback) {
        if (!mod || !key || !hasSettingSafe(mod, key)) return fallback;
        auto s = mod->getSetting(key);
        if (!s) return fallback;
        if constexpr (requires { dynamic_cast<FloatT*>(s.get())->getValue(); }) {
            if (auto* fs = dynamic_cast<FloatT*>(s.get())) {
                double val = static_cast<double>(fs->getValue());
                double mx = tryGetSettingMax(fs);
                if (mx > 1.01) {
                    val /= mx;
                } else if (mx < 0.0 && val > 1.0) {
                    val = (val <= 100.0) ? (val / 100.0) : (val / 255.0);
                }
                return std::clamp(static_cast<float>(val), 0.f, 1.f);
            }
        }
        if constexpr (requires { dynamic_cast<IntT*>(s.get())->getValue(); }) {
            if (auto* is = dynamic_cast<IntT*>(s.get())) {
                double val = static_cast<double>(is->getValue());
                double mx = tryGetSettingMax(is);
                double denom = (mx > 0.0) ? mx : 255.0;
                return std::clamp(static_cast<float>(val / denom), 0.f, 1.f);
            }
        }
        return std::clamp(static_cast<float>(mod->getSettingValue<double>(key)), 0.f, 1.f);
    }

    template <typename C3T = Color3BSettingV3, typename C4T = Color4BSettingV3>
    ccColor3B getColorSettingSafe(Mod* mod, char const* key, ccColor3B fallback) {
        if (!mod || !key || !hasSettingSafe(mod, key)) return fallback;
        auto s = mod->getSetting(key);
        if (!s) return fallback;
        if constexpr (requires { dynamic_cast<C3T*>(s.get())->getValue(); }) {
            if (auto* c3 = dynamic_cast<C3T*>(s.get())) {
                return c3->getValue();
            }
        }
        if constexpr (requires { dynamic_cast<C4T*>(s.get())->getValue(); }) {
            if (auto* c4 = dynamic_cast<C4T*>(s.get())) {
                auto v = c4->getValue();
                return ccColor3B{ v.r, v.g, v.b };
            }
        }
        return mod->getSettingValue<ccColor3B>(key);
    }

    inline void bumpSettingsGeneration() {
        g_settingsGeneration.fetch_add(1, std::memory_order_relaxed);
    }

    template <typename SettingT = SettingV3>
    void installSettingListener() {
        if constexpr (requires {
            listenForAllSettingChanges([](std::string_view, std::shared_ptr<SettingT>) { bumpSettingsGeneration(); });
        }) {
            listenForAllSettingChanges([](std::string_view, std::shared_ptr<SettingT>) { bumpSettingsGeneration(); });
            g_hasSettingListener = true;
        } else if constexpr (requires {
            listenForAllSettingChanges([](std::shared_ptr<SettingT>) { bumpSettingsGeneration(); });
        }) {
            listenForAllSettingChanges([](std::shared_ptr<SettingT>) { bumpSettingsGeneration(); });
            g_hasSettingListener = true;
        }
    }

    template <typename T>
    std::string saveDirJoin(T const& dir, char const* rel) {
        if constexpr (requires { dir.string(); }) {
            return dir.string() + rel;
        } else {
            return std::string(dir) + rel;
        }
    }

    

    inline bool sameColor3B(ccColor3B a, ccColor3B b) {
        return a.r == b.r && a.g == b.g && a.b == b.b;
    }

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
        bool hotZoneHighlight = true;
        float hotOpacity = 0.10f;
        bool proximityHeat = false;
        bool showInnerBox = false;
        bool deathLog = false;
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
            if (!mod) return;
            enabled          = getBoolSettingSafe(mod, "enabled", true);
            pauseButton      = getBoolSettingSafe(mod, "pause-button", true);
            onlyPractice     = getBoolSettingSafe(mod, "only-practice", false);
            showOnDeath      = getBoolSettingSafe(mod, "show-on-death", false);
            hidePlayer       = getBoolSettingSafe(mod, "hide-player", true);
            zoneOpacity      = getOpacity255SettingSafe(mod, "zone-opacity", 95);
            zoneOutline      = getBoolSettingSafe(mod, "zone-outline", true);
            outlineWidth     = std::max(0.f, static_cast<float>(getDoubleSettingSafe(mod, "outline-width", 0.8)));
            outlineOpacity   = getOpacity255SettingSafe(mod, "outline-opacity", 200);
            dotSize          = std::clamp(static_cast<float>(getDoubleSettingSafe(mod, "dot-size", 1.8)), 0.1f, 32.f);
            pinpointRatio    = std::clamp(static_cast<float>(getDoubleSettingSafe(mod, "pinpoint-ratio", 0.30)), 0.05f, 0.95f);
            showTrail        = getBoolSettingSafe(mod, "show-trail", true);
            trailLength      = std::max(0.f, static_cast<float>(getDoubleSettingSafe(mod, "trail-length", 0.65)));
            smoothMorph      = getBoolSettingSafe(mod, "smooth-morph", true);
            morphSpeed       = std::clamp(static_cast<float>(getDoubleSettingSafe(mod, "morph-speed", 14.0)), 0.1f, 200.f);
            showSolids       = getBoolSettingSafe(mod, "show-solids", true);
            showInteractive  = getBoolSettingSafe(mod, "show-interactive", true);
            showOrbs         = getBoolSettingSafe(mod, "show-orbs", true);
            extraMargin      = std::clamp(static_cast<float>(getDoubleSettingSafe(mod, "extra-margin", 120.0)), 0.f, 1000.f);
            hotZoneHighlight = getBoolSettingSafe(mod, "hot-zone-highlight", true);
            hotOpacity       = getNormalizedOpacitySettingSafe(mod, "hot-opacity", 0.10f);
            proximityHeat    = getBoolSettingSafe(mod, "proximity-heat", false);
            showInnerBox     = getBoolSettingSafe(mod, "show-inner-box", false);
            deathLog         = getBoolSettingSafe(mod, "death-log", false);
            hazardColor      = getColorSettingSafe(mod, "hazard-color", ccColor3B{ 255, 40, 40 });
            solidColor       = getColorSettingSafe(mod, "solid-color", ccColor3B{ 45, 115, 255 });
            interactiveColor = getColorSettingSafe(mod, "interactive-color", ccColor3B{ 50, 235, 85 });
            orbColor         = getColorSettingSafe(mod, "orb-color", ccColor3B{ 15, 145, 55 });
            p1DotColor       = getColorSettingSafe(mod, "p1-dot-color", ccColor3B{ 255, 255, 255 });
            p2DotColor       = getColorSettingSafe(mod, "p2-dot-color", ccColor3B{ 255, 224, 32 });
            p2HazardColor    = getColorSettingSafe(mod, "p2-hazard-color", ccColor3B{ 216, 56, 255 });
            p2SolidColor     = getColorSettingSafe(mod, "p2-solid-color", ccColor3B{ 255, 146, 24 });
        }
    };



    
    SavedEditorTrail g_savedTrail;

    template <typename T>
    inline bool checkPassable(T* obj) {
        if constexpr (requires { obj->m_isPassable; }) {
            if (obj->m_isPassable) return true;
        }
        return false;
    }

    template <typename T>
    inline bool checkNoTouch(T* obj) {
        if constexpr (requires { obj->m_isNoTouch; }) {
            if (obj->m_isNoTouch) return true;
        }
        return false;
    }

    template <typename T>
    inline bool checkSlopeHazard(T* obj) {
        if constexpr (requires { obj->m_slopeIsHazard; }) {
            if (obj->m_slopeIsHazard) return true;
        }
        return false;
    }

    template <typename T>
    inline int getSlopeDirectionSafe(T* obj) {
        if constexpr (requires { obj->m_slopeDirection; }) {
            return static_cast<int>(obj->m_slopeDirection);
        }
        return -1;
    }

    template <typename T>
    inline int getGroupCountSafe(T* obj) {
        if constexpr (requires { obj->m_groupCount; }) {
            return static_cast<int>(obj->m_groupCount);
        }
        return 1;
    }

    template <typename T>
    inline bool checkIsTrigger(T* obj) {
        if constexpr (requires { obj->m_isTrigger; }) {
            if (obj->m_isTrigger) return true;
        }
        return typeinfo_cast<EffectGameObject*>(obj) != nullptr;
    }

    template <typename T>
    inline bool checkTouchTriggered(T* obj) {
        if (auto* eff = typeinfo_cast<EffectGameObject*>(obj)) {
            if constexpr (requires { eff->m_isTouchTriggered; }) {
                return eff->m_isTouchTriggered;
            }
        }
        return false;
    }

    template <typename T>
    inline bool checkEditorPlaying(T* editor) {
        if (!editor) return false;
        if constexpr (requires { editor->m_playbackMode; }) {
            return editor->m_playbackMode != PlaybackMode::Not;
        }
        return true;
    }

    template <typename T>
    inline bool checkShouldUseOuterOb(T* obj) {
        if constexpr (requires { obj->m_shouldUseOuterOb; }) {
            return obj->m_shouldUseOuterOb;
        }
        return false;
    }

    template <typename T>
    inline bool checkFixRadiusCollision(T* layer) {
        if constexpr (requires { layer->m_levelSettings->m_fixRadiusCollision; }) {
            if (layer->m_levelSettings) {
                return layer->m_levelSettings->m_fixRadiusCollision;
            }
        }
        return true;
    }

    template <typename T>
    inline double getLevelTimeSafe(T* layer) {
        if constexpr (requires { layer->m_gameState.m_levelTime; }) {
            return static_cast<double>(layer->m_gameState.m_levelTime);
        }
        return -1.0;
    }

    template <typename T>
    inline bool extractOBBCorners(T* obb, CCPoint out[4]) {
        if (!obb) return false;
        if constexpr (requires { obb->m_corners; }) {
            for (int i = 0; i < 4; i++) {
                if (!isFinitePoint(obb->m_corners[i])) return false;
                out[i] = obb->m_corners[i];
            }
            return true;
        }
        return false;
    }

    template <typename T>
    inline bool tryGetObjectOBBCorners(T* obj, CCPoint out[4]) {
        if (!obj) return false;
        if constexpr (requires { obj->getOrientedBox(); }) {
            if (auto* obb = obj->getOrientedBox()) {
                return extractOBBCorners(obb, out);
            }
        }
        return false;
    }

    inline float normalizeAngle360(float deg) {
        if (!std::isfinite(deg)) return 0.f;
        float a = std::fmod(deg, 360.f);
        if (a < 0.f) a += 360.f;
        return a;
    }

    inline bool isValidQuad(CCPoint const q[4]) {
        for (int i = 0; i < 4; i++) {
            if (!isFinitePoint(q[i])) return false;
        }
        float minX = std::min({ q[0].x, q[1].x, q[2].x, q[3].x });
        float maxX = std::max({ q[0].x, q[1].x, q[2].x, q[3].x });
        float minY = std::min({ q[0].y, q[1].y, q[2].y, q[3].y });
        float maxY = std::max({ q[0].y, q[1].y, q[2].y, q[3].y });
        return (maxX - minX) > 0.01f || (maxY - minY) > 0.01f;
    }

    // Быстрая выпуклая оболочка (сортировка вставками для N <= 32 быстрее std::sort)
    int convexHullPts(CCPoint const* pts, int n, CCPoint* hull, int maxOut = 16) {
        if (n < 1 || maxOut < 3) return 0;
        CCPoint sorted[32];
        int validN = 0;
        int limit = std::min(n, 32);
        for (int i = 0; i < limit; i++) {
            if (isFinitePoint(pts[i])) {
                sorted[validN++] = pts[i];
            }
        }
        if (validN < 1) return 0;

        for (int i = 1; i < validN; i++) {
            CCPoint key = sorted[i];
            int j = i - 1;
            while (j >= 0 && (sorted[j].x > key.x || (sorted[j].x == key.x && sorted[j].y > key.y))) {
                sorted[j + 1] = sorted[j];
                j--;
            }
            sorted[j + 1] = key;
        }

        auto cross = [](CCPoint const& o, CCPoint const& a, CCPoint const& b) {
            return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
        };

        CCPoint tmp[33];
        int k = 0;
        for (int i = 0; i < validN; i++) {
            while (k >= 2 && cross(tmp[k - 2], tmp[k - 1], sorted[i]) <= 0.f) k--;
            tmp[k++] = sorted[i];
        }
        for (int i = validN - 1, t = k + 1; i > 0; i--) {
            while (k >= t && cross(tmp[k - 2], tmp[k - 1], sorted[i - 1]) <= 0.f) k--;
            tmp[k++] = sorted[i - 1];
        }
        k--;
        if (k <= 0) return 0;
        int outCount = std::min(k, maxOut);
        for (int i = 0; i < outCount; i++) hull[i] = tmp[i];
        return outCount;
    }

    inline int computeBoxMinkowskiHull(
        CCPoint const* base, int baseCount,
        float hw, float hh,
        CCPoint* outHull
    ) {
        if (baseCount < 3) return 0;
        if (hw < 0.0001f && hh < 0.0001f) {
            return convexHullPts(base, baseCount, outHull, 16);
        }
        CCPoint pts[32];
        int n = 0;
        int lim = std::min(baseCount, 8);
        for (int i = 0; i < lim; i++) {
            float bx = base[i].x;
            float by = base[i].y;
            pts[n++] = ccp(bx - hw, by - hh);
            pts[n++] = ccp(bx + hw, by - hh);
            pts[n++] = ccp(bx + hw, by + hh);
            pts[n++] = ccp(bx - hw, by + hh);
        }
        return convexHullPts(pts, n, outHull, 16);
    }

    inline bool pointInConvexPolygon(
        CCPoint const& pt, CCPoint const* poly, int n,
        float slack = 0.02f
    ) {
        if (n < 3) return false;
        float const slack2 = slack * slack;
        for (int i = 0; i < n; i++) {
            CCPoint const& a = poly[i];
            CCPoint const& b = poly[(i + 1 == n) ? 0 : (i + 1)];
            float ex = b.x - a.x;
            float ey = b.y - a.y;
            float cross = ex * (pt.y - a.y) - ey * (pt.x - a.x);
            if (cross < 0.f) {
                float len2 = ex * ex + ey * ey;
                if (cross * cross > slack2 * len2) return false;
            }
        }
        return true;
    }

    inline float distPointToSegmentSQ(CCPoint const& p, CCPoint const& a, CCPoint const& b) {
        float dx = b.x - a.x;
        float dy = b.y - a.y;
        float len2 = dx * dx + dy * dy;
        if (len2 < 1e-9f) return ccpDistanceSQ(p, a);
        float t = std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / len2, 0.f, 1.f);
        float px = a.x + dx * t - p.x;
        float py = a.y + dy * t - p.y;
        return px * px + py * py;
    }

    inline float minEdgeDistance(CCPoint const& pt, CCPoint const* poly, int n) {
        float best2 = 1e18f;
        for (int i = 0; i < n; i++) {
            best2 = std::min(best2, distPointToSegmentSQ(pt, poly[i], poly[(i + 1 == n) ? 0 : (i + 1)]));
        }
        return std::sqrt(best2);
    }

    // Знаковое расстояние до скруглённого прямоугольника (SDF).
    // < 0 — точка внутри, > 0 — снаружи, |значение| — расстояние до границы.
    // Это ровно та фигура, в которую превращается круглый коллайдер после
    // сложения с AABB игрока, поэтому она же используется для hot-зоны и лога.
    inline float signedDistRoundedBox(
        CCPoint const& p, CCPoint const& c,
        float hw, float hh, float r
    ) {
        float const dx = std::max(0.f, std::abs(p.x - c.x) - hw);
        float const dy = std::max(0.f, std::abs(p.y - c.y) - hh);
        return std::sqrt(dx * dx + dy * dy) - r;
    }

    inline void pushQuad(
        std::vector<ColorVert>& buf,
        float minX, float minY, float maxX, float maxY,
        ccColor4B col
    ) {
        if (maxX <= minX || maxY <= minY) return;
        size_t const oldSize = buf.size();
        buf.resize(oldSize + 6);
        ColorVert* v = buf.data() + oldSize;
        v[0] = { minX, minY, col.r, col.g, col.b, col.a };
        v[1] = { maxX, minY, col.r, col.g, col.b, col.a };
        v[2] = { maxX, maxY, col.r, col.g, col.b, col.a };
        v[3] = { minX, minY, col.r, col.g, col.b, col.a };
        v[4] = { maxX, maxY, col.r, col.g, col.b, col.a };
        v[5] = { minX, maxY, col.r, col.g, col.b, col.a };
    }

    // Полая прямоугольная рамка (4 непересекающиеся полосы) — используется без stencil
    inline void pushHollowQuad(
        std::vector<ColorVert>& buf,
        float ox0, float oy0, float ox1, float oy1,
        float ix0, float iy0, float ix1, float iy1,
        ccColor4B col
    ) {
        if (ix0 >= ix1 || iy0 >= iy1) {
            pushQuad(buf, ox0, oy0, ox1, oy1, col);
            return;
        }
        pushQuad(buf, ox0, oy0, ox1, iy0, col);
        pushQuad(buf, ox0, iy1, ox1, oy1, col);
        pushQuad(buf, ox0, iy0, ix0, iy1, col);
        pushQuad(buf, ix1, iy0, ox1, iy1, col);
    }

    inline void pushConvexFan(
        std::vector<ColorVert>& buf,
        CCPoint const* poly, int count,
        ccColor4B col
    ) {
        if (count < 3) return;
        size_t const triCount = static_cast<size_t>(count - 2);
        size_t const oldSize = buf.size();
        buf.resize(oldSize + triCount * 3);
        ColorVert* v = buf.data() + oldSize;
        ColorVert const v0{ poly[0].x, poly[0].y, col.r, col.g, col.b, col.a };
        for (int i = 1; i + 1 < count; i++) {
            v[0] = v0;
            v[1] = { poly[i].x,     poly[i].y,     col.r, col.g, col.b, col.a };
            v[2] = { poly[i + 1].x, poly[i + 1].y, col.r, col.g, col.b, col.a };
            v += 3;
        }
    }

    // Вычисление внутреннего смещённого CCW-полигона для полой обводки без stencil
    inline void computeInwardInsetPoly(
        CCPoint const* outer, int n, float ow, CCPoint* inset
    ) {
        CCPoint centroid = ccp(0.f, 0.f);
        for (int i = 0; i < n; i++) {
            centroid.x += outer[i].x;
            centroid.y += outer[i].y;
        }
        float const invN = 1.f / static_cast<float>(n);
        centroid.x *= invN;
        centroid.y *= invN;

        CCPoint normals[16];
        for (int i = 0; i < n; i++) {
            CCPoint const& a = outer[i];
            CCPoint const& b = outer[(i + 1 == n) ? 0 : (i + 1)];
            float dx = b.x - a.x;
            float dy = b.y - a.y;
            float len2 = dx * dx + dy * dy;
            if (len2 > 1e-8f) {
                float inv = 1.f / std::sqrt(len2);
                normals[i] = ccp(-dy * inv, dx * inv);
            } else {
                normals[i] = ccp(0.f, 0.f);
            }
        }

        for (int i = 0; i < n; i++) {
            CCPoint const& nPrev = normals[(i == 0) ? (n - 1) : (i - 1)];
            CCPoint const& nCur  = normals[i];
            float mx = nPrev.x + nCur.x;
            float my = nPrev.y + nCur.y;
            float denom = std::max(0.35f, 1.f + (nPrev.x * nCur.x + nPrev.y * nCur.y));
            float offX = mx * (ow / denom);
            float offY = my * (ow / denom);

            // Не даём вершине уйти за центр полигона
            float toCx = centroid.x - outer[i].x;
            float toCy = centroid.y - outer[i].y;
            float maxD2 = (toCx * toCx + toCy * toCy) * 0.72f;
            float offD2 = offX * offX + offY * offY;
            if (offD2 > maxD2 && offD2 > 1e-8f) {
                float s = std::sqrt(maxD2 / offD2);
                offX *= s;
                offY *= s;
            }
            inset[i] = ccp(outer[i].x + offX, outer[i].y + offY);
        }
    }

    inline void pushHollowConvexRing(
        std::vector<ColorVert>& buf,
        CCPoint const* outer, CCPoint const* inner, int n,
        ccColor4B col
    ) {
        if (n < 3) return;
        size_t const oldSize = buf.size();
        buf.resize(oldSize + static_cast<size_t>(n) * 6);
        ColorVert* v = buf.data() + oldSize;
        for (int i = 0; i < n; i++) {
            int j = (i + 1 == n) ? 0 : (i + 1);
            ColorVert o0{ outer[i].x, outer[i].y, col.r, col.g, col.b, col.a };
            ColorVert o1{ outer[j].x, outer[j].y, col.r, col.g, col.b, col.a };
            ColorVert i1{ inner[j].x, inner[j].y, col.r, col.g, col.b, col.a };
            ColorVert i0{ inner[i].x, inner[i].y, col.r, col.g, col.b, col.a };
            v[0] = o0; v[1] = o1; v[2] = i1;
            v[3] = o0; v[4] = i1; v[5] = i0;
            v += 6;
        }
    }

    inline void pickCircleTable(float radius, float const*& cs, float const*& sn, int& segs) {
        auto const& lut = getLUT();
        if (radius < 14.f) {
            cs = lut.cos12.data();
            sn = lut.sin12.data();
            segs = TrigLUT::kSegSmall;
        } else if (radius < 42.f) {
            cs = lut.cos16.data();
            sn = lut.sin16.data();
            segs = TrigLUT::kSegMed;
        } else {
            cs = lut.cos24.data();
            sn = lut.sin24.data();
            segs = TrigLUT::kSegLarge;
        }
    }

    inline void emitFilledCircle(
        std::vector<ColorVert>& buf,
        CCPoint center, float radius,
        ccColor4B col
    ) {
        if (radius <= 0.01f || !isFinitePoint(center) || !std::isfinite(radius)) return;
        float const* cs = nullptr;
        float const* sn = nullptr;
        int segs = 0;
        pickCircleTable(radius, cs, sn, segs);
        size_t const oldSize = buf.size();
        buf.resize(oldSize + static_cast<size_t>(segs) * 3);
        ColorVert* v = buf.data() + oldSize;
        ColorVert const vc{ center.x, center.y, col.r, col.g, col.b, col.a };
        for (int i = 0; i < segs; i++) {
            v[0] = vc;
            v[1] = { center.x + cs[i]     * radius, center.y + sn[i]     * radius, col.r, col.g, col.b, col.a };
            v[2] = { center.x + cs[i + 1] * radius, center.y + sn[i + 1] * radius, col.r, col.g, col.b, col.a };
            v += 3;
        }
    }

    inline void emitHollowCircle(
        std::vector<ColorVert>& buf,
        CCPoint center, float innerR, float outerR,
        ccColor4B col
    ) {
        if (outerR <= 0.01f || !isFinitePoint(center)) return;
        if (innerR <= 0.01f) {
            emitFilledCircle(buf, center, outerR, col);
            return;
        }
        float const* cs = nullptr;
        float const* sn = nullptr;
        int segs = 0;
        pickCircleTable(outerR, cs, sn, segs);
        size_t const oldSize = buf.size();
        buf.resize(oldSize + static_cast<size_t>(segs) * 6);
        ColorVert* v = buf.data() + oldSize;
        for (int i = 0; i < segs; i++) {
            ColorVert o0{ center.x + cs[i]     * outerR, center.y + sn[i]     * outerR, col.r, col.g, col.b, col.a };
            ColorVert o1{ center.x + cs[i + 1] * outerR, center.y + sn[i + 1] * outerR, col.r, col.g, col.b, col.a };
            ColorVert i1{ center.x + cs[i + 1] * innerR, center.y + sn[i + 1] * innerR, col.r, col.g, col.b, col.a };
            ColorVert i0{ center.x + cs[i]     * innerR, center.y + sn[i]     * innerR, col.r, col.g, col.b, col.a };
            v[0] = o0; v[1] = o1; v[2] = i1;
            v[3] = o0; v[4] = i1; v[5] = i0;
            v += 6;
        }
    }

    // Непересекающийся скруглённый прямоугольник (в 4-6 раз меньше треугольников, чем 4 полных круга!)
    inline void emitFilledRoundedBox(
        std::vector<ColorVert>& buf,
        CCPoint c, float hw, float hh, float r,
        ccColor4B col
    ) {
        pushQuad(buf, c.x - hw, c.y - hh, c.x + hw, c.y + hh, col);
        if (r <= 0.01f) return;
        pushQuad(buf, c.x - hw,     c.y + hh,     c.x + hw,     c.y + hh + r, col);
        pushQuad(buf, c.x - hw,     c.y - hh - r, c.x + hw,     c.y - hh,     col);
        pushQuad(buf, c.x - hw - r, c.y - hh,     c.x - hw,     c.y + hh,     col);
        pushQuad(buf, c.x + hw,     c.y - hh,     c.x + hw + r, c.y + hh,     col);

        auto const& lut = getLUT();
        constexpr int qSeg = TrigLUT::kSegMed / 4; // 4 сегмента на четверть -> 16 на весь круг
        CCPoint corners[4] = {
            ccp(c.x + hw, c.y + hh),
            ccp(c.x - hw, c.y + hh),
            ccp(c.x - hw, c.y - hh),
            ccp(c.x + hw, c.y - hh)
        };
        size_t const oldSize = buf.size();
        buf.resize(oldSize + static_cast<size_t>(TrigLUT::kSegMed) * 3);
        ColorVert* v = buf.data() + oldSize;
        for (int q = 0; q < 4; q++) {
            ColorVert const vc{ corners[q].x, corners[q].y, col.r, col.g, col.b, col.a };
            int base = q * qSeg;
            for (int k = 0; k < qSeg; k++) {
                int i = base + k;
                v[0] = vc;
                v[1] = { corners[q].x + lut.cos16[i]     * r, corners[q].y + lut.sin16[i]     * r, col.r, col.g, col.b, col.a };
                v[2] = { corners[q].x + lut.cos16[i + 1] * r, corners[q].y + lut.sin16[i + 1] * r, col.r, col.g, col.b, col.a };
                v += 3;
            }
        }
    }

    inline void emitHollowRoundedBox(
        std::vector<ColorVert>& buf,
        CCPoint c, float hw, float hh, float innerR, float outerR,
        ccColor4B col
    ) {
        if (outerR <= 0.01f) return;
        float ir = std::max(0.f, innerR);
        pushQuad(buf, c.x - hw,          c.y + hh + ir,     c.x + hw,          c.y + hh + outerR, col);
        pushQuad(buf, c.x - hw,          c.y - hh - outerR, c.x + hw,          c.y - hh - ir,     col);
        pushQuad(buf, c.x - hw - outerR, c.y - hh,          c.x - hw - ir,     c.y + hh,          col);
        pushQuad(buf, c.x + hw + ir,     c.y - hh,          c.x + hw + outerR, c.y + hh,          col);

        auto const& lut = getLUT();
        constexpr int qSeg = TrigLUT::kSegMed / 4;
        CCPoint corners[4] = {
            ccp(c.x + hw, c.y + hh),
            ccp(c.x - hw, c.y + hh),
            ccp(c.x - hw, c.y - hh),
            ccp(c.x + hw, c.y - hh)
        };
        size_t const oldSize = buf.size();
        buf.resize(oldSize + static_cast<size_t>(TrigLUT::kSegMed) * 6);
        ColorVert* v = buf.data() + oldSize;
        for (int q = 0; q < 4; q++) {
            int base = q * qSeg;
            for (int k = 0; k < qSeg; k++) {
                int i = base + k;
                ColorVert o0{ corners[q].x + lut.cos16[i]     * outerR, corners[q].y + lut.sin16[i]     * outerR, col.r, col.g, col.b, col.a };
                ColorVert o1{ corners[q].x + lut.cos16[i + 1] * outerR, corners[q].y + lut.sin16[i + 1] * outerR, col.r, col.g, col.b, col.a };
                ColorVert i1{ corners[q].x + lut.cos16[i + 1] * ir,     corners[q].y + lut.sin16[i + 1] * ir,     col.r, col.g, col.b, col.a };
                ColorVert i0{ corners[q].x + lut.cos16[i]     * ir,     corners[q].y + lut.sin16[i]     * ir,     col.r, col.g, col.b, col.a };
                v[0] = o0; v[1] = o1; v[2] = i1;
                v[3] = o0; v[4] = i1; v[5] = i0;
                v += 6;
            }
        }
    }

    

    bool convexPolysOverlap(CCPoint const* A, int na, CCPoint const* B, int nb) {
        auto separated = [](CCPoint const* P, int np, CCPoint const* Q, int nq) {
            for (int i = 0; i < np; i++) {
                CCPoint const& a = P[i];
                CCPoint const& b = P[(i + 1 == np) ? 0 : (i + 1)];
                float ax = -(b.y - a.y);
                float ay = (b.x - a.x);
                float minP = 1e9f, maxP = -1e9f;
                for (int j = 0; j < np; j++) {
                    float d = P[j].x * ax + P[j].y * ay;
                    minP = std::min(minP, d);
                    maxP = std::max(maxP, d);
                }
                float minQ = 1e9f, maxQ = -1e9f;
                for (int j = 0; j < nq; j++) {
                    float d = Q[j].x * ax + Q[j].y * ay;
                    minQ = std::min(minQ, d);
                    maxQ = std::max(maxQ, d);
                }
                if (maxP <= minQ || maxQ <= minP) return true;
            }
            return false;
        };
        return !separated(A, na, B, nb) && !separated(B, nb, A, na);
    }

    bool getObjectHitboxCorners(GameObject* obj, CCRect const& r, CCPoint out[4]) {
        if (!obj) return false;
        if (checkShouldUseOuterOb(obj)) {
            CCPoint obb[4];
            if (tryGetObjectOBBCorners(obj, obb) && isValidQuad(obb)) {
                for (int i = 0; i < 4; i++) out[i] = obb[i];
                return true;
            }
            return false;
        }
        CCPoint bl = ccp(r.getMinX(), r.getMinY());
        CCPoint br = ccp(r.getMaxX(), r.getMinY());
        CCPoint tr = ccp(r.getMaxX(), r.getMaxY());
        CCPoint tl = ccp(r.getMinX(), r.getMaxY());
        int steps = static_cast<int>(std::lround(normalizeAngle360(obj->getRotationX()) / 90.f)) & 3;
        switch (steps) {
            case 0: out[0] = bl; out[1] = br; out[2] = tr; out[3] = tl; break;
            case 1: out[0] = tl; out[1] = bl; out[2] = br; out[3] = tr; break;
            case 2: out[0] = tr; out[1] = tl; out[2] = bl; out[3] = br; break;
            case 3: out[0] = br; out[1] = tr; out[2] = tl; out[3] = bl; break;
        }
        return isValidQuad(out);
    }

    void getSlopeTriangle(GameObject* obj, CCRect const& r, CCPoint out[3]) {
        bool fx = obj->isFlipX();
        bool fy = obj->isFlipY();

        if (checkShouldUseOuterOb(obj)) {
            CCPoint obb[4];
            if (tryGetObjectOBBCorners(obj, obb) && isValidQuad(obb)) {
                CCPoint center = ccp(
                    (obb[0].x + obb[1].x + obb[2].x + obb[3].x) * 0.25f,
                    (obb[0].y + obb[1].y + obb[2].y + obb[3].y) * 0.25f
                );
                float rad = obj->getRotationX() * kPi / 180.f;
                float cs = std::cos(rad);
                float sn = std::sin(rad);
                CCPoint right = ccp(cs, -sn);
                CCPoint up    = ccp(sn,  cs);

                CCPoint cBL = obb[0], cBR = obb[0], cTR = obb[0], cTL = obb[0];
                for (int i = 0; i < 4; i++) {
                    float dx = obb[i].x - center.x;
                    float dy = obb[i].y - center.y;
                    float px = dx * right.x + dy * right.y;
                    float py = dx * up.x    + dy * up.y;
                    if (px <= 0.f && py <= 0.f) cBL = obb[i];
                    else if (px >= 0.f && py <= 0.f) cBR = obb[i];
                    else if (px >= 0.f && py >= 0.f) cTR = obb[i];
                    else cTL = obb[i];
                }
                if (!fx && !fy)      { out[0] = cBL; out[1] = cBR; out[2] = cTR; }
                else if (fx && !fy)  { out[0] = cBL; out[1] = cBR; out[2] = cTL; }
                else if (!fx && fy)  { out[0] = cTL; out[1] = cTR; out[2] = cBR; }
                else                 { out[0] = cTL; out[1] = cTR; out[2] = cBL; }
                return;
            }
        }

        CCPoint bl = ccp(r.getMinX(), r.getMinY());
        CCPoint br = ccp(r.getMaxX(), r.getMinY());
        CCPoint tr = ccp(r.getMaxX(), r.getMaxY());
        CCPoint tl = ccp(r.getMinX(), r.getMaxY());

        int dir = getSlopeDirectionSafe(obj);
        if (dir >= 0 && dir <= 6) {
            bool wallLeft = ((0x5Cu >> dir) & 1u) != 0;
            bool floorTop = ((0x6Au >> dir) & 1u) != 0;
            if (!wallLeft && !floorTop)      { out[0] = bl; out[1] = br; out[2] = tr; }
            else if (wallLeft && !floorTop)  { out[0] = bl; out[1] = br; out[2] = tl; }
            else if (!wallLeft && floorTop)  { out[0] = tl; out[1] = tr; out[2] = br; }
            else                             { out[0] = tl; out[1] = tr; out[2] = bl; }
            return;
        }

        CCPoint corners[4]{};
        if (!getObjectHitboxCorners(obj, r, corners)) {
            corners[0] = bl; corners[1] = br; corners[2] = tr; corners[3] = tl;
        }
        if (!fx && !fy)      { out[0] = corners[0]; out[1] = corners[1]; out[2] = corners[2]; }
        else if (fx && !fy)  { out[0] = corners[0]; out[1] = corners[1]; out[2] = corners[3]; }
        else if (!fx && fy)  { out[0] = corners[3]; out[1] = corners[2]; out[2] = corners[1]; }
        else                 { out[0] = corners[3]; out[1] = corners[2]; out[2] = corners[0]; }
    }

    

    

    inline bool isSpeedPortalID(int id) {
        return id == 200 || id == 201 || id == 202 || id == 203 || id == 1334;
    }

    inline bool isSpecialModifierBlockID(int id) {
        return id == 1755 || id == 1813 || id == 1829 || id == 1859 || id == 2866;
    }

    // Классификация без привязки к фильтрам cfg (чтобы кешировать на уровне и мгновенно переключать фильтры)
    inline ObjKind classifyObjectBase(GameObject* obj, bool isEditor) {
        int id = obj->m_objectID;
        int type = static_cast<int>(obj->m_objectType);
        if (isSpeedPortalID(id)) {
            return ObjKind::Interactive;
        }
        if (type == 7 || type == 21 || type == 39 || type == 45) return ObjKind::None;
        if (checkNoTouch(obj)) return ObjKind::None;
        switch (type) {
            case 2:
            case 47:
                return ObjKind::Hazard;
            case 25:
                if (checkSlopeHazard(obj)) return ObjKind::SlopeHazard;
                if (checkPassable(obj)) return ObjKind::None;
                return ObjKind::SlopeSolid;
            case 0:
                if (checkPassable(obj)) return ObjKind::None;
                return ObjKind::Solid;
            case 11: case 12: case 29: case 32: case 35:
            case 36: case 37: case 38: case 43: case 46:
                return ObjKind::Orb;
            case 3:  case 4:  case 5:  case 6:  case 8:  case 9:
            case 10: case 13: case 14: case 15: case 16: case 17:
            case 18: case 19: case 22: case 23: case 24: case 26:
            case 27: case 28: case 30: case 31: case 33: case 34:
            case 41: case 42: case 44:
                return ObjKind::Interactive;
            case 20:
            case 40:
                if (!isEditor) return ObjKind::None;
                if (isSpecialModifierBlockID(id) || checkTouchTriggered(obj)) {
                    return ObjKind::Interactive;
                }
                return ObjKind::EditorTriggerBox;
            default:
                if (isEditor && checkIsTrigger(obj)) {
                    return checkTouchTriggered(obj) ? ObjKind::Interactive : ObjKind::EditorTriggerBox;
                }
                return ObjKind::None;
        }
    }

    inline uint32_t buildKindMask(ModConfig const& cfg) {
        uint32_t mask = (1u << static_cast<uint8_t>(ObjKind::Hazard)) |
                        (1u << static_cast<uint8_t>(ObjKind::SlopeHazard));
        if (cfg.showSolids) {
            mask |= (1u << static_cast<uint8_t>(ObjKind::Solid)) |
                    (1u << static_cast<uint8_t>(ObjKind::SlopeSolid));
        }
        if (cfg.showOrbs) {
            mask |= (1u << static_cast<uint8_t>(ObjKind::Orb));
        }
        if (cfg.showInteractive) {
            mask |= (1u << static_cast<uint8_t>(ObjKind::Interactive)) |
                    (1u << static_cast<uint8_t>(ObjKind::EditorTriggerBox));
        }
        return mask;
    }

    

    

    

    



    struct PlayerMorphState {
        bool initialized = false;
        float hazardHW = 15.f, hazardHH = 15.f;
        float solidHW  = 4.5f, solidHH  = 4.5f;
        float interHW  = 15.f, interHH  = 15.f;
        bool isWave = false;
        bool isSpider = false;
        bool prevUpsideDown = false;
        bool breakNextTrail = false;
        float trailClock = 0.f;
        std::vector<TrailSample> trail;
        size_t trailHead = 0;

        void reset() {
            initialized = false;
            isWave = false;
            isSpider = false;
            prevUpsideDown = false;
            breakNextTrail = false;
            trailClock = 0.f;
            trail.clear();
            trailHead = 0;
        }

        void pushTrailSample(
            CCPoint const& center,
            bool needBreak,
            bool unlimitedTrail,
            float maxHistory
        ) {
            if (!isFinitePoint(center)) return;
            if (needBreak || trailHead >= trail.size() || ccpDistanceSQ(center, trail.back().pos) > 0.45f) {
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

        void recordTeleportEndpoint(PlayerObject* p, bool isExit, bool unlimitedTrail, float maxHistory) {
            if (!p) return;
            auto pr = p->getObjectRect();
            if (pr.size.width <= 0.f || pr.size.height <= 0.f) return;
            CCPoint center = ccp(pr.getMidX(), pr.getMidY());
            if (!isFinitePoint(center)) return;
            if (isExit) {
                pushTrailSample(center, true, unlimitedTrail, maxHistory);
                breakNextTrail = false;
                prevUpsideDown = p->m_isUpsideDown;
            } else {
                pushTrailSample(center, breakNextTrail, unlimitedTrail, maxHistory);
                breakNextTrail = false;
            }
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
            isWave = p->m_isDart;
            isSpider = p->m_isSpider;
            float outerHW = (pr.size.width  > 0.1f) ? pr.size.width  * 0.5f : 15.f * vSize;
            float outerHH = (pr.size.height > 0.1f) ? pr.size.height * 0.5f : 15.f * vSize;
            float targetHazHW = outerHW;
            float targetHazHH = outerHH;
            float targetSolidHW = outerHW * 0.3f;
            float targetSolidHH = outerHH * 0.3f;
            float targetInterHW = outerHW;
            float targetInterHH = outerHH;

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

            if (recordTrail && pr.size.width > 0.f && pr.size.height > 0.f) {
                trailClock += dt;
                CCPoint center = ccp(pr.getMidX(), pr.getMidY());
                if (isFinitePoint(center)) {
                    bool needBreak = breakNextTrail;
                    breakNextTrail = false;
                    if (!needBreak && trailHead < trail.size()) {
                        float dx = center.x - trail.back().pos.x;
                        float dy = center.y - trail.back().pos.y;
                        float d2 = dx * dx + dy * dy;
                        float maxStep = std::max(48.f, 1600.f * std::max(dt, 1.f / 60.f));
                        if (isSpider) {
                            bool flipped = (p->m_isUpsideDown != prevUpsideDown);
                            if (std::abs(dx) > maxStep || (!flipped && d2 > maxStep * maxStep)) {
                                needBreak = true;
                            }
                        } else if (d2 > maxStep * maxStep) {
                            needBreak = true;
                        }
                    }
                    pushTrailSample(center, needBreak, unlimitedTrail, maxHistory);
                }
            } else {
                breakNextTrail = false;
            }
            prevUpsideDown = p->m_isUpsideDown;
        }
    };

    inline void computeZoneExpansion(
        ObjKind kind,
        PlayerMorphState const& st,
        float& outHW,
        float& outHH
    ) {
        if (kind == ObjKind::EditorTriggerBox) {
            outHW = 0.f;
            outHH = 0.f;
        } else if (kind == ObjKind::Solid || kind == ObjKind::SlopeSolid) {
            // В GD смерть от твёрдого блока/склона происходит при касании
            // малым внутренним хитбоксом игрока (0.3 * outer), а не внешним.
            outHW = st.solidHW;
            outHH = st.solidHH;
        } else if (kind == ObjKind::Orb || kind == ObjKind::Interactive) {
            outHW = st.interHW;
            outHH = st.interHH;
        } else {
            outHW = st.hazardHW;
            outHH = st.hazardHH;
        }
    }

    inline bool queryCurrentFramebufferStencil(GLint& outBits) {
        outBits = 0;
        if (glIsEnabled(GL_STENCIL_TEST)) {
            return false;
        }
#if defined(GL_FRAMEBUFFER_BINDING) && defined(GL_STENCIL_ATTACHMENT) && defined(GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE)
        GLint boundFBO = 0;
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &boundFBO);
        if (boundFBO == 0) {
            static GLint s_defaultStencilBits = -1;
            if (s_defaultStencilBits < 0) {
                glGetIntegerv(GL_STENCIL_BITS, &s_defaultStencilBits);
            }
            outBits = s_defaultStencilBits;
            return outBits > 0;
        }
        GLint attachType = GL_NONE;
        glGetFramebufferAttachmentParameteriv(
            GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT,
            GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &attachType
        );
        if (attachType == GL_NONE) {
            return false;
        }
#ifdef GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE
        GLint fboStencilBits = 0;
        glGetFramebufferAttachmentParameteriv(
            GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT,
            GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE, &fboStencilBits
        );
        outBits = (fboStencilBits > 0) ? fboStencilBits : 8;
#else
        outBits = 8;
#endif
        return outBits > 0;
#else
        static GLint s_defaultStencilBits = -1;
        if (s_defaultStencilBits < 0) {
            glGetIntegerv(GL_STENCIL_BITS, &s_defaultStencilBits);
        }
        outBits = s_defaultStencilBits;
        return outBits > 0;
#endif
    }

    class IHOverlayNode;
    GJBaseGameLayer* g_lastLayer = nullptr;
    IHOverlayNode* g_lastOverlay = nullptr;

    class IHOverlayNode : public CCNode {
    public:
        GJBaseGameLayer* m_gameLayer = nullptr;
        ModConfig m_cfg;
        uint32_t m_cfgGen = 0;
        PlayerMorphState m_p1State;
        PlayerMorphState m_p2State;
        bool m_playersHiddenByMod = false;
        bool m_wasEditorPlaying = false;
        bool m_steppedThisFrame = false;
        double m_lastLevelTime = -1.0;

        std::array<std::vector<ColorVert>, LayerCount> m_fillVerts;
        std::array<std::vector<ColorVert>, LayerCount> m_outlineVerts;
        std::vector<ColorVert> m_fgVerts;
        std::vector<ColorVert> m_hotVerts;
        std::vector<ColorVert> m_gpuVerts;
        size_t m_curZoneVerts = 0;
        GLuint m_vbo = 0;
        size_t m_vboBytes = 0;
        int m_stencilQueryAge = 0;

        bool m_useStencil = false;
        GLint m_stencilBits = 0;

        float m_hotClock = 0.f;
        bool m_deathLogArmed = false;
        int m_deathLogPlayer = 0;
        bool m_deathLogFound = false;
        float m_deathLogBestDist = 1e9f;
        int m_deathLogObjID = 0;
        int m_deathLogKind = 0;

        std::vector<WaveSolidItem> m_waveSolids;
        bool m_waveStackedBuilt = false;
        uint32_t m_waveStamp = 0;
        size_t m_waveStampCount = 0;

        static constexpr float kBucketSize = 128.f;
        bool m_spatialBuilt = false;
        bool m_spatialWasEditMode = false;
        bool m_spatialWasEditor = false;
        unsigned int m_spatialObjCount = 0;
        CCArray* m_spatialObjectsPtr = nullptr;
        int m_minBucket = 0;
        int m_numBuckets = 0;
        std::vector<uint32_t> m_bucketOffsets;
        std::vector<StaticSpatialItem> m_staticItems;
        std::vector<StaticPolyEntry> m_staticPolys;
        std::vector<GameObject*> m_dynamicItems;

        static IHOverlayNode* create(GJBaseGameLayer* layer) {
            auto* ret = new IHOverlayNode();
            if (ret && ret->initWithLayer(layer)) {
                ret->autorelease();
                return ret;
            }
            CC_SAFE_DELETE(ret);
            return nullptr;
        }

        void syncConfigIfNeeded(bool force = false) {
            uint32_t gen = g_settingsGeneration.load(std::memory_order_relaxed);
            if (!force && gen == m_cfgGen) {
                if (g_hasSettingListener) return;
                if ((CCDirector::sharedDirector()->getTotalFrames() % 60) != 0) return;
            }
            m_cfg.reload();
            m_cfgGen = gen;
        }

        bool initWithLayer(GJBaseGameLayer* layer) {
            if (!CCNode::init()) return false;
            m_gameLayer = layer;
            g_lastLayer = layer;
            g_lastOverlay = this;
            syncConfigIfNeeded(true);

            for (int i = 0; i < LayerCount; i++) {
                m_fillVerts[i].reserve(2048);
                m_outlineVerts[i].reserve(2048);
            }
            m_fgVerts.reserve(1024);
            m_hotVerts.reserve(512);
            m_gpuVerts.reserve(16384);
            m_waveSolids.reserve(256);

            if (typeinfo_cast<LevelEditorLayer*>(layer) && g_savedTrail.pendingRestore) {
                m_p1State.trail = std::move(g_savedTrail.p1);
                m_p1State.trailHead = 0;
                m_p1State.trailClock = g_savedTrail.p1Clock;
                m_p2State.trail = std::move(g_savedTrail.p2);
                m_p2State.trailHead = 0;
                m_p2State.trailClock = g_savedTrail.p2Clock;
                g_savedTrail.pendingRestore = false;
            } else if (typeinfo_cast<PlayLayer*>(layer)) {
                g_savedTrail.pendingRestore = false;
                g_savedTrail.p1.clear();
                g_savedTrail.p2.clear();
            }
            this->scheduleUpdate();
            return true;
        }

        void cleanup() override {
            this->unscheduleUpdate();
            if (g_lastOverlay == this) {
                g_lastLayer = nullptr;
                g_lastOverlay = nullptr;
            }
            if (m_vbo != 0) {
                glDeleteBuffers(1, &m_vbo);
                m_vbo = 0;
            }
            m_gameLayer = nullptr;
            m_waveSolids.clear();
            m_staticItems.clear();
            m_staticPolys.clear();
            m_dynamicItems.clear();
            m_bucketOffsets.clear();
            CCNode::cleanup();
        }

        void onResetLevel() {
            m_p1State.reset();
            m_p2State.reset();
            m_deathLogArmed = false;
            m_lastLevelTime = 0.0;
            m_stencilQueryAge = 0;
        }

        void onBeforeTeleport(PlayerObject* p) {
            if (!m_gameLayer || !p || p->m_isDead) return;
            auto* editor = typeinfo_cast<LevelEditorLayer*>(m_gameLayer);
            bool isEditor = (editor != nullptr);
            bool isEditMode = isEditor && !checkEditorPlaying(editor);
            if (!m_cfg.enabled || !m_cfg.showTrail || isEditMode) return;
            if (p == m_gameLayer->m_player1) {
                m_p1State.recordTeleportEndpoint(p, false, isEditor, m_cfg.trailLength);
            } else if (p == m_gameLayer->m_player2 && m_gameLayer->m_gameState.m_isDualMode) {
                m_p2State.recordTeleportEndpoint(p, false, isEditor, m_cfg.trailLength);
            }
        }

        void onAfterTeleport(PlayerObject* p) {
            if (!m_gameLayer || !p || p->m_isDead) return;
            auto* editor = typeinfo_cast<LevelEditorLayer*>(m_gameLayer);
            bool isEditor = (editor != nullptr);
            bool isEditMode = isEditor && !checkEditorPlaying(editor);
            if (!m_cfg.enabled || !m_cfg.showTrail || isEditMode) return;
            if (p == m_gameLayer->m_player1) {
                m_p1State.recordTeleportEndpoint(p, true, isEditor, m_cfg.trailLength);
            } else if (p == m_gameLayer->m_player2 && m_gameLayer->m_gameState.m_isDualMode) {
                m_p2State.recordTeleportEndpoint(p, true, isEditor, m_cfg.trailLength);
            }
        }

        static inline void setSpriteOpacityIfNeeded(CCNodeRGBA* node, GLubyte alpha) {
            if (node && node->getOpacity() != alpha) {
                node->setOpacity(alpha);
            }
        }

        void setPlayerVisibility(PlayerObject* p, bool hide) {
            if (!p) return;
            GLubyte alpha = hide ? 0 : 255;
            setSpriteOpacityIfNeeded(p, alpha);
            setSpriteOpacityIfNeeded(p->m_iconSprite, alpha);
            setSpriteOpacityIfNeeded(p->m_iconSpriteSecondary, alpha);
            setSpriteOpacityIfNeeded(p->m_iconSpriteWhitener, alpha);
            setSpriteOpacityIfNeeded(p->m_iconGlow, alpha);
            setSpriteOpacityIfNeeded(p->m_vehicleSprite, alpha);
            setSpriteOpacityIfNeeded(p->m_vehicleSpriteSecondary, alpha);
            setSpriteOpacityIfNeeded(p->m_vehicleGlow, alpha);
            setSpriteOpacityIfNeeded(p->m_robotSprite, alpha);
            setSpriteOpacityIfNeeded(p->m_spiderSprite, alpha);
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

        void stepPlayers(float dt) {
            if (!m_gameLayer) return;
            syncConfigIfNeeded();
            float safeDt = std::clamp(dt, 0.f, 0.05f);
            m_hotClock += safeDt;
            if (m_deathLogArmed) {
                PlayerObject* pd = (m_deathLogPlayer == 2) ? m_gameLayer->m_player2 : m_gameLayer->m_player1;
                if (!pd || !pd->m_isDead) m_deathLogArmed = false;
            }

            auto* editor = typeinfo_cast<LevelEditorLayer*>(m_gameLayer);
            bool isEditor = (editor != nullptr);
            bool isEditMode = isEditor && !checkEditorPlaying(editor);
            if (isEditor) {
                bool isPlaying = !isEditMode;
                if (isPlaying && !m_wasEditorPlaying) {
                    onResetLevel();
                }
                m_wasEditorPlaying = isPlaying;
            }

            double levelTime = getLevelTimeSafe(m_gameLayer);
            if (levelTime >= 0.0) {
                if (m_lastLevelTime >= 0.0 && levelTime + 0.05 < m_lastLevelTime) {
                    onResetLevel();
                }
                m_lastLevelTime = levelTime;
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

        void stepFromGameLayer(float dt) {
            m_steppedThisFrame = true;
            stepPlayers(dt);
        }

        void update(float dt) override {
            if (!m_gameLayer) return;
            if (m_steppedThisFrame) {
                m_steppedThisFrame = false;
                return;
            }
            stepPlayers(dt);
        }

        static inline CCPoint getPlayerDot(PlayerObject* p) {
            if (!p) return ccp(0.f, 0.f);
            auto pr = p->getObjectRect();
            if (pr.size.width > 0.f && pr.size.height > 0.f) {
                return ccp(pr.getMidX(), pr.getMidY());
            }
            return p->getRealPosition();
        }

        inline void noteDeathLog(ZoneLayer layer, ObjKind kind, GameObject* obj, float edgeDist) {
            if (!m_cfg.deathLog || !m_deathLogArmed) return;
            int want = m_deathLogPlayer;
            bool matches =
                (want == 1 && (layer == LayerHazardP1 || layer == LayerSolidP1)) ||
                (want == 2 && (layer == LayerHazardP2 || layer == LayerSolidP2));
            if (!matches) return;
            if (edgeDist < m_deathLogBestDist) {
                m_deathLogBestDist = edgeDist;
                m_deathLogFound = true;
                m_deathLogObjID = obj ? obj->m_objectID : 0;
                m_deathLogKind = static_cast<int>(kind);
            }
        }

        void finishDeathLog(bool dead) {
            if (!m_deathLogArmed) return;
            if (!dead) {
                m_deathLogArmed = false;
                return;
            }
            std::string path = saveDirJoin(Mod::get()->getSaveDir(), "/death_log.csv");
            FILE* f = nullptr;
#if defined(_WIN32) || defined(_MSC_VER)
            if (fopen_s(&f, path.c_str(), "a") != 0) f = nullptr;
#else
            f = std::fopen(path.c_str(), "a");
#endif
            if (f) {
                if (std::ftell(f) == 0) {
                    std::fprintf(f, "time,player,objectID,zoneKind,distToEdge,inside\n");
                }
                if (m_deathLogFound) {
                    std::fprintf(f, "%.3f,%d,%d,%d,%.3f,1\n",
                        static_cast<double>(m_hotClock), m_deathLogPlayer,
                        m_deathLogObjID, m_deathLogKind,
                        static_cast<double>(m_deathLogBestDist));
                } else {
                    std::fprintf(f, "%.3f,%d,0,0,-1.000,0\n",
                        static_cast<double>(m_hotClock), m_deathLogPlayer);
                }
                std::fclose(f);
            }
            m_deathLogArmed = false;
        }

        void rebuildStackedSet() {
            int const k = static_cast<int>(m_waveSolids.size());
            if (k < 2) return;
            std::sort(m_waveSolids.begin(), m_waveSolids.end(),
                [](WaveSolidItem const& a, WaveSolidItem const& b) {
                    return a.minX < b.minX;
                });
            for (int i = 0; i < k; i++) {
                WaveSolidItem& A = m_waveSolids[static_cast<size_t>(i)];
                float const limitX = A.maxX - 0.5f;
                for (int j = i + 1; j < k; j++) {
                    WaveSolidItem& B = m_waveSolids[static_cast<size_t>(j)];
                    if (B.minX >= limitX) break;
                    float oy = std::min(A.maxY, B.maxY) - std::max(A.minY, B.minY);
                    if (oy <= 0.5f) continue;
                    if (A.isAxisRect && B.isAxisRect) {
                        A.stacked = true;
                        B.stacked = true;
                    } else if (A.nPoly >= 3 && B.nPoly >= 3 &&
                               convexPolysOverlap(A.poly, A.nPoly, B.poly, B.nPoly)) {
                        A.stacked = true;
                        B.stacked = true;
                    }
                }
            }
        }

        // Единый высокоскоростной эмиттер геометрии (без хеш-таблиц и лишних аллокаций)
        void emitZoneDirect(
            GameObject* obj,
            ObjKind kind,
            ShapeType shape,
            float minX, float minY, float maxX, float maxY,
            float cx, float cy, float radius,
            CCPoint const* basePoly, int nBase,
            HullCacheSlot* hullSlot,
            ZoneLayer layer,
            PlayerMorphState const& st,
            bool fixRadius,
            CCPoint dot1,
            CCPoint const* dot2,
            ZonePalette const& pal,
            bool stackedWave = false
        ) {
            auto& fillBuf = m_fillVerts[layer];
            auto& outBuf  = m_outlineVerts[layer];
            size_t const startVerts = fillBuf.size() + outBuf.size() + m_hotVerts.size();

            ccColor4B fillCol = pal.fill;
            ccColor4B outCol  = pal.out;
            if ((kind == ObjKind::Solid || kind == ObjKind::SlopeSolid) && st.isWave) {
                ccColor3B base = stackedWave ? pal.walkRGB : pal.lethalRGB;
                fillCol = { base.r, base.g, base.b, pal.fill.a };
                outCol = {
                    static_cast<GLubyte>(std::min(255, base.r + 55)),
                    static_cast<GLubyte>(std::min(255, base.g + 55)),
                    static_cast<GLubyte>(std::min(255, base.b + 55)),
                    pal.out.a
                };
            }

            if (m_cfg.proximityHeat && fillCol.a > 0) {
                float dx = dot1.x - cx;
                float dy = dot1.y - cy;
                float d2 = dx * dx + dy * dy;
                if (dot2) {
                    float dx2 = dot2->x - cx;
                    float dy2 = dot2->y - cy;
                    d2 = std::min(d2, dx2 * dx2 + dy2 * dy2);
                }
                float heat = (d2 >= 810000.f)
                    ? 0.45f
                    : std::clamp(1.f - std::sqrt(d2) * (1.f / 900.f), 0.45f, 1.f);
                fillCol.a = static_cast<GLubyte>(fillCol.a * heat);
            }

            float exHW = 0.f, exHH = 0.f;
            computeZoneExpansion(kind, st, exHW, exHH);

            bool const doOut = m_cfg.zoneOutline && outCol.a > 0 && m_cfg.outlineWidth > 0.01f;
            bool const doFill = (fillCol.a > 0) || (m_useStencil && doOut);
            bool const wantHotOrLog = m_cfg.hotZoneHighlight || m_deathLogArmed;
            constexpr float kHotSlack = 1.5f;

            float ow = 0.f;
            if (doOut) {
                if (kind == ObjKind::EditorTriggerBox) {
                    ow = m_cfg.outlineWidth;
                } else {
                    float maxOw = std::min(exHW, exHH) * 0.85f;
                    ow = (maxOw > 0.01f) ? std::min(m_cfg.outlineWidth, maxOw) : m_cfg.outlineWidth;
                }
            }

            if (shape == ShapeType::Rect) {
                if (kind == ObjKind::EditorTriggerBox) {
                    if (doFill) {
                        pushQuad(fillBuf, minX, minY, maxX, maxY, fillCol);
                    }
                    if (doOut) {
                        if (m_useStencil) {
                            pushQuad(outBuf, minX - ow, minY - ow, maxX + ow, maxY + ow, outCol);
                        } else {
                            pushHollowQuad(outBuf, minX - ow, minY - ow, maxX + ow, maxY + ow, minX, minY, maxX, maxY, outCol);
                        }
                    }
                } else {
                    float ox0 = minX - exHW;
                    float oy0 = minY - exHH;
                    float ox1 = maxX + exHW;
                    float oy1 = maxY + exHH;
                    if (doOut) {
                        float fillHW = std::max(0.f, exHW - ow);
                        float fillHH = std::max(0.f, exHH - ow);
                        float ix0 = minX - fillHW;
                        float iy0 = minY - fillHH;
                        float ix1 = maxX + fillHW;
                        float iy1 = maxY + fillHH;
                        if (doFill) {
                            pushQuad(fillBuf, ix0, iy0, ix1, iy1, fillCol);
                        }
                        if (m_useStencil) {
                            pushQuad(outBuf, ox0, oy0, ox1, oy1, outCol);
                        } else {
                            pushHollowQuad(outBuf, ox0, oy0, ox1, oy1, ix0, iy0, ix1, iy1, outCol);
                        }
                    } else if (doFill) {
                        pushQuad(fillBuf, ox0, oy0, ox1, oy1, fillCol);
                    }

                    if (wantHotOrLog) {
                        auto inRectSlack = [&](CCPoint const& p) {
                            return p.x >= ox0 - kHotSlack && p.x <= ox1 + kHotSlack &&
                                   p.y >= oy0 - kHotSlack && p.y <= oy1 + kHotSlack;
                        };
                        bool n1 = inRectSlack(dot1);
                        bool n2 = dot2 && inRectSlack(*dot2);
                        if (n1 || n2) {
                            auto checkExact = [&](CCPoint const& p) {
                                if (p.x >= ox0 - 0.02f && p.x <= ox1 + 0.02f &&
                                    p.y >= oy0 - 0.02f && p.y <= oy1 + 0.02f) {
                                    float dist = std::max(0.f, std::min({ p.x - ox0, ox1 - p.x, p.y - oy0, oy1 - p.y }));
                                    noteDeathLog(layer, kind, obj, dist);
                                }
                            };
                            if (n1) checkExact(dot1);
                            if (n2) checkExact(*dot2);
                            if (m_cfg.hotZoneHighlight) {
                                pushQuad(m_hotVerts, ox0, oy0, ox1, oy1, ccColor4B{ 255, 255, 255, 255 });
                            }
                        }
                    }
                }
            } else if (shape == ShapeType::Circle) {
                CCPoint center = ccp(cx, cy);
                float const cr = std::max(0.f, radius);
                if (fixRadius) {
                    // В GD 2.2 (m_fixRadiusCollision = true) столкновение с кругом
                    // проверяется строго как круг-круг:
                    // ccpDistance(playerPos, objRealPos) <= playerWidth * 0.5f + objRadius.
                    float const zoneR = cr + exHW;
                    float const innerR = std::max(0.f, zoneR - ow);
                    if (doOut) {
                        if (doFill) emitFilledCircle(fillBuf, center, innerR, fillCol);
                        if (m_useStencil) emitFilledCircle(outBuf, center, zoneR, outCol);
                        else emitHollowCircle(outBuf, center, innerR, zoneR, outCol);
                    } else if (doFill) {
                        emitFilledCircle(fillBuf, center, zoneR, fillCol);
                    }

                    if (wantHotOrLog) {
                        float const rSlack = zoneR + kHotSlack;
                        float const rSlack2 = rSlack * rSlack;
                        float const d1_2 = ccpDistanceSQ(dot1, center);
                        float const d2_2 = dot2 ? ccpDistanceSQ(*dot2, center) : 1e18f;
                        if (d1_2 <= rSlack2 || d2_2 <= rSlack2) {
                            float const r2 = zoneR * zoneR;
                            if (d1_2 <= r2) noteDeathLog(layer, kind, obj, zoneR - std::sqrt(d1_2));
                            if (dot2 && d2_2 <= r2) noteDeathLog(layer, kind, obj, zoneR - std::sqrt(d2_2));
                            if (m_cfg.hotZoneHighlight) {
                                emitFilledCircle(m_hotVerts, center, zoneR, ccColor4B{ 255, 255, 255, 255 });
                            }
                        }
                    }
                } else {
                    if (doOut) {
                        if (doFill) {
                            emitFilledRoundedBox(
                                fillBuf, center,
                                exHW, exHH,
                                std::max(0.f, cr - ow), fillCol
                            );
                        }
                        if (m_useStencil) {
                            emitFilledRoundedBox(outBuf, center, exHW, exHH, cr, outCol);
                        } else {
                            emitHollowRoundedBox(
                                outBuf, center, exHW, exHH,
                                std::max(0.f, cr - ow), cr, outCol
                            );
                        }
                    } else if (doFill) {
                        emitFilledRoundedBox(fillBuf, center, exHW, exHH, cr, fillCol);
                    }

                    if (wantHotOrLog) {
                        float const padX = exHW + cr + kHotSlack;
                        float const padY = exHH + cr + kHotSlack;
                        bool const near1 = std::abs(dot1.x - cx) <= padX && std::abs(dot1.y - cy) <= padY;
                        bool const near2 = dot2 && std::abs(dot2->x - cx) <= padX && std::abs(dot2->y - cy) <= padY;
                        if (near1 || near2) {
                            float sd1 = 1e18f;
                            float sd2 = 1e18f;
                            if (near1) sd1 = signedDistRoundedBox(dot1, center, exHW, exHH, cr);
                            if (near2) sd2 = signedDistRoundedBox(*dot2, center, exHW, exHH, cr);
                            if (sd1 <= kHotSlack || sd2 <= kHotSlack) {
                                if (sd1 <= 0.f) noteDeathLog(layer, kind, obj, -sd1);
                                if (sd2 <= 0.f) noteDeathLog(layer, kind, obj, -sd2);
                                if (m_cfg.hotZoneHighlight) {
                                    emitFilledRoundedBox(
                                        m_hotVerts, center, exHW, exHH, cr,
                                        ccColor4B{ 255, 255, 255, 255 }
                                    );
                                }
                            }
                        }
                    }
                }            } else {
                // OBB или Slope
                CCPoint localOuter[16];
                CCPoint localInner[16];
                CCPoint const* outerHull = localOuter;
                CCPoint const* innerHull = localInner;
                int nOuter = 0;
                int nInner = 0;

                if (hullSlot &&
                    std::abs(hullSlot->exHW - exHW) < 0.01f &&
                    std::abs(hullSlot->exHH - exHH) < 0.01f &&
                    (!doOut || (hullSlot->hasInner && std::abs(hullSlot->ow - ow) < 0.005f))) {
                    outerHull = hullSlot->outer;
                    nOuter = hullSlot->nOuter;
                    if (doOut) {
                        innerHull = hullSlot->inner;
                        nInner = hullSlot->nInner;
                    }
                } else {
                    nOuter = computeBoxMinkowskiHull(basePoly, nBase, exHW, exHH, localOuter);
                    if (doOut && nOuter >= 3) {
                        if (m_useStencil) {
                            nInner = computeBoxMinkowskiHull(
                                basePoly, nBase,
                                std::max(0.f, exHW - ow),
                                std::max(0.f, exHH - ow),
                                localInner
                            );
                        } else {
                            computeInwardInsetPoly(localOuter, nOuter, ow, localInner);
                            nInner = nOuter;
                        }
                    }
                    if (hullSlot) {
                        hullSlot->exHW = exHW;
                        hullSlot->exHH = exHH;
                        hullSlot->ow = ow;
                        hullSlot->hasInner = doOut;
                        hullSlot->nOuter = static_cast<uint8_t>(nOuter);
                        hullSlot->nInner = static_cast<uint8_t>(nInner);
                        for (int i = 0; i < nOuter; i++) hullSlot->outer[i] = localOuter[i];
                        for (int i = 0; i < nInner; i++) hullSlot->inner[i] = localInner[i];
                    }
                }

                if (nOuter >= 3) {
                    if (doOut) {
                        if (doFill && nInner >= 3) {
                            pushConvexFan(fillBuf, innerHull, nInner, fillCol);
                        }
                        if (m_useStencil) {
                            pushConvexFan(outBuf, outerHull, nOuter, outCol);
                        } else if (nInner == nOuter) {
                            pushHollowConvexRing(outBuf, outerHull, innerHull, nOuter, outCol);
                        }
                    } else if (doFill) {
                        pushConvexFan(fillBuf, outerHull, nOuter, fillCol);
                    }

                    if (wantHotOrLog) {
                        float ax0 = minX - exHW - kHotSlack;
                        float ay0 = minY - exHH - kHotSlack;
                        float ax1 = maxX + exHW + kHotSlack;
                        float ay1 = maxY + exHH + kHotSlack;
                        bool near1 = (dot1.x >= ax0 && dot1.x <= ax1 && dot1.y >= ay0 && dot1.y <= ay1);
                        bool near2 = dot2 && (dot2->x >= ax0 && dot2->x <= ax1 && dot2->y >= ay0 && dot2->y <= ay1);
                        if (near1 || near2) {
                            bool exact1 = near1 && pointInConvexPolygon(dot1, outerHull, nOuter);
                            bool exact2 = near2 && pointInConvexPolygon(*dot2, outerHull, nOuter);
                            bool in = exact1 || exact2 ||
                                      (near1 && pointInConvexPolygon(dot1, outerHull, nOuter, kHotSlack)) ||
                                      (near2 && pointInConvexPolygon(*dot2, outerHull, nOuter, kHotSlack));
                            if (in) {
                                if (exact1) noteDeathLog(layer, kind, obj, minEdgeDistance(dot1, outerHull, nOuter));
                                if (exact2) noteDeathLog(layer, kind, obj, minEdgeDistance(*dot2, outerHull, nOuter));
                                if (m_cfg.hotZoneHighlight) {
                                    pushConvexFan(m_hotVerts, outerHull, nOuter, ccColor4B{ 255, 255, 255, 255 });
                                }
                            }
                        }
                    }
                }
            }

            size_t const endVerts = fillBuf.size() + outBuf.size() + m_hotVerts.size();
            m_curZoneVerts += (endVerts - startVerts);
        }

        void rebuildSpatialIndexIfNeeded(bool isEditor, bool isEditMode) {
            CCArray* objects = m_gameLayer ? m_gameLayer->m_objects : nullptr;
            if (!objects) {
                m_spatialBuilt = false;
                m_staticItems.clear();
                m_staticPolys.clear();
                m_dynamicItems.clear();
                m_bucketOffsets.clear();
                return;
            }
            unsigned int count = objects->count();
            if (m_spatialBuilt &&
                m_spatialObjectsPtr == objects &&
                m_spatialObjCount == count &&
                m_spatialWasEditMode == isEditMode &&
                m_spatialWasEditor == isEditor) {
                return;
            }

            m_spatialBuilt = true;
            m_spatialObjectsPtr = objects;
            m_spatialObjCount = count;
            m_spatialWasEditMode = isEditMode;
            m_spatialWasEditor = isEditor;
            m_staticItems.clear();
            m_staticPolys.clear();
            m_dynamicItems.clear();
            m_bucketOffsets.clear();
            m_minBucket = 0;
            m_numBuckets = 0;

            if (count == 0) return;

            if (isEditMode) {
                m_dynamicItems.reserve(count / 4 + 64);
                for (auto* obj : CCArrayExt<GameObject*>(objects)) {
                    if (!obj) continue;
                    if (obj == m_gameLayer->m_player1 || obj == m_gameLayer->m_player2) continue;
                    if (classifyObjectBase(obj, isEditor) == ObjKind::None) continue;
                    m_dynamicItems.push_back(obj);
                }
                return;
            }

            struct TempStatic {
                StaticSpatialItem item;
                int bucket;
            };
            std::vector<TempStatic> temp;
            temp.reserve(count / 4 + 64);
            m_dynamicItems.reserve(256);

            int minB = 0x7fffffff;
            int maxB = -0x7fffffff;

            for (auto* obj : CCArrayExt<GameObject*>(objects)) {
                if (!obj) continue;
                if (obj == m_gameLayer->m_player1 || obj == m_gameLayer->m_player2) continue;
                ObjKind kind = classifyObjectBase(obj, isEditor);
                if (kind == ObjKind::None) continue;

                if (getGroupCountSafe(obj) > 0) {
                    m_dynamicItems.push_back(obj);
                    continue;
                }

                CCRect r = obj->getObjectRect();
                if (!std::isfinite(r.origin.x) || !std::isfinite(r.origin.y) ||
                    !std::isfinite(r.size.width) || !std::isfinite(r.size.height)) {
                    continue;
                }

                StaticSpatialItem item{};
                item.obj = obj;
                item.kind = kind;
                item.minX = r.getMinX();
                item.minY = r.getMinY();
                item.maxX = r.getMaxX();
                item.maxY = r.getMaxY();
                item.cx = r.getMidX();
                item.cy = r.getMidY();

                bool isSlope = (kind == ObjKind::SlopeHazard || kind == ObjKind::SlopeSolid);
                float rad = isSlope ? 0.f : obj->getObjectRadius();

                if (isSlope) {
                    StaticPolyEntry pe{};
                    getSlopeTriangle(obj, r, pe.base);
                    pe.nBase = 3;
                    item.shape = ShapeType::Slope;
                    item.minX = std::min({ pe.base[0].x, pe.base[1].x, pe.base[2].x });
                    item.maxX = std::max({ pe.base[0].x, pe.base[1].x, pe.base[2].x });
                    item.minY = std::min({ pe.base[0].y, pe.base[1].y, pe.base[2].y });
                    item.maxY = std::max({ pe.base[0].y, pe.base[1].y, pe.base[2].y });
                    item.cx = (item.minX + item.maxX) * 0.5f;
                    item.cy = (item.minY + item.maxY) * 0.5f;
                    item.polyIdx = static_cast<uint32_t>(m_staticPolys.size());
                    m_staticPolys.push_back(pe);
                } else if (rad > 0.f && std::isfinite(rad)) {
                    CCPoint center = obj->getRealPosition();
                    if (!isFinitePoint(center)) continue;
                    item.shape = ShapeType::Circle;
                    item.cx = center.x;
                    item.cy = center.y;
                    item.radius = rad;
                    item.minX = center.x - rad;
                    item.maxX = center.x + rad;
                    item.minY = center.y - rad;
                    item.maxY = center.y + rad;
                } else if (checkShouldUseOuterOb(obj)) {
                    StaticPolyEntry pe{};
                    if (!tryGetObjectOBBCorners(obj, pe.base) || !isValidQuad(pe.base)) {
                        pe.base[0] = ccp(r.getMinX(), r.getMinY());
                        pe.base[1] = ccp(r.getMaxX(), r.getMinY());
                        pe.base[2] = ccp(r.getMaxX(), r.getMaxY());
                        pe.base[3] = ccp(r.getMinX(), r.getMaxY());
                    }
                    pe.nBase = 4;
                    item.shape = ShapeType::OBB;
                    item.minX = std::min({ pe.base[0].x, pe.base[1].x, pe.base[2].x, pe.base[3].x });
                    item.maxX = std::max({ pe.base[0].x, pe.base[1].x, pe.base[2].x, pe.base[3].x });
                    item.minY = std::min({ pe.base[0].y, pe.base[1].y, pe.base[2].y, pe.base[3].y });
                    item.maxY = std::max({ pe.base[0].y, pe.base[1].y, pe.base[2].y, pe.base[3].y });
                    item.cx = (item.minX + item.maxX) * 0.5f;
                    item.cy = (item.minY + item.maxY) * 0.5f;
                    item.polyIdx = static_cast<uint32_t>(m_staticPolys.size());
                    m_staticPolys.push_back(pe);
                } else {
                    if (r.size.width <= 0.f || r.size.height <= 0.f) {
                        // Объект мог ещё не инициализировать rect — оставим в динамических
                        m_dynamicItems.push_back(obj);
                        continue;
                    }
                    item.shape = ShapeType::Rect;
                }

                int b = static_cast<int>(std::floor(item.cx / kBucketSize));
                minB = std::min(minB, b);
                maxB = std::max(maxB, b);
                temp.push_back({ item, b });
            }

            if (temp.empty() || minB > maxB) return;
            int span = maxB - minB + 1;
            if (span > 2000000) {
                m_dynamicItems.reserve(m_dynamicItems.size() + temp.size());
                for (auto const& it : temp) m_dynamicItems.push_back(it.item.obj);
                m_staticPolys.clear();
                return;
            }

            m_minBucket = minB;
            m_numBuckets = span;
            m_bucketOffsets.assign(static_cast<size_t>(span + 1), 0u);
            for (auto const& it : temp) {
                m_bucketOffsets[static_cast<size_t>(it.bucket - minB + 1)]++;
            }
            for (int i = 1; i <= span; i++) {
                m_bucketOffsets[static_cast<size_t>(i)] += m_bucketOffsets[static_cast<size_t>(i - 1)];
            }
            m_staticItems.resize(temp.size());
            std::vector<uint32_t> writePos = m_bucketOffsets;
            for (auto const& it : temp) {
                uint32_t idx = writePos[static_cast<size_t>(it.bucket - minB)]++;
                m_staticItems[idx] = it.item;
            }
        }

        static inline ccColor3B innerContrastColor(ccColor3B c) {
            int luma = (c.r * 299 + c.g * 587 + c.b * 114) / 1000;
            return (luma > 110) ? ccColor3B{ 15, 15, 20 } : ccColor3B{ 255, 255, 255 };
        }

        void emitTrailRibbon(
            PlayerMorphState const& st,
            ccColor3B color,
            float thickness,
            float baseAlpha,
            bool unlimited,
            CCRect const& view
        ) {
            if (st.trail.size() <= st.trailHead + 1) return;
            if (!unlimited && m_cfg.trailLength <= 0.01f) return;

            float const vMinX = view.getMinX();
            float const vMaxX = view.getMaxX();
            float const vMinY = view.getMinY();
            float const vMaxY = view.getMaxY();
            size_t const first = st.trailHead;
            size_t const count = st.trail.size() - first;
            float const invTrailLen = (!unlimited && m_cfg.trailLength > 0.01f) ? (1.f / m_cfg.trailLength) : 0.f;

            auto computeSegNormal = [&](size_t j) -> CCPoint {
                if (j + 1 >= count) return ccp(0.f, 0.f);
                auto const& sa = st.trail[first + j];
                auto const& sb = st.trail[first + j + 1];
                if (sb.breakBefore || !isFinitePoint(sa.pos) || !isFinitePoint(sb.pos)) {
                    return ccp(0.f, 0.f);
                }
                float dx = sb.pos.x - sa.pos.x;
                float dy = sb.pos.y - sa.pos.y;
                float len2 = dx * dx + dy * dy;
                if (len2 <= 1e-6f) return ccp(0.f, 0.f);
                float invLen = 1.f / std::sqrt(len2);
                return ccp(-dy * invLen, dx * invLen);
            };

            auto computeOffset = [&](CCPoint const& segPrev, CCPoint const& segCur, float t) -> CCPoint {
                float w = (t <= 0.f) ? 0.f : (unlimited ? thickness : (thickness * (0.35f + 0.65f * t)));
                bool hasA = (std::abs(segCur.x) + std::abs(segCur.y) > 0.001f);
                bool hasB = (std::abs(segPrev.x) + std::abs(segPrev.y) > 0.001f);
                if (hasA && hasB) {
                    CCPoint m = ccp(segCur.x + segPrev.x, segCur.y + segPrev.y);
                    float mlen2 = m.x * m.x + m.y * m.y;
                    if (mlen2 < 1e-6f) {
                        return ccp(segCur.x * w, segCur.y * w);
                    }
                    float invMLen = 1.f / std::sqrt(mlen2);
                    m.x *= invMLen;
                    m.y *= invMLen;
                    float d = std::max(0.35f, m.x * segCur.x + m.y * segCur.y);
                    float scale = w / d;
                    return ccp(m.x * scale, m.y * scale);
                }
                CCPoint n = hasA ? segCur : segPrev;
                return ccp(n.x * w, n.y * w);
            };

            size_t prevK = static_cast<size_t>(-2);
            CCPoint prevSegCur = ccp(0.f, 0.f);
            CCPoint prevSegNext = ccp(0.f, 0.f);
            CCPoint prevO2 = ccp(0.f, 0.f);

            for (size_t k = 0; k + 1 < count; ++k) {
                auto const& s1 = st.trail[first + k];
                auto const& s2 = st.trail[first + k + 1];
                if (s2.breakBefore) continue;
                CCPoint const& p1 = s1.pos;
                CCPoint const& p2 = s2.pos;
                if (!isFinitePoint(p1) || !isFinitePoint(p2)) continue;
                if (std::max(p1.x, p2.x) < vMinX || std::min(p1.x, p2.x) > vMaxX ||
                    std::max(p1.y, p2.y) < vMinY || std::min(p1.y, p2.y) > vMaxY) {
                    continue;
                }

                float t1 = 1.f;
                float t2 = 1.f;
                if (!unlimited) {
                    t1 = std::clamp(1.f - (st.trailClock - s1.time) * invTrailLen, 0.f, 1.f);
                    t2 = std::clamp(1.f - (st.trailClock - s2.time) * invTrailLen, 0.f, 1.f);
                    if (t1 <= 0.f && t2 <= 0.f) continue;
                }

                CCPoint segPrev, segCur, segNext, o1, o2;
                if (k == prevK + 1) {
                    segPrev = prevSegCur;
                    segCur  = prevSegNext;
                    o1      = prevO2;
                } else {
                    segPrev = (k > 0) ? computeSegNormal(k - 1) : ccp(0.f, 0.f);
                    segCur  = computeSegNormal(k);
                    o1      = computeOffset(segPrev, segCur, t1);
                }
                segNext = (k + 2 < count) ? computeSegNormal(k + 1) : ccp(0.f, 0.f);
                o2      = computeOffset(segCur, segNext, t2);

                prevK = k;
                prevSegCur = segCur;
                prevSegNext = segNext;
                prevO2 = o2;

                GLubyte a1 = static_cast<GLubyte>(baseAlpha * t1);
                GLubyte a2 = static_cast<GLubyte>(baseAlpha * t2);
                size_t const oldSize = m_fgVerts.size();
                m_fgVerts.resize(oldSize + 6);
                ColorVert* v = m_fgVerts.data() + oldSize;
                v[0] = { p1.x + o1.x, p1.y + o1.y, color.r, color.g, color.b, a1 };
                v[1] = { p1.x - o1.x, p1.y - o1.y, color.r, color.g, color.b, a1 };
                v[2] = { p2.x + o2.x, p2.y + o2.y, color.r, color.g, color.b, a2 };
                v[3] = { p1.x - o1.x, p1.y - o1.y, color.r, color.g, color.b, a1 };
                v[4] = { p2.x - o2.x, p2.y - o2.y, color.r, color.g, color.b, a2 };
                v[5] = { p2.x + o2.x, p2.y + o2.y, color.r, color.g, color.b, a2 };
            }
        }

        void emitPlayerPinpointDot(
            PlayerObject* p, ccColor3B outerColor, float cameraScale,
            float innerHW, float innerHH
        ) {
            if (!p) return;
            auto pr = p->getObjectRect();
            if (pr.size.width <= 0.f || pr.size.height <= 0.f) return;
            CCPoint center = ccp(pr.getMidX(), pr.getMidY());
            if (!isFinitePoint(center)) return;
            float boost = (cameraScale < 0.6f && cameraScale > 0.02f) ? (0.6f / cameraScale) : 1.f;
            boost = std::clamp(boost, 1.f, 2.5f);
            float outerR = m_cfg.dotSize * boost;
            float haloR  = outerR + (0.35f * boost);
            float innerR = std::max(0.25f * boost, outerR * m_cfg.pinpointRatio);
            ccColor3B ic = innerContrastColor(outerColor);
            emitFilledCircle(m_fgVerts, center, haloR, ccColor4B{ 0, 0, 0, 175 });
            emitFilledCircle(m_fgVerts, center, outerR, ccColor4B{ outerColor.r, outerColor.g, outerColor.b, 255 });
            emitFilledCircle(m_fgVerts, center, innerR, ccColor4B{ ic.r, ic.g, ic.b, 255 });
            if (m_cfg.showInnerBox && innerHW > 0.3f && innerHH > 0.3f) {
                float t = std::max(0.35f, 0.18f * boost);
                float x0 = center.x - innerHW;
                float x1 = center.x + innerHW;
                float y0 = center.y - innerHH;
                float y1 = center.y + innerHH;
                ccColor4B boxCol{ outerColor.r, outerColor.g, outerColor.b, 170 };
                pushHollowQuad(m_fgVerts, x0 - t, y0 - t, x1 + t, y1 + t, x0, y0, x1, y1, boxCol);
            }
        }

        void buildFrameGeometry() {
            for (int i = 0; i < LayerCount; i++) {
                m_fillVerts[i].clear();
                m_outlineVerts[i].clear();
            }
            m_fgVerts.clear();
            m_hotVerts.clear();
            m_curZoneVerts = 0;

            if (!m_gameLayer || !m_gameLayer->m_objectLayer) return;
            syncConfigIfNeeded();

            auto* editor = typeinfo_cast<LevelEditorLayer*>(m_gameLayer);
            bool isEditor = (editor != nullptr);
            bool isEditMode = isEditor && !checkEditorPlaying(editor);
            bool drawZones = shouldRenderZones(isEditor, isEditMode);
            syncPlayerOpacity(drawZones && m_cfg.hidePlayer && !isEditMode);
            if (!drawZones) return;

            // Проверяем stencil для текущего FBO ДО генерации вершин (чтобы при отсутствии stencil строить полые обводки)
            // glGetIntegerv(GL_FRAMEBUFFER_BINDING) — потенциальная точка
            // синхронизации с драйвером, поэтому опрашиваем не каждый кадр.
            // Рендертаргет посреди игровой сцены не меняется, а редкий кадр со
            // «старым» способом обводки визуально неотличим.
            bool prevStencil = m_useStencil;
            if (m_stencilQueryAge <= 0) {
                m_useStencil = queryCurrentFramebufferStencil(m_stencilBits);
                m_stencilQueryAge = 20;
            } else {
                m_stencilQueryAge--;
            }
            if (prevStencil != m_useStencil) {
                for (auto& pe : m_staticPolys) {
                    pe.slots[0].hasInner = false;
                    pe.slots[1].hasInner = false;
                }
            }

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
            if (!std::isfinite(minX) || !std::isfinite(maxX) || !std::isfinite(minY) || !std::isfinite(maxY)) return;
            CCRect view(minX, minY, maxX - minX, maxY - minY);
            float camScale = std::abs(objLayer->getScaleX());
            if (camScale < 0.001f || !std::isfinite(camScale)) camScale = 1.f;

            if (isEditMode && !m_p1State.initialized) {
                m_p1State.hazardHW = 15.f; m_p1State.hazardHH = 15.f;
                m_p1State.solidHW  = 4.5f; m_p1State.solidHH  = 4.5f;
                m_p1State.interHW  = 15.f; m_p1State.interHH  = 15.f;
                m_p1State.initialized = true;
            }

            bool hasDual = m_gameLayer->m_gameState.m_isDualMode && m_gameLayer->m_player2 && !isEditMode;
            bool asymHazard = hasDual && (
                std::abs(m_p1State.hazardHW - m_p2State.hazardHW) > 0.25f ||
                std::abs(m_p1State.hazardHH - m_p2State.hazardHH) > 0.25f
            );
            bool asymSolid = hasDual && (
                std::abs(m_p1State.solidHW - m_p2State.solidHW) > 0.25f ||
                std::abs(m_p1State.solidHH - m_p2State.solidHH) > 0.25f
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

            ZonePalette hazPal1 { makeCol(m_cfg.hazardColor, fillA),      brighten(m_cfg.hazardColor, outA),      m_cfg.hazardColor, m_cfg.hazardColor };
            ZonePalette solPal1 { makeCol(m_cfg.solidColor, fillA),       brighten(m_cfg.solidColor, outA),       m_cfg.hazardColor, m_cfg.solidColor };
            ZonePalette orbPal  { makeCol(m_cfg.orbColor, fillA),         brighten(m_cfg.orbColor, outA),         m_cfg.orbColor,    m_cfg.orbColor };
            ZonePalette intPal  { makeCol(m_cfg.interactiveColor, fillA), brighten(m_cfg.interactiveColor, outA), m_cfg.interactiveColor, m_cfg.interactiveColor };
            ZonePalette hazPal2 { makeCol(m_cfg.p2HazardColor, fillA),    brighten(m_cfg.p2HazardColor, outA),    m_cfg.p2HazardColor, m_cfg.p2HazardColor };
            ZonePalette solPal2 { makeCol(m_cfg.p2SolidColor, fillA),     brighten(m_cfg.p2SolidColor, outA),     m_cfg.p2HazardColor, m_cfg.p2SolidColor };

            constexpr float kBroadPad = 260.f;
            float broadMinX = minX - kBroadPad;
            float broadMaxX = maxX + kBroadPad;
            float broadMinY = minY - kBroadPad;
            float broadMaxY = maxY + kBroadPad;
            constexpr size_t kMaxZoneVerts = 240000;

            float maxInflate = std::max({
                m_p1State.hazardHW, m_p1State.solidHW, m_p1State.interHW,
                m_p2State.hazardHW, m_p2State.solidHW, 20.f
            });
            bool fixRadius = checkFixRadiusCollision(m_gameLayer);
            bool waveActive = m_p1State.isWave || (hasDual && m_p2State.isWave);
            uint32_t const kindMask = buildKindMask(m_cfg);
            m_waveSolids.clear();

            CCPoint dot1 = getPlayerDot(m_gameLayer->m_player1);
            CCPoint dot2 = hasDual ? getPlayerDot(m_gameLayer->m_player2) : dot1;
            CCPoint const* pDot2 = hasDual ? &dot2 : nullptr;
            bool dead1 = m_gameLayer->m_player1 && m_gameLayer->m_player1->m_isDead;
            bool dead2 = hasDual && m_gameLayer->m_player2 && m_gameLayer->m_player2->m_isDead;

            PlayerMorphState mergedInter = m_p1State;
            if (hasDual) {
                mergedInter.interHW = std::max(m_p1State.interHW, m_p2State.interHW);
                mergedInter.interHH = std::max(m_p1State.interHH, m_p2State.interHH);
            }

            bool const needZones = (fillA > 0 || (m_cfg.zoneOutline && outA > 0) || m_deathLogArmed);
            if (m_gameLayer->m_objects && needZones) {
                rebuildSpatialIndexIfNeeded(isEditor, isEditMode);

                auto dispatchItem = [&](
                    GameObject* obj,
                    ObjKind kind,
                    ShapeType shape,
                    float ix0, float iy0, float ix1, float iy1,
                    float cx, float cy, float rad,
                    CCPoint const* poly, int nPoly,
                    StaticPolyEntry* staticPE,
                    int32_t staticPolyIdx
                ) {
                    switch (kind) {
                        case ObjKind::Hazard:
                        case ObjKind::SlopeHazard:
                            emitZoneDirect(
                                obj, kind, shape, ix0, iy0, ix1, iy1, cx, cy, rad,
                                poly, nPoly, staticPE ? &staticPE->slots[0] : nullptr,
                                LayerHazardP1, m_p1State, fixRadius,
                                dot1, asymHazard ? nullptr : pDot2, hazPal1
                            );
                            if (asymHazard) {
                                emitZoneDirect(
                                    obj, kind, shape, ix0, iy0, ix1, iy1, cx, cy, rad,
                                    poly, nPoly, staticPE ? &staticPE->slots[1] : nullptr,
                                    LayerHazardP2, m_p2State, fixRadius,
                                    dot2, nullptr, hazPal2
                                );
                            }
                            break;
                        case ObjKind::Solid:
                        case ObjKind::SlopeSolid:
                            if (waveActive) {
                                WaveSolidItem ws{};
                                ws.obj = obj;
                                ws.kind = kind;
                                ws.shape = shape;
                                ws.minX = ix0; ws.minY = iy0; ws.maxX = ix1; ws.maxY = iy1;
                                ws.cx = cx; ws.cy = cy; ws.radius = rad;
                                ws.staticPolyIdx = staticPolyIdx;
                                if (shape == ShapeType::Slope || shape == ShapeType::OBB) {
                                    ws.nPoly = static_cast<uint8_t>(std::min(nPoly, 4));
                                    for (int p = 0; p < ws.nPoly; p++) ws.poly[p] = poly[p];
                                    ws.isAxisRect = false;
                                } else {
                                    ws.poly[0] = ccp(ix0, iy0);
                                    ws.poly[1] = ccp(ix1, iy0);
                                    ws.poly[2] = ccp(ix1, iy1);
                                    ws.poly[3] = ccp(ix0, iy1);
                                    ws.nPoly = 4;
                                    ws.isAxisRect = true;
                                }
                                m_waveSolids.push_back(ws);
                                break;
                            }
                            emitZoneDirect(
                                obj, kind, shape, ix0, iy0, ix1, iy1, cx, cy, rad,
                                poly, nPoly, staticPE ? &staticPE->slots[0] : nullptr,
                                LayerSolidP1, m_p1State, fixRadius,
                                dot1, asymSolid ? nullptr : pDot2, solPal1
                            );
                            if (asymSolid) {
                                emitZoneDirect(
                                    obj, kind, shape, ix0, iy0, ix1, iy1, cx, cy, rad,
                                    poly, nPoly, staticPE ? &staticPE->slots[1] : nullptr,
                                    LayerSolidP2, m_p2State, fixRadius,
                                    dot2, nullptr, solPal2
                                );
                            }
                            break;
                        case ObjKind::Orb:
                            emitZoneDirect(
                                obj, kind, shape, ix0, iy0, ix1, iy1, cx, cy, rad,
                                poly, nPoly, staticPE ? &staticPE->slots[0] : nullptr,
                                LayerOrb, mergedInter, fixRadius,
                                dot1, pDot2, orbPal
                            );
                            break;
                        case ObjKind::Interactive:
                        case ObjKind::EditorTriggerBox:
                            emitZoneDirect(
                                obj, kind, shape, ix0, iy0, ix1, iy1, cx, cy, rad,
                                poly, nPoly, staticPE ? &staticPE->slots[0] : nullptr,
                                LayerInteractive, mergedInter, fixRadius,
                                dot1, pDot2, intPal
                            );
                            break;
                        default:
                            break;
                    }
                };

                // 1. Быстрый проход по статическим объектам (без getObjectRect / getPosition / unordered_map)
                if (m_numBuckets > 0) {
                    int b0 = std::max(0, static_cast<int>(std::floor(broadMinX / kBucketSize)) - m_minBucket);
                    int b1 = std::min(m_numBuckets - 1, static_cast<int>(std::floor(broadMaxX / kBucketSize)) - m_minBucket);
                    if (b0 <= b1) {
                        uint32_t iStart = m_bucketOffsets[static_cast<size_t>(b0)];
                        uint32_t iEnd   = m_bucketOffsets[static_cast<size_t>(b1 + 1)];
                        for (uint32_t i = iStart; i < iEnd; ++i) {
                            if (m_curZoneVerts > kMaxZoneVerts) break;
                            StaticSpatialItem const& it = m_staticItems[i];
                            if ((kindMask & (1u << static_cast<uint8_t>(it.kind))) == 0) continue;
                            if (it.maxX + maxInflate < minX || it.minX - maxInflate > maxX ||
                                it.maxY + maxInflate < minY || it.minY - maxInflate > maxY) {
                                continue;
                            }
                            if (!isEditMode && it.obj->m_isGroupDisabled) continue;

                            StaticPolyEntry* pe = nullptr;
                            CCPoint const* poly = nullptr;
                            int nPoly = 0;
                            int32_t polyIdx = -1;
                            if (it.shape == ShapeType::OBB || it.shape == ShapeType::Slope) {
                                pe = &m_staticPolys[it.polyIdx];
                                poly = pe->base;
                                nPoly = pe->nBase;
                                polyIdx = static_cast<int32_t>(it.polyIdx);
                            }

                            dispatchItem(
                                it.obj, it.kind, it.shape,
                                it.minX, it.minY, it.maxX, it.maxY,
                                it.cx, it.cy, it.radius,
                                poly, nPoly, pe, polyIdx
                            );
                        }
                    }
                }

                // 2. Проход по динамическим объектам (только объекты с группами или режим редактирования)
                for (GameObject* obj : m_dynamicItems) {
                    if (m_curZoneVerts > kMaxZoneVerts) break;
                    if (!isEditMode && obj->m_isGroupDisabled) continue;

                    float px = obj->getPositionX();
                    float py = obj->getPositionY();
                    if (!std::isfinite(px) || !std::isfinite(py)) continue;
                    if (px < broadMinX || px > broadMaxX || py < broadMinY || py > broadMaxY) continue;

                    ObjKind kind = classifyObjectBase(obj, isEditor);
                    if (kind == ObjKind::None || (kindMask & (1u << static_cast<uint8_t>(kind))) == 0) continue;

                    CCRect r = obj->getObjectRect();
                    if (!std::isfinite(r.origin.x) || !std::isfinite(r.origin.y)) continue;
                    if (r.getMaxX() + maxInflate < minX || r.getMinX() - maxInflate > maxX ||
                        r.getMaxY() + maxInflate < minY || r.getMinY() - maxInflate > maxY) {
                        continue;
                    }

                    bool isSlope = (kind == ObjKind::SlopeHazard || kind == ObjKind::SlopeSolid);
                    float rad = isSlope ? 0.f : obj->getObjectRadius();
                    CCPoint dynPoly[4]{};

                    if (isSlope) {
                        getSlopeTriangle(obj, r, dynPoly);
                        float sx0 = std::min({ dynPoly[0].x, dynPoly[1].x, dynPoly[2].x });
                        float sx1 = std::max({ dynPoly[0].x, dynPoly[1].x, dynPoly[2].x });
                        float sy0 = std::min({ dynPoly[0].y, dynPoly[1].y, dynPoly[2].y });
                        float sy1 = std::max({ dynPoly[0].y, dynPoly[1].y, dynPoly[2].y });
                        dispatchItem(
                            obj, kind, ShapeType::Slope,
                            sx0, sy0, sx1, sy1, (sx0 + sx1) * 0.5f, (sy0 + sy1) * 0.5f, 0.f,
                            dynPoly, 3, nullptr, -1
                        );
                    } else if (rad > 0.f && std::isfinite(rad)) {
                        CCPoint center = obj->getRealPosition();
                        if (!isFinitePoint(center)) continue;
                        dispatchItem(
                            obj, kind, ShapeType::Circle,
                            center.x - rad, center.y - rad, center.x + rad, center.y + rad,
                            center.x, center.y, rad,
                            nullptr, 0, nullptr, -1
                        );
                    } else if (checkShouldUseOuterOb(obj)) {
                        if (!tryGetObjectOBBCorners(obj, dynPoly) || !isValidQuad(dynPoly)) {
                            dynPoly[0] = ccp(r.getMinX(), r.getMinY());
                            dynPoly[1] = ccp(r.getMaxX(), r.getMinY());
                            dynPoly[2] = ccp(r.getMaxX(), r.getMaxY());
                            dynPoly[3] = ccp(r.getMinX(), r.getMaxY());
                        }
                        float ox0 = std::min({ dynPoly[0].x, dynPoly[1].x, dynPoly[2].x, dynPoly[3].x });
                        float ox1 = std::max({ dynPoly[0].x, dynPoly[1].x, dynPoly[2].x, dynPoly[3].x });
                        float oy0 = std::min({ dynPoly[0].y, dynPoly[1].y, dynPoly[2].y, dynPoly[3].y });
                        float oy1 = std::max({ dynPoly[0].y, dynPoly[1].y, dynPoly[2].y, dynPoly[3].y });
                        dispatchItem(
                            obj, kind, ShapeType::OBB,
                            ox0, oy0, ox1, oy1, (ox0 + ox1) * 0.5f, (oy0 + oy1) * 0.5f, 0.f,
                            dynPoly, 4, nullptr, -1
                        );
                    } else {
                        if (r.size.width <= 0.f || r.size.height <= 0.f) continue;
                        dispatchItem(
                            obj, kind, ShapeType::Rect,
                            r.getMinX(), r.getMinY(), r.getMaxX(), r.getMaxY(),
                            r.getMidX(), r.getMidY(), 0.f,
                            nullptr, 0, nullptr, -1
                        );
                    }
                }
            }

            if (!m_waveSolids.empty()) {
                // Пересобираем набор «перекрывающихся» блоков только когда его
                // содержимое реально изменилось: раньше sort() выполнялся каждый
                // кадр, хотя при стоящей камере набор тот же самый.
                uint32_t waveStamp = 2166136261u;
                for (WaveSolidItem const& it : m_waveSolids) {
                    waveStamp = (waveStamp ^ static_cast<uint32_t>(static_cast<int32_t>(it.minX * 4.f))) * 16777619u;
                    waveStamp = (waveStamp ^ static_cast<uint32_t>(static_cast<int32_t>(it.maxY * 4.f))) * 16777619u;
                }
                if (!m_waveStackedBuilt || m_waveStamp != waveStamp ||
                    m_waveStampCount != m_waveSolids.size()) {
                    rebuildStackedSet();
                    m_waveStackedBuilt = true;
                    m_waveStamp = waveStamp;
                    m_waveStampCount = m_waveSolids.size();
                }
                auto emitWaveSolids = [&](
                    PlayerMorphState const& st, ZoneLayer layer, int slotIdx,
                    ZonePalette const& pal, CCPoint dt, CCPoint const* dt2
                ) {
                    for (int pass = 0; pass < 2; pass++) {
                        for (WaveSolidItem const& it : m_waveSolids) {
                            if (m_curZoneVerts > kMaxZoneVerts) return;
                            if ((pass == 0) != it.stacked) continue;
                            HullCacheSlot* slot = (it.staticPolyIdx >= 0)
                                ? &m_staticPolys[static_cast<size_t>(it.staticPolyIdx)].slots[slotIdx]
                                : nullptr;
                            emitZoneDirect(
                                it.obj, it.kind, it.shape,
                                it.minX, it.minY, it.maxX, it.maxY,
                                it.cx, it.cy, it.radius,
                                it.poly, it.nPoly, slot,
                                layer, st, fixRadius, dt, dt2, pal, it.stacked
                            );
                        }
                    }
                };
                emitWaveSolids(m_p1State, LayerSolidP1, 0, solPal1, dot1, asymSolid ? nullptr : pDot2);
                if (asymSolid) {
                    emitWaveSolids(m_p2State, LayerSolidP2, 1, solPal2, dot2, nullptr);
                }
            }

            if (m_deathLogArmed) {
                bool d = (m_deathLogPlayer == 2) ? dead2 : dead1;
                finishDeathLog(d);
            }

            if (m_cfg.showTrail) {
                float bigW   = std::max(0.35f, m_cfg.dotSize);
                float innerW = std::max(0.20f, m_cfg.dotSize * m_cfg.pinpointRatio);
                emitTrailRibbon(m_p1State, m_cfg.p1DotColor, bigW, 140.f, isEditor, view);
                emitTrailRibbon(m_p1State, innerContrastColor(m_cfg.p1DotColor), innerW, 235.f, isEditor, view);
                if (hasDual || (isEditMode && m_p2State.trail.size() > m_p2State.trailHead + 1)) {
                    emitTrailRibbon(m_p2State, m_cfg.p2DotColor, bigW, 140.f, isEditor, view);
                    emitTrailRibbon(m_p2State, innerContrastColor(m_cfg.p2DotColor), innerW, 235.f, isEditor, view);
                }
            }

            if (!isEditMode) {
                emitPlayerPinpointDot(
                    m_gameLayer->m_player1, m_cfg.p1DotColor, camScale,
                    m_p1State.solidHW, m_p1State.solidHH
                );
                if (hasDual) {
                    emitPlayerPinpointDot(
                        m_gameLayer->m_player2, m_cfg.p2DotColor, camScale,
                        m_p2State.solidHW, m_p2State.solidHH
                    );
                }
            }
        }

        void draw() override {
            if (!m_gameLayer || !this->isVisible()) return;
            buildFrameGeometry();

            struct DrawSlice {
                GLint first;
                GLsizei count;
            };
            DrawSlice fillSlice[LayerCount]{};
            DrawSlice outSlice[LayerCount]{};
            bool layerNonEmpty[LayerCount]{};
            bool anyZone = false;
            size_t totalVerts = 0;

            for (int i = 0; i < LayerCount; i++) {
                size_t fc = (m_fillVerts[i].size() / 3) * 3;
                size_t oc = (m_outlineVerts[i].size() / 3) * 3;
                if (fc > 0 || oc > 0) {
                    layerNonEmpty[i] = true;
                    anyZone = true;
                    totalVerts += fc + oc;
                }
            }
            size_t hotCount = (m_hotVerts.size() / 3) * 3;
            size_t fgCount  = (m_fgVerts.size() / 3) * 3;
            totalVerts += hotCount + fgCount;
            if (totalVerts == 0) return;

            // Не сжимаем буфер каждый кадр: resize вниз/вверх дёргает память,
            // а данные всё равно пишутся только в первые totalVerts вершин.
            if (m_gpuVerts.size() < totalVerts) m_gpuVerts.resize(totalVerts);
            size_t cursor = 0;

            auto appendSlice = [&](std::vector<ColorVert> const& src, size_t cnt) -> DrawSlice {
                if (cnt == 0) return { 0, 0 };
                std::memcpy(m_gpuVerts.data() + cursor, src.data(), cnt * sizeof(ColorVert));
                DrawSlice s{ static_cast<GLint>(cursor), static_cast<GLsizei>(cnt) };
                cursor += cnt;
                return s;
            };

            for (int i = 0; i < LayerCount; i++) {
                size_t fc = (m_fillVerts[i].size() / 3) * 3;
                size_t oc = (m_outlineVerts[i].size() / 3) * 3;
                fillSlice[i] = appendSlice(m_fillVerts[i], fc);
                outSlice[i]  = appendSlice(m_outlineVerts[i], oc);
            }

            DrawSlice hotSlice{};
            if (hotCount > 0) {
                float pulse = 0.5f + 0.5f * std::sin(m_hotClock * 9.f);
                GLubyte a = static_cast<GLubyte>(std::clamp(255.f * m_cfg.hotOpacity * (0.35f + 0.65f * pulse), 0.f, 255.f));
                for (size_t i = 0; i < hotCount; i++) m_hotVerts[i].a = a;
                hotSlice = appendSlice(m_hotVerts, hotCount);
            }
            DrawSlice fgSlice = appendSlice(m_fgVerts, fgCount);

            auto* shader = CCShaderCache::sharedShaderCache()->programForKey(kCCShader_PositionColor);
            if (!shader) return;
            shader->use();
            shader->setUniformsForBuiltins();

            if (m_vbo == 0) {
                glGenBuffers(1, &m_vbo);
                m_vboBytes = 0;
            }

            // Отвязываем чужой VAO перед привязкой VBO и настройкой атрибутов
            ccGLBindVAO(0);
            glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

            // Загружаем ровно столько байт, сколько нужно в этом кадре (без лишней переаллокации буфера)
            size_t const totalBytes = totalVerts * sizeof(ColorVert);
            // Раньше glBufferData вызывался с данными каждый кадр — драйвер
            // заново выделял память (и ждал предыдущий кадр). Теперь буфер
            // только «орфанится» (nullptr) и заливается через glBufferSubData:
            // ни перевыделения, ни синхронизации с GPU.
            if (totalBytes > m_vboBytes) {
                m_vboBytes = totalBytes + totalBytes / 2 + 4096;
            }
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(m_vboBytes), nullptr, GL_STREAM_DRAW);
            glBufferSubData(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(totalBytes), m_gpuVerts.data());

            ccGLEnableVertexAttribs(kCCVertexAttribFlag_Position | kCCVertexAttribFlag_Color);
            glVertexAttribPointer(
                kCCVertexAttrib_Position, 2, GL_FLOAT, GL_FALSE,
                sizeof(ColorVert), reinterpret_cast<void const*>(offsetof(ColorVert, x))
            );
            glVertexAttribPointer(
                kCCVertexAttrib_Color, 4, GL_UNSIGNED_BYTE, GL_TRUE,
                sizeof(ColorVert), reinterpret_cast<void const*>(offsetof(ColorVert, r))
            );

            // ГАРАНТИРОВАННОЕ включение альфа-блендинга (синхронизируем кеш Cocos2d-x + реальное состояние OpenGL)
            ccGLBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

            auto drawSlice = [](DrawSlice const& s) {
                if (s.count > 0) {
                    glDrawArrays(GL_TRIANGLES, s.first, s.count);
                }
            };

            if (anyZone) {
                if (m_useStencil) {
                    glEnable(GL_STENCIL_TEST);
                    glStencilMask(0xFF);
                    glClearStencil(0);
                    bool const multiRef = (m_stencilBits >= 4);
                    if (multiRef) {
                        glClear(GL_STENCIL_BUFFER_BIT);
                    }
                    GLint ref = 1;
                    bool const zeroFillAlpha = (m_cfg.zoneOpacity == 0);
                    for (int i = 0; i < LayerCount; i++) {
                        if (!layerNonEmpty[i]) continue;
                        if (!multiRef) {
                            glClear(GL_STENCIL_BUFFER_BIT);
                            ref = 1;
                        }
                        glStencilFunc(GL_NOTEQUAL, ref, 0xFF);
                        glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
                        if (fillSlice[i].count > 0) {
                            if (zeroFillAlpha) {
                                glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
                                drawSlice(fillSlice[i]);
                                glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                            } else {
                                drawSlice(fillSlice[i]);
                            }
                        }
                        drawSlice(outSlice[i]);
                        if (multiRef) ref++;
                    }
                    glStencilFunc(GL_ALWAYS, 0, 0xFF);
                    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
                    glDisable(GL_STENCIL_TEST);
                } else {
                    // Без stencil: fillSlice использует zoneOpacity, а outSlice — полая рамка без заливки центра
                    for (int i = 0; i < LayerCount; i++) {
                        if (!layerNonEmpty[i]) continue;
                        drawSlice(fillSlice[i]);
                        drawSlice(outSlice[i]);
                    }
                }
            }

            drawSlice(hotSlice);
            drawSlice(fgSlice);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
        }
    };

    inline IHOverlayNode* getExistingOverlay(GJBaseGameLayer* layer) {
        if (!layer || !layer->m_objectLayer) return nullptr;
        if (layer == g_lastLayer && g_lastOverlay && g_lastOverlay->m_gameLayer == layer) {
            return g_lastOverlay;
        }
        if (auto* child = layer->m_objectLayer->getChildByTag(kOverlayTag)) {
            if (auto* ov = dynamic_cast<IHOverlayNode*>(child)) {
                g_lastLayer = layer;
                g_lastOverlay = ov;
                return ov;
            }
        }
        return nullptr;
    }

    inline IHOverlayNode* ensureOverlay(GJBaseGameLayer* layer) {
        if (!layer || !layer->m_objectLayer) return nullptr;
        if (auto* existing = getExistingOverlay(layer)) {
            return existing;
        }
        auto* node = IHOverlayNode::create(layer);
        if (!node) return nullptr;
        node->setTag(kOverlayTag);
        layer->m_objectLayer->addChild(node, 99999);
        return node;
    }
}

$on_mod(Loaded) {
    installSettingListener();
}

class $modify(IHPlayerDeath, PlayerObject) {
    void playerDestroyed(bool noEffects) {
        PlayerObject::playerDestroyed(noEffects);
        GJBaseGameLayer* layer = nullptr;
        if (auto* pl = PlayLayer::get()) layer = pl;
        else if (auto* el = LevelEditorLayer::get()) layer = el;
        if (!layer) return;
        if (this != layer->m_player1 && this != layer->m_player2) return;
        auto* ov = ensureOverlay(layer);
        if (!ov) return;
        ov->syncConfigIfNeeded();
        if (!ov->m_cfg.deathLog) return;
        ov->m_deathLogArmed = true;
        ov->m_deathLogPlayer = (this == layer->m_player2) ? 2 : 1;
        ov->m_deathLogFound = false;
        ov->m_deathLogBestDist = 1e9f;
        ov->m_deathLogObjID = 0;
        ov->m_deathLogKind = 0;
    }
};

class $modify(IHBaseGameLayer, GJBaseGameLayer) {
    void update(float dt) {
        GJBaseGameLayer::update(dt);
        if (auto* ov = ensureOverlay(this)) {
            ov->stepFromGameLayer(dt);
        }
    }

    void resetLevelVariables() {
        GJBaseGameLayer::resetLevelVariables();
        if (auto* ov = getExistingOverlay(this)) {
            ov->onResetLevel();
        }
    }

    void teleportPlayer(TeleportPortalObject* portal, PlayerObject* player) {
        auto* ov = getExistingOverlay(this);
        if (ov && player) {
            ov->onBeforeTeleport(player);
        }
        GJBaseGameLayer::teleportPlayer(portal, player);
        if (ov && player) {
            ov->onAfterTeleport(player);
        }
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

    void resetLevelFromStart() {
        PlayLayer::resetLevelFromStart();
        if (auto* ov = ensureOverlay(this)) {
            ov->onResetLevel();
        }
    }
};

class $modify(IHPauseLayer, PauseLayer) {
    void onEdit(CCObject* sender) {
        if (auto* pl = PlayLayer::get()) {
            if (auto* ov = ensureOverlay(pl)) {
                auto const& t1 = ov->m_p1State.trail;
                if (ov->m_p1State.trailHead < t1.size()) {
                    g_savedTrail.p1.assign(
                        t1.begin() + static_cast<std::ptrdiff_t>(ov->m_p1State.trailHead),
                        t1.end()
                    );
                } else {
                    g_savedTrail.p1.clear();
                }
                g_savedTrail.p1Clock = ov->m_p1State.trailClock;

                auto const& t2 = ov->m_p2State.trail;
                if (ov->m_p2State.trailHead < t2.size()) {
                    g_savedTrail.p2.assign(
                        t2.begin() + static_cast<std::ptrdiff_t>(ov->m_p2State.trailHead),
                        t2.end()
                    );
                } else {
                    g_savedTrail.p2.clear();
                }
                g_savedTrail.p2Clock = ov->m_p2State.trailClock;
                g_savedTrail.pendingRestore = true;
            }
        }
        PauseLayer::onEdit(sender);
    }

    void onToggleIH(CCObject* sender) {
        auto* mod = Mod::get();
        bool next = !getBoolSettingSafe(mod, "enabled", true);
        if (hasSettingSafe(mod, "enabled")) {
            mod->setSettingValue<bool>("enabled", next);
        }
        g_settingsGeneration.fetch_add(1, std::memory_order_relaxed);
        if (auto* item = typeinfo_cast<CCMenuItemSpriteExtra*>(sender)) {
            if (auto* spr = ButtonSprite::create(
                "IH", "bigFont.fnt",
                next ? "GJ_button_01.png" : "GJ_button_06.png",
                0.8f
            )) {
                spr->setScale(0.7f);
                item->setNormalImage(spr);
            }
        }
        if (auto* pl = PlayLayer::get()) {
            if (auto* ov = ensureOverlay(pl)) {
                ov->syncConfigIfNeeded(true);
                if (!next) {
                    ov->syncPlayerOpacity(false);
                }
            }
        }
    }

    void customSetup() {
        PauseLayer::customSetup();
        auto* mod = Mod::get();
        if (!getBoolSettingSafe(mod, "pause-button", true)) return;
        bool en = getBoolSettingSafe(mod, "enabled", true);
        auto* spr = ButtonSprite::create(
            "IH", "bigFont.fnt",
            en ? "GJ_button_01.png" : "GJ_button_06.png",
            0.8f
        );
        if (!spr) return;
        spr->setScale(0.7f);
        auto* menu = CCMenu::create();
        if (!menu) return;
        menu->setPosition({ 0.f, 0.f });
        menu->setID("ih-toggle-menu"_spr);
        menu->setZOrder(1000);
        this->addChild(menu, 1000);
        auto* btn = CCMenuItemSpriteExtra::create(
            spr, this, menu_selector(IHPauseLayer::onToggleIH)
        );
        if (!btn) return;
        btn->setID("toggle-inversive-hitbox"_spr);
        btn->setPosition({ 34.f, 34.f });
        menu->addChild(btn);
    }
};
