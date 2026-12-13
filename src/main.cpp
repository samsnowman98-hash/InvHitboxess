// ============================================================================
// Inversive Hitboxes — исправленная версия (GD 2.2091 / Geode)
//
// Все исправления выверены по декомпилированному коду GD 2.2
// (GJBaseGameLayer::checkCollisions / GameObject::getObjectRect /
//  GameObject::updateOrientedBox / GameObject::updateIsOriented):
//
// 1. Хитбокс игрока (GameObject::m_width/m_height, PlayerObject::resetPlayerIcon
//    и переключение режимов):
//      куб/корабль/шар/НЛО/робот/свинг = 30x30, ВОЛНА (m_isDart) = 10x10,
//      ПАУК (m_isSpider) = 27x27; мини-режим умножает через setScale(m_vehicleSize),
//      т.е. PlayerObject::getObjectRect() УЖЕ содержит истинный внешний хитбокс.
// 2. Смерть от опасности (hazard) = пересечение ВНЕШНЕГО rect игрока с rect
//    объекта (для волны и паука — их собственные размеры 10x10 / 27x27).
// 3. Круглые опасности (m_objectRadius > 0, пилы) при включённом
//    "Fix Radius Collision" (LevelSettingsObject::m_fixRadiusCollision, по
//    умолчанию true): смерть = dist(центр игрока, центр объекта) <= R + (ширина
//    rect игрока)/2. Зона смерти — ТОЧНЫЙ КРУГ, а не скруглённый прямоугольник.
// 4. Повёрнутые объекты (GameObject::updateIsOriented): флаг
//    m_shouldUseOuterOb ставится ТОЛЬКО для объектов, повёрнутых не на
//    кратный 90° угол (не круг, не декой). Смерть от такого объекта требует
//    ОДНОВРЕМЕННО пересечения AABB и OBB — зона = пересечение двух областей.
//    OBB строится из ХИТБОКСНЫХ размеров (m_width/m_height) — берем углы
//    прямо из OBB2D::m_corners.
// 5. Смерть от блока (краш) определяется ВНУТРЕННИМ хитбоксом игрока (~0.3x
//    внешнего) у ВСЕХ режимов, включая волну: она умирает, когда внутренний
//    бокс касается блока/слоупа; там, где внешний бокс лишь задевает, волна
//    пролетает (зона не рисуется). Для волны блоки красятся КРАСНЫМ, кроме
//    д-блоков (блоков, поставленных ПОВЕРХ других блоков/слоупов): по ним
//    волна скользит — они СИНИЕ. У паука коллизия при телепорте — по
//    внутреннему боксу, поэтому его зоны "где точка может пролететь" тоже
//    строятся по внутреннему. Остальные режимы — литая зона без окраски.
// 6. Слоупы: угол наклона = atan(h/w) (GameObject::getSlopeAngle), т.е.
//    хитбокс слоупа — диагональ ПОЛОВИНЫ его rect. Катание по слоупу
//    коллидирует внешним боксом: центр игрока едет ровно ПО ГРАНИЦЕ
//    (треугольник + внешний бокс), поэтому зона слоупа строится с внешним
//    боксом — точка на границе ровно в момент смерти, и никогда не внутри.
// 7. Активация орбов/п-padов/порталов — внешним боксом (петля активации).
// 8. Зеркальный портал и триггер камеры трансформируют m_objectLayer
//    (масштаб/поворот/позиция). Оверлей — потомок m_objectLayer и рисуется в
//    системе координат уровня, поэтому любые трансформации камеры/зеркала
//    применяются к хитбоксам автоматически и синхронно с объектами.
// ============================================================================

