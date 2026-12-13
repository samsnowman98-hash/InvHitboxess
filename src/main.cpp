#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/LevelEditorLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/cocos/draw_nodes/CCDrawNode.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

using namespace geode::prelude;

namespace {

    // ============================================================
    // CONSTANTS
    // ============================================================

    constexpr float PI = 3.14159265358979323846f;

    constexpr std::size_t MAX_TRAIL_POINTS = 4096;
    constexpr std::size_t MAX_EDITOR_TRAIL_POINTS = 12000;

    constexpr std::size_t MAX_VISIBLE_OBJECTS = 2500;
    constexpr std::size_t MAX_DRAW_COMMANDS = 8000;

    constexpr int CIRCLE_SEGMENTS = 24;

    constexpr float MAX_COORDINATE = 10000000.f;
    constexpr float MAX_OBJECT_SIZE = 100000.f;

    // ============================================================
    // SAFE UTILITIES
    // ============================================================

    bool finiteFloat(float value) {
        return std::isfinite(value);
    }

    bool validPoint(CCPoint const& point) {
        return finiteFloat(point.x) &&
               finiteFloat(point.y) &&
               std::abs(point.x) < MAX_COORDINATE &&
               std::abs(point.y) < MAX_COORDINATE;
    }

    bool validRect(CCRect const& rect) {
        return validPoint(rect.origin) &&
               finiteFloat(rect.size.width) &&
               finiteFloat(rect.size.height) &&
               rect.size.width > 0.001f &&
               rect.size.height > 0.001f &&
               rect.size.width < MAX_OBJECT_SIZE &&
               rect.size.height < MAX_OBJECT_SIZE;
    }

    float safeFloat(
        float value,
        float fallback,
        float minimum,
        float maximum
    ) {
        if (!finiteFloat(value)) {
            return fallback;
        }

        return std::clamp(value, minimum, maximum);
    }

    float distanceSquared(
        CCPoint const& a,
        CCPoint const& b
    ) {
        float dx = a.x - b.x;
        float dy = a.y - b.y;

        return dx * dx + dy * dy;
    }

    float distanceBetween(
        CCPoint const& a,
        CCPoint const& b
    ) {
        return std::sqrt(distanceSquared(a, b));
    }

    float cross(
        CCPoint const& origin,
        CCPoint const& a,
        CCPoint const& b
    ) {
        return
            (a.x - origin.x) * (b.y - origin.y) -
            (a.y - origin.y) * (b.x - origin.x);
    }

    template <typename T>
    T readSetting(char const* key, T fallback) {
        auto* mod = Mod::get();

        if (!mod) {
            return fallback;
        }

        auto setting = mod->getSetting(key);

        if (!setting) {
            return fallback;
        }

        return mod->getSettingValue<T>(key);
    }

    float readFloat(
        char const* key,
        float fallback,
        float minimum,
        float maximum
    ) {
        auto value = readSetting<double>(
            key,
            static_cast<double>(fallback)
        );

        if (!std::isfinite(value)) {
            return fallback;
        }

        return static_cast<float>(
            std::clamp(
                value,
                static_cast<double>(minimum),
                static_cast<double>(maximum)
            )
        );
    }

    int readOpacity(char const* key, int fallback) {
        auto value = readSetting<int64_t>(
            key,
            static_cast<int64_t>(fallback)
        );

        return static_cast<int>(
            std::clamp<int64_t>(value, 0, 255)
        );
    }

    ccColor4F makeColor(
        ccColor3B color,
        float alpha
    ) {
        return {
            static_cast<float>(color.r) / 255.f,
            static_cast<float>(color.g) / 255.f,
            static_cast<float>(color.b) / 255.f,
            std::clamp(alpha, 0.f, 1.f)
        };
    }

    ccColor3B brighten(ccColor3B color) {
        return {
            static_cast<GLubyte>(
                std::min(255, static_cast<int>(color.r) + 55)
            ),
            static_cast<GLubyte>(
                std::min(255, static_cast<int>(color.g) + 55)
            ),
            static_cast<GLubyte>(
                std::min(255, static_cast<int>(color.b) + 55)
            )
        };
    }

    ccColor3B contrastColor(ccColor3B color) {
        int luminance = (
            static_cast<int>(color.r) * 299 +
            static_cast<int>(color.g) * 587 +
            static_cast<int>(color.b) * 114
        ) / 1000;

        return luminance > 110
            ? ccColor3B{15, 15, 20}
            : ccColor3B{255, 255, 255};
    }

    // ============================================================
    // CONFIGURATION
    // ============================================================

    struct Config {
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

        ccColor3B hazardColor = {255, 40, 40};
        ccColor3B solidColor = {45, 115, 255};

        ccColor3B interactiveColor = {50, 235, 85};
        ccColor3B orbColor = {15, 145, 55};

        ccColor3B p1DotColor = {255, 255, 255};
        ccColor3B p2DotColor = {255, 224, 32};

        ccColor3B p2HazardColor = {216, 56, 255};
        ccColor3B p2SolidColor = {255, 146, 24};

        void reload() {
            enabled = readSetting<bool>(
                "enabled", true
            );

            pauseButton = readSetting<bool>(
                "pause-button", true
            );

            onlyPractice = readSetting<bool>(
                "only-practice", false
            );

            showOnDeath = readSetting<bool>(
                "show-on-death", false
            );

            hidePlayer = readSetting<bool>(
                "hide-player", true
            );

            zoneOpacity = readOpacity(
                "zone-opacity", 95
            );

            zoneOutline = readSetting<bool>(
                "zone-outline", true
            );

            outlineWidth = readFloat(
                "outline-width", 0.8f, 0.f, 10.f
            );

            outlineOpacity = readOpacity(
                "outline-opacity", 200
            );

            dotSize = readFloat(
                "dot-size", 1.8f, 0.1f, 50.f
            );

            pinpointRatio = readFloat(
                "pinpoint-ratio", 0.30f, 0.01f, 1.f
            );

            showTrail = readSetting<bool>(
                "show-trail", true
            );

            trailLength = readFloat(
                "trail-length", 0.65f, 0.f, 30.f
            );

            smoothMorph = readSetting<bool>(
                "smooth-morph", true
            );

            morphSpeed = readFloat(
                "morph-speed", 14.f, 0.1f, 100.f
            );

            showSolids = readSetting<bool>(
                "show-solids", true
            );

            showInteractive = readSetting<bool>(
                "show-interactive", true
            );

            showOrbs = readSetting<bool>(
                "show-orbs", true
            );

            extraMargin = readFloat(
                "extra-margin", 120.f, 0.f, 2000.f
            );

            hotZoneHighlight = readSetting<bool>(
                "hot-zone-highlight", true
            );

            hotOpacity = readFloat(
                "hot-opacity", 0.10f, 0.f, 0.25f
            );

            proximityHeat = readSetting<bool>(
                "proximity-heat", false
            );

            showInnerBox = readSetting<bool>(
                "show-inner-box", false
            );

            deathLog = readSetting<bool>(
                "death-log", false
            );

            hazardColor = readSetting<ccColor3B>(
                "hazard-color", {255, 40, 40}
            );

            solidColor = readSetting<ccColor3B>(
                "solid-color", {45, 115, 255}
            );

            interactiveColor = readSetting<ccColor3B>(
                "interactive-color", {50, 235, 85}
            );

            orbColor = readSetting<ccColor3B>(
                "orb-color", {15, 145, 55}
            );

            p1DotColor = readSetting<ccColor3B>(
                "p1-dot-color", {255, 255, 255}
            );

            p2DotColor = readSetting<ccColor3B>(
                "p2-dot-color", {255, 224, 32}
            );

            p2HazardColor = readSetting<ccColor3B>(
                "p2-hazard-color", {216, 56, 255}
            );

            p2SolidColor = readSetting<ccColor3B>(
                "p2-solid-color", {255, 146, 24}
            );
        }
    };

