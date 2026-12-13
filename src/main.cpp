#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/LevelEditorLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

using namespace geode::prelude;

namespace {
    constexpr float kPi = 3.14159265358979323846f;
    constexpr int kOverlayTag = 0x49484F56;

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
        std::array<float, kCircleSegs> circleCos{};
        std::array<float, kCircleSegs> circleSin{};
        TrigLUT() {
            for (int i = 0; i < kCircleSegs; i++) {
                float a = static_cast<float>(i) / kCircleSegs * 2.f * kPi;
                circleCos[i] = std::cos(a);
                circleSin[i] = std::sin(a);
            }
        }
    };

    TrigLUT const& getLUT() {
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

    template <typename T>
    T getSettingSafe(char const* key, T fallback) {
        auto* mod = Mod::get();
        if (!mod || !key) return fallback;
        static std::set<std::string> s_missing;
        std::string k(key);
        if (s_missing.count(k)) return fallback;
        if (!hasSettingSafe(mod, key)) {
            s_missing.insert(k);
            return fallback;
        }
        return mod->getSettingValue<T>(key);
    }

    template <typename T>
    std::string saveDirJoin(T const& dir, char const* rel) {
        if constexpr (requires { dir.string(); }) {
            return dir.string() + rel;
        } else {
            return std::string(dir) + rel;
        }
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
        int version = 0;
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
            version++;
            enabled          = getSettingSafe<bool>("enabled", true);
            pauseButton      = getSettingSafe<bool>("pause-button", true);
            onlyPractice     = getSettingSafe<bool>("only-practice", false);
            showOnDeath      = getSettingSafe<bool>("show-on-death", false);
            hidePlayer       = getSettingSafe<bool>("hide-player", true);
            zoneOpacity      = std::clamp(static_cast<int>(getSettingSafe<int64_t>("zone-opacity", 95)), 0, 255);
            zoneOutline      = getSettingSafe<bool>("zone-outline", true);
            outlineWidth     = static_cast<float>(getSettingSafe<double>("outline-width", 0.8));
            outlineOpacity   = std::clamp(static_cast<int>(getSettingSafe<int64_t>("outline-opacity", 200)), 0, 255);
            dotSize          = static_cast<float>(getSettingSafe<double>("dot-size", 1.8));
            pinpointRatio    = static_cast<float>(getSettingSafe<double>("pinpoint-ratio", 0.30));
            showTrail        = getSettingSafe<bool>("show-trail", true);
            trailLength      = static_cast<float>(getSettingSafe<double>("trail-length", 0.65));
            smoothMorph      = getSettingSafe<bool>("smooth-morph", true);
            morphSpeed       = static_cast<float>(getSettingSafe<double>("morph-speed", 14.0));
            showSolids       = getSettingSafe<bool>("show-solids", true);
            showInteractive  = getSettingSafe<bool>("show-interactive", true);
            showOrbs         = getSettingSafe<bool>("show-orbs", true);
            extraMargin      = static_cast<float>(getSettingSafe<double>("extra-margin", 120.0));
            hotZoneHighlight = getSettingSafe<bool>("hot-zone-highlight", true);
            hotOpacity       = std::clamp(static_cast<float>(getSettingSafe<double>("hot-opacity", 0.10)), 0.f, 0.25f);
            proximityHeat    = getSettingSafe<bool>("proximity-heat", false);
            showInnerBox     = getSettingSafe<bool>("show-inner-box", false);
            deathLog         = getSettingSafe<bool>("death-log", false);
            hazardColor      = getSettingSafe<ccColor3B>("hazard-color", ccColor3B{ 255, 40, 40 });
            solidColor       = getSettingSafe<ccColor3B>("solid-color", ccColor3B{ 45, 115, 255 });
            interactiveColor = getSettingSafe<ccColor3B>("interactive-color", ccColor3B{ 50, 235, 85 });
            orbColor         = getSettingSafe<ccColor3B>("orb-color", ccColor3B{ 15, 145, 55 });
            p1DotColor       = getSettingSafe<ccColor3B>("p1-dot-color", ccColor3B{ 255, 255, 255 });
            p2DotColor       = getSettingSafe<ccColor3B>("p2-dot-color", ccColor3B{ 255, 224, 32 });
            p2HazardColor    = getSettingSafe<ccColor3B>("p2-hazard-color", ccColor3B{ 216, 56, 255 });
            p2SolidColor     = getSettingSafe<ccColor3B>("p2-solid-color", ccColor3B{ 255, 146, 24 });
        }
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
    SavedEditorTrail g_savedTrail;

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
    int getSlopeDirectionSafe(T* obj) {
        if constexpr (requires { obj->m_slopeDirection; }) {
            return static_cast<int>(obj->m_slopeDirection);
        }
        return -1;
    }

    template <typename T>
    int getGroupCountSafe(T* obj) {
        if constexpr (requires { obj->m_groupCount; }) {
            return static_cast<int>(obj->m_groupCount);
        }
        return 1;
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
    bool checkShouldUseOuterOb(T* obj) {
        if constexpr (requires { obj->m_shouldUseOuterOb; }) {
            return obj->m_shouldUseOuterOb;
        }
        return false;
    }

    template <typename T>
    bool checkFixRadiusCollision(T* layer) {
        if constexpr (requires { layer->m_levelSettings->m_fixRadiusCollision; }) {
            if (layer->m_levelSettings) {
                return layer->m_levelSettings->m_fixRadiusCollision;
            }
        }
        return true;
    }

    template <typename T>
    double getLevelTimeSafe(T* layer) {
        if constexpr (requires { layer->m_gameState.m_levelTime; }) {
            return static_cast<double>(layer->m_gameState.m_levelTime);
        }
        return -1.0;
    }

    template <typename T>
    bool extractOBBCorners(T* obb, CCPoint out[4]) {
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
    bool tryGetObjectOBBCorners(T* obj, CCPoint out[4]) {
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

    inline CCPoint rotatePointAroundCW(CCPoint pt, CCPoint pivot, float rotXDeg, float rotYDeg) {
        float radX = rotXDeg * kPi / 180.f;
        float radY = rotYDeg * kPi / 180.f;
        float dx = pt.x - pivot.x;
        float dy = pt.y - pivot.y;
        return ccp(
            pivot.x + dx * std::cos(radY) + dy * std::sin(radX),
            pivot.y - dx * std::sin(radY) + dy * std::cos(radX)
        );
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

    template <int kMaxIn>
    int convexHull(CCPoint const (&pts)[kMaxIn], int n, CCPoint* hull, int maxOut = 16) {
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

        std::sort(sorted, sorted + validN, [](CCPoint const& a, CCPoint const& b) {
            return a.x < b.x || (a.x == b.x && a.y < b.y);
        });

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

    template <int kMaxIn>
    bool pointInConvexPolygon(
        CCPoint const& pt, CCPoint const (&poly)[kMaxIn], int n,
        float slack = 0.02f
    ) {
        if (n < 3) return false;
        float const slack2 = slack * slack;
        for (int i = 0; i < n; i++) {
            CCPoint const& a = poly[i];
            CCPoint const& b = poly[(i + 1) % n];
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

    float distPointToSegment(CCPoint const& p, CCPoint const& a, CCPoint const& b) {
        float dx = b.x - a.x;
        float dy = b.y - a.y;
        float len2 = dx * dx + dy * dy;
        if (len2 < 1e-9f) return ccpDistance(p, a);
        float t = ((p.x - a.x) * dx + (p.y - a.y) * dy) / len2;
        t = std::clamp(t, 0.f, 1.f);
        return ccpDistance(p, ccp(a.x + dx * t, a.y + dy * t));
    }

    template <int kMaxIn>
    float minEdgeDistance(CCPoint const& pt, CCPoint const (&poly)[kMaxIn], int n) {
        float best = 1e9f;
        for (int i = 0; i < n; i++) {
            best = std::min(best, distPointToSegment(pt, poly[i], poly[(i + 1) % n]));
        }
        return best;
    }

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

    struct ZonePalette {
        ccColor4B fill;
        ccColor4B out;
        ccColor4B lethal;
        ccColor4B walk;
    };

    bool convexPolysOverlap(CCPoint const* A, int na, CCPoint const* B, int nb) {
        auto separated = [](CCPoint const* P, int np, CCPoint const* Q, int nq) {
            for (int i = 0; i < np; i++) {
                CCPoint const& a = P[i];
                CCPoint const& b = P[(i + 1) % np];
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

    template <int kMaxBase, int kMaxOff>
    void emitMinkowskiOffsets(
        std::vector<ColorVert>& buf,
        CCPoint const (&base)[kMaxBase], int baseCount,
        CCPoint const (&offs)[kMaxOff], int offCount,
        ccColor4B col,
        CCPoint* outHull = nullptr,
        int* outHullCount = nullptr
    ) {
        if (baseCount < 1 || offCount < 1) return;
        CCPoint pts[32];
        int n = 0;
        for (int i = 0; i < baseCount && i < kMaxBase; i++) {
            for (int j = 0; j < offCount && j < kMaxOff; j++) {
                if (n >= 32) break;
                pts[n++] = ccp(base[i].x + offs[j].x, base[i].y + offs[j].y);
            }
        }
        CCPoint hull[16];
        int k = convexHull<32>(pts, n, hull, 16);
        if (outHull && outHullCount) {
            for (int i = 0; i < k; i++) outHull[i] = hull[i];
            *outHullCount = k;
        }
        if (k >= 3) {
            pushConvexFan(buf, hull, k, col);
        }
    }

    template <int kMaxBase>
    void emitBoxMinkowski(
        std::vector<ColorVert>& buf,
        CCPoint const (&base)[kMaxBase], int baseCount,
        float hw, float hh,
        ccColor4B col,
        CCPoint* outHull = nullptr,
        int* outHullCount = nullptr
    ) {
        if (hw < 0.0001f && hh < 0.0001f) {
            if (outHull && outHullCount) {
                int k = std::min(baseCount, 16);
                for (int i = 0; i < k; i++) outHull[i] = base[i];
                *outHullCount = k;
            }
            pushConvexFan(buf, base, baseCount, col);
            return;
        }
        CCPoint offs[4] = {
            ccp(-hw, -hh), ccp(hw, -hh), ccp(hw, hh), ccp(-hw, hh)
        };
        emitMinkowskiOffsets(buf, base, baseCount, offs, 4, col, outHull, outHullCount);
    }

    void emitFilledCircle(
        std::vector<ColorVert>& buf,
        CCPoint center, float radius,
        ccColor4B col
    ) {
        if (radius <= 0.01f || !isFinitePoint(center) || !std::isfinite(radius)) return;
        auto const& lut = getLUT();
        constexpr int N = TrigLUT::kCircleSegs;
        for (int i = 0; i < N; i++) {
            int j = (i + 1) % N;
            CCPoint p1 = ccp(center.x + lut.circleCos[i] * radius, center.y + lut.circleSin[i] * radius);
            CCPoint p2 = ccp(center.x + lut.circleCos[j] * radius, center.y + lut.circleSin[j] * radius);
            pushTriangle(buf, center, p1, p2, col);
        }
    }

    bool getObjectHitboxCorners(GameObject* obj, CCPoint out[4]) {
        if (!obj) return false;
        if (checkShouldUseOuterOb(obj)) {
            CCPoint obb[4];
            if (tryGetObjectOBBCorners(obj, obb) && isValidQuad(obb)) {
                for (int i = 0; i < 4; i++) out[i] = obb[i];
                return true;
            }
            return false;
        }
        CCRect r = obj->getObjectRect();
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

    void getSlopeTriangle(GameObject* obj, CCPoint out[3]) {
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

        CCRect r = obj->getObjectRect();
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
        if (!getObjectHitboxCorners(obj, corners)) {
            corners[0] = bl; corners[1] = br; corners[2] = tr; corners[3] = tl;
        }
        if (!fx && !fy)      { out[0] = corners[0]; out[1] = corners[1]; out[2] = corners[2]; }
        else if (fx && !fy)  { out[0] = corners[0]; out[1] = corners[1]; out[2] = corners[3]; }
        else if (!fx && fy)  { out[0] = corners[3]; out[1] = corners[2]; out[2] = corners[1]; }
        else                 { out[0] = corners[3]; out[1] = corners[2]; out[2] = corners[0]; }
    }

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

    inline bool isSpeedPortalID(int id) {
        return id == 200 || id == 201 || id == 202 || id == 203 || id == 1334;
    }

    inline bool isSpecialModifierBlockID(int id) {
        return id == 1755 || id == 1813 || id == 1829 || id == 1859 || id == 2866;
    }

    inline bool isAlwaysNonHitboxType(int type) {
        return type == 7 || type == 39 || type == 45;
    }

    ObjKind classifyObject(GameObject* obj, bool isEditor, ModConfig const& cfg) {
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
            case 11: case 12: case 29: case 32: case 35:
            case 36: case 37: case 38: case 43: case 46:
                return cfg.showOrbs ? ObjKind::Orb : ObjKind::None;
            case 3:  case 4:  case 5:  case 6:  case 8:  case 9:
            case 10: case 13: case 14: case 15: case 16: case 17:
            case 18: case 19: case 22: case 23: case 24: case 26:
            case 27: case 28: case 30: case 31: case 33: case 34:
            case 41: case 42: case 44:
                return cfg.showInteractive ? ObjKind::Interactive : ObjKind::None;
            case 21:
            case 39:
            case 45:
                return ObjKind::None;
            case 20:
            case 40:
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

    struct WaveSolidItem {
        GameObject* obj;
        ObjKind kind;
        float x0, y0, x1, y1;
        bool stacked = false;
    };

    int zoneShapePoly(GameObject* obj, ObjKind kind, CCPoint* out) {
        if (kind == ObjKind::SlopeSolid) {
            getSlopeTriangle(obj, out);
            return 3;
        }
        if (getObjectHitboxCorners(obj, out)) return 4;
        CCRect r = obj->getObjectRect();
        out[0] = ccp(r.getMinX(), r.getMinY());
        out[1] = ccp(r.getMaxX(), r.getMinY());
        out[2] = ccp(r.getMaxX(), r.getMaxY());
        out[3] = ccp(r.getMinX(), r.getMaxY());
        return 4;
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
        if (kind == ObjKind::Solid) {
            outHW = st.solidHW;
            outHH = st.solidHH;
        } else if (kind == ObjKind::SlopeSolid && (st.isWave || st.isSpider)) {
            outHW = st.solidHW;
            outHH = st.solidHH;
        } else if (kind == ObjKind::Orb || kind == ObjKind::Interactive ||
                   kind == ObjKind::EditorTriggerBox) {
            outHW = st.interHW;
            outHH = st.interHH;
        } else {
            outHW = st.hazardHW;
            outHH = st.hazardHH;
        }
    }

    class IHOverlayNode : public CCNode {
    public:
        GJBaseGameLayer* m_gameLayer = nullptr;
        ModConfig m_cfg;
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
        GLuint m_vbo = 0;
        size_t m_vboCapBytes = 0;

        float m_hotClock = 0.f;
        bool m_deathLogArmed = false;
        int m_deathLogPlayer = 0;
        bool m_deathLogFound = false;
        float m_deathLogBestDist = 1e9f;
        int m_deathLogObjID = 0;
        int m_deathLogKind = 0;

        enum class HotShape : int { None = 0, Poly = 1, Disk = 2, Legacy = 3 };

        struct ZoneCacheEntry {
            std::vector<ColorVert> fill;
            std::vector<ColorVert> outline;
            HotShape shape = HotShape::None;
            CCPoint poly[16];
            int nPoly = 0;
            CCPoint center;
            float radius = 0.f;
            float legHW = 0.f, legHH = 0.f;
            float x = 0.f, y = 0.f, rotX = 0.f, rotY = 0.f, sx = 0.f, sy = 0.f;
            bool fx = false, fy = false, disabled = false, fixRadius = false;
            bool wave = false, spider = false, stacked = false;
            float exHW = 0.f, exHH = 0.f;
            int objID = 0, objType = 0, slopeDir = -1;
            int kind = -1, layer = -1;
            uint32_t cfgVer = 0;
            uint32_t lastFrame = 0;
        };

        std::unordered_map<uint64_t, ZoneCacheEntry> m_zoneCache;
        std::vector<WaveSolidItem> m_waveSolids;
        uint32_t m_frameNo = 0;

        struct StaticSpatialItem {
            GameObject* obj;
            float x;
            float y;
        };
        static constexpr float kBucketSize = 128.f;
        bool m_spatialBuilt = false;
        bool m_spatialWasEditMode = false;
        unsigned int m_spatialObjCount = 0;
        CCArray* m_spatialObjectsPtr = nullptr;
        int m_minBucket = 0;
        int m_numBuckets = 0;
        std::vector<uint32_t> m_bucketOffsets;
        std::vector<StaticSpatialItem> m_staticItems;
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

        bool initWithLayer(GJBaseGameLayer* layer) {
            if (!CCNode::init()) return false;
            m_gameLayer = layer;
            m_cfg.reload();
            for (int i = 0; i < LayerCount; i++) {
                m_fillVerts[i].reserve(4096);
                m_outlineVerts[i].reserve(4096);
            }
            m_fgVerts.reserve(2048);
            m_hotVerts.reserve(2048);
            m_gpuVerts.reserve(32768);
            m_zoneCache.reserve(2048);
            m_waveSolids.reserve(512);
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
            if (m_vbo != 0) {
                glDeleteBuffers(1, &m_vbo);
                m_vbo = 0;
                m_vboCapBytes = 0;
            }
            m_gameLayer = nullptr;
            m_zoneCache.clear();
            m_waveSolids.clear();
            m_staticItems.clear();
            m_dynamicItems.clear();
            m_bucketOffsets.clear();
            CCNode::cleanup();
        }

        void onResetLevel() {
            m_p1State.reset();
            m_p2State.reset();
            m_deathLogArmed = false;
            m_lastLevelTime = 0.0;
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

        void stepPlayers(float dt) {
            if (!m_gameLayer) return;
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

        static CCPoint getPlayerDot(PlayerObject* p) {
            if (!p) return ccp(0.f, 0.f);
            auto pr = p->getObjectRect();
            if (pr.size.width > 0.f && pr.size.height > 0.f) {
                return ccp(pr.getMidX(), pr.getMidY());
            }
            return p->getRealPosition();
        }

        size_t totalZoneVerts() const {
            size_t total = m_hotVerts.size();
            for (int i = 0; i < LayerCount; i++) {
                total += m_fillVerts[i].size() + m_outlineVerts[i].size();
            }
            return total;
        }

        void noteDeathLog(ZoneLayer layer, ObjKind kind, GameObject* obj, float edgeDist) {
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
            FILE* f = std::fopen(path.c_str(), "a");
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

        void computeObjectZone(
            GameObject* obj,
            ObjKind kind,
            ZoneLayer layer,
            PlayerMorphState const& st,
            bool fixRadius,
            ZonePalette const& pal,
            bool stackedWave,
            ZoneCacheEntry& e
        ) {
            (void)layer;
            auto& fillBuf = e.fill;
            auto& outBuf  = e.outline;
            ccColor4B fillCol = pal.fill;
            ccColor4B outCol  = pal.out;
            if ((kind == ObjKind::Solid || kind == ObjKind::SlopeSolid) && st.isWave) {
                ccColor3B base = stackedWave
                    ? ccColor3B{ pal.walk.r, pal.walk.g, pal.walk.b }
                    : ccColor3B{ pal.lethal.r, pal.lethal.g, pal.lethal.b };
                fillCol = ccColor4B{ base.r, base.g, base.b, pal.fill.a };
                outCol = ccColor4B{
                    static_cast<GLubyte>(std::min(255, base.r + 55)),
                    static_cast<GLubyte>(std::min(255, base.g + 55)),
                    static_cast<GLubyte>(std::min(255, base.b + 55)),
                    pal.out.a
                };
            }
            e.x = obj->getPositionX();
            e.y = obj->getPositionY();
            bool doOut = m_cfg.zoneOutline && m_cfg.outlineOpacity > 0 && m_cfg.outlineWidth > 0.01f;
            bool isSlope = (kind == ObjKind::SlopeHazard || kind == ObjKind::SlopeSolid);
            float exHW = 0.f, exHH = 0.f;
            computeZoneExpansion(kind, st, exHW, exHH);
            float ow = doOut ? std::min(m_cfg.outlineWidth, std::min(exHW, exHH) * 0.45f) : 0.f;

            if (isSlope) {
                CCPoint tri[3];
                getSlopeTriangle(obj, tri);
                CCPoint hull[16];
                int nHull = 0;
                float fillHW = std::max(0.f, exHW - ow);
                float fillHH = std::max(0.f, exHH - ow);
                if (doOut) {
                    emitBoxMinkowski(outBuf, tri, 3, exHW, exHH, outCol, hull, &nHull);
                    emitBoxMinkowski(fillBuf, tri, 3, fillHW, fillHH, fillCol);
                } else {
                    emitBoxMinkowski(fillBuf, tri, 3, exHW, exHH, fillCol, hull, &nHull);
                }
                captureHotRecordPoly(e, hull, nHull);
                return;
            }

            float R = obj->getObjectRadius();
            if (R > 0.f && std::isfinite(R)) {
                CCPoint center = obj->getRealPosition();
                if (!isFinitePoint(center)) return;
                if (fixRadius) {
                    float zoneR = R + 0.5f * (exHW + exHH);
                    if (doOut) {
                        emitFilledCircle(outBuf, center, zoneR, outCol);
                        emitFilledCircle(fillBuf, center, std::max(0.f, zoneR - ow), fillCol);
                    } else {
                        emitFilledCircle(fillBuf, center, zoneR, fillCol);
                    }
                    e.shape = HotShape::Disk;
                    e.center = center;
                    e.radius = zoneR;
                    return;
                }
                float fillR = std::max(0.f, R - ow);
                e.shape = HotShape::Legacy;
                e.center = center;
                e.radius = R;
                e.legHW = exHW;
                e.legHH = exHH;
                if (doOut) {
                    for (int sx = -1; sx <= 1; sx += 2) {
                        for (int sy = -1; sy <= 1; sy += 2) {
                            emitFilledCircle(outBuf, ccp(center.x + sx * exHW, center.y + sy * exHH), R, outCol);
                        }
                    }
                    pushQuad(outBuf,
                        center.x - exHW - R, center.y - exHH,
                        center.x + exHW + R, center.y + exHH, outCol);
                    pushQuad(outBuf,
                        center.x - exHW, center.y - exHH - R,
                        center.x + exHW, center.y + exHH + R, outCol);

                    for (int sx = -1; sx <= 1; sx += 2) {
                        for (int sy = -1; sy <= 1; sy += 2) {
                            emitFilledCircle(fillBuf, ccp(center.x + sx * exHW, center.y + sy * exHH), fillR, fillCol);
                        }
                    }
                    pushQuad(fillBuf,
                        center.x - exHW - fillR, center.y - exHH,
                        center.x + exHW + fillR, center.y + exHH, fillCol);
                    pushQuad(fillBuf,
                        center.x - exHW, center.y - exHH - fillR,
                        center.x + exHW, center.y + exHH + fillR, fillCol);
                } else {
                    for (int sx = -1; sx <= 1; sx += 2) {
                        for (int sy = -1; sy <= 1; sy += 2) {
                            emitFilledCircle(fillBuf, ccp(center.x + sx * exHW, center.y + sy * exHH), R, fillCol);
                        }
                    }
                    pushQuad(fillBuf,
                        center.x - exHW - R, center.y - exHH,
                        center.x + exHW + R, center.y + exHH, fillCol);
                    pushQuad(fillBuf,
                        center.x - exHW, center.y - exHH - R,
                        center.x + exHW, center.y + exHH + R, fillCol);
                }
                return;
            }

            if (checkShouldUseOuterOb(obj)) {
                CCRect baseRect = obj->getObjectRect();
                CCPoint obbCorners[4];
                if (!tryGetObjectOBBCorners(obj, obbCorners) || !isValidQuad(obbCorners)) {
                    obbCorners[0] = ccp(baseRect.getMinX(), baseRect.getMinY());
                    obbCorners[1] = ccp(baseRect.getMaxX(), baseRect.getMinY());
                    obbCorners[2] = ccp(baseRect.getMaxX(), baseRect.getMaxY());
                    obbCorners[3] = ccp(baseRect.getMinX(), baseRect.getMaxY());
                }
                CCPoint solidHull[16];
                int nSolidHull = 0;
                float fillHW = std::max(0.f, exHW - ow);
                float fillHH = std::max(0.f, exHH - ow);
                if (doOut) {
                    emitBoxMinkowski(outBuf, obbCorners, 4, exHW, exHH, outCol, solidHull, &nSolidHull);
                    emitBoxMinkowski(fillBuf, obbCorners, 4, fillHW, fillHH, fillCol);
                } else {
                    emitBoxMinkowski(fillBuf, obbCorners, 4, exHW, exHH, fillCol, solidHull, &nSolidHull);
                }
                captureHotRecordPoly(e, solidHull, nSolidHull);
                return;
            }

            if (kind == ObjKind::EditorTriggerBox) {
                CCRect rect = obj->getObjectRect();
                pushQuad(fillBuf, rect.getMinX(), rect.getMinY(), rect.getMaxX(), rect.getMaxY(), fillCol);
                if (doOut) {
                    pushQuad(outBuf,
                        rect.getMinX() - ow, rect.getMinY() - ow,
                        rect.getMaxX() + ow, rect.getMaxY() + ow, outCol);
                }
                return;
            }

            CCRect rect = obj->getObjectRect();
            if (rect.size.width <= 0.f || rect.size.height <= 0.f) return;
            float fillHW = std::max(0.f, exHW - ow);
            float fillHH = std::max(0.f, exHH - ow);
            CCPoint zoneQuad[4] = {
                ccp(rect.getMinX() - exHW, rect.getMinY() - exHH),
                ccp(rect.getMaxX() + exHW, rect.getMinY() - exHH),
                ccp(rect.getMaxX() + exHW, rect.getMaxY() + exHH),
                ccp(rect.getMinX() - exHW, rect.getMaxY() + exHH)
            };
            if (doOut) {
                pushQuad(outBuf,
                    rect.getMinX() - exHW, rect.getMinY() - exHH,
                    rect.getMaxX() + exHW, rect.getMaxY() + exHH,
                    outCol
                );
                pushQuad(fillBuf,
                    rect.getMinX() - fillHW, rect.getMinY() - fillHH,
                    rect.getMaxX() + fillHW, rect.getMaxY() + fillHH,
                    fillCol
                );
            } else {
                pushQuad(fillBuf,
                    rect.getMinX() - exHW, rect.getMinY() - exHH,
                    rect.getMaxX() + exHW, rect.getMaxY() + exHH,
                    fillCol
                );
            }
            captureHotRecordPoly(e, zoneQuad, 4);
        }

        void captureHotRecordPoly(ZoneCacheEntry& e, CCPoint const* poly, int n) {
            if (n < 3) return;
            int cnt = std::min(n, 16);
            for (int i = 0; i < cnt; i++) e.poly[i] = poly[i];
            e.nPoly = cnt;
            e.shape = HotShape::Poly;
        }

        static inline uint64_t cacheKey(GameObject* obj, ZoneLayer layer) {
            return (static_cast<uint64_t>(reinterpret_cast<uintptr_t>(obj)) << 3) |
                   static_cast<uint64_t>(layer);
        }

        static inline bool sameFp(float a, float b) {
            return std::abs(a - b) < 0.0001f;
        }

        static void resetEntry(ZoneCacheEntry& e) {
            e.fill.clear();
            e.outline.clear();
            e.shape = HotShape::None;
            e.nPoly = 0;
            e.center = ccp(0.f, 0.f);
            e.radius = 0.f;
            e.legHW = 0.f;
            e.legHH = 0.f;
        }

        void rebuildStackedSet() {
            int const k = static_cast<int>(m_waveSolids.size());
            if (k < 2) return;
            std::sort(m_waveSolids.begin(), m_waveSolids.end(),
                [](WaveSolidItem const& a, WaveSolidItem const& b) {
                    return a.x0 < b.x0;
                });
            CCPoint pa[8];
            CCPoint pb[8];
            for (int i = 0; i < k; i++) {
                WaveSolidItem& A = m_waveSolids[static_cast<size_t>(i)];
                float const limitX = A.x1 - 0.5f;
                for (int j = i + 1; j < k; j++) {
                    WaveSolidItem& B = m_waveSolids[static_cast<size_t>(j)];
                    if (B.x0 >= limitX) break;
                    float oy = std::min(A.y1, B.y1) - std::max(A.y0, B.y0);
                    if (oy <= 0.5f) continue;
                    int na = zoneShapePoly(A.obj, A.kind, pa);
                    int nb = zoneShapePoly(B.obj, B.kind, pb);
                    if (na >= 3 && nb >= 3 && convexPolysOverlap(pa, na, pb, nb)) {
                        A.stacked = true;
                        B.stacked = true;
                    }
                }
            }
        }

        void emitCached(
            GameObject* obj,
            ObjKind kind,
            ZoneLayer layer,
            PlayerMorphState const& st,
            bool fixRadius,
            CCPoint dot,
            CCPoint const* dot2,
            ZonePalette const& pal,
            bool stackedWave = false
        ) {
            float exHW = 0.f, exHH = 0.f;
            computeZoneExpansion(kind, st, exHW, exHH);
            bool wave = st.isWave;
            bool spider = st.isSpider;
            bool stacked = wave && stackedWave;
            int slopeDir = (kind == ObjKind::SlopeHazard || kind == ObjKind::SlopeSolid)
                ? getSlopeDirectionSafe(obj) : -1;

            auto& e = m_zoneCache[cacheKey(obj, layer)];
            bool hit =
                e.objID == obj->m_objectID &&
                e.objType == static_cast<int>(obj->m_objectType) &&
                e.kind == static_cast<int>(kind) && e.layer == static_cast<int>(layer) &&
                e.slopeDir == slopeDir &&
                sameFp(e.x, obj->getPositionX()) && sameFp(e.y, obj->getPositionY()) &&
                sameFp(e.rotX, obj->getRotationX()) && sameFp(e.rotY, obj->getRotationY()) &&
                sameFp(e.sx, obj->getScaleX()) && sameFp(e.sy, obj->getScaleY()) &&
                e.fx == obj->isFlipX() && e.fy == obj->isFlipY() &&
                e.disabled == obj->m_isGroupDisabled && e.fixRadius == fixRadius &&
                e.wave == wave && e.spider == spider && e.stacked == stacked &&
                e.cfgVer == static_cast<uint32_t>(m_cfg.version) &&
                std::abs(e.exHW - exHW) < 0.01f && std::abs(e.exHH - exHH) < 0.01f;

            if (!hit) {
                resetEntry(e);
                e.objID = obj->m_objectID;
                e.objType = static_cast<int>(obj->m_objectType);
                e.slopeDir = slopeDir;
                e.rotX = obj->getRotationX();
                e.rotY = obj->getRotationY();
                e.sx = obj->getScaleX();
                e.sy = obj->getScaleY();
                e.fx = obj->isFlipX();
                e.fy = obj->isFlipY();
                e.disabled = obj->m_isGroupDisabled;
                e.fixRadius = fixRadius;
                e.wave = wave;
                e.spider = spider;
                e.stacked = stacked;
                e.exHW = exHW;
                e.exHH = exHH;
                e.kind = static_cast<int>(kind);
                e.layer = static_cast<int>(layer);
                e.cfgVer = static_cast<uint32_t>(m_cfg.version);
                computeObjectZone(obj, kind, layer, st, fixRadius, pal, stacked, e);
            }
            e.lastFrame = m_frameNo;
            copyCachedZone(e, obj, kind, layer, dot, dot2);
        }

        void copyCachedZone(
            ZoneCacheEntry const& e,
            GameObject* obj,
            ObjKind kind,
            ZoneLayer layer,
            CCPoint dot,
            CCPoint const* dot2
        ) {
            auto& fillBuf = m_fillVerts[layer];
            auto& outBuf  = m_outlineVerts[layer];
            float heat = 1.f;
            if (m_cfg.proximityHeat) {
                float d = ccpDistance(dot, ccp(e.x, e.y));
                if (dot2) {
                    d = std::min(d, ccpDistance(*dot2, ccp(e.x, e.y)));
                }
                heat = std::clamp(1.f - d / 900.f, 0.45f, 1.f);
            }
            if (heat < 0.999f) {
                for (auto const& v : e.fill) {
                    fillBuf.push_back({ v.x, v.y, v.r, v.g, v.b,
                        static_cast<GLubyte>(v.a * heat) });
                }
            } else {
                fillBuf.insert(fillBuf.end(), e.fill.begin(), e.fill.end());
            }
            outBuf.insert(outBuf.end(), e.outline.begin(), e.outline.end());
            if (!m_cfg.hotZoneHighlight) return;

            constexpr float kHotSlack = 1.5f;
            switch (e.shape) {
                case HotShape::None:
                    break;
                case HotShape::Poly: {
                    if (e.nPoly < 3) break;
                    bool exact1 = pointInConvexPolygon(dot, e.poly, e.nPoly);
                    bool exact2 = dot2 && pointInConvexPolygon(*dot2, e.poly, e.nPoly);
                    bool in = exact1 || exact2 ||
                              pointInConvexPolygon(dot, e.poly, e.nPoly, kHotSlack) ||
                              (dot2 && pointInConvexPolygon(*dot2, e.poly, e.nPoly, kHotSlack));
                    if (!in) break;
                    if (exact1) noteDeathLog(layer, kind, obj, minEdgeDistance(dot, e.poly, e.nPoly));
                    if (exact2) noteDeathLog(layer, kind, obj, minEdgeDistance(*dot2, e.poly, e.nPoly));
                    for (int i = 1; i + 1 < e.nPoly; i++) {
                        pushTriangle(m_hotVerts, e.poly[0], e.poly[i], e.poly[i + 1],
                                     ccColor4B{ 255, 255, 255, 255 });
                    }
                    break;
                }
                case HotShape::Disk: {
                    float rSlack = e.radius + kHotSlack;
                    float rSlack2 = rSlack * rSlack;
                    float r2 = e.radius * e.radius;
                    float d1_2 = ccpDistanceSQ(dot, e.center);
                    float d2_2 = dot2 ? ccpDistanceSQ(*dot2, e.center) : 1e18f;
                    bool exact1 = d1_2 <= r2;
                    bool exact2 = dot2 && (d2_2 <= r2);
                    if (d1_2 > rSlack2 && d2_2 > rSlack2) break;
                    if (exact1) noteDeathLog(layer, kind, obj, e.radius - std::sqrt(d1_2));
                    if (exact2) noteDeathLog(layer, kind, obj, e.radius - std::sqrt(d2_2));
                    emitFilledCircle(m_hotVerts, e.center, e.radius,
                                     ccColor4B{ 255, 255, 255, 255 });
                    break;
                }
                case HotShape::Legacy: {
                    auto testLegacy = [&](CCPoint const& p, bool& exactOut, float& distOut) -> bool {
                        float dx = std::max(0.f, std::abs(p.x - e.center.x) - e.legHW);
                        float dy = std::max(0.f, std::abs(p.y - e.center.y) - e.legHH);
                        float d2 = dx * dx + dy * dy;
                        exactOut = d2 <= e.radius * e.radius;
                        if (exactOut) {
                            distOut = std::max(0.f, e.radius - std::sqrt(d2));
                            return true;
                        }
                        float maxR = e.radius + kHotSlack;
                        return d2 <= maxR * maxR;
                    };
                    bool exact1 = false, exact2 = false;
                    float best1 = 0.f, best2 = 0.f;
                    bool in1 = testLegacy(dot, exact1, best1);
                    bool in2 = dot2 ? testLegacy(*dot2, exact2, best2) : false;
                    if (!in1 && !in2) break;
                    if (exact1) noteDeathLog(layer, kind, obj, best1);
                    if (exact2) noteDeathLog(layer, kind, obj, best2);
                    for (int sx = -1; sx <= 1; sx += 2) {
                        for (int sy = -1; sy <= 1; sy += 2) {
                            emitFilledCircle(m_hotVerts,
                                ccp(e.center.x + sx * e.legHW, e.center.y + sy * e.legHH),
                                e.radius, ccColor4B{ 255, 255, 255, 255 });
                        }
                    }
                    pushQuad(m_hotVerts,
                        e.center.x - e.legHW - e.radius, e.center.y - e.legHH,
                        e.center.x + e.legHW + e.radius, e.center.y + e.legHH,
                        ccColor4B{ 255, 255, 255, 255 });
                    pushQuad(m_hotVerts,
                        e.center.x - e.legHW, e.center.y - e.legHH - e.radius,
                        e.center.x + e.legHW, e.center.y + e.legHH + e.radius,
                        ccColor4B{ 255, 255, 255, 255 });
                    break;
                }
            }
        }

        void gcCache() {
            uint32_t const now = m_frameNo;
            for (auto it = m_zoneCache.begin(); it != m_zoneCache.end();) {
                if (now - it->second.lastFrame > 1024) {
                    it = m_zoneCache.erase(it);
                } else {
                    ++it;
                }
            }
        }

        void rebuildSpatialIndexIfNeeded(bool isEditMode) {
            CCArray* objects = m_gameLayer ? m_gameLayer->m_objects : nullptr;
            if (!objects) {
                m_spatialBuilt = false;
                m_staticItems.clear();
                m_dynamicItems.clear();
                m_bucketOffsets.clear();
                return;
            }
            unsigned int count = objects->count();
            if (m_spatialBuilt &&
                m_spatialObjectsPtr == objects &&
                m_spatialObjCount == count &&
                m_spatialWasEditMode == isEditMode) {
                return;
            }

            m_spatialBuilt = true;
            m_spatialObjectsPtr = objects;
            m_spatialObjCount = count;
            m_spatialWasEditMode = isEditMode;
            m_staticItems.clear();
            m_dynamicItems.clear();
            m_bucketOffsets.clear();
            m_minBucket = 0;
            m_numBuckets = 0;

            if (count == 0) return;

            if (isEditMode) {
                m_dynamicItems.reserve(count / 4 + 64);
                for (auto* obj : CCArrayExt<GameObject*>(objects)) {
                    if (!obj) continue;
                    int type = static_cast<int>(obj->m_objectType);
                    if (isAlwaysNonHitboxType(type) && !isSpeedPortalID(obj->m_objectID)) continue;
                    if (obj == m_gameLayer->m_player1 || obj == m_gameLayer->m_player2) continue;
                    m_dynamicItems.push_back(obj);
                }
                return;
            }

            struct TempStatic {
                GameObject* obj;
                float x;
                float y;
                int bucket;
            };
            std::vector<TempStatic> temp;
            temp.reserve(count / 4 + 64);
            m_dynamicItems.reserve(256);

            int minB = 0x7fffffff;
            int maxB = -0x7fffffff;

            for (auto* obj : CCArrayExt<GameObject*>(objects)) {
                if (!obj) continue;
                int type = static_cast<int>(obj->m_objectType);
                if (isAlwaysNonHitboxType(type) && !isSpeedPortalID(obj->m_objectID)) continue;
                if (obj == m_gameLayer->m_player1 || obj == m_gameLayer->m_player2) continue;
                if (getGroupCountSafe(obj) > 0) {
                    m_dynamicItems.push_back(obj);
                    continue;
                }
                float px = obj->getPositionX();
                float py = obj->getPositionY();
                if (!std::isfinite(px) || !std::isfinite(py)) continue;
                int b = static_cast<int>(std::floor(px / kBucketSize));
                minB = std::min(minB, b);
                maxB = std::max(maxB, b);
                temp.push_back({ obj, px, py, b });
            }

            if (temp.empty() || minB > maxB) return;
            int span = maxB - minB + 1;
            if (span > 2000000) {
                m_dynamicItems.reserve(m_dynamicItems.size() + temp.size());
                for (auto const& it : temp) m_dynamicItems.push_back(it.obj);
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
                m_staticItems[idx] = { it.obj, it.x, it.y };
            }
        }

        ccColor3B innerContrastColor(ccColor3B c) const {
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

            auto computeOffset = [&](size_t k, CCPoint const& segPrev, CCPoint const& segCur, float t) -> CCPoint {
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
                    float d = m.x * segCur.x + m.y * segCur.y;
                    if (d < 0.35f) d = 0.35f;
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
                    t1 = std::clamp(1.f - (st.trailClock - s1.time) / m_cfg.trailLength, 0.f, 1.f);
                    t2 = std::clamp(1.f - (st.trailClock - s2.time) / m_cfg.trailLength, 0.f, 1.f);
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
                    o1      = computeOffset(k, segPrev, segCur, t1);
                }
                segNext = (k + 2 < count) ? computeSegNormal(k + 1) : ccp(0.f, 0.f);
                o2      = computeOffset(k + 1, segCur, segNext, t2);

                prevK = k;
                prevSegCur = segCur;
                prevSegNext = segNext;
                prevO2 = o2;

                ccColor4B c1 = { color.r, color.g, color.b, static_cast<GLubyte>(baseAlpha * t1) };
                ccColor4B c2 = { color.r, color.g, color.b, static_cast<GLubyte>(baseAlpha * t2) };
                m_fgVerts.push_back({ p1.x + o1.x, p1.y + o1.y, c1.r, c1.g, c1.b, c1.a });
                m_fgVerts.push_back({ p1.x - o1.x, p1.y - o1.y, c1.r, c1.g, c1.b, c1.a });
                m_fgVerts.push_back({ p2.x + o2.x, p2.y + o2.y, c2.r, c2.g, c2.b, c2.a });
                m_fgVerts.push_back({ p1.x - o1.x, p1.y - o1.y, c1.r, c1.g, c1.b, c1.a });
                m_fgVerts.push_back({ p2.x - o2.x, p2.y - o2.y, c2.r, c2.g, c2.b, c2.a });
                m_fgVerts.push_back({ p2.x + o2.x, p2.y + o2.y, c2.r, c2.g, c2.b, c2.a });
            }
        }

        void emitPlayerPinpointDot(PlayerObject* p, ccColor3B outerColor, float cameraScale, float innerHW) {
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
            ccColor4B innerCol = { ic.r, ic.g, ic.b, 255 };
            emitFilledCircle(m_fgVerts, center, haloR, ccColor4B{ 0, 0, 0, 175 });
            emitFilledCircle(m_fgVerts, center, outerR, ccColor4B{ outerColor.r, outerColor.g, outerColor.b, 255 });
            emitFilledCircle(m_fgVerts, center, innerR, innerCol);
            if (m_cfg.showInnerBox && innerHW > 0.3f) {
                float t = std::max(0.35f, 0.18f * boost);
                float x0 = center.x - innerHW;
                float x1 = center.x + innerHW;
                float y0 = center.y - innerHW;
                float y1 = center.y + innerHW;
                ccColor4B boxCol{ outerColor.r, outerColor.g, outerColor.b, 170 };
                pushQuad(m_fgVerts, x0, y0 - t, x1, y0, boxCol);
                pushQuad(m_fgVerts, x0, y1, x1, y1 + t, boxCol);
                pushQuad(m_fgVerts, x0 - t, y0, x0, y1, boxCol);
                pushQuad(m_fgVerts, x1, y0, x1 + t, y1, boxCol);
            }
        }

        void buildFrameGeometry() {
            for (int i = 0; i < LayerCount; i++) {
                m_fillVerts[i].clear();
                m_outlineVerts[i].clear();
            }
            m_fgVerts.clear();
            m_hotVerts.clear();
            if (!m_gameLayer || !m_gameLayer->m_objectLayer) return;
            if (CCDirector::sharedDirector()->getTotalFrames() % 30 == 0) {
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
            GLubyte bandA = std::max(fillA, outA);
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

            ZonePalette hazPal1 { hazFill1, hazOut1, hazFill1, hazOut1 };
            ZonePalette solPal1 {
                solFill1, solOut1,
                makeCol(m_cfg.hazardColor, bandA),
                brighten(m_cfg.solidColor, bandA)
            };
            ZonePalette orbPal { orbFill, orbOut, orbFill, orbOut };
            ZonePalette intPal { intFill, intOut, intFill, intOut };
            ZonePalette hazPal2 { hazFill2, hazOut2, hazFill2, hazOut2 };
            ZonePalette solPal2 {
                solFill2, solOut2,
                makeCol(m_cfg.p2HazardColor, bandA),
                brighten(m_cfg.p2SolidColor, bandA)
            };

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
            m_waveSolids.clear();
            m_frameNo++;
            if ((m_frameNo & 511) == 0) gcCache();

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

            if (m_gameLayer->m_objects && (fillA > 0 || (m_cfg.zoneOutline && outA > 0))) {
                rebuildSpatialIndexIfNeeded(isEditMode);

                auto processObject = [&](GameObject* obj) {
                    if (!isEditMode && obj->m_isGroupDisabled) return;
                    if (totalZoneVerts() > kMaxZoneVerts) return;
                    ObjKind kind = classifyObject(obj, isEditor, m_cfg);
                    if (kind == ObjKind::None) return;
                    auto r = obj->getObjectRect();
                    CCRect expanded(
                        r.origin.x - maxInflate, r.origin.y - maxInflate,
                        r.size.width + maxInflate * 2.f, r.size.height + maxInflate * 2.f
                    );
                    if (!view.intersectsRect(expanded)) return;

                    switch (kind) {
                        case ObjKind::Hazard:
                        case ObjKind::SlopeHazard:
                            emitCached(
                                obj, kind, LayerHazardP1,
                                m_p1State, fixRadius,
                                dot1, asymHazard ? nullptr : pDot2, hazPal1
                            );
                            if (asymHazard) {
                                emitCached(
                                    obj, kind, LayerHazardP2,
                                    m_p2State, fixRadius,
                                    dot2, nullptr, hazPal2
                                );
                            }
                            break;
                        case ObjKind::Solid:
                        case ObjKind::SlopeSolid:
                            if (waveActive) {
                                m_waveSolids.push_back(WaveSolidItem{
                                    obj, kind,
                                    r.getMinX(), r.getMinY(),
                                    r.getMaxX(), r.getMaxY(),
                                    false
                                });
                                break;
                            }
                            emitCached(
                                obj, kind, LayerSolidP1,
                                m_p1State, fixRadius,
                                dot1, asymSolid ? nullptr : pDot2, solPal1
                            );
                            if (asymSolid) {
                                emitCached(
                                    obj, kind, LayerSolidP2,
                                    m_p2State, fixRadius,
                                    dot2, nullptr, solPal2
                                );
                            }
                            break;
                        case ObjKind::Orb:
                            emitCached(
                                obj, kind, LayerOrb,
                                mergedInter, fixRadius,
                                dot1, pDot2, orbPal
                            );
                            break;
                        case ObjKind::Interactive:
                        case ObjKind::EditorTriggerBox:
                            emitCached(
                                obj, kind, LayerInteractive,
                                mergedInter, fixRadius,
                                dot1, pDot2, intPal
                            );
                            break;
                        default:
                            break;
                    }
                };

                if (m_numBuckets > 0) {
                    int b0 = std::max(0, static_cast<int>(std::floor(broadMinX / kBucketSize)) - m_minBucket);
                    int b1 = std::min(m_numBuckets - 1, static_cast<int>(std::floor(broadMaxX / kBucketSize)) - m_minBucket);
                    if (b0 <= b1) {
                        uint32_t iStart = m_bucketOffsets[static_cast<size_t>(b0)];
                        uint32_t iEnd   = m_bucketOffsets[static_cast<size_t>(b1 + 1)];
                        for (uint32_t i = iStart; i < iEnd; ++i) {
                            auto const& it = m_staticItems[i];
                            if (it.x < broadMinX || it.x > broadMaxX ||
                                it.y < broadMinY || it.y > broadMaxY) {
                                continue;
                            }
                            if (totalZoneVerts() > kMaxZoneVerts) break;
                            processObject(it.obj);
                        }
                    }
                }

                for (GameObject* obj : m_dynamicItems) {
                    if (totalZoneVerts() > kMaxZoneVerts) break;
                    float px = obj->getPositionX();
                    float py = obj->getPositionY();
                    if (!std::isfinite(px) || !std::isfinite(py)) continue;
                    if (px < broadMinX || px > broadMaxX || py < broadMinY || py > broadMaxY) {
                        continue;
                    }
                    processObject(obj);
                }
            }

            if (!m_waveSolids.empty()) {
                rebuildStackedSet();
                auto emitWaveSolids = [&](
                    PlayerMorphState const& st, ZoneLayer layer,
                    ZonePalette const& pal, CCPoint dt, CCPoint const* dt2
                ) {
                    for (int pass = 0; pass < 2; pass++) {
                        for (WaveSolidItem const& it : m_waveSolids) {
                            if (totalZoneVerts() > kMaxZoneVerts) return;
                            if ((pass == 0) != it.stacked) continue;
                            emitCached(it.obj, it.kind, layer,
                                st, fixRadius, dt, dt2, pal, it.stacked);
                        }
                    }
                };
                emitWaveSolids(m_p1State, LayerSolidP1, solPal1, dot1, asymSolid ? nullptr : pDot2);
                if (asymSolid) {
                    emitWaveSolids(m_p2State, LayerSolidP2, solPal2, dot2, nullptr);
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
                emitPlayerPinpointDot(m_gameLayer->m_player1, m_cfg.p1DotColor, camScale, m_p1State.solidHW);
                if (hasDual) {
                    emitPlayerPinpointDot(m_gameLayer->m_player2, m_cfg.p2DotColor, camScale, m_p2State.solidHW);
                }
            }
        }

        void draw() override {
            if (!m_gameLayer) return;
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

            m_gpuVerts.clear();
            m_gpuVerts.resize(totalVerts);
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
                GLubyte a = static_cast<GLubyte>(255.f * m_cfg.hotOpacity * (0.35f + 0.65f * pulse));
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
            }

            // КРИТИЧНО: отвязываем чужой VAO до glBindBuffer и glVertexAttribPointer
            ccGLBindVAO(0);
            glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

            size_t totalBytes = totalVerts * sizeof(ColorVert);
            if (totalBytes > m_vboCapBytes) {
                m_vboCapBytes = totalBytes * 2;
            }
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(m_vboCapBytes), nullptr, GL_STREAM_DRAW);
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
            ccGLBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

            auto drawSlice = [](DrawSlice const& s) {
                if (s.count > 0) {
                    glDrawArrays(GL_TRIANGLES, s.first, s.count);
                }
            };

            if (anyZone) {
                static GLint s_stencilBits = -1;
                if (s_stencilBits < 0) {
                    glGetIntegerv(GL_STENCIL_BITS, &s_stencilBits);
                }
                GLboolean wasStencil = glIsEnabled(GL_STENCIL_TEST);
                if (s_stencilBits >= 4 && !wasStencil) {
                    glEnable(GL_STENCIL_TEST);
                    glStencilMask(0xFF);
                    glClearStencil(0);
                    glClear(GL_STENCIL_BUFFER_BIT);
                    GLint ref = 1;
                    for (int i = 0; i < LayerCount; i++) {
                        if (!layerNonEmpty[i]) continue;
                        glStencilFunc(GL_NOTEQUAL, ref, 0xFF);
                        glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
                        drawSlice(fillSlice[i]);
                        drawSlice(outSlice[i]);
                        ref++;
                    }
                    glStencilFunc(GL_ALWAYS, 0, 0xFF);
                    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
                    glDisable(GL_STENCIL_TEST);
                } else if (s_stencilBits > 0 && !wasStencil) {
                    glEnable(GL_STENCIL_TEST);
                    glStencilMask(0xFF);
                    glClearStencil(0);
                    for (int i = 0; i < LayerCount; i++) {
                        if (!layerNonEmpty[i]) continue;
                        glClear(GL_STENCIL_BUFFER_BIT);
                        glStencilFunc(GL_NOTEQUAL, 1, 0xFF);
                        glStencilOp(GL_KEEP, GL_KEEP, GL_INCR);
                        drawSlice(fillSlice[i]);
                        drawSlice(outSlice[i]);
                    }
                    glStencilFunc(GL_ALWAYS, 0, 0xFF);
                    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
                    glDisable(GL_STENCIL_TEST);
                } else {
                    for (int i = 0; i < LayerCount; i++) {
                        drawSlice(outSlice[i]);
                        drawSlice(fillSlice[i]);
                    }
                }
            }

            drawSlice(hotSlice);
            drawSlice(fgSlice);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
        }
    };

    IHOverlayNode* getExistingOverlay(GJBaseGameLayer* layer) {
        if (!layer || !layer->m_objectLayer) return nullptr;
        if (auto* child = layer->m_objectLayer->getChildByTag(kOverlayTag)) {
            return dynamic_cast<IHOverlayNode*>(child);
        }
        return nullptr;
    }

    IHOverlayNode* ensureOverlay(GJBaseGameLayer* layer) {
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

class $modify(IHPlayerDeath, PlayerObject) {
    void playerDestroyed(bool noEffects) {
        PlayerObject::playerDestroyed(noEffects);
        if (!getSettingSafe<bool>("death-log", false)) return;
        GJBaseGameLayer* layer = nullptr;
        if (auto* pl = PlayLayer::get()) layer = pl;
        else if (auto* el = LevelEditorLayer::get()) layer = el;
        if (!layer) return;
        if (this != layer->m_player1 && this != layer->m_player2) return;
        if (auto* ov = ensureOverlay(layer)) {
            ov->m_deathLogArmed = true;
            ov->m_deathLogPlayer = (this == layer->m_player2) ? 2 : 1;
            ov->m_deathLogFound = false;
            ov->m_deathLogBestDist = 1e9f;
            ov->m_deathLogObjID = 0;
            ov->m_deathLogKind = 0;
        }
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
        bool next = !getSettingSafe<bool>("enabled", true);
        if (hasSettingSafe(mod, "enabled")) {
            mod->setSettingValue<bool>("enabled", next);
        }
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
                ov->m_cfg.reload();
                if (!next) {
                    ov->syncPlayerOpacity(false);
                }
            }
        }
    }

    void customSetup() {
        PauseLayer::customSetup();
        if (!getSettingSafe<bool>("pause-button", true)) return;
        bool en = getSettingSafe<bool>("enabled", true);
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