#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/LevelEditorLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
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

    // Безопасное чтение настройки: если ключа нет в mod.json, возвращаем
    // fallback (и запоминаем отсутствие, чтобы не спамить предупреждениями
    // Geode). Позволяет добавлять новые настройки без правки mod.json.
    template <typename T>
    T getSettingSafe(char const* key, T fallback) {
        auto* mod = Mod::get();
        static std::set<std::string> s_missing;
        std::string k(key);
        if (s_missing.count(k)) return fallback;
        if constexpr (requires { static_cast<bool>(mod->getSetting(key)); }) {
            if (!static_cast<bool>(mod->getSetting(key))) {
                s_missing.insert(k);
                return fallback;
            }
        }
        return mod->getSettingValue<T>(key);
    }

    // Путь к директории сохранения: в свежих SDK getSaveDir() возвращает
    // asp::fs::Path, в старых — std::filesystem::path/std::string.
    // Шаблон обязателен: только в шаблоне if constexpr отбрасывает
    // семантическую проверку несовместимой ветки.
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
        // Счётчик версии настроек: любое изменение настроек -> сброс кэша зон.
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

        // Новые опции (при отсутствии ключей в mod.json применяются
        // значения по умолчанию — см. new-settings-fragment.json).
        bool hotZoneHighlight = true;   // белая пульсация зоны, в которой сейчас точка
        bool proximityHeat = false;     // зоны бледнеют с расстоянием от игрока
        bool showInnerBox = false;      // рамка внутреннего (блок-краш) бокса вокруг точки
        bool deathLog = false;          // CSV-лог смертей для проверки точности зон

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
            version++;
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

            hotZoneHighlight = getSettingSafe<bool>("hot-zone-highlight", true);
            proximityHeat    = getSettingSafe<bool>("proximity-heat", false);
            showInnerBox     = getSettingSafe<bool>("show-inner-box", false);
            deathLog         = getSettingSafe<bool>("death-log", false);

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

    // Флаг GD "объект повёрнут на произвольный угол" (не кратный 90°).
    // Именно этот флаг GD ставит в GameObject::updateIsOriented и
    // использует в checkCollisions для OBB-проверки. Никаких m_isOriented
    // в 2.2091 не существует — прежняя проверка была мёртвым кодом.
    template <typename T>
    bool checkShouldUseOuterOb(T* obj) {
        if constexpr (requires { obj->m_shouldUseOuterOb; }) {
            return obj->m_shouldUseOuterOb;
        }
        return false;
    }

    // Настройка уровня "Fix Radius Collision" (по умолчанию в GD = true).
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
    bool extractOBBCorners(T* obb, CCPoint out[4]) {
        if (!obb) return false;
        if constexpr (requires { obb->m_corners; }) {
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
    // ГЕОМЕТРИЯ
    // -----------------------------------------------------------------

    float normalizeAngle360(float deg) {
        float a = std::fmod(deg, 360.f);
        if (a < 0.f) a += 360.f;
        return a;
    }

    // Поворот/перекос точки вокруг pivot по конвенции Cocos2d-x (rot > 0 = по
    // часовой на экране). Совпадает с матрицей nodeToParentTransform и с
    // ориентацией OBB в GD (calculateWithCenter получает -getObjectRotation()
    // в математической конвенции — результат идентичен).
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

    bool isValidQuad(CCPoint const q[4]) {
        float minX = std::min({ q[0].x, q[1].x, q[2].x, q[3].x });
        float maxX = std::max({ q[0].x, q[1].x, q[2].x, q[3].x });
        float minY = std::min({ q[0].y, q[1].y, q[2].y, q[3].y });
        float maxY = std::max({ q[0].y, q[1].y, q[2].y, q[3].y });
        return (maxX - minX) > 0.01f || (maxY - minY) > 0.01f;
    }

    // Выпуклая оболочка (алгоритм Эндрю). Возвращает CCW-контур без дублей.
    // Порядок входных точек не важен — критично для OBB2D::m_corners,
    // порядок которых в GD не документирован.
    template <int kMaxIn>
    int convexHull(CCPoint const (&pts)[kMaxIn], int n, CCPoint* hull) {
        if (n < 1) return 0;
        CCPoint sorted[64];
        if (n > 64) n = 64;
        for (int i = 0; i < n; i++) sorted[i] = pts[i];
        std::sort(sorted, sorted + n, [](CCPoint const& a, CCPoint const& b) {
            return a.x < b.x || (a.x == b.x && a.y < b.y);
        });

        auto cross = [](CCPoint const& o, CCPoint const& a, CCPoint const& b) {
            return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
        };

        int k = 0;
        for (int i = 0; i < n; i++) {
            while (k >= 2 && cross(hull[k - 2], hull[k - 1], sorted[i]) <= 0.f) k--;
            hull[k++] = sorted[i];
        }
        for (int i = n - 1, t = k + 1; i > 0; i--) {
            while (k >= t && cross(hull[k - 2], hull[k - 1], sorted[i - 1]) <= 0.f) k--;
            hull[k++] = sorted[i - 1];
        }
        k--;
        return k;
    }

    // Отсечение выпуклого многоугольника subject выпуклым контуром clip
    // (оба CCW). Возвращает точную область пересечения — это ровно то
    // множество позиций точки игрока, где умираешь от повёрнутого объекта
    // (в GD смерть требует И AABB-пересечения, И OBB-пересечения).
    template <int kMaxSub, int kMaxClip>
    int clipConvex(CCPoint const (&subject)[kMaxSub], int nSub,
                   CCPoint const (&clip)[kMaxClip], int nClip, CCPoint* out) {
        if (nSub < 3 || nClip < 3) return 0;
        CCPoint cur[64];
        CCPoint next[64];
        int nCur = std::min(nSub, 64);
        for (int i = 0; i < nCur; i++) cur[i] = subject[i];

        for (int e = 0; e < nClip; e++) {
            CCPoint const& a = clip[e];
            CCPoint const& b = clip[(e + 1) % nClip];
            float ex = b.x - a.x;
            float ey = b.y - a.y;

            int nNext = 0;
            for (int i = 0; i < nCur; i++) {
                CCPoint const& p = cur[i];
                CCPoint const& q = cur[(i + 1) % nCur];
                float sp = ex * (p.y - a.y) - ey * (p.x - a.x);
                float sq = ex * (q.y - a.y) - ey * (q.x - a.x);
                if (sp >= -0.0001f) {
                    next[nNext++] = p;
                }
                if ((sp > 0.f && sq < -0.0001f) || (sp < -0.0001f && sq > 0.f)) {
                    float denom = sp - sq;
                    if (std::abs(denom) > 1e-9f) {
                        float t = sp / denom;
                        next[nNext++] = ccp(p.x + (q.x - p.x) * t, p.y + (q.y - p.y) * t);
                    }
                }
                if (nNext > 60) return 0;
            }
            nCur = nNext;
            for (int i = 0; i < nCur; i++) cur[i] = next[i];
            if (nCur < 3) return 0;
        }
        for (int i = 0; i < nCur; i++) out[i] = cur[i];
        return nCur;
    }

    // Сдвиг выпуклого CCW-многоугольника внутрь на dist по всем рёбрам
    // (используется для внутренней заливки при включённой обводке).
    template <int kMaxIn>
    bool insetConvexPolygon(CCPoint const (&poly)[kMaxIn], int n, float dist, CCPoint* out) {
        if (n < 3 || dist <= 0.0001f) {
            for (int i = 0; i < n; i++) out[i] = poly[i];
            return n >= 3;
        }
        CCPoint shifted[64];
        int nShifted = std::min(n, 64);
        for (int i = 0; i < nShifted; i++) {
            CCPoint const& a = poly[i];
            CCPoint const& b = poly[(i + 1) % n];
            float ex = b.x - a.x;
            float ey = b.y - a.y;
            float len = std::sqrt(ex * ex + ey * ey);
            if (len < 1e-6f) return false;
            // внутренняя нормаль CCW-контура — левая нормаль ребра
            float nx = -ey / len;
            float ny = ex / len;
            shifted[i] = ccp(a.x + nx * dist, a.y + ny * dist);
        }
        return clipConvex(poly, n, shifted, nShifted, out) >= 3;
    }

    // Точка внутри выпуклого CCW-многоугольника? slack — допуск СНАРУЖИ
    // границы в юнитах (для гистерезиса подсветки, чтобы она не мигала
    // на самой границе зоны); -0.02 внутрь — точка "на краю" в момент
    // смерти считается внутренней (лог смертей).
    template <int kMaxIn>
    bool pointInConvexPolygon(
        CCPoint const& pt, CCPoint const (&poly)[kMaxIn], int n,
        float slack = 0.02f
    ) {
        if (n < 3) return false;
        for (int i = 0; i < n; i++) {
            CCPoint const& a = poly[i];
            CCPoint const& b = poly[(i + 1) % n];
            float cross = (b.x - a.x) * (pt.y - a.y) - (b.y - a.y) * (pt.x - a.x);
            if (cross < -slack) return false;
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

    // Палитра зоны: заливка/обводка + цвета волны: lethal — летальный блок
    // (красный), walk — д-блок, по которому волна скользит (синий).
    struct ZonePalette {
        ccColor4B fill;
        ccColor4B out;
        ccColor4B lethal;
        ccColor4B walk;
    };

    // SAT-тест пересечения двух выпуклых контуров. СТРОГИЙ: касание по
    // ребру/вершине — НЕ пересечение (обычная платформа из соседних
    // блоков д-блоками не считается; нужна положительная площадь
    // наложения, как у блока, поставленного поверх другого).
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

    // Сумма Минковского произвольного выпуклого основания с набором
    // офсетов: hull{base_i + off_j}. Для офсетов (±hw, ±hh) это зона
    // "объект + бокс игрока", для офсетов углов повёрнутого OBB игрока —
    // зона "объект + повёрнутый бокс игрока".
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
        CCPoint pts[64];
        int n = 0;
        for (int i = 0; i < baseCount && i < kMaxBase; i++) {
            for (int j = 0; j < offCount && j < kMaxOff; j++) {
                if (n >= 64) return;
                pts[n++] = ccp(base[i].x + offs[j].x, base[i].y + offs[j].y);
            }
        }
        CCPoint hull[64];
        int k = convexHull<64>(pts, n, hull);
        if (outHull && outHullCount) {
            for (int i = 0; i < k; i++) outHull[i] = hull[i];
            *outHullCount = k;
        }
        if (k >= 3) {
            pushConvexFan(buf, hull, k, col);
        }
    }

    // Сумма Минковского выпуклого основания с осевым боксом (±hw, ±hh).
    // outHull/outHullCount (если заданы) получают контур нарисованной зоны —
    // используется для теста "точка внутри зоны" (подсветка/лог смертей).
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
                int k = std::min(baseCount, 64);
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
        if (radius <= 0.01f) return;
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
    // Хитбокс объекта: 4 угла в порядке [BL, BR, TR, TL] локальной рамки
    // -----------------------------------------------------------------

    // Возвращает 4 угла хитбокса в МИРОВЫХ координатах, упорядоченных как
    // локальные [BL, BR, TR, TL] объекта:
    //  - объект без поворота / на кратных 90°: getObjectRect() — GD сам
    //    пересчитывает rect с учётом m_isRotationAligned (swap w/h);
    //  - произвольный угол (m_shouldUseOuterOb): OBB2D::m_corners — данные
    //    GD о повёрнутом хитбоксе, порядок нормализуем, сохраняя контур.
    // Возвращает false, если данные получить не удалось.
    bool getObjectHitboxCorners(GameObject* obj, CCPoint out[4]) {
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
        return true;
    }

    // Точные 3 вершины уклона (Slope). Хитбокс слоупа в GD — диагональ
    // половины rect (getSlopeAngle() = atan(h/w)). Базовый уклон: "/|"
    // (низ плоский, стенка справа) с вершинами BL, BR, TR; флипы меняют
    // набор вершин; поворот добирается по quadrant-у или явным поворотом
    // вокруг позиции объекта (для Rotate Trigger / произвольных углов).
    void getSlopeTriangle(GameObject* obj, CCPoint out[3]) {
        CCRect r = obj->getObjectRect();
        bool fx = obj->isFlipX();
        bool fy = obj->isFlipY();

        float rotX = obj->getRotationX();
        float rotY = obj->getRotationY();

        if (checkShouldUseOuterOb(obj)) {
            // Произвольный угол: rect — не повёрнут (нет swap), вершины
            // локальной рамки поворачиваем вокруг позиции объекта.
            CCPoint pivot = obj->getPosition();
            CCPoint bl = ccp(r.getMinX(), r.getMinY());
            CCPoint br = ccp(r.getMaxX(), r.getMinY());
            CCPoint tr = ccp(r.getMaxX(), r.getMaxY());
            CCPoint tl = ccp(r.getMinX(), r.getMaxY());

            CCPoint a, b, c;
            if (!fx && !fy)      { a = bl; b = br; c = tr; }
            else if (fx && !fy)  { a = bl; b = br; c = tl; }
            else if (!fx && fy)  { a = tl; b = tr; c = br; }
            else                 { a = tl; b = tr; c = bl; }

            out[0] = rotatePointAroundCW(a, pivot, rotX, rotY);
            out[1] = rotatePointAroundCW(b, pivot, rotX, rotY);
            out[2] = rotatePointAroundCW(c, pivot, rotX, rotY);
            return;
        }

        // Кратные 90°: getObjectRect() уже развёрнут (swap w/h), углы
        // перемаркировываем в локальный порядок [BL, BR, TR, TL].
        CCPoint corners[4];
        getObjectHitboxCorners(obj, corners);

        CCPoint const& bl = corners[0];
        CCPoint const& br = corners[1];
        CCPoint const& tr = corners[2];
        CCPoint const& tl = corners[3];

        if (!fx && !fy)      { out[0] = bl; out[1] = br; out[2] = tr; }
        else if (fx && !fy)  { out[0] = bl; out[1] = br; out[2] = tl; }
        else if (!fx && fy)  { out[0] = tl; out[1] = tr; out[2] = br; }
        else                 { out[0] = tl; out[1] = tr; out[2] = bl; }
    }

    // -----------------------------------------------------------------
    // Классификация объектов GD (по GameObjectType из биндингов 2.2091)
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

    // Особые блоки-модификаторы (тип Modifier); в игре сами по себе с
    // игроком не взаимодействуют — показываем их рамки только в редакторе.
    bool isSpecialModifierBlockID(int id) {
        return id == 1755 || id == 1813 || id == 1829 || id == 1859 || id == 2866;
    }

    ObjKind classifyObject(GameObject* obj, bool isEditor, ModConfig const& cfg) {
        int id = obj->m_objectID;
        int type = static_cast<int>(obj->m_objectType);

        if (isSpeedPortalID(id)) {
            return cfg.showInteractive ? ObjKind::Interactive : ObjKind::None;
        }

        if (type == 7) return ObjKind::None; // Decoration
        if (checkNoTouch(obj)) return ObjKind::None;

        switch (type) {
            case 2:  // Hazard
            case 47: // AnimatedHazard
                return ObjKind::Hazard;

            case 25: // Slope
                if (checkSlopeHazard(obj)) return ObjKind::SlopeHazard;
                if (!cfg.showSolids || checkPassable(obj)) return ObjKind::None;
                return ObjKind::SlopeSolid;

            case 0: // Solid
                if (!cfg.showSolids || checkPassable(obj)) return ObjKind::None;
                return ObjKind::Solid;

            case 11: case 12: case 29: case 32: case 35:
            case 36: case 37: case 38: case 43: case 46:
                // YellowJumpRing, PinkJumpRing, GreenRing, DropRing,
                // RedJumpRing, CustomRing, DashRing, GravityDashRing,
                // SpiderOrb, TeleportOrb
                return cfg.showOrbs ? ObjKind::Orb : ObjKind::None;

            case 3:  case 4:  case 5:  case 6:  case 8:  case 9:
            case 10: case 13: case 14: case 15: case 16: case 17:
            case 18: case 19: case 22: case 23: case 24: case 26:
            case 27: case 28: case 30: case 31: case 33: case 34:
            case 41: case 42: case 44:
                // Порталы (гравитация/режимы/размер/дуал/зеркало/телепорт),
                // пады, SecretCoin/Collectible/UserCoin, свинг-портал и пр.
                // ИСПРАВЛЕНО: сюда добавлен 19 — UfoPortal (раньше UFO-порталы
                // не отображались в игре вовсе: 19 ошибочно числился
                // "редакторным триггером").
                return cfg.showInteractive ? ObjKind::Interactive : ObjKind::None;

            case 21: // Breakable — разбивается при касании, смерти не даёт
            case 39: // CollisionObject — взаимодействует только с объектами
            case 45: // EnterEffectObject
                return ObjKind::None;

            case 20: // Modifier (блоки-модификаторы 1755/1813/1829/1859/2866)
            case 40: // Special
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

    // Видимый блок/слоуп, собранный за кадр для поиска д-блоков волны.
    struct WaveSolidItem {
        GameObject* obj;
        ObjKind kind;
        float x0, y0, x1, y1;
    };

    // Реальный контур хитбокса блока/слоупа (с учётом поворота и флипов)
    // для SAT-теста д-блоков. Возвращает число вершин (3 или 4).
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

    // -----------------------------------------------------------------
    // Состояние анимации хитбокса и следа для каждого игрока.
    // Размеры берем ТОЛЬКО из getObjectRect() — это истинный внешний
    // хитбокс GD (30 куб, 10 волна, 27 паук, умноженный на масштаб мини).
    // -----------------------------------------------------------------

    struct PlayerMorphState {
        bool initialized = false;
        float hazardHW = 15.f, hazardHH = 15.f;
        float solidHW  = 4.5f, solidHH  = 4.5f;
        float interHW  = 15.f, interHH  = 15.f;
        // Волна (m_isDart): умирает от блока/слоупа по ВНУТРЕННЕМУ хитбоксу
        // смерти (как все режимы) — там, где внешний бокс лишь задевает
        // блок, она пролетает. Блоки для неё красные, д-блоки — синие.
        bool isWave = false;
        // Паук (m_isSpider): при телепорте коллизию проверяет внутренний
        // хитбокс — зоны "где точка может пролететь" считаются по нему.
        bool isSpider = false;

        float trailClock = 0.f;
        std::vector<TrailSample> trail;
        size_t trailHead = 0;

        void reset() {
            initialized = false;
            isWave = false;
            isSpider = false;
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
            isWave = p->m_isDart;
            isSpider = p->m_isSpider;

            // Внешний бокс игрока: именно с ним GD проверяет смерть от
            // опасностей и активацию объектов. Фоллбэк — только на случай
            // вырожденного rect (в норме недостижим).
            float outerHW = (pr.size.width  > 0.1f) ? pr.size.width  * 0.5f : 15.f * vSize;
            float outerHH = (pr.size.height > 0.1f) ? pr.size.height * 0.5f : 15.f * vSize;

            // Опасности: ИСПРАВЛЕНО — полный внешний бокс у всех режимов
            // (волна 5, паук 13.5, мини x0.6 — берется из rect). Прежний
            // код подменял волне rect фейковым 30x30, из-за чего зоны
            // волны не совпадали с реальной смертью.
            float targetHazHW = outerHW;
            float targetHazHH = outerHH;
            // Блоки: краш определяется ВНУТРЕННИМ хитбоксом (~0.3x внешнего)
            // у ВСЕХ режимов — и у волны тоже: она умирает, когда внутренний
            // бокс касается блока/слоупа, а там, где внешний бокс лишь
            // задевает, пролетает (зона не рисуется). Прежняя модель "волна
            // умирает от любого касания внешним боксом" завышала зону смерти.
            float targetSolidHW = outerHW * 0.3f;
            float targetSolidHH = outerHH * 0.3f;
            // Интерактив (орбы, пады, порталы): внешний бокс (активация).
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
        // Скретчи ленты трейла (переиспользуются между кадрами, clear()
        // сохраняет capacity — без аллокаций в кадре): нормали сегментов и
        // пер-точечные miter-смещения.
        std::vector<CCPoint> m_trailSegN;
        std::vector<CCPoint> m_trailOff;

        // Подсветка "горячих" зон (точка игрока внутри зоны — смерть или
        // тревога о неточности) и данные для CSV-лога смертей.
        std::vector<ColorVert> m_hotVerts;
        float m_hotClock = 0.f;
        bool m_deathLogArmed = false;
        int m_deathLogPlayer = 0;
        bool m_deathLogFound = false;
        float m_deathLogBestDist = 1e9f;
        int m_deathLogObjID = 0;
        int m_deathLogKind = 0;

        // -----------------------------------------------------------------
        // Кэш статических зон (дорожная карта №1). Геометрия объекта
        // пересчитывается только когда изменился его "отпечаток"
        // (позиция/поворот/масштаб/флип/видимость/расширение игрока/настройки).
        // В обычном кадре кэш лишь копируется в буферы вершин — на порядок
        // дешевле hull+clip+emit для каждой видимой зоны каждый кадр.
        // Повёрнутые ОПАСНОСТИ не кэшируются: их зона зависит от текущего
        // OBB игрока (обновляется каждый кадр).
        // -----------------------------------------------------------------
        enum class HotShape : int { None = 0, Poly = 1, Disk = 2, Legacy = 3 };

        struct ZoneCacheEntry {
            std::vector<ColorVert> fill;
            std::vector<ColorVert> outline;
            HotShape shape = HotShape::None;
            CCPoint poly[64];
            int nPoly = 0;
            CCPoint center;
            float radius = 0.f;
            float legHW = 0.f, legHH = 0.f;
            // отпечаток входов
            float x = 0.f, y = 0.f, rotX = 0.f, rotY = 0.f, sx = 0.f, sy = 0.f;
            bool fx = false, fy = false, disabled = false, fixRadius = false;
            bool wave = false;    // режим волны у игрока этого слоя
            bool stacked = false; // д-блок: стоит поверх другого блока/слоупа
            float exHW = 0.f, exHH = 0.f;
            int kind = -1, layer = -1;
            uint32_t cfgVer = 0;
            uint32_t lastFrame = 0;
        };

        std::unordered_map<uint64_t, ZoneCacheEntry> m_zoneCache;
        ZoneCacheEntry m_scratch;
        // Д-блоки волны: видимые блоки/слоупы, собранные за кадр, и
        // пометка «стоит поверх другого блока/слоупа» (волна по таким
        // местам скользит — зона красится синим вместо красного).
        std::vector<WaveSolidItem> m_waveSolids;
        std::unordered_set<GameObject*> m_stackedSet;
        uint32_t m_frameNo = 0;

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
            m_hotVerts.reserve(4096);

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
            m_hotClock += safeDt;

            // Если игрок уже возродился, ожидающий лог смерти не нужен.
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

        // -----------------------------------------------------------------
        // "Горячие" зоны и CSV-лог смертей
        // -----------------------------------------------------------------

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

        void finishDeathLog(CCPoint const& dot, bool dead) {
            if (!m_deathLogArmed) return;
            (void)dot;
            if (!dead) {
                m_deathLogArmed = false;
                return;
            }
            // ИСПРАВЛЕНО (CI): см. saveDirJoin — совместимость с Path и
            // std::string одновременно.
            std::string path = saveDirJoin(Mod::get()->getSaveDir(), "/death_log.csv");
            FILE* f = fopen(path.c_str(), "a");
            if (f) {
                if (ftell(f) == 0) {
                    // zoneKind: 1=Hazard, 2=Solid, 4=SlopeHazard, 5=SlopeSolid
                    fprintf(f, "time,player,objectID,zoneKind,distToEdge,inside\n");
                }
                if (m_deathLogFound) {
                    fprintf(f, "%.3f,%d,%d,%d,%.3f,1\n",
                        static_cast<double>(m_hotClock), m_deathLogPlayer,
                        m_deathLogObjID, m_deathLogKind,
                        static_cast<double>(m_deathLogBestDist));
                } else {
                    fprintf(f, "%.3f,%d,0,0,-1.000,0\n",
                        static_cast<double>(m_hotClock), m_deathLogPlayer);
                }
                fclose(f);
            }
            m_deathLogArmed = false;
        }

        // -----------------------------------------------------------------
        // Построение зоны одного объекта. Расширение (exHW/exHH) — половины
        // бокса игрока (внешний / внутренний), уже вычислены в morph state.
        // Точка игрока (центр) оказывается ровно на краю зоны в момент
        // смерти и НИКОГДА не попадает внутрь живым игроком.
        // -----------------------------------------------------------------
        // Чистое построение зоны в кэш-запись: без подсветки и "тепла" —
        // они зависят от позиции точки игрока и применяются при копировании.
        void computeObjectZone(
            GameObject* obj,
            ObjKind kind,
            ZoneLayer layer,
            PlayerMorphState const& st,
            PlayerObject* player,
            bool fixRadius,
            ZonePalette const& pal,
            ZoneCacheEntry& e
        ) {
            auto& fillBuf = e.fill;
            auto& outBuf  = e.outline;
            ccColor4B fillCol = pal.fill;
            ccColor4B outCol  = pal.out;
            (void)layer;
            (void)player;

            // Окраска блоков ТОЛЬКО для волны: все блоки/слоупы для неё
            // летальны — красные. Исключение — д-блоки (стоящие поверх
            // других блоков/слоупов): по ним волна скользит, они красятся
            // синим. Остальные режимы — обычная литая зона без окраски.
            if ((kind == ObjKind::Solid || kind == ObjKind::SlopeSolid) && st.isWave) {
                bool stacked = m_stackedSet.count(obj) != 0;
                ccColor3B base = stacked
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
            // Слоупы обоих видов для обычных режимов коллидируют ВНЕШНИМ
            // боксом (катание по наклонной и краш в стену): центр игрока при
            // катании едет ровно по границе "треугольник + внешний бокс".
            // Блоки — внутренний. ИСКЛЮЧЕНИЯ (всё по внутреннему боксу):
            //  - волна: умирает от блока/слоупа по хитбоксу смерти (~0.3x);
            //  - паук: при телепорте коллизию проверяет внутренний хитбокс.
            float exHW = st.hazardHW;
            float exHH = st.hazardHH;
            if (kind == ObjKind::Solid) {
                exHW = st.solidHW;
                exHH = st.solidHH;
            }
            if (kind == ObjKind::SlopeSolid && (st.isWave || st.isSpider)) {
                exHW = st.solidHW;
                exHH = st.solidHH;
            }
            if (kind == ObjKind::Orb || kind == ObjKind::Interactive) {
                exHW = st.interHW;
                exHH = st.interHH;
            }

            // ИСПРАВЛЕНО: ширина обводки ограничивается реальным расширением,
            // чтобы заливка не вырождалась при маленьких зонах (волна/мини).
            float ow = doOut ? std::min(m_cfg.outlineWidth, std::min(exHW, exHH) * 0.45f) : 0.f;

            // 1. Слоупы: треугольник (диагональ полупрямоугольника, угол =
            //    atan(h/w) как в GD) плюс бокс игрока (для обычных режимов —
            //    внешний: катание по слоупу, центр едет ровно по границе
            //    зоны; для волны и паука — внутренний, см. выбор exHW выше).
            if (isSlope) {
                CCPoint tri[3];
                getSlopeTriangle(obj, tri);
                CCPoint hull[64];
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

            // 2. Круглые опасности (пилы, m_objectRadius > 0) — ТОЧНЫЙ КРУГ.
            //    GD (playerIntersectsCircle, включён по умолчанию через
            //    "Fix Radius Collision"): смерть = dist(центр, центр) <= R +
            //    (ширина rect игрока)/2. Раньше рисовался скруглённый
            //    прямоугольник, который на диагоналях выпирал за реальную
            //    зону смерти — точка попадала внутрь живым игроком.
            float R = obj->getObjectRadius();
            if (R > 0.f) {
                CCPoint center = obj->getRealPosition();
                if (fixRadius) {
                    float zoneR = R + exHW;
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
                // Legacy-режим (Fix Radius Collision выключен):
                // objectIntersectsCircle — центр объекта внутри rect игрока
                // или угол rect игрока в радиусе R от центра объекта.
                // Точная зона = rect(C) плюс 4 диска по углам бокса игрока.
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
                        center.x - exHW, center.y - exHH,
                        center.x + exHW, center.y + exHH, outCol);
                    for (int sx = -1; sx <= 1; sx += 2) {
                        for (int sy = -1; sy <= 1; sy += 2) {
                            emitFilledCircle(fillBuf, ccp(center.x + sx * exHW, center.y + sy * exHH), fillR, fillCol);
                        }
                    }
                    pushQuad(fillBuf,
                        center.x - (exHW - ow), center.y - (exHH - ow),
                        center.x + (exHW - ow), center.y + (exHH - ow), fillCol);
                } else {
                    for (int sx = -1; sx <= 1; sx += 2) {
                        for (int sy = -1; sy <= 1; sy += 2) {
                            emitFilledCircle(fillBuf, ccp(center.x + sx * exHW, center.y + sy * exHH), R, fillCol);
                        }
                    }
                    pushQuad(fillBuf,
                        center.x - exHW, center.y - exHH,
                        center.x + exHW, center.y + exHH, fillCol);
                }
                return;
            }

            // 3. Повёрнутый на произвольный угол объект (m_shouldUseOuterOb —
            //    флаг GD из updateIsOriented; раньше код проверял несуществующее
            //    m_isOriented, и все повёрнутые объекты шли по неверной ветке).
            //    ИСПРАВЛЕНО (лаги/растяжение): раньше повёрнутые ОПАСНОСТИ
            //    строились как Minkowski(OBB объекта, РЕАЛЬНЫЙ OBB игрока)
            //    вообще без кэша — при вращении кубика и наклоне кораблика/
            //    UFO зона пересчитывалась каждый кадр и «странно тянулась»
            //    вслед за поворотом игрока. Теперь зона = OBB объекта +
            //    ОСЕВОЙ внешний бокс игрока: стабильный надмножество
            //    вращающегося OBB (AABB повёрнутого OBB всегда ⊇ OBB),
            //    без морфинга и без покадрового пересчёта; кэш сбрасывается
            //    только при повороте самого объекта.
            if (checkShouldUseOuterOb(obj)) {
                CCRect baseRect = obj->getObjectRect();
                CCPoint obbCorners[4];
                if (!tryGetObjectOBBCorners(obj, obbCorners) || !isValidQuad(obbCorners)) {
                    obbCorners[0] = ccp(baseRect.getMinX(), baseRect.getMinY());
                    obbCorners[1] = ccp(baseRect.getMaxX(), baseRect.getMinY());
                    obbCorners[2] = ccp(baseRect.getMaxX(), baseRect.getMaxY());
                    obbCorners[3] = ccp(baseRect.getMinX(), baseRect.getMaxY());
                }

                CCPoint solidHull[64];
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

            // 4. Рамка триггера в редакторе: точный rect, обводка СНАРУЖИ
            //    (расширение +ow), чтобы кольцо не съедалось заливкой.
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

            // 5. Осевой хитбокс (0°/90°/180°/270°): getObjectRect() — точный
            //    rect, которым GD коллидирует (включая swap w/h для
            //    поворотов на 90°/270° через m_isRotationAligned).
            CCRect rect = obj->getObjectRect();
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

        // Сохранение контура зоны в кэш-запись (для подсветки и лога смертей).
        void captureHotRecordPoly(ZoneCacheEntry& e, CCPoint const* poly, int n) {
            if (n < 3) return;
            for (int i = 0; i < n && i < 64; i++) e.poly[i] = poly[i];
            e.nPoly = std::min(n, 64);
            e.shape = HotShape::Poly;
        }

        static uint64_t cacheKey(GameObject* obj, ZoneLayer layer) {
            // Указатели выровнены по 8 байт — младшие 3 бита свободны.
            return (static_cast<uint64_t>(reinterpret_cast<uintptr_t>(obj)) << 3) |
                   static_cast<uint64_t>(layer);
        }

        static bool sameFp(float a, float b) {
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

        // Кэш-обёртка: сравниваем отпечаток, при попадании копируем готовую
        // геометрию, при промахе пересчитываем. Проверка "точка внутри зоны"
        // и "тепло" выполняются по кэш-записи каждый кадр (они дешёвые).
        // ИСПРАВЛЕНО (лаги/растяжение): bypass-ветка для повёрнутых опасностей
        // удалена — ни одна зона больше не зависит от поворота игрока, всё
        // кэшируется по отпечатку самого объекта.

        // Д-блоки волны: пометить каждый видимый блок/слоуп, чей РЕАЛЬНЫЙ
        // хитбокс (с учётом поворота/флипов) пересекается с хитбоксом
        // другого блока/слоупа с положительной площадью. Простое касание
        // рёбрами (платформа из соседних блоков) — НЕ д-блок. Помечаются
        // ОБА объекта пары: волна скользит по всей стопке. Пары ищутся
        // только среди видимых объектов с AABB-предфильтром и SAT-тестом —
        // это доли миллисекунды даже на плотном экране блоков.
        void rebuildStackedSet() {
            m_stackedSet.clear();
            int const k = static_cast<int>(m_waveSolids.size());
            if (k < 2) return;
            CCPoint pa[8];
            CCPoint pb[8];
            for (int i = 0; i < k; i++) {
                WaveSolidItem const& A = m_waveSolids[static_cast<size_t>(i)];
                for (int j = i + 1; j < k; j++) {
                    WaveSolidItem const& B = m_waveSolids[static_cast<size_t>(j)];
                    float ox = std::min(A.x1, B.x1) - std::max(A.x0, B.x0);
                    float oy = std::min(A.y1, B.y1) - std::max(A.y0, B.y0);
                    if (ox <= 0.5f || oy <= 0.5f) continue;
                    int na = zoneShapePoly(A.obj, A.kind, pa);
                    int nb = zoneShapePoly(B.obj, B.kind, pb);
                    if (na >= 3 && nb >= 3 && convexPolysOverlap(pa, na, pb, nb)) {
                        m_stackedSet.insert(A.obj);
                        m_stackedSet.insert(B.obj);
                    }
                }
            }
        }

        void emitCached(
            GameObject* obj,
            ObjKind kind,
            ZoneLayer layer,
            PlayerMorphState const& st,
            PlayerObject* player,
            bool fixRadius,
            CCPoint dot,
            bool dotDead,
            ZonePalette const& pal
        ) {
            float exHW = st.hazardHW;
            float exHH = st.hazardHH;
            (void)dotDead;
            if (kind == ObjKind::Solid) {
                exHW = st.solidHW;
                exHH = st.solidHH;
            } else if (kind == ObjKind::Orb || kind == ObjKind::Interactive ||
                       kind == ObjKind::EditorTriggerBox) {
                exHW = st.interHW;
                exHH = st.interHH;
            }
            // Режим волны и признак д-блока влияют на ЦВЕТ блока (красный /
            // синий), поэтому входят в отпечаток: портал режима или
            // появление/исчезновение соседа под блоком моментально
            // перекрашивает зону (кэш пересобирается).
            bool wave = st.isWave;
            bool stacked = wave && m_stackedSet.count(obj) != 0;

            auto& e = m_zoneCache[cacheKey(obj, layer)];
            bool hit =
                e.kind == static_cast<int>(kind) && e.layer == static_cast<int>(layer) &&
                sameFp(e.x, obj->getPositionX()) && sameFp(e.y, obj->getPositionY()) &&
                sameFp(e.rotX, obj->getRotationX()) && sameFp(e.rotY, obj->getRotationY()) &&
                sameFp(e.sx, obj->getScaleX()) && sameFp(e.sy, obj->getScaleY()) &&
                e.fx == obj->isFlipX() && e.fy == obj->isFlipY() &&
                e.disabled == obj->m_isGroupDisabled && e.fixRadius == fixRadius &&
                e.wave == wave && e.stacked == stacked &&
                e.cfgVer == static_cast<uint32_t>(m_cfg.version) &&
                std::abs(e.exHW - exHW) < 0.01f && std::abs(e.exHH - exHH) < 0.01f;
            if (!hit) {
                resetEntry(e);
                e.rotX = obj->getRotationX();
                e.rotY = obj->getRotationY();
                e.sx = obj->getScaleX();
                e.sy = obj->getScaleY();
                e.fx = obj->isFlipX();
                e.fy = obj->isFlipY();
                e.disabled = obj->m_isGroupDisabled;
                e.fixRadius = fixRadius;
                e.wave = wave;
                e.stacked = stacked;
                e.exHW = exHW;
                e.exHH = exHH;
                e.kind = static_cast<int>(kind);
                e.layer = static_cast<int>(layer);
                e.cfgVer = static_cast<uint32_t>(m_cfg.version);
                computeObjectZone(obj, kind, layer, st, player, fixRadius, pal, e);
            }
            e.lastFrame = m_frameNo;
            copyCachedZone(e, obj, kind, layer, dot);
        }

        // Копирование кэш-записи в буферы кадра + "тепло" + подсветка.
        void copyCachedZone(
            ZoneCacheEntry const& e,
            GameObject* obj,
            ObjKind kind,
            ZoneLayer layer,
            CCPoint dot
        ) {
            auto& fillBuf = m_fillVerts[layer];
            auto& outBuf  = m_outlineVerts[layer];

            // "Тепло" близости (proximity-heat): чем дальше зона от точки
            // игрока, тем прозрачнее заливка.
            float heat = 1.f;
            if (m_cfg.proximityHeat) {
                float d = ccpDistance(dot, ccp(e.x, e.y));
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

            // Подсветка "горячей" зоны по сохранённой форме. ГИСТЕРЕЗИС:
            // подсветка включается с допуском 1.5 юнита наружу, чтобы на
            // самой границе зоны (где точка дрожит из-за физики GD) она
            // не мигала попеременно кадр через кадр. В CSV-лог попадает
            // только ТОЧНОЕ попадание в зону — гистерезис на точность
            // лога не влияет. Самих тестов на кадр — несколько сотен по
            // 4-20 рёбрам, это микросекунды; мигание и лагов нет.
            if (!m_cfg.hotZoneHighlight) return;
            constexpr float kHotSlack = 1.5f;
            switch (e.shape) {
                case HotShape::None:
                    break;
                case HotShape::Poly: {
                    if (e.nPoly < 3) break;
                    bool exact = pointInConvexPolygon(dot, e.poly, e.nPoly);
                    if (!exact && !pointInConvexPolygon(dot, e.poly, e.nPoly, kHotSlack)) break;
                    if (exact) {
                        noteDeathLog(layer, kind, obj, minEdgeDistance(dot, e.poly, e.nPoly));
                    }
                    for (int i = 1; i + 1 < e.nPoly; i++) {
                        pushTriangle(m_hotVerts, e.poly[0], e.poly[i], e.poly[i + 1],
                                     ccColor4B{ 255, 255, 255, 255 });
                    }
                    break;
                }
                case HotShape::Disk: {
                    float d = ccpDistance(dot, e.center);
                    bool exact = d <= e.radius;
                    if (d > e.radius + kHotSlack) break;
                    if (exact) {
                        noteDeathLog(layer, kind, obj, e.radius - d);
                    }
                    emitFilledCircle(m_hotVerts, e.center, e.radius,
                                     ccColor4B{ 255, 255, 255, 255 });
                    break;
                }
                case HotShape::Legacy: {
                    bool exact = (dot.x >= e.center.x - e.legHW && dot.x <= e.center.x + e.legHW &&
                                  dot.y >= e.center.y - e.legHH && dot.y <= e.center.y + e.legHH);
                    bool in = exact;
                    float best = 1e9f;
                    for (int sx = -1; sx <= 1; sx += 2) {
                        for (int sy = -1; sy <= 1; sy += 2) {
                            float dd = ccpDistance(dot, ccp(e.center.x + sx * e.legHW,
                                                            e.center.y + sy * e.legHH));
                            if (dd <= e.radius) { in = true; exact = true; }
                            best = std::min(best, e.radius - dd);
                        }
                    }
                    if (!exact) {
                        // допуск по всем элементам объединения
                        if (!(dot.x >= e.center.x - e.legHW - kHotSlack &&
                              dot.x <= e.center.x + e.legHW + kHotSlack &&
                              dot.y >= e.center.y - e.legHH - kHotSlack &&
                              dot.y <= e.center.y + e.legHH + kHotSlack)) {
                            in = false;
                            for (int sx = -1; sx <= 1; sx += 2) {
                                for (int sy = -1; sy <= 1; sy += 2) {
                                    float dd = ccpDistance(dot, ccp(e.center.x + sx * e.legHW,
                                                                    e.center.y + sy * e.legHH));
                                    if (dd <= e.radius + kHotSlack) in = true;
                                }
                            }
                        } else {
                            in = true;
                        }
                    }
                    if (!in) break;
                    if (exact) {
                        noteDeathLog(layer, kind, obj, std::max(0.f, best));
                    }
                    for (int sx = -1; sx <= 1; sx += 2) {
                        for (int sy = -1; sy <= 1; sy += 2) {
                            emitFilledCircle(m_hotVerts,
                                ccp(e.center.x + sx * e.legHW, e.center.y + sy * e.legHH),
                                e.radius, ccColor4B{ 255, 255, 255, 255 });
                        }
                    }
                    pushQuad(m_hotVerts,
                        e.center.x - e.legHW, e.center.y - e.legHH,
                        e.center.x + e.legHW, e.center.y + e.legHH,
                        ccColor4B{ 255, 255, 255, 255 });
                    break;
                }
            }
        }

        // Сборка мусора кэша: записи, не попадавшие в кадр последние ~17 сек.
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

        // Авто-контрастный цвет внутренней точки/ленты: на светлом цвете
        // игрока — тёмная сердцевина, на тёмном — белая.
        ccColor3B innerContrastColor(ccColor3B c) const {
            int luma = (c.r * 299 + c.g * 587 + c.b * 114) / 1000;
            return (luma > 110) ? ccColor3B{ 15, 15, 20 } : ccColor3B{ 255, 255, 255 };
        }

        // Плавная лента трейла. Стыки сегментов соединяются "усом" (miter):
        // смещение считается ПЕР-ТОЧЕЧНО, соседние квад-сегменты делят общее
        // ребро — лента непрерывна, без клиньев-разрывов на поворотах и без
        // двойного блендинга в стыках. Телепорты (breakBefore) тоже рисуются
        // прямой лентой — как родной луч телепорта паука; при рестарте трейл
        // очищается (onResetLevel), так что сквозных артефактов не будет.
        // baseAlpha — базовая непрозрачность (внешняя лента мягкая, внутренняя
        // плотная); ширина и альфа по-прежнему затухают с возрастом точки.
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

            float vMinX = view.getMinX();
            float vMaxX = view.getMaxX();
            float vMinY = view.getMinY();
            float vMaxY = view.getMaxY();

            size_t first = st.trailHead;
            size_t last  = st.trail.size() - 1;
            size_t count = last - first + 1;

            // Проход 1: нормали сегментов.
            m_trailSegN.clear();
            m_trailSegN.resize(count);
            for (size_t k = 0; k + 1 < count; ++k) {
                CCPoint a = st.trail[first + k].pos;
                CCPoint b = st.trail[first + k + 1].pos;
                float dx = b.x - a.x;
                float dy = b.y - a.y;
                float len = std::sqrt(dx * dx + dy * dy);
                m_trailSegN[k] = (len > 0.001f)
                    ? CCPoint{ -dy / len, dx / len }
                    : CCPoint{ 0.f, 0.f };
            }

            // Проход 2: пер-точечные усы. Для точки i ус — нормаль соседних
            // сегментов с длиной w / cos(угла); зажим 0.35 не даёт усу улететь
            // на острых разворотах. Хвост затухает и по ширине, и по альфе.
            m_trailOff.clear();
            m_trailOff.resize(count);
            for (size_t k = 0; k < count; ++k) {
                float t = 1.f;
                if (!unlimited) {
                    t = std::clamp(1.f - (st.trailClock - st.trail[first + k].time) / m_cfg.trailLength, 0.f, 1.f);
                }
                float w = unlimited ? thickness : (thickness * (0.35f + 0.65f * t));
                if (t <= 0.f) w = 0.f;

                bool hasA = (k + 1 < count) &&
                    (std::abs(m_trailSegN[k].x) + std::abs(m_trailSegN[k].y) > 0.001f);
                bool hasB = (k > 0) &&
                    (std::abs(m_trailSegN[k - 1].x) + std::abs(m_trailSegN[k - 1].y) > 0.001f);

                CCPoint off;
                if (hasA && hasB) {
                    CCPoint m = { m_trailSegN[k].x + m_trailSegN[k - 1].x,
                                  m_trailSegN[k].y + m_trailSegN[k - 1].y };
                    float mlen = std::sqrt(m.x * m.x + m.y * m.y);
                    if (mlen < 0.001f) {
                        // Разворот на 180° — зажимаем на ширину ленты.
                        off = { m_trailSegN[k].x * w, m_trailSegN[k].y * w };
                    } else {
                        m = { m.x / mlen, m.y / mlen };
                        float d = m.x * m_trailSegN[k].x + m.y * m_trailSegN[k].y;
                        if (d < 0.35f) d = 0.35f;
                        off = { m.x * (w / d), m.y * (w / d) };
                    }
                } else {
                    CCPoint n = hasA ? m_trailSegN[k] : m_trailSegN[k ? k - 1 : 0];
                    off = { n.x * w, n.y * w };
                }
                m_trailOff[k] = off;
            }

            // Проход 3: квад-сегменты с общими рёбрами (непрерывная лента).
            for (size_t k = 0; k + 1 < count; ++k) {
                size_t i = first + k;
                auto const& s1 = st.trail[i];
                auto const& s2 = st.trail[i + 1];
                CCPoint p1 = s1.pos;
                CCPoint p2 = s2.pos;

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

                ccColor4B c1 = { color.r, color.g, color.b, static_cast<GLubyte>(baseAlpha * t1) };
                ccColor4B c2 = { color.r, color.g, color.b, static_cast<GLubyte>(baseAlpha * t2) };

                CCPoint o1 = m_trailOff[k];
                CCPoint o2 = m_trailOff[k + 1];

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

            // ИСПРАВЛЕНО: boost ограничен. Раньше при зеркальном портале
            // (анимация переворота прогоняет масштаб m_objectLayer через 0)
            // и при сильном зуме точка раздувалась до огромного размера.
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

            // Опциональная рамка внутреннего (блок-краш) бокса вокруг точки —
            // видно и "якорь смерти" (точку), и бокс краша о блоки.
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

            // Область видимости в координатах уровня. convertToNodeSpace
            // учитывает ВСЮ трансформацию m_objectLayer — масштаб камеры,
            // её поворот (триггер камеры) и зеркальный флип (scaleX = -1),
            // поэтому зоны и точка всегда совпадают с экранным положением
            // объектов. Оверлей — потомок m_objectLayer, так что все
            // трансформации применяются к нему синхронно с объектами.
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
            // Полосы граней блоков: не тусклее заливки (иначе их не видно).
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

            // Грани блоков: летальная ("врезание") — цвет опасности (красная),
            // проходимая ("можно идти") — цвет блока (синяя).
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

            // Защита от перегрузки GPU на огромных уровнях: предохранитель
            // по общему числу вершин зон за кадр.
            constexpr size_t kMaxZoneVerts = 240000;

            // ИСПРАВЛЕНО: раньше в maxInflate не входили хазарды/интерактив
            // второго игрока — зоны P2 могли отсекаться на краю экрана.
            float maxInflate = std::max({
                m_p1State.hazardHW, m_p1State.solidHW, m_p1State.interHW,
                m_p2State.hazardHW, m_p2State.solidHW, 20.f
            });

            bool fixRadius = checkFixRadiusCollision(m_gameLayer);

            // Волна активна хотя бы у одного игрока? Тогда блоки/слоупы
            // собираются в список и окрашиваются ПОСЛЕ общего цикла —
            // красные / синие (д-блоки) со строго гарантированным порядком.
            bool waveActive = m_p1State.isWave || (hasDual && m_p2State.isWave);
            m_waveSolids.clear();
            m_stackedSet.clear();

            // Кэш статических зон: счётчик кадра + периодическая сборка.
            m_frameNo++;
            if ((m_frameNo & 511) == 0) gcCache();

            // Точки игроков (центры их внешних rect) и признаки смерти.
            CCPoint dot1 = getPlayerDot(m_gameLayer->m_player1);
            CCPoint dot2 = hasDual ? getPlayerDot(m_gameLayer->m_player2) : dot1;
            bool dead1 = m_gameLayer->m_player1 && m_gameLayer->m_player1->m_isDead;
            bool dead2 = hasDual && m_gameLayer->m_player2 && m_gameLayer->m_player2->m_isDead;

            // Орб/интерактив-зоны активируются ЛЮБЫМ игроком, поэтому в
            // дуале расширение берётся по большему боксу (объединение зон).
            PlayerMorphState mergedInter = m_p1State;
            if (hasDual) {
                mergedInter.interHW = std::max(m_p1State.interHW, m_p2State.interHW);
                mergedInter.interHH = std::max(m_p1State.interHH, m_p2State.interHH);
            }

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

                    if (totalZoneVerts() > kMaxZoneVerts) break;

                    ObjKind kind = classifyObject(obj, isEditor, m_cfg);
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
                            emitCached(
                                obj, kind, LayerHazardP1,
                                m_p1State, m_gameLayer->m_player1, fixRadius,
                                dot1, dead1, hazPal1
                            );
                            if (asymHazard) {
                                emitCached(
                                    obj, kind, LayerHazardP2,
                                    m_p2State, m_gameLayer->m_player2, fixRadius,
                                    dot2, dead2, hazPal2
                                );
                            }
                            break;

                        case ObjKind::Solid:
                        case ObjKind::SlopeSolid:
                            if (waveActive) {
                                // Волна: блок собирается в список; окраска
                                // (красный / синий д-блок) решается после
                                // общего цикла — с гарантированным порядком
                                // «синие раньше красных», чтобы наложения
                                // зон оставались синими.
                                auto rr = obj->getObjectRect();
                                m_waveSolids.push_back(WaveSolidItem{
                                    obj, kind,
                                    rr.getMinX(), rr.getMinY(),
                                    rr.getMaxX(), rr.getMaxY()
                                });
                                break;
                            }
                            emitCached(
                                obj, kind, LayerSolidP1,
                                m_p1State, m_gameLayer->m_player1, fixRadius,
                                dot1, dead1, solPal1
                            );
                            if (asymSolid) {
                                emitCached(
                                    obj, kind, LayerSolidP2,
                                    m_p2State, m_gameLayer->m_player2, fixRadius,
                                    dot2, dead2, solPal2
                                );
                            }
                            break;

                        case ObjKind::Orb:
                            emitCached(
                                obj, kind, LayerOrb,
                                mergedInter, m_gameLayer->m_player1, fixRadius,
                                dot1, dead1, orbPal
                            );
                            break;

                        case ObjKind::Interactive:
                            emitCached(
                                obj, kind, LayerInteractive,
                                mergedInter, m_gameLayer->m_player1, fixRadius,
                                dot1, dead1, intPal
                            );
                            break;

                        case ObjKind::EditorTriggerBox:
                            emitCached(
                                obj, kind, LayerInteractive,
                                mergedInter, m_gameLayer->m_player1, fixRadius,
                                dot1, dead1, intPal
                            );
                            break;

                        default:
                            break;
                    }
                }
            }

            // Отложенная окраска блоков при активной волне. Сначала д-блоки
            // (синие), затем одиночные блоки (красные): стенсил-дедуп
            // («каждый пиксель красится ровно один раз за слой») оставляет
            // в местах наложения зон именно синий цвет — там, где стоят
            // д-блоки, волна скользит.
            if (!m_waveSolids.empty()) {
                rebuildStackedSet();
                auto emitWaveSolids = [&](
                    PlayerMorphState const& st, PlayerObject* pl,
                    ZonePalette const& pal, CCPoint dt, bool dd
                ) {
                    for (int pass = 0; pass < 2; pass++) {
                        for (WaveSolidItem const& it : m_waveSolids) {
                            if (totalZoneVerts() > kMaxZoneVerts) return;
                            bool stk = m_stackedSet.count(it.obj) != 0;
                            if ((pass == 0) != stk) continue;
                            emitCached(it.obj, it.kind, LayerSolidP1,
                                st, pl, fixRadius, dt, dd, pal);
                        }
                    }
                };
                emitWaveSolids(m_p1State, m_gameLayer->m_player1, solPal1, dot1, dead1);
                if (asymSolid) {
                    emitWaveSolids(m_p2State, m_gameLayer->m_player2, solPal2, dot2, dead2);
                }
            }

            // CSV-лог смерти: после кадра пишем расстояние от точки до края
            // зоны смерти (0 = точность идеальна).
            if (m_deathLogArmed) {
                bool d = (m_deathLogPlayer == 2) ? dead2 : dead1;
                CCPoint const& dd = (m_deathLogPlayer == 2) ? dot2 : dot1;
                finishDeathLog(dd, d);
            }

            if (m_cfg.showTrail) {
                // Две ленты на игрока: внешняя — под большую точку (цвет
                // точки, мягкая), внутренняя — под маленькую сердцевину
                // (авто-контраст, плотная). По зазору между лентами видно,
                // насколько тесно прошёл игрок: там, где внутренняя лента
                // прижата к зоне смерти, а внешняя её задевает — проход был
                // "фрейм-перфект".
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

                    for (int i = 0; i < LayerCount; i++) {
                        if (m_fillVerts[i].empty() && m_outlineVerts[i].empty()) continue;

                        // Слияние зон (дубли блоков друг на друге, пересе-
                        // кающиеся зоны): каждый пиксель внутри одного слоя
                        // красится РОВНО ОДИН РАЗ. Стенсил сбрасывается на
                        // каждый слой; заливка/полосы пишут INCR, повторное
                        // рисование того же пикселя отсекается (stencil
                        // == 1). Полосы добавлены в буфер раньше заливки,
                        // поэтому заливка на их место уже не попадает —
                        // пересечения дают ровный цвет без пересвета.
                        glClear(GL_STENCIL_BUFFER_BIT);
                        glStencilFunc(GL_NOTEQUAL, 1, 0xFF);
                        glStencilOp(GL_KEEP, GL_KEEP, GL_INCR);
                        drawBuffer(m_fillVerts[i]);
                        drawBuffer(m_outlineVerts[i]);
                    }

                    if (!wasStencil) {
                        glDisable(GL_STENCIL_TEST);
                    }
                } else {
                    // ИСПРАВЛЕНО: без стенсила рисуем СНАЧАЛА обводку, потом
                    // заливку. Прежний порядок (заливка -> обводка) приводил
                    // к тому, что сплошная форма обводки накрывала заливку.
                    for (int i = 0; i < LayerCount; i++) {
                        drawBuffer(m_outlineVerts[i]);
                        drawBuffer(m_fillVerts[i]);
                    }
                }
            }

            // "Горячая" зона (точка игрока внутри зоны смерти): деликатная
            // пульсация поверх всего. ДЕФОЛТ — максимум 10% яркости
            // (настройка "hot-opacity" в mod.json, диапазон 0..0.25, если
            // её нет — берётся 0.10). При смерти это момент гибели; если
            // пульсация видна при ЖИВОМ игроке — мод нашёл расхождение
            // с реальной механикой GD (диагностический сигнал).
            if (!m_hotVerts.empty()) {
                float hotMax = static_cast<float>(
                    getSettingSafe<double>("hot-opacity", 0.10)
                );
                hotMax = std::clamp(hotMax, 0.f, 0.25f);
                float pulse = 0.5f + 0.5f * std::sin(m_hotClock * 9.f);
                GLubyte a = static_cast<GLubyte>(255.f * hotMax * (0.35f + 0.65f * pulse));
                for (auto& v : m_hotVerts) v.a = a;
                drawBuffer(m_hotVerts);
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

// Смерть игрока: взводим CSV-лог (если включён). playerDestroyed имеет
// адреса на всех платформах, в отличие от GJBaseGameLayer::destroyPlayer
// (тот помечен "= inline" и ненадёжен для хука).
class $modify(IHPlayerDeath, PlayerObject) {
    void playerDestroyed(bool noEffects) {
        PlayerObject::playerDestroyed(noEffects);
        if (!getSettingSafe<bool>("death-log", false)) return;

        GJBaseGameLayer* layer = nullptr;
        if (auto* pl = PlayLayer::get()) layer = pl;
        else if (auto* el = LevelEditorLayer::get()) layer = el;
        if (!layer) return;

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

        // ИСПРАВЛЕНО (телефоны): своя кнопка в собственном меню —
        // фиксированная позиция, высокий z-order, ноль вмешательства в
        // layout GD. Прежний вариант (добавление в left/right-button-menu
        // + updateLayout()) на телефонах работал нестабильно: AnchorLayout
        // перекладывал ЧУЖОЕ меню вместе с нашей кнопкой (вплоть до
        // недоступных мест и перекрытия другими элементами), а на паузе
        // touches могли съедаться слоями GD. CCMenu на весь экран с
        // высоким z-order решает всё это сразу на всех платформах.
        bool en = Mod::get()->getSettingValue<bool>("enabled");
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
        // Свободный угол меню паузы (низ-лево): не пересекается ни с одним
        // элементом GD ни на телефоне, ни на ПК.
        btn->setPosition({ 34.f, 34.f });
        menu->addChild(btn);
    }
};