    // ============================================================
    // OBJECT HELPERS
    // ============================================================

    template <typename T>
    bool isPassable(T* object) {
        if (!object) return false;

        if constexpr (requires {
            object->m_isPassable;
        }) {
            return object->m_isPassable;
        }

        return false;
    }

    template <typename T>
    bool isNoTouch(T* object) {
        if (!object) return false;

        if constexpr (requires {
            object->m_isNoTouch;
        }) {
            return object->m_isNoTouch;
        }

        return false;
    }

    template <typename T>
    bool isSlopeHazard(T* object) {
        if (!object) return false;

        if constexpr (requires {
            object->m_slopeIsHazard;
        }) {
            return object->m_slopeIsHazard;
        }

        return false;
    }

    template <typename T>
    bool useOuterBox(T* object) {
        if (!object) return false;

        if constexpr (requires {
            object->m_shouldUseOuterOb;
        }) {
            return object->m_shouldUseOuterOb;
        }

        return false;
    }

    template <typename T>
    bool fixRadiusCollision(T* layer) {
        if (!layer) return true;

        if constexpr (requires {
            layer->m_levelSettings->m_fixRadiusCollision;
        }) {
            if (layer->m_levelSettings) {
                return layer->m_levelSettings
                    ->m_fixRadiusCollision;
            }
        }

        return true;
    }

    bool isSpeedPortal(int id) {
        switch (id) {
            case 200:
            case 201:
            case 202:
            case 203:
            case 1334:
                return true;

            default:
                return false;
        }
    }

    enum class ObjectKind {
        None,
        Hazard,
        Solid,
        SlopeHazard,
        SlopeSolid,
        Orb,
        Interactive,
        EditorTrigger
    };

    ObjectKind classifyObject(
        GameObject* object,
        Config const& config,
        bool editor
    ) {
        if (!object) {
            return ObjectKind::None;
        }

        int id = object->m_objectID;
        int type = static_cast<int>(object->m_objectType);

        if (isSpeedPortal(id)) {
            return config.showInteractive
                ? ObjectKind::Interactive
                : ObjectKind::None;
        }

        if (type == 7 || isNoTouch(object)) {
            return ObjectKind::None;
        }

        switch (type) {
            case 0:
                if (!config.showSolids ||
                    isPassable(object)) {
                    return ObjectKind::None;
                }

                return ObjectKind::Solid;

            case 2:
            case 47:
                return ObjectKind::Hazard;

            case 25:
                if (isSlopeHazard(object)) {
                    return ObjectKind::SlopeHazard;
                }

                if (!config.showSolids ||
                    isPassable(object)) {
                    return ObjectKind::None;
                }

                return ObjectKind::SlopeSolid;

            case 11:
            case 12:
            case 29:
            case 32:
            case 35:
            case 36:
            case 37:
            case 38:
            case 43:
            case 46:
                return config.showOrbs
                    ? ObjectKind::Orb
                    : ObjectKind::None;

            case 3:
            case 4:
            case 5:
            case 6:
            case 8:
            case 9:
            case 10:
            case 13:
            case 14:
            case 15:
            case 16:
            case 17:
            case 18:
            case 19:
            case 22:
            case 23:
            case 24:
            case 26:
            case 27:
            case 28:
            case 30:
            case 31:
            case 33:
            case 34:
            case 41:
            case 42:
            case 44:
                return config.showInteractive
                    ? ObjectKind::Interactive
                    : ObjectKind::None;

            case 20:
            case 40:
                if (editor && config.showInteractive) {
                    return ObjectKind::EditorTrigger;
                }

                return ObjectKind::None;

            default:
                return ObjectKind::None;
        }
    }

    // ============================================================
    // GEOMETRY
    // ============================================================

    using Polygon = std::vector<CCPoint>;

    Polygon rectanglePolygon(CCRect const& rect) {
        if (!validRect(rect)) {
            return {};
        }

        float x0 = rect.origin.x;
        float y0 = rect.origin.y;

        float x1 = x0 + rect.size.width;
        float y1 = y0 + rect.size.height;

        return {
            ccp(x0, y0),
            ccp(x1, y0),
            ccp(x1, y1),
            ccp(x0, y1)
        };
    }

    Polygon convexHull(Polygon points) {
        if (points.size() < 3) {
            return {};
        }

        for (auto const& point : points) {
            if (!validPoint(point)) {
                return {};
            }
        }

        std::sort(
            points.begin(),
            points.end(),
            [](CCPoint const& a, CCPoint const& b) {
                if (a.x == b.x) {
                    return a.y < b.y;
                }

                return a.x < b.x;
            }
        );

        points.erase(
            std::unique(
                points.begin(),
                points.end(),
                [](CCPoint const& a, CCPoint const& b) {
                    return a.x == b.x && a.y == b.y;
                }
            ),
            points.end()
        );

        if (points.size() < 3) {
            return {};
        }

        Polygon lower;
        Polygon upper;

        lower.reserve(points.size());
        upper.reserve(points.size());

        for (auto const& point : points) {
            while (
                lower.size() >= 2 &&
                cross(
                    lower[lower.size() - 2],
                    lower.back(),
                    point
                ) <= 0.f
            ) {
                lower.pop_back();
            }

            lower.push_back(point);
        }

        for (
            auto it = points.rbegin();
            it != points.rend();
            ++it
        ) {
            while (
                upper.size() >= 2 &&
                cross(
                    upper[upper.size() - 2],
                    upper.back(),
                    *it
                ) <= 0.f
            ) {
                upper.pop_back();
            }

            upper.push_back(*it);
        }

        if (lower.empty() || upper.empty()) {
            return {};
        }

        lower.pop_back();
        upper.pop_back();

        lower.insert(
            lower.end(),
            upper.begin(),
            upper.end()
        );

        if (lower.size() < 3) {
            return {};
        }

        return lower;
    }

