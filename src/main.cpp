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
    SavedEditorTrail g_savedTrail;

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

    // FIX: mx == 1.0 ровно больше не рвёт таблицу 0–100 → 0–255 (int-настройка с max=1).
    template <typename IntT = IntSettingV3, typename FloatT = FloatSettingV3>
    int getOpacity255SettingSafe(Mod* mod, char const* key, int fallback) {
        if (!mod || !key || !hasSettingSafe(mod, key)) return fallback;
        auto s = mod->getSetting(key);
        if (!s) return fallback;
        if constexpr (requires { dynamic_cast<IntT*>(s.get())->getValue(); }) {
            if (auto* is = dynamic_cast<IntT*>(s.get())) {
                double val = static_cast<double>(is->getValue());
                double mx = tryGetSettingMax(is);
                if (mx >= 1.0 && mx <= 100.01) {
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

    template <typename SettingT = SettingV3>
    void installSettingListener() {
        auto bump = []() {
            g_settingsGeneration.fetch_add(1, std::memory_order_relaxed);
        };
        if constexpr (requires {
            listenForAllSettingChanges([bump](std::string_view, std::shared_ptr<SettingT>) { bump(); });
        }) {
            listenForAllSettingChanges([bump](std::string_view, std::shared_ptr<SettingT>) { bump(); });
            g_hasSettingListener = true;
        } else if constexpr (requires {
            listenForAllSettingChanges([bump](std::shared_ptr<SettingT>) { bump(); });
        }) {
            listenForAllSettingChanges([bump](std::shared_ptr<SettingT>) { bump(); });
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

    enum ZoneLayer : int {
        LayerInteractive = 0,
        LayerOrb         = 1,
        LayerSolidP1     = 2,
        LayerSolidP2     = 3,
        LayerHazardP1    = 4,
        LayerHazardP2    = 5,
        LayerCount       = 6
    };

    inline bool sameColor3B(ccColor3B a, ccColor3B b) {
        return a.r == b.r && a.g == a.g && a.b == b.b;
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

    struct TrailSample {
        CCPoint pos;
        float time = 0.f;
        bool breakBefore = false;
    };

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

        // FIX: порядок операндов больше не держит UB — пустота проверяется первой,
        // и trail.back() вычисляется только при заведомо непустом trail.
        void pushTrailSample(
            CCPoint const& center,
            bool needBreak,
            bool unlimitedTrail,
            float maxHistory
        ) {
            if (!isFinitePoint(center)) return;
            if (trail.empty() || needBreak || trailHead >= trail.size() || ccpDistanceSQ(center, trail.back().pos) > 0.45f) {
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

        // FIX: порог разрыва следа — дистанция, а не dt. Один и тот же телепорт рвёт
        // след одинаково на 30 и 120 FPS.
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
                    if (!needBreak && !trail.empty()) {
                        float dx = center.x - trail.back().pos.x;
                        float dy = center.y - trail.back().pos.y;
                        float d2 = dx * dx + dy * dy;
                        constexpr float kMaxStep = 96.f;
                        if (isSpider) {
                            bool flipped = (p->m_isUpsideDown != prevUpsideDown);
                            if (std::abs(dx) > kMaxStep || (!flipped && d2 > kMaxStep * kMaxStep)) {
                                needBreak = true;
                            }
                        } else if (d2 > kMaxStep * kMaxStep) {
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
        HullCacheSlot slots[2];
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
        float cx = 0.f, cy = 0.f, radius = 0.f;
        CCPoint poly[4]{};
        uint8_t nPoly = 0;
        bool isAxisRect = true;
        bool stacked = false;
        int32_t staticPolyIdx = -1;
    };

    // FIX: классификация кешируется один раз при попадании в dynamicItems,
    // второй classifyObjectBase в buildFrameGeometry уходит.
    struct DynamicItem {
        GameObject* obj = nullptr;
        ObjKind kind = ObjKind::None;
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
        } else if (kind == ObjKind::Solid) {
            outHW = st.solidHW;
            outHH = st.solidHH;
        } else if (kind == ObjKind::SlopeSolid && (st.isWave || st.isSpider)) {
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

    // FIX: смысл имени не менял (API лезет в рантайм), но результат больше не
    // опрашивает драйвер каждый кадр: кэш по привязанному FBO, повторный
    // glGetFramebufferAttachmentParameteriv только при смене FBO.
    // Возвращает «можем занять stencil» (битов > 0 и stencil-тест НЕ включён).
    class IHOverlayNode;
    GJBaseGameLayer* g_lastLayer = nullptr;
    IHOverlayNode* g_lastOverlay = nullptr;

    bool queryCurrentFramebufferStencil(GLint& outBits) {
        outBits = 0;
        if (glIsEnabled(GL_STENCIL_TEST)) {
            return false;
        }
#if defined(GL_FRAMEBUFFER_BINDING) && defined(GL_STENCIL_ATTACHMENT) && defined(GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE)
        GLint boundFBO = 0;
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &boundFBO);
        static GLint s_cachedFBO = -1;
        static GLint s_cachedBits = -1;
        if (boundFBO == s_cachedFBO && s_cachedBits >= 0) {
            outBits = s_cachedBits;
            return outBits > 0;
        }
        if (boundFBO == 0) {
            static GLint s_defaultStencilBits = -1;
            if (s_defaultStencilBits < 0) {
                glGetIntegerv(GL_STENCIL_BITS, &s_defaultStencilBits);
            }
            outBits = s_defaultStencilBits;
        } else {
            GLint attachType = GL_NONE;
            glGetFramebufferAttachmentParameteriv(
                GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT,
                GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &attachType
            );
            if (attachType == GL_NONE) {
                s_cachedFBO = boundFBO;
                s_cachedBits = 0;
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
        }
        s_cachedFBO = boundFBO;
        s_cachedBits = outBits;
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
        // FIX: буфер растёт только при превышении, кадр льётся через glBufferSubData.
        size_t m_gpuCapacity = 0;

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
        // FIX: связка «набор stacked пересобирается только когда содержимое изменилось».
        size_t m_waveSolidsBuiltCount = 0;
        bool m_waveStackedBuilt = false;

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
        std::vector<DynamicItem> m_dynamicItems;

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
            m_lastLevelTime = -1.0;   // FIX: единый sentinel «неизвестно», а не 0.0
            m_hotClock = 0.f;         // FIX: time в death_log.csv = «с начала попытки»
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
            // FIX: выключенный мод спит — не шагает морф-состояние и трейл,
            // не тянет stencil-запрос в этом кадре (проверка в buildFrameGeometry тоже есть).
            if (!m_cfg.enabled && !m_deathLogArmed) return;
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
                if (fixRadius) {
                    float zoneR = radius + 0.5f * (exHW + exHH);
                    float innerR = std::max(0.f, zoneR - ow);
                    if (doOut) {
                        if (doFill) emitFilledCircle(fillBuf, center, innerR, fillCol);
                        if (m_useStencil) emitFilledCircle(outBuf, center, zoneR, outCol);
                        else emitHollowCircle(outBuf, center, innerR, zoneR, outCol);
                    } else if (doFill) {
                        emitFilledCircle(fillBuf, center, zoneR, fillCol);
                    }

                    if (wantHotOrLog) {
                        float rSlack = zoneR + kHotSlack;
                        float rSlack2 = rSlack * rSlack;
                        float d1_2 = ccpDistanceSQ(dot1, center);
                        float d2_2 = dot2 ? ccpDistanceSQ(*dot2, center) : 1e18f;
                        if (d1_2 <= rSlack2 || d2_2 <= rSlack2) {
                            float r2 = zoneR * zoneR;
                            if (d1_2 <= r2) noteDeathLog(layer, kind, obj, zoneR - std::sqrt(d1_2));
                            if (dot2 && d2_2 <= r2) noteDeathLog(layer, kind, obj, zoneR - std::sqrt(d2_2));
                            if (m_cfg.hotZoneHighlight) {
                                emitFilledCircle(m_hotVerts, center, zoneR, ccColor4B{ 255, 255, 255, 255 });
                            }
                        }
                    }
                } else {
                    float innerR = std::max(0.f, radius - ow);
                    if (doOut) {
                        if (doFill) emitFilledRoundedBox(fillBuf, center, exHW, exHH, innerR, fillCol);
                        if (m_useStencil) emitFilledRoundedBox(outBuf, center, exHW, exHH, radius, outCol);
                        else emitHollowRoundedBox(outBuf, center, exHW, exHH, innerR, radius, outCol);
                    } else if (doFill) {
                        emitFilledRoundedBox(fillBuf, center, exHW, exHH, radius, fillCol);
                    }

                    if (wantHotOrLog) {
                        float padX = exHW + radius + kHotSlack;
                        float padY = exHH + radius + kHotSlack;
                        bool near1 = std::abs(dot1.x - cx) <= padX && std::abs(dot1.y - cy) <= padY;
                        bool near2 = dot2 && std::abs(dot2->x - cx) <= padX && std::abs(dot2->y - cy) <= padY;
                        if (near1 || near2) {
                            auto testLegacy = [&](CCPoint const& p, bool& exactOut, float& distOut) -> bool {
                                float dx = std::max(0.f, std::abs(p.x - cx) - exHW);
                                float dy = std::max(0.f, std::abs(p.y - cy) - exHH);
                                float d2 = dx * dx + dy * dy;
                                exactOut = d2 <= radius * radius;
                                if (exactOut) {
                                    distOut = std::max(0.f, radius - std::sqrt(d2));
                                    return true;
                                }
                                float maxR = radius + kHotSlack;
                                return d2 <= maxR * maxR;
                            };
                            bool e1 = false, e2 = false;
                            float b1 = 0.f, b2 = 0.f;
                            bool in1 = near1 && testLegacy(dot1, e1, b1);
                            bool in2 = near2 && testLegacy(*dot2, e2, b2);
                            if (in1 || in2) {
                                if (e1) noteDeathLog(layer, kind, obj, b1);
                                if (e2) noteDeathLog(layer, kind, obj, b2);
                                if (m_cfg.hotZoneHighlight) {
                                    emitFilledRoundedBox(m_hotVerts, center, exHW, exHH, radius, ccColor4B{ 255, 255, 255, 255 });
                                }
                            }
                        }
                    }
                }
            } else {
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
                    ObjKind kind = classifyObjectBase(obj, isEditor);
                    if (kind == ObjKind::None) continue;
                    m_dynamicItems.push_back({ obj, kind });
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
                    m_dynamicItems.push_back({ obj, kind });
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
                        m_dynamicItems.push_back({ obj, kind });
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
                for (auto const& it : temp) m_dynamicItems.push_back({ it.item.obj, it.item.kind });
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

    // 1. круги строго первыми — порядок в буфере = порядок отрисовки: halo -> outer -> inner
    emitFilledCircle(m_fgVerts, center, haloR, ccColor4B{ 0, 0, 0, 175 });
    emitFilledCircle(m_fgVerts, center, outerR, ccColor4B{ outerColor.r, outerColor.g, outerColor.b, 255 });
    emitFilledCircle(m_fgVerts, center, innerR, ccColor4B{ ic.r, ic.g, ic.b, 255 });

    // 2. внутренний бокс — только здесь появляются x0/x1/y0/y1/t/boxCol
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
            if (!m_cfg.enabled && !m_deathLogArmed) return;   // FIX: выключенный мод не тянет stencil-запрос
            syncConfigIfNeeded();

            auto* editor = typeinfo_cast<LevelEditorLayer*>(m_gameLayer);
            bool isEditor = (editor != nullptr);
            bool isEditMode = isEditor && !checkEditorPlaying(editor);
            bool drawZones = shouldRenderZones(isEditor, isEditMode);
            syncPlayerOpacity(drawZones && m_cfg.hidePlayer && !isEditMode);
            if (!drawZones && !m_deathLogArmed) return;

            bool prevStencil = m_useStencil;
            m_useStencil = queryCurrentFramebufferStencil(m_stencilBits);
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

            ZonePalette hazPal1{ makeCol(m_cfg.hazardColor, fillA),      brighten(m_cfg.hazardColor, outA),      m_cfg.hazardColor, m_cfg.hazardColor };
            ZonePalette solPal1{ makeCol(m_cfg.solidColor, fillA),       brighten(m_cfg.solidColor, outA),       m_cfg.hazardColor, m_cfg.solidColor };
            ZonePalette orbPal { makeCol(m_cfg.orbColor, fillA),         brighten(m_cfg.orbColor, outA),         m_cfg.orbColor,    m_cfg.orbColor };
            ZonePalette intPal { makeCol(m_cfg.interactiveColor, fillA), brighten(m_cfg.interactiveColor, outA), m_cfg.interactiveColor, m_cfg.interactiveColor };
            ZonePalette hazPal2{ makeCol(m_cfg.p2HazardColor, fillA),    brighten(m_cfg.p2HazardColor, outA),    m_cfg.p2HazardColor, m_cfg.p2HazardColor };
            ZonePalette solPal2{ makeCol(m_cfg.p2SolidColor, fillA),     brighten(m_cfg.p2SolidColor, outA),     m_cfg.p2HazardColor, m_cfg.p2SolidColor };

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

                // 1. Статика по бакетам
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

                // 2. Динамика (группы + редактор). FIX: kind уже посчитан при сборке индекса.
                for (DynamicItem const& d : m_dynamicItems) {
                    if (m_curZoneVerts > kMaxZoneVerts) break;
                    GameObject* obj = d.obj;
                    if (!isEditMode && obj->m_isGroupDisabled) continue;

                    float px = obj->getPositionX();
                    float py = obj->getPositionY();
                    if (!std::isfinite(px) || !std::isfinite(py)) continue;
                    if (px < broadMinX || px > broadMaxX || py < broadMinY || py > broadMaxY) continue;

                    ObjKind kind = d.kind;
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
                // FIX: пересборка stacked-множества только при изменении содержимого.
                if (!m_waveStackedBuilt || m_waveSolidsBuiltCount != m_waveSolids.size()) {
                    rebuildStackedSet();
                    m_waveStackedBuilt = true;
                    m_waveSolidsBuiltCount = m_waveSolids.size();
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

            // FIX: размер буфера растёт только при превышении; кадр льётся SubData,
            // а не пересозданием GL-буфера каждый раз.
            if (totalVerts > m_gpuCapacity) {
                m_gpuCapacity = totalVerts;
                m_gpuVerts.resize(totalVerts);
            } else {
                if (m_gpuVerts.size() < totalVerts) m_gpuVerts.resize(totalVerts);
            }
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
                m_gpuCapacity = 0;   // первый glBufferData ниже создаст буфер нужного размера
            }

            ccGLBindVAO(0);
            glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);

            size_t const totalBytes = totalVerts * sizeof(ColorVert);
            if (totalVerts > m_gpuCapacity) {
                m_gpuCapacity = totalVerts;
                glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(totalBytes), m_gpuVerts.data(), GL_STREAM_DRAW);
            } else {
                glBufferSubData(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(totalBytes), m_gpuVerts.data());
            }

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
                    // FIX: один clear до цикла при любом числе бит; per-layer clear не нужен —
                    // ref один (multiRef по имени так и не различал слои: NOTEQUAL+REPLACE затирает ref).
                    glClear(GL_STENCIL_BUFFER_BIT);
                    GLint ref = 1;
                    bool const zeroFillAlpha = (m_cfg.zoneOpacity == 0);
                    for (int i = 0; i < LayerCount; i++) {
                        if (!layerNonEmpty[i]) continue;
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
                    }
                    glStencilFunc(GL_ALWAYS, 0, 0xFF);
                    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
                    glDisable(GL_STENCIL_TEST);
                } else {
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
        // FIX: фолбэк больше не ходит в getChildByTag каждый кадр (линейный проход
        // по детям objectLayer); при промахе кеша оверлей создаётся один раз ниже.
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
        g_lastLayer = layer;
        g_lastOverlay = node;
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
        // FIX: повторная смерть до finishDeathLog не затирает накопленный bestDist,
        // если запись уже найдена в этом же кадре.
        if (!ov->m_deathLogArmed) {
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