    Polygon expandPolygon(
        Polygon const& base,
        float halfWidth,
        float halfHeight
    ) {
        if (base.size() < 3 || base.size() > 32) {
            return {};
        }

        if (!finiteFloat(halfWidth) ||
            !finiteFloat(halfHeight)) {
            return {};
        }

        halfWidth = std::max(0.f, halfWidth);
        halfHeight = std::max(0.f, halfHeight);

        Polygon points;

        points.reserve(base.size() * 4);

        for (auto const& point : base) {
            if (!validPoint(point)) {
                return {};
            }

            points.push_back(
                ccp(point.x - halfWidth,
                    point.y - halfHeight)
            );

            points.push_back(
                ccp(point.x + halfWidth,
                    point.y - halfHeight)
            );

            points.push_back(
                ccp(point.x + halfWidth,
                    point.y + halfHeight)
            );

            points.push_back(
                ccp(point.x - halfWidth,
                    point.y + halfHeight)
            );
        }

        return convexHull(std::move(points));
    }

    Polygon circlePolygon(
        CCPoint center,
        float radius
    ) {
        if (!validPoint(center) ||
            !finiteFloat(radius) ||
            radius <= 0.001f ||
            radius > MAX_OBJECT_SIZE) {
            return {};
        }

        Polygon result;
        result.reserve(CIRCLE_SEGMENTS);

        for (int i = 0; i < CIRCLE_SEGMENTS; ++i) {
            float angle =
                static_cast<float>(i) *
                2.f * PI /
                static_cast<float>(CIRCLE_SEGMENTS);

            result.push_back(
                ccp(
                    center.x + std::cos(angle) * radius,
                    center.y + std::sin(angle) * radius
                )
            );
        }

        return result;
    }

    CCPoint rotatePoint(
        CCPoint point,
        CCPoint center,
        float rotationX,
        float rotationY
    ) {
        float rx = rotationX * PI / 180.f;
        float ry = rotationY * PI / 180.f;

        float dx = point.x - center.x;
        float dy = point.y - center.y;

        return ccp(
            center.x +
                dx * std::cos(ry) +
                dy * std::sin(rx),

            center.y -
                dx * std::sin(ry) +
                dy * std::cos(rx)
        );
    }

    Polygon getObjectPolygon(
        GameObject* object,
        CCRect const& rect
    ) {
        if (!object || !validRect(rect)) {
            return {};
        }

        if (useOuterBox(object)) {
            auto* box = object->getOrientedBox();

            if (box) {
                Polygon points;

                points.reserve(4);

                for (int i = 0; i < 4; ++i) {
                    auto point = box->m_corners[i];

                    if (!validPoint(point)) {
                        points.clear();
                        break;
                    }

                    points.push_back(point);
                }

                if (points.size() == 4) {
                    auto hull = convexHull(
                        std::move(points)
                    );

                    if (hull.size() >= 3) {
                        return hull;
                    }
                }
            }
        }

        return rectanglePolygon(rect);
    }

    Polygon getSlopePolygon(
        GameObject* object,
        CCRect const& rect
    ) {
        if (!object || !validRect(rect)) {
            return {};
        }

        auto corners = rectanglePolygon(rect);

        if (corners.size() != 4) {
            return {};
        }

        float rx = object->getRotationX();
        float ry = object->getRotationY();

        if (!finiteFloat(rx) || !finiteFloat(ry)) {
            return {};
        }

        if (useOuterBox(object)) {
            CCPoint center = object->getPosition();

            if (!validPoint(center)) {
                return {};
            }

            for (auto& point : corners) {
                point = rotatePoint(
                    point,
                    center,
                    rx,
                    ry
                );
            }
        }
        else {
            float normalized = std::fmod(rx, 360.f);

            if (normalized < 0.f) {
                normalized += 360.f;
            }

            int steps = static_cast<int>(
                std::lround(normalized / 90.f)
            ) & 3;

            if (steps != 0) {
                std::rotate(
                    corners.begin(),
                    corners.end() - steps,
                    corners.end()
                );
            }
        }

        bool flipX = object->isFlipX();
        bool flipY = object->isFlipY();

        Polygon triangle;

        if (!flipX && !flipY) {
            triangle = {
                corners[0],
                corners[1],
                corners[2]
            };
        }
        else if (flipX && !flipY) {
            triangle = {
                corners[0],
                corners[1],
                corners[3]
            };
        }
        else if (!flipX && flipY) {
            triangle = {
                corners[3],
                corners[2],
                corners[1]
            };
        }
        else {
            triangle = {
                corners[3],
                corners[2],
                corners[0]
            };
        }

        return convexHull(std::move(triangle));
    }

    bool pointInsidePolygon(
        CCPoint point,
        Polygon const& polygon,
        float tolerance = 0.f
    ) {
        if (!validPoint(point) ||
            polygon.size() < 3) {
            return false;
        }

        for (std::size_t i = 0;
             i < polygon.size();
             ++i) {
            auto const& a = polygon[i];
            auto const& b =
                polygon[(i + 1) % polygon.size()];

            float length = distanceBetween(a, b);

            if (length < 0.0001f) {
                continue;
            }

            if (cross(a, b, point) <
                -tolerance * length) {
                return false;
            }
        }

        return true;
    }

    float distanceToEdge(
        CCPoint point,
        Polygon const& polygon
    ) {
        float best = std::numeric_limits<float>::max();

        for (std::size_t i = 0;
             i < polygon.size();
             ++i) {
            auto const& a = polygon[i];
            auto const& b =
                polygon[(i + 1) % polygon.size()];

            float dx = b.x - a.x;
            float dy = b.y - a.y;

            float lengthSquared = dx * dx + dy * dy;

            if (lengthSquared < 0.000001f) {
                continue;
            }

            float t = (
                (point.x - a.x) * dx +
                (point.y - a.y) * dy
            ) / lengthSquared;

            t = std::clamp(t, 0.f, 1.f);

            CCPoint nearest = ccp(
                a.x + dx * t,
                a.y + dy * t
            );

            best = std::min(
                best,
                distanceBetween(point, nearest)
            );
        }

        return best;
    }

    // ============================================================
    // CAMERA
    // ============================================================

    struct ViewBounds {
        float left = 0.f;
        float right = 0.f;
        float bottom = 0.f;
        float top = 0.f;

        bool intersects(
            CCRect const& rect,
            float margin = 0.f
        ) const {
            float x0 = rect.origin.x;
            float y0 = rect.origin.y;

            float x1 = x0 + rect.size.width;
            float y1 = y0 + rect.size.height;

            return
                x1 + margin >= left &&
                x0 - margin <= right &&
                y1 + margin >= bottom &&
                y0 - margin <= top;
        }

        bool contains(
            CCPoint point,
            float margin = 0.f
        ) const {
            return
                point.x >= left - margin &&
                point.x <= right + margin &&
                point.y >= bottom - margin &&
                point.y <= top + margin;
        }
    };

    bool calculateView(
        CCNode* objectLayer,
        float margin,
        ViewBounds& result
    ) {
        if (!objectLayer) {
            return false;
        }

        auto* director = CCDirector::sharedDirector();

        if (!director) {
            return false;
        }

        auto size = director->getWinSize();

        if (!finiteFloat(size.width) ||
            !finiteFloat(size.height) ||
            size.width <= 0.f ||
            size.height <= 0.f) {
            return false;
        }

        float sx = objectLayer->getScaleX();
        float sy = objectLayer->getScaleY();

        if (!finiteFloat(sx) ||
            !finiteFloat(sy) ||
            std::abs(sx) < 0.0001f ||
            std::abs(sy) < 0.0001f) {
            return false;
        }

        std::array<CCPoint, 4> corners = {
            objectLayer->convertToNodeSpace(
                ccp(0.f, 0.f)
            ),

            objectLayer->convertToNodeSpace(
                ccp(size.width, 0.f)
            ),

            objectLayer->convertToNodeSpace(
                ccp(size.width, size.height)
            ),

            objectLayer->convertToNodeSpace(
                ccp(0.f, size.height)
            )
        };

        for (auto const& point : corners) {
            if (!validPoint(point)) {
                return false;
            }
        }

        result.left = corners[0].x;
        result.right = corners[0].x;
        result.bottom = corners[0].y;
        result.top = corners[0].y;

        for (auto const& point : corners) {
            result.left = std::min(
                result.left, point.x
            );

            result.right = std::max(
                result.right, point.x
            );

            result.bottom = std::min(
                result.bottom, point.y
            );

            result.top = std::max(
                result.top, point.y
            );
        }

        result.left -= margin;
        result.right += margin;
        result.bottom -= margin;
        result.top += margin;

        return true;
    }

    // ============================================================
    // PLAYER STATE
    // ============================================================

    struct TrailSample {
        CCPoint position = ccp(0.f, 0.f);
        double time = 0.0;
        bool breakBefore = false;
    };

    struct PlayerState {
        bool initialized = false;
        bool valid = false;
        bool dead = false;

        bool wave = false;
        bool spider = false;

        CCPoint center = ccp(0.f, 0.f);

        float outerHW = 15.f;
        float outerHH = 15.f;

        float innerHW = 4.5f;
        float innerHH = 4.5f;

        double clock = 0.0;

        std::deque<TrailSample> trail;

        void reset() {
            initialized = false;
            valid = false;
            dead = false;

            wave = false;
            spider = false;

            center = ccp(0.f, 0.f);

            outerHW = 15.f;
            outerHH = 15.f;

            innerHW = 4.5f;
            innerHH = 4.5f;

            clock = 0.0;

            trail.clear();
        }

        void update(
            PlayerObject* player,
            Config const& config,
            float dt,
            bool editor
        ) {
            if (!player) {
                valid = false;
                return;
            }

            bool previouslyDead = dead;

            dead = player->m_isDead;

            if (previouslyDead && !dead) {
                reset();
            }

            if (dead && initialized) {
                return;
            }

            auto rect = player->getObjectRect();

            if (!validRect(rect)) {
                valid = false;
                return;
            }

            CCPoint newCenter = ccp(
                rect.origin.x + rect.size.width * 0.5f,
                rect.origin.y + rect.size.height * 0.5f
            );

            if (!validPoint(newCenter)) {
                valid = false;
                return;
            }

            center = newCenter;

            valid = true;

            wave = player->m_isDart;
            spider = player->m_isSpider;

            float targetHW = std::clamp(
                rect.size.width * 0.5f,
                0.1f,
                500.f
            );

            float targetHH = std::clamp(
                rect.size.height * 0.5f,
                0.1f,
                500.f
            );

            if (!initialized ||
                !config.smoothMorph ||
                dt <= 0.f) {
                outerHW = targetHW;
                outerHH = targetHH;
            }
            else {
                float factor =
                    1.f - std::exp(
                        -config.morphSpeed * dt
                    );

                factor = std::clamp(
                    factor, 0.f, 1.f
                );

                outerHW += (
                    targetHW - outerHW
                ) * factor;

                outerHH += (
                    targetHH - outerHH
                ) * factor;
            }

            innerHW = outerHW * 0.30f;
            innerHH = outerHH * 0.30f;

            initialized = true;

            if (!config.showTrail) {
                trail.clear();
                return;
            }

            if (dead) {
                return;
            }

            clock += static_cast<double>(dt);

            if (!editor && config.trailLength <= 0.f) {
                trail.clear();
                return;
            }

            bool shouldAdd = trail.empty();
            bool shouldBreak = false;

            if (!trail.empty()) {
                float d2 = distanceSquared(
                    center,
                    trail.back().position
                );

                shouldAdd = d2 > 0.20f;
                shouldBreak = d2 > 160.f * 160.f;
            }

            if (shouldAdd) {
                trail.push_back({
                    center,
                    clock,
                    shouldBreak
                });
            }

            std::size_t maximum = editor
                ? MAX_EDITOR_TRAIL_POINTS
                : MAX_TRAIL_POINTS;

            while (trail.size() > maximum) {
                trail.pop_front();
            }

            if (!editor) {
                while (
                    !trail.empty() &&
                    clock - trail.front().time >
                        static_cast<double>(
                            config.trailLength
                        )
                ) {
                    trail.pop_front();
                }
            }
        }
    };

    // ============================================================
    // PLAYER VISIBILITY
    // ============================================================

    struct VisibilityState {
        Ref<PlayerObject> player;

        bool hidden = false;
        GLubyte previousOpacity = 255;

        void restore() {
            if (hidden && player) {
                if (player->getOpacity() == 0) {
                    player->setOpacity(previousOpacity);
                }
            }

            hidden = false;
            player = nullptr;
        }

        void apply(
            PlayerObject* target,
            bool shouldHide
        ) {
            if (!target || !shouldHide) {
                restore();
                return;
            }

            if (player.data() != target) {
                restore();

                player = target;
            }

            if (!hidden) {
                previousOpacity = target->getOpacity();
                hidden = true;
            }
            else if (target->getOpacity() != 0) {
                previousOpacity = target->getOpacity();
            }

            if (target->getOpacity() != 0) {
                target->setOpacity(0);
            }
        }
    };

    // ============================================================
    // DEATH LOG
    // ============================================================

    struct DeathCandidate {
        bool found = false;

        int objectID = 0;
        int kind = 0;

        float distance =
            std::numeric_limits<float>::max();

        void reset() {
            found = false;

            objectID = 0;
            kind = 0;

            distance =
                std::numeric_limits<float>::max();
        }

        void consider(
            int id,
            ObjectKind objectKind,
            float newDistance
        ) {
            if (!finiteFloat(newDistance) ||
                newDistance < 0.f) {
                return;
            }

            if (newDistance >= distance) {
                return;
            }

            found = true;

            objectID = id;
            kind = static_cast<int>(objectKind);

            distance = newDistance;
        }

        void write(
            double time,
            int playerIndex
        ) const {
            auto* mod = Mod::get();

            if (!mod) {
                return;
            }

            auto path = std::filesystem::path(
                mod->getSaveDir()
            ) / "death_log.csv";

            std::ofstream file(
                path,
                std::ios::out | std::ios::app
            );

            if (!file.is_open()) {
                return;
            }

            file.seekp(0, std::ios::end);

            if (file.tellp() == std::streampos(0)) {
                file
                    << "time,player,objectID,"
                    << "zoneKind,distToEdge,inside\n";
            }

            file
                << time << ','
                << playerIndex << ','
                << objectID << ','
                << kind << ','
                << (found ? distance : -1.f) << ','
                << (found ? 1 : 0)
                << '\n';
        }
    };

    // ============================================================
    // OVERLAY
    // ============================================================

    struct Overlay {
        Config config;

        Ref<CCDrawNode> zones;
        Ref<CCDrawNode> foreground;

        PlayerState p1;
        PlayerState p2;

        VisibilityState visibility1;
        VisibilityState visibility2;

        DeathCandidate death1;
        DeathCandidate death2;

        bool configLoaded = false;
        bool wasEditorPlaying = false;
        bool wasDual = false;

        bool previousDeath1 = false;
        bool previousDeath2 = false;

        float reloadTimer = 0.f;

        double elapsed = 0.0;

        std::size_t drawCommands = 0;

        bool updating = false;

        void loadConfig() {
            config.reload();

            configLoaded = true;

            reloadTimer = 0.f;
        }

        void clearDrawing() {
            if (zones) {
                zones->clear();
            }

            if (foreground) {
                foreground->clear();
            }

            drawCommands = 0;
        }

        void restorePlayers() {
            visibility1.restore();
            visibility2.restore();
        }

        void reset() {
            restorePlayers();

            p1.reset();
            p2.reset();

            death1.reset();
            death2.reset();

            previousDeath1 = false;
            previousDeath2 = false;

            wasDual = false;

            clearDrawing();
        }

        void shutdown() {
            reset();

            if (zones) {
                if (zones->getParent()) {
                    zones->removeFromParentAndCleanup(
                        true
                    );
                }

                zones = nullptr;
            }

            if (foreground) {
                if (foreground->getParent()) {
                    foreground
                        ->removeFromParentAndCleanup(
                            true
                        );
                }

                foreground = nullptr;
            }
        }

        bool ensureNodes(CCNode* parent) {
            if (!parent) {
                return false;
            }

            if (zones &&
                zones->getParent() != parent) {
                if (zones->getParent()) {
                    zones->removeFromParentAndCleanup(
                        true
                    );
                }

                zones = nullptr;
            }

            if (foreground &&
                foreground->getParent() != parent) {
                if (foreground->getParent()) {
                    foreground
                        ->removeFromParentAndCleanup(
                            true
                        );
                }

                foreground = nullptr;
            }

            if (!zones) {
                auto* node = CCDrawNode::create();

                if (!node) {
                    return false;
                }

                node->setID("ih-zones"_spr);

                parent->addChild(node, 99998);

                zones = node;
            }

            if (!foreground) {
                auto* node = CCDrawNode::create();

                if (!node) {
                    return false;
                }

                node->setID("ih-foreground"_spr);

                parent->addChild(node, 99999);

                foreground = node;
            }

            return zones && foreground;
        }

        bool canDraw() const {
            return drawCommands < MAX_DRAW_COMMANDS;
        }

        void drawPolygonSafe(
            CCDrawNode* node,
            Polygon& polygon,
            ccColor4F fill,
            float outlineWidth,
            ccColor4F outline
        ) {
            if (!node ||
                polygon.size() < 3 ||
                polygon.size() > 128 ||
                !canDraw()) {
                return;
            }

            float area = 0.f;

            auto const origin = polygon.front();

            for (std::size_t i = 0;
                 i < polygon.size();
                 ++i) {
                auto const& a = polygon[i];

                auto const& b =
                    polygon[(i + 1) % polygon.size()];

                if (!validPoint(a) ||
                    !validPoint(b)) {
                    return;
                }

                if (distanceSquared(a, b) <
                    0.000001f) {
                    return;
                }

                area += cross(origin, a, b);
            }

            if (!finiteFloat(area) ||
                std::abs(area) < 0.0001f) {
                return;
            }

            if (area < 0.f) {
                std::reverse(
                    polygon.begin(),
                    polygon.end()
                );
            }

            outlineWidth = safeFloat(
                outlineWidth,
                0.f,
                0.f,
                10.f
            );

            node->drawPolygon(
                polygon.data(),
                static_cast<unsigned int>(
                    polygon.size()
                ),
                fill,
                outlineWidth,
                outline
            );

            ++drawCommands;
        }

        void drawDotSafe(
            CCDrawNode* node,
            CCPoint point,
            float radius,
            ccColor4F color
        ) {
            if (!node ||
                !validPoint(point) ||
                !finiteFloat(radius) ||
                radius <= 0.001f ||
                radius > 10000.f) {
                return;
            }

            node->drawDot(
                point,
                radius,
                color
            );
        }

        void drawTrail(
            PlayerState const& state,
            ccColor3B color,
            bool editor,
            ViewBounds const& view
        ) {
            if (!foreground ||
                !config.showTrail ||
                state.trail.size() < 2) {
                return;
            }

            float outerWidth = std::max(
                0.35f,
                config.dotSize
            );

            float innerWidth = std::max(
                0.20f,
                config.dotSize *
                    config.pinpointRatio
            );

            ccColor3B innerColor =
                contrastColor(color);

            std::size_t drawnSegments = 0;

            constexpr std::size_t MAX_SEGMENTS = 3000;

            for (std::size_t i = state.trail.size() - 1;
                 i > 0;
                 --i) {
                if (drawnSegments >= MAX_SEGMENTS) {
                    break;
                }

                auto const& first =
                    state.trail[i - 1];

                auto const& second =
                    state.trail[i];

                if (second.breakBefore) {
                    continue;
                }

                if (!validPoint(first.position) ||
                    !validPoint(second.position)) {
                    continue;
                }

                if (!view.contains(
                        first.position, 180.f
                    ) &&
                    !view.contains(
                        second.position, 180.f
                    )) {
                    continue;
                }

                float d2 = distanceSquared(
                    first.position,
                    second.position
                );

                if (d2 < 0.0001f ||
                    d2 > 160.f * 160.f) {
                    continue;
                }

                float factor = 1.f;

                if (!editor) {
                    if (config.trailLength <= 0.f) {
                        break;
                    }

                    double age =
                        state.clock - second.time;

                    factor = static_cast<float>(
                        1.0 - age /
                        static_cast<double>(
                            config.trailLength
                        )
                    );

                    factor = std::clamp(
                        factor, 0.f, 1.f
                    );

                    if (factor <= 0.f) {
                        continue;
                    }
                }

                float widthFactor =
                    0.35f + 0.65f * factor;

                foreground->drawSegment(
                    first.position,
                    second.position,
                    outerWidth * widthFactor,
                    makeColor(
                        color,
                        0.55f * factor
                    )
                );

                foreground->drawSegment(
                    first.position,
                    second.position,
                    innerWidth * widthFactor,
                    makeColor(
                        innerColor,
                        0.92f * factor
                    )
                );

                ++drawnSegments;
            }
        }

        void drawPlayer(
            PlayerState const& state,
            ccColor3B color,
            float cameraScale
        ) {
            if (!foreground ||
                !state.valid ||
                !validPoint(state.center)) {
                return;
            }

            float boost = 1.f;

            if (cameraScale > 0.02f &&
                cameraScale < 0.6f) {
                boost = std::clamp(
                    0.6f / cameraScale,
                    1.f,
                    2.5f
                );
            }

            float outerRadius =
                config.dotSize * boost;

            float haloRadius =
                outerRadius + 0.35f * boost;

            float innerRadius = std::max(
                0.25f * boost,
                outerRadius * config.pinpointRatio
            );

            drawDotSafe(
                foreground.data(),
                state.center,
                haloRadius,
                {0.f, 0.f, 0.f, 0.69f}
            );

            drawDotSafe(
                foreground.data(),
                state.center,
                outerRadius,
                makeColor(color, 1.f)
            );

            drawDotSafe(
                foreground.data(),
                state.center,
                innerRadius,
                makeColor(
                    contrastColor(color),
                    1.f
                )
            );

            if (!config.showInnerBox) {
                return;
            }

            if (state.innerHW <= 0.1f ||
                state.innerHH <= 0.1f) {
                return;
            }

            CCRect rect(
                state.center.x - state.innerHW,
                state.center.y - state.innerHH,
                state.innerHW * 2.f,
                state.innerHH * 2.f
            );

            auto polygon = rectanglePolygon(rect);

            if (polygon.size() != 4) {
                return;
            }

            foreground->drawPolygon(
                polygon.data(),
                static_cast<unsigned int>(
                    polygon.size()
                ),
                {0.f, 0.f, 0.f, 0.f},
                0.35f * boost,
                makeColor(color, 0.7f)
            );
        }

        Polygon buildZone(
            GameObject* object,
            ObjectKind kind,
            CCRect const& rect,
            PlayerState const& state,
            bool fixRadius
        ) {
            if (!object || !validRect(rect)) {
                return {};
            }

            float hw = state.outerHW;
            float hh = state.outerHH;

            if (kind == ObjectKind::Solid) {
                hw = state.innerHW;
                hh = state.innerHH;
            }

            if (kind == ObjectKind::SlopeSolid &&
                (state.wave || state.spider)) {
                hw = state.innerHW;
                hh = state.innerHH;
            }

            if (kind == ObjectKind::EditorTrigger) {
                return rectanglePolygon(rect);
            }

            if (kind == ObjectKind::SlopeSolid ||
                kind == ObjectKind::SlopeHazard) {
                auto triangle = getSlopePolygon(
                    object,
                    rect
                );

                return expandPolygon(
                    triangle,
                    hw,
                    hh
                );
            }

            float radius = object->getObjectRadius();

            if (finiteFloat(radius) &&
                radius > 0.001f &&
                radius < MAX_OBJECT_SIZE) {
                CCPoint center =
                    object->getRealPosition();

                if (!validPoint(center)) {
                    return {};
                }

                if (fixRadius) {
                    return circlePolygon(
                        center,
                        radius + hw
                    );
                }

                // Аппроксимация старого режима
                // круговых коллизий.

                auto circle = circlePolygon(
                    center,
                    radius
                );

                return expandPolygon(
                    circle,
                    hw,
                    hh
                );
            }

            if (!useOuterBox(object)) {
                CCRect expanded(
                    rect.origin.x - hw,
                    rect.origin.y - hh,
                    rect.size.width + 2.f * hw,
                    rect.size.height + 2.f * hh
                );

                return rectanglePolygon(expanded);
            }

            auto base = getObjectPolygon(
                object,
                rect
            );

            return expandPolygon(
                base,
                hw,
                hh
            );
        }

        void renderZone(
            GameObject* object,
            ObjectKind kind,
            CCRect const& rect,
            PlayerState const& state,
            PlayerState const* secondState,
            ccColor3B baseColor,
            bool fixRadius,
            DeathCandidate* candidate,
            DeathCandidate* secondCandidate
        ) {
            if (!object || !zones || !canDraw()) {
                return;
            }

            auto polygon = buildZone(
                object,
                kind,
                rect,
                state,
                fixRadius
            );

            if (polygon.size() < 3) {
                return;
            }

            float alpha =
                static_cast<float>(
                    config.zoneOpacity
                ) / 255.f;

            float outlineAlpha =
                static_cast<float>(
                    config.outlineOpacity
                ) / 255.f;

            if (config.proximityHeat &&
                state.valid) {
                CCPoint center = ccp(
                    rect.origin.x +
                        rect.size.width * 0.5f,

                    rect.origin.y +
                        rect.size.height * 0.5f
                );

                float distance = distanceBetween(
                    center,
                    state.center
                );

                if (secondState &&
                    secondState->valid) {
                    distance = std::min(
                        distance,
                        distanceBetween(
                            center,
                            secondState->center
                        )
                    );
                }

                float heat = std::clamp(
                    1.f - distance / 900.f,
                    0.45f,
                    1.f
                );

                alpha *= heat;
            }

            float width = config.zoneOutline
                ? config.outlineWidth
                : 0.f;

            if (!config.zoneOutline) {
                outlineAlpha = 0.f;
            }

            bool hot = false;

            auto checkPlayer = [&](
                PlayerState const& checked,
                DeathCandidate* result
            ) {
                if (!checked.valid) {
                    return;
                }

                bool inside = pointInsidePolygon(
                    checked.center,
                    polygon
                );

                if (inside &&
                    result &&
                    checked.dead &&
                    config.deathLog) {
                    result->consider(
                        object->m_objectID,
                        kind,
                        distanceToEdge(
                            checked.center,
                            polygon
                        )
                    );
                }

                if (config.hotZoneHighlight) {
                    if (inside ||
                        pointInsidePolygon(
                            checked.center,
                            polygon,
                            1.5f
                        )) {
                        hot = true;
                    }
                }
            };

            checkPlayer(state, candidate);

            if (secondState) {
                checkPlayer(
                    *secondState,
                    secondCandidate
                );
            }

            if (alpha > 0.f ||
                (width > 0.f && outlineAlpha > 0.f)) {
                drawPolygonSafe(
                    zones.data(),
                    polygon,
                    makeColor(baseColor, alpha),
                    width,
                    makeColor(
                        brighten(baseColor),
                        outlineAlpha
                    )
                );
            }

            if (hot && config.hotOpacity > 0.f) {
                float pulse =
                    0.5f + 0.5f *
                    static_cast<float>(
                        std::sin(elapsed * 9.0)
                    );

                float hotAlpha =
                    config.hotOpacity *
                    (0.35f + 0.65f * pulse);

                drawPolygonSafe(
                    zones.data(),
                    polygon,
                    {1.f, 1.f, 1.f, hotAlpha},
                    0.f,
                    {0.f, 0.f, 0.f, 0.f}
                );
            }
        }

        void renderObjects(
            GJBaseGameLayer* layer,
            bool editor,
            bool editMode,
            bool dual,
            ViewBounds const& view
        ) {
            if (!layer ||
                !layer->m_objects ||
                !zones) {
                return;
            }

            bool fixRadius =
                fixRadiusCollision(layer);

            bool asymmetricOuter = dual && (
                std::abs(
                    p1.outerHW - p2.outerHW
                ) > 0.25f ||

                std::abs(
                    p1.outerHH - p2.outerHH
                ) > 0.25f
            );

            bool asymmetricInner = dual && (
                std::abs(
                    p1.innerHW - p2.innerHW
                ) > 0.25f ||

                std::abs(
                    p1.innerHH - p2.innerHH
                ) > 0.25f ||

                p1.wave != p2.wave ||
                p1.spider != p2.spider
            );

            float inflate = std::max({
                p1.outerHW,
                p1.outerHH,
                p2.outerHW,
                p2.outerHH,
                20.f
            });

            std::size_t visibleCount = 0;

            for (auto* object :
                 CCArrayExt<GameObject*>(
                     layer->m_objects
                 )) {
                if (!canDraw() ||
                    visibleCount >=
                        MAX_VISIBLE_OBJECTS) {
                    break;
                }

                if (!object) {
                    continue;
                }

                if (object == layer->m_player1 ||
                    object == layer->m_player2) {
                    continue;
                }

                if (static_cast<int>(
                        object->m_objectType
                    ) == 7) {
                    continue;
                }

                if (!editMode &&
                    object->m_isGroupDisabled) {
                    continue;
                }

                float x = object->getPositionX();
                float y = object->getPositionY();

                if (!finiteFloat(x) ||
                    !finiteFloat(y)) {
                    continue;
                }

                // Быстрая предварительная фильтрация.

                if (!view.contains(
                        ccp(x, y),
                        500.f + inflate
                    )) {
                    continue;
                }

                ObjectKind kind = classifyObject(
                    object,
                    config,
                    editor
                );

                if (kind == ObjectKind::None) {
                    continue;
                }

                auto rect = object->getObjectRect();

                if (!validRect(rect)) {
                    continue;
                }

                if (!view.intersects(rect, inflate)) {
                    continue;
                }

                ++visibleCount;

                switch (kind) {
                    case ObjectKind::Hazard:
                    case ObjectKind::SlopeHazard: {
                        renderZone(
                            object,
                            kind,
                            rect,
                            p1,
                            dual && !asymmetricOuter
                                ? &p2 : nullptr,
                            config.hazardColor,
                            fixRadius,
                            &death1,
                            dual && !asymmetricOuter
                                ? &death2 : nullptr
                        );

                        if (asymmetricOuter) {
                            renderZone(
                                object,
                                kind,
                                rect,
                                p2,
                                nullptr,
                                config.p2HazardColor,
                                fixRadius,
                                &death2,
                                nullptr
                            );
                        }

                        break;
                    }

                    case ObjectKind::Solid:
                    case ObjectKind::SlopeSolid: {
                        ccColor3B color1 = p1.wave
                            ? config.hazardColor
                            : config.solidColor;

                        ccColor3B color2 = p2.wave
                            ? config.p2HazardColor
                            : config.p2SolidColor;

                        bool asymmetric =
                            asymmetricInner ||
                            (
                                kind ==
                                    ObjectKind::SlopeSolid &&
                                asymmetricOuter
                            );

                        renderZone(
                            object,
                            kind,
                            rect,
                            p1,
                            dual && !asymmetric
                                ? &p2 : nullptr,
                            color1,
                            fixRadius,
                            &death1,
                            dual && !asymmetric
                                ? &death2 : nullptr
                        );

                        if (dual && asymmetric) {
                            renderZone(
                                object,
                                kind,
                                rect,
                                p2,
                                nullptr,
                                color2,
                                fixRadius,
                                &death2,
                                nullptr
                            );
                        }

                        break;
                    }

                    case ObjectKind::Orb:
                    case ObjectKind::Interactive:
                    case ObjectKind::EditorTrigger: {
                        ccColor3B color =
                            kind == ObjectKind::Orb
                                ? config.orbColor
                                : config.interactiveColor;

                        renderZone(
                            object,
                            kind,
                            rect,
                            p1,
                            dual && !asymmetricOuter
                                ? &p2 : nullptr,
                            color,
                            fixRadius,
                            nullptr,
                            nullptr
                        );

                        if (dual &&
                            asymmetricOuter &&
                            kind !=
                                ObjectKind::EditorTrigger) {
                            renderZone(
                                object,
                                kind,
                                rect,
                                p2,
                                nullptr,
                                color,
                                fixRadius,
                                nullptr,
                                nullptr
                            );
                        }

                        break;
                    }

                    default:
                        break;
                }
            }
        }

        void update(
            GJBaseGameLayer* layer,
            float deltaTime,
            bool editor,
            bool editMode,
            bool practiceAllowed
        ) {
            if (updating) {
                return;
            }

            struct UpdateGuard {
                bool& flag;

                explicit UpdateGuard(bool& value)
                    : flag(value) {
                    flag = true;
                }

                ~UpdateGuard() {
                    flag = false;
                }
            };

            UpdateGuard guard(updating);

            if (!layer ||
                !layer->m_objectLayer) {
                clearDrawing();
                restorePlayers();
                return;
            }

            float dt = safeFloat(
                deltaTime,
                0.f,
                0.f,
                0.1f
            );

            elapsed += static_cast<double>(dt);

            reloadTimer += dt;

            if (!configLoaded ||
                reloadTimer >= 0.35f) {
                loadConfig();
            }

            clearDrawing();

            if (!config.enabled) {
                restorePlayers();

                p1.trail.clear();
                p2.trail.clear();

                return;
            }

            if (config.onlyPractice &&
                !editor &&
                !practiceAllowed) {
                restorePlayers();

                p1.trail.clear();
                p2.trail.clear();

                return;
            }

            bool playing = editor && !editMode;

            if (playing && !wasEditorPlaying) {
                reset();
            }

            wasEditorPlaying = playing;

            auto* player1 = layer->m_player1;

            auto* player2 =
                layer->m_gameState.m_isDualMode
                    ? layer->m_player2
                    : nullptr;

            bool dual =
                player2 != nullptr &&
                !editMode;

            if (!editMode && !player1) {
                restorePlayers();
                return;
            }

            if (!editMode) {
                p1.update(
                    player1,
                    config,
                    dt,
                    editor
                );

                if (dual) {
                    p2.update(
                        player2,
                        config,
                        dt,
                        editor
                    );
                }
                else if (wasDual) {
                    visibility2.restore();

                    p2.reset();
                }
            }
            else {
                p1.valid = false;
                p2.valid = false;

                p1.dead = false;
                p2.dead = false;

                p1.wave = false;
                p1.spider = false;

                p1.outerHW = 15.f;
                p1.outerHH = 15.f;

                p1.innerHW = 4.5f;
                p1.innerHH = 4.5f;
            }

            wasDual = dual;

            bool dead1 =
                !editMode &&
                player1 &&
                player1->m_isDead;

            bool dead2 =
                dual &&
                player2 &&
                player2->m_isDead;

            bool newDeath1 =
                dead1 && !previousDeath1;

            bool newDeath2 =
                dead2 && !previousDeath2;

            previousDeath1 = dead1;
            previousDeath2 = dead2;

            bool active =
                !config.showOnDeath ||
                editMode ||
                dead1 ||
                dead2;

            if (!active) {
                restorePlayers();
                return;
            }

            if (!ensureNodes(
                    layer->m_objectLayer
                )) {
                restorePlayers();
                return;
            }

            ViewBounds view;

            if (!calculateView(
                    layer->m_objectLayer,
                    config.extraMargin,
                    view
                )) {
                restorePlayers();
                return;
            }

            bool hide =
                config.hidePlayer &&
                !editMode;

            visibility1.apply(
                player1,
                hide && p1.valid
            );

            visibility2.apply(
                player2,
                hide && dual && p2.valid
            );

            death1.reset();
            death2.reset();

            renderObjects(
                layer,
                editor,
                editMode,
                dual,
                view
            );

            if (config.deathLog) {
                if (newDeath1) {
                    death1.write(elapsed, 1);
                }

                if (newDeath2) {
                    death2.write(elapsed, 2);
                }
            }

            if (config.showTrail) {
                drawTrail(
                    p1,
                    config.p1DotColor,
                    editor,
                    view
                );

                if (dual ||
                    (editMode &&
                     !p2.trail.empty())) {
                    drawTrail(
                        p2,
                        config.p2DotColor,
                        editor,
                        view
                    );
                }
            }

            if (!editMode) {
                float cameraScale = std::abs(
                    static_cast<float>(
                        layer->m_objectLayer
                            ->getScaleX()
                    )
                );

                cameraScale = safeFloat(
                    cameraScale,
                    1.f,
                    0.001f,
                    100.f
                );

                drawPlayer(
                    p1,
                    config.p1DotColor,
                    cameraScale
                );

                if (dual) {
                    drawPlayer(
                        p2,
                        config.p2DotColor,
                        cameraScale
                    );
                }
            }
        }
    };

} // namespace

// ================================================================
// PLAY LAYER
// ================================================================

class $modify(IHPlayLayer, PlayLayer) {
    struct Fields {
        Overlay overlay;
    };

    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);

        if (!this->m_objectLayer) {
            return;
        }

        bool practiceAllowed =
            this->m_isPracticeMode ||
            this->m_isTestMode;

        m_fields->overlay.update(
            this,
            dt,
            false,
            false,
            practiceAllowed
        );
    }

    void resetLevel() {
        m_fields->overlay.reset();

        PlayLayer::resetLevel();
    }

    void onExit() {
        m_fields->overlay.shutdown();

        PlayLayer::onExit();
    }

    void ihRefreshConfig() {
        auto& overlay = m_fields->overlay;

        overlay.loadConfig();

        if (!overlay.config.enabled ||
            !overlay.config.hidePlayer) {
            overlay.restorePlayers();
        }

        if (!overlay.config.enabled) {
            overlay.clearDrawing();
        }
    }
};

// ================================================================
// LEVEL EDITOR
// ================================================================

class $modify(IHEditorLayer, LevelEditorLayer) {
    struct Fields {
        Overlay overlay;
    };

    void updateVisibility(float dt) {
        LevelEditorLayer::updateVisibility(dt);

        if (!this->m_objectLayer) {
            return;
        }

        bool editMode =
            this->m_playbackMode ==
                PlaybackMode::Not;

        m_fields->overlay.update(
            this,
            dt,
            true,
            editMode,
            true
        );
    }
};

// ================================================================
// PAUSE LAYER
// ================================================================

class $modify(IHPauseLayer, PauseLayer) {
    void onToggleIH(CCObject* sender) {
        auto* mod = Mod::get();

        if (!mod) {
            return;
        }

        if (!mod->getSetting("enabled")) {
            log::warn(
                "IH: Missing 'enabled' setting"
            );

            return;
        }

        bool enabled = readSetting<bool>(
            "enabled",
            true
        );

        bool next = !enabled;

        mod->setSettingValue<bool>(
            "enabled",
            next
        );

        auto* item = typeinfo_cast<
            CCMenuItemSpriteExtra*
        >(sender);

        if (item) {
            auto* sprite = ButtonSprite::create(
                "IH",
                "bigFont.fnt",
                next
                    ? "GJ_button_01.png"
                    : "GJ_button_06.png",
                0.8f
            );

            if (sprite) {
                sprite->setScale(0.7f);

                item->setNormalImage(sprite);
            }
        }

        if (auto* playLayer = PlayLayer::get()) {
            static_cast<IHPlayLayer*>(
                playLayer
            )->ihRefreshConfig();
        }
    }

    void customSetup() {
        PauseLayer::customSetup();

        if (!readSetting<bool>(
                "pause-button",
                true
            )) {
            return;
        }

        if (!Mod::get()->getSetting("enabled")) {
            return;
        }

        if (this->getChildByID(
                "ih-toggle-menu"_spr
            )) {
            return;
        }

        bool enabled = readSetting<bool>(
            "enabled",
            true
        );

        auto* sprite = ButtonSprite::create(
            "IH",
            "bigFont.fnt",
            enabled
                ? "GJ_button_01.png"
                : "GJ_button_06.png",
            0.8f
        );

        if (!sprite) {
            return;
        }

        sprite->setScale(0.7f);

        auto* menu = CCMenu::create();

        if (!menu) {
            return;
        }

        auto* button =
            CCMenuItemSpriteExtra::create(
                sprite,
                this,
                menu_selector(
                    IHPauseLayer::onToggleIH
                )
            );

        if (!button) {
            return;
        }

        menu->setID("ih-toggle-menu"_spr);

        menu->setPosition(
            ccp(0.f, 0.f)
        );

        button->setID(
            "toggle-inversive-hitbox"_spr
        );

        button->setPosition(
            ccp(34.f, 34.f)
        );

        menu->addChild(button);

        this->addChild(menu, 1000);
    }
};
