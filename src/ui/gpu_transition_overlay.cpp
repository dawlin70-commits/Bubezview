/**
 * @file gpu_transition_overlay.cpp
 * @brief Implementation of the VSync-locked OpenGL transition overlay engine.
 */

#include "gpu_transition_overlay.h"
#include "gpu_acceleration_manager.h"

#include <QOpenGLContext>
#include <QOpenGLShaderProgram>
#include <QSurfaceFormat>
#include <QPainter>
#include <QTimer>
#include <QVector2D>
#include <QVector3D>
#include <QVector4D>
#include <QtMath>

namespace {

constexpr GLenum kGlBgra = 0x80E1;
constexpr GLenum kGlRgba8 = 0x8058;
constexpr GLenum kGlUnpackRowLength = 0x0CF2;

QPixmap cropLogicalSubPixmap(const QPixmap &source, const QRect &logicalRect)
{
    if (source.isNull() || !logicalRect.isValid() || logicalRect.isEmpty()) {
        return QPixmap();
    }
    const qreal dpr = qMax(0.01, source.devicePixelRatio());
    const QRect physicalRect(
        qRound(logicalRect.x() * dpr),
        qRound(logicalRect.y() * dpr),
        qRound(logicalRect.width() * dpr),
        qRound(logicalRect.height() * dpr)
    );
    const QRect bounded = physicalRect.intersected(source.rect());
    if (bounded.isEmpty()) {
        return QPixmap();
    }
    QPixmap sub = source.copy(bounded);
    sub.setDevicePixelRatio(dpr);
    return sub;
}

} // namespace

GpuTransitionOverlay::GpuTransitionOverlay(QWidget *parent)
    : QOpenGLWidget(parent)
    , m_vbo(QOpenGLBuffer::VertexBuffer)
    , m_watchdogTimer(new QTimer(this))
{
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setAttribute(Qt::WA_AlwaysStackOnTop, true);
    setFocusPolicy(Qt::NoFocus);

    QSurfaceFormat fmt = QSurfaceFormat::defaultFormat();
    fmt.setAlphaBufferSize(8);
    fmt.setDepthBufferSize(0);
    fmt.setStencilBufferSize(0);
    fmt.setSwapBehavior(QSurfaceFormat::DoubleBuffer);
    fmt.setSwapInterval(1);
    setFormat(fmt);
    setTextureFormat(kGlRgba8);
    setUpdateBehavior(QOpenGLWidget::NoPartialUpdate);

    // Stay warm at 1x1 pixel (4 bytes FBO, 100% transparent) so MainWindow initializes its
    // OpenGL backing store once at startup with zero first-transition black flash or stall.
    setGeometry(0, 0, 1, 1);

    connect(this, &QOpenGLWidget::frameSwapped, this, &GpuTransitionOverlay::onFrameSwapped);

    // Safety watchdog guarantees transition completion even if a Wayland compositor
    // suspends wl_surface.frame / frameSwapped callbacks while the window is occluded.
    m_watchdogTimer->setInterval(20);
    connect(m_watchdogTimer, &QTimer::timeout, this, &GpuTransitionOverlay::onWatchdogTick);
}

GpuTransitionOverlay::~GpuTransitionOverlay()
{
    m_watchdogTimer->stop();
    if (isValid()) {
        makeCurrent();
        destroyTexturesInCurrentContext();
        m_vbo.destroy();
        m_vao.destroy();
        m_program.reset();
        doneCurrent();
    }
}

void GpuTransitionOverlay::setGpuEnabled(bool enabled)
{
    if (m_gpuEnabled == enabled) {
        return;
    }
    m_gpuEnabled = enabled;
    if (!enabled) {
        stop();
        hide();
    } else if (!m_gpuFailed && GpuAccelerationManager::instance().isGpuAvailable()) {
        setGeometry(0, 0, 1, 1);
        lower();
        show();
        update();
    }
}

void GpuTransitionOverlay::initializeGL()
{
    initializeOpenGLFunctions();

    QOpenGLContext *ctx = context();
    if (!ctx) {
        m_gpuFailed = true;
        return;
    }

    const bool isGles = ctx->isOpenGLES();
    const int major = ctx->format().majorVersion();
    m_supportsMipmaps = (!isGles || major >= 3);
    m_supportsUnpackRowLength = (!isGles || major >= 3);
    m_supportsBgra = !isGles;

    if (!buildShaderProgram()) {
        m_gpuFailed = true;
        QTimer::singleShot(0, this, &QWidget::hide);
        return;
    }

    // Full-screen triangle strip quad in NDC [-1, +1]
    static const GLfloat kQuadVertices[] = {
        -1.0f, -1.0f,
         1.0f, -1.0f,
        -1.0f,  1.0f,
         1.0f,  1.0f
    };

    m_vao.create();
    QOpenGLVertexArrayObject::Binder vaoBinder(&m_vao);

    m_vbo.create();
    m_vbo.bind();
    m_vbo.setUsagePattern(QOpenGLBuffer::StaticDraw);
    m_vbo.allocate(kQuadVertices, sizeof(kQuadVertices));

    m_program->bind();
    const int posLoc = m_program->attributeLocation("aPos");
    if (posLoc >= 0) {
        m_program->enableAttributeArray(posLoc);
        m_program->setAttributeBuffer(posLoc, GL_FLOAT, 0, 2, 2 * sizeof(GLfloat));
    }
    m_program->release();
    m_vbo.release();

    m_glInitialized = true;

    if (m_pending.dirty) {
        uploadPendingTexturesInCurrentContext();
    }
}

bool GpuTransitionOverlay::buildShaderProgram()
{
    QOpenGLContext *ctx = context();
    if (!ctx) {
        return false;
    }

    const bool isGles = ctx->isOpenGLES();
    const int major = ctx->format().majorVersion();
    const int minor = ctx->format().minorVersion();
    const bool useModernGlsl = isGles ? (major >= 3)
                                      : (major > 3 || (major == 3 && minor >= 2) ||
                                         ctx->format().profile() == QSurfaceFormat::CoreProfile);

    QByteArray vertHeader;
    QByteArray fragHeader;
    if (useModernGlsl) {
        if (isGles) {
            vertHeader = "#version 300 es\nprecision highp float;\n";
            fragHeader = "#version 300 es\nprecision highp float;\n";
        } else {
            vertHeader = "#version 150\n";
            fragHeader = "#version 150\n";
        }
        vertHeader += "#define VERT_IN in\n#define VERT_OUT out\n";
        fragHeader += "#define FRAG_IN in\n#define TEX2D texture\nout vec4 outFragColor;\n#define FRAG_OUT outFragColor\n";
    } else {
        if (isGles) {
            vertHeader = "#version 100\nprecision highp float;\n";
            fragHeader = "#version 100\nprecision highp float;\n";
        } else {
            vertHeader = "#version 120\n";
            fragHeader = "#version 120\n";
        }
        vertHeader += "#define VERT_IN attribute\n#define VERT_OUT varying\n";
        fragHeader += "#define FRAG_IN varying\n#define TEX2D texture2D\n#define FRAG_OUT gl_FragColor\n";
    }

    static const char *kVertBody = R"(
VERT_IN vec2 aPos;
VERT_OUT vec2 vUv;

void main() {
    // Map NDC (-1,+1 top-left, +1,-1 bottom-right) directly to top-down QImage UVs [0..1]
    vUv = vec2(aPos.x * 0.5 + 0.5, 0.5 - aPos.y * 0.5);
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)";

    static const char *kFragBody = R"(
FRAG_IN vec2 vUv;

uniform int uMode;               // 1 = FileSwitch, 2 = GalleryMorph, 3 = FrozenFrame
uniform float uProgress;         // Eased [0..1]
uniform vec2 uOverlaySize;       // Logical widget width, height
uniform float uDpr;              // Device pixel ratio for 1-physical-pixel SDF AA

// Outer frameless window rounded corner preservation
uniform vec2 uWindowSize;
uniform vec2 uOverlayWinOffset;
uniform float uWinCornerRadius;
uniform float uIsLightTheme;

// Textures (all uploaded top-down directly from QImage without CPU flip)
uniform sampler2D uTexSource;
uniform sampler2D uTexTarget;
uniform sampler2D uTexCard;
uniform sampler2D uTexThumb;

// Mode 1: FileSwitch
uniform int uFileEffect;         // 0 = ZoomFade, 1 = ParallaxSlide, 2 = CrossFade
uniform float uForward;          // 1.0 = forward, 0.0 = backward
uniform float uHasTargetTex;     // 1.0 when both outgoing and incoming snapshots are bound (Slide Push)
uniform vec3 uBgColor;

// Mode 2: GalleryMorph
uniform int uMorphDir;           // 0 = ZoomInToViewer, 1 = ZoomOutToGallery
uniform vec4 uStartRect;         // (x, y, w, h) in logical pixels
uniform vec4 uEndRect;           // (x, y, w, h) in logical pixels
uniform vec4 uCardRect;          // (x, y, w, h) in logical pixels
uniform float uTargetRadius;
uniform float uHasCardTex;
uniform vec2 uSourceLogicalSize;
uniform vec2 uTargetLogicalSize;
uniform vec3 uBackdropColor;

float sdRoundedBox(vec2 p, vec2 b, float r) {
    float rad = clamp(r, 0.0, min(b.x, b.y));
    vec2 q = abs(p) - b + vec2(rad);
    return min(max(q.x, q.y), 0.0) + length(max(q, vec2(0.0))) - rad;
}

vec3 sampleAspectPreserved(sampler2D tex, vec2 texSize, vec2 localUv, vec2 dstSize, float cropWeight) {
    float srcAspect = texSize.x / max(1.0, texSize.y);
    float dstAspect = dstSize.x / max(1.0, dstSize.y);
    float wMix = clamp(cropWeight, 0.0, 1.0);
    vec2 uv = localUv;
    if (srcAspect > dstAspect) {
        float curWFrac = mix(1.0, dstAspect / srcAspect, wMix);
        uv.x = 0.5 + (localUv.x - 0.5) * curWFrac;
    } else if (dstAspect > srcAspect) {
        float curHFrac = mix(1.0, srcAspect / max(0.01, dstAspect), wMix);
        uv.y = 0.5 + (localUv.y - 0.5) * curHFrac;
    }
    return TEX2D(tex, clamp(uv, vec2(0.0), vec2(1.0))).rgb;
}

void main() {
    float aa = 1.0 / max(1.0, uDpr);
    vec2 px = vUv * uOverlaySize;

    // Outer frameless window rounded corner mask so bottom 18px corners stay crisp & transparent
    float winMask = 1.0;
    float dWin = -100.0;
    if (uWinCornerRadius > 0.5) {
        vec2 winPx = uOverlayWinOffset + px;
        dWin = sdRoundedBox(winPx - 0.5 * uWindowSize, 0.5 * uWindowSize, uWinCornerRadius);
        winMask = 1.0 - smoothstep(-0.5 * aa, 0.5 * aa, dWin);
        if (winMask <= 0.0005) {
            FRAG_OUT = vec4(0.0);
            return;
        }
    }

    if (uMode == 3) {
        // Static freeze-frame shield holding pre-transition snapshot while viewer loads underneath
        vec3 rgb = TEX2D(uTexSource, vUv).rgb;
        FRAG_OUT = vec4(rgb * winMask, winMask);
        return;
    }

    if (uMode == 1) {
        float t = clamp(uProgress, 0.0, 1.0);

        // Two-texture Card Stack (uFileEffect == 0) or Slide-Projector Push (uFileEffect == 1)
        if ((uFileEffect == 0 || uFileEffect == 1) && uHasTargetTex > 0.5) {
            float w = max(1.0, uOverlaySize.x);
            vec3 rgb = uBgColor;

            if (uFileEffect == 0) {
                // Card Stack: top card slides left/right with cast shadow over recessed bottom card
                bool fwd = (uForward > 0.5);
                float underScale = fwd ? mix(0.94, 1.0, t) : mix(1.0, 0.94, t);
                float underDim   = fwd ? (0.28 * (1.0 - t)) : (0.28 * t);
                vec2 underUv = (vUv - vec2(0.5)) / underScale + vec2(0.5);

                if (underUv.x >= 0.0 && underUv.x <= 1.0 && underUv.y >= 0.0 && underUv.y <= 1.0) {
                    vec3 underRgb = fwd ? TEX2D(uTexTarget, underUv).rgb : TEX2D(uTexSource, underUv).rgb;
                    rgb = mix(underRgb, vec3(0.0), underDim);
                } else {
                    rgb = uBgColor * 0.45;
                }

                float topX = fwd ? (-w * t) : (-w * (1.0 - t));
                float topRightEdge = topX + w;
                if (px.x <= topRightEdge) {
                    float topLocalX = px.x - topX;
                    if (topLocalX >= 0.0 && topLocalX <= w) {
                        vec2 topUv = vec2(topLocalX / w, vUv.y);
                        rgb = fwd ? TEX2D(uTexSource, clamp(topUv, vec2(0.0), vec2(1.0))).rgb
                                  : TEX2D(uTexTarget, clamp(topUv, vec2(0.0), vec2(1.0))).rgb;
                    }
                } else {
                    float dx = px.x - topRightEdge;
                    if (dx < 36.0) {
                        float edgeFade = 1.0 - smoothstep(0.85, 1.0, t);
                        float shadowStr = (1.0 - smoothstep(0.0, 36.0, dx)) * edgeFade * 0.42;
                        rgb = mix(rgb, vec3(0.0), shadowStr);
                    }
                }
            } else {
                // Full-width two-texture Slide-Projector / Carousel push
                float gap = 18.0;
                float travel = w + gap;
                float dir = (uForward > 0.5) ? 1.0 : -1.0;

                float oldX = -dir * travel * t;
                float newX =  dir * travel * (1.0 - t);

                rgb = uBgColor * 0.42;
                float oldLocalX = px.x - oldX;
                float newLocalX = px.x - newX;

                if (oldLocalX >= 0.0 && oldLocalX <= w) {
                    vec2 uvOld = vec2(oldLocalX / w, vUv.y);
                    rgb = TEX2D(uTexSource, clamp(uvOld, vec2(0.0), vec2(1.0))).rgb;
                    float distToEdge = (uForward > 0.5) ? (w - oldLocalX) : oldLocalX;
                    float edgeShadow = (1.0 - smoothstep(0.0, 12.0, distToEdge)) * 0.16;
                    rgb = mix(rgb, vec3(0.0), edgeShadow);
                } else if (newLocalX >= 0.0 && newLocalX <= w) {
                    vec2 uvNew = vec2(newLocalX / w, vUv.y);
                    rgb = TEX2D(uTexTarget, clamp(uvNew, vec2(0.0), vec2(1.0))).rgb;
                    float distToEdge = (uForward > 0.5) ? newLocalX : (w - newLocalX);
                    float edgeShadow = (1.0 - smoothstep(0.0, 12.0, distToEdge)) * 0.16;
                    rgb = mix(rgb, vec3(0.0), edgeShadow);
                }
            }

            if (uWinCornerRadius > 0.5) {
                float halfAa = min(0.4, 0.5 * aa);
                float rimDist = abs(dWin + 0.85);
                float rimCov = 1.0 - smoothstep(0.8 - halfAa, 0.8 + halfAa, rimDist);
                if (rimCov > 0.001) {
                    vec2 winPx = uOverlayWinOffset + px;
                    float wy = clamp(winPx.y / max(1.0, uWindowSize.y), 0.0, 1.0);
                    vec3 rimRgb = (uIsLightTheme > 0.5)
                        ? ((wy < 0.25) ? mix(vec3(1.0), vec3(15.0 / 255.0, 23.0 / 255.0, 42.0 / 255.0), wy / 0.25)
                                       : vec3(15.0 / 255.0, 23.0 / 255.0, 42.0 / 255.0))
                        : vec3(1.0);
                    float rimAlpha = (uIsLightTheme > 0.5)
                        ? ((wy < 0.25) ? mix(220.0 / 255.0, 35.0 / 255.0, wy / 0.25)
                                       : mix(35.0 / 255.0, 55.0 / 255.0, (wy - 0.25) / 0.75))
                        : ((wy < 0.35) ? mix(58.0 / 255.0, 28.0 / 255.0, wy / 0.35)
                                       : mix(28.0 / 255.0, 16.0 / 255.0, (wy - 0.35) / 0.65));
                    rgb = mix(rgb, rimRgb, rimAlpha * rimCov);
                }
            }

            FRAG_OUT = vec4(rgb * winMask, winMask);
            return;
        }

        // Single-texture ZoomFade / CrossFade over live viewer underneath
        float alpha = (1.0 - t) * winMask;
        if (alpha <= 0.0005) {
            FRAG_OUT = vec4(0.0);
            return;
        }

        vec2 sampleUv = vUv;
        if (uFileEffect == 0) {
            // ZoomFade
            float deltaScale = ((uForward > 0.5) ? 0.035 : -0.035) * t;
            float scale = max(0.1, 1.0 + deltaScale);
            sampleUv = (vUv - vec2(0.5)) / scale + vec2(0.5);
        } else if (uFileEffect == 1) {
            // Fallback single-texture slide
            float slideOffset = ((uForward > 0.5) ? -64.0 : 64.0) * t;
            sampleUv = vec2((px.x - slideOffset) / max(1.0, uOverlaySize.x), vUv.y);
        }

        vec3 rgb = uBgColor;
        if (sampleUv.x >= 0.0 && sampleUv.x <= 1.0 && sampleUv.y >= 0.0 && sampleUv.y <= 1.0) {
            rgb = TEX2D(uTexSource, sampleUv).rgb;
        }

        // Premultiplied alpha output for Qt6 QOpenGLWidget FBO compositor
        FRAG_OUT = vec4(rgb * alpha, alpha);
        return;
    }

    // Mode 2: GalleryMorph (ZoomInToViewer / ZoomOutToGallery)
    float t = clamp(uProgress, 0.0, 1.0);
    vec4 morphRect = mix(uStartRect, uEndRect, t);
    vec2 morphPos = morphRect.xy;
    vec2 morphSize = max(morphRect.zw, vec2(1.0));
    vec2 morphCenter = morphPos + 0.5 * morphSize;
    vec2 morphHalf = 0.5 * morphSize;

    vec3 rgb;
    if (uMorphDir == 0) {
        // ZoomInToViewer
        // 1. Background gallery dims smoothly toward viewer backdrop
        vec3 galleryRgb = TEX2D(uTexSource, vUv).rgb;
        rgb = mix(galleryRgb, uBackdropColor, clamp(t * 0.75, 0.0, 1.0));

        // Card container frame softly dissolves in-place
        if (uHasCardTex > 0.5 && t < 0.45 && uCardRect.z > 0.5 && uCardRect.w > 0.5) {
            vec2 cardUv = (px - uCardRect.xy) / uCardRect.zw;
            if (cardUv.x >= 0.0 && cardUv.x <= 1.0 && cardUv.y >= 0.0 && cardUv.y <= 1.0) {
                float cardAlpha = clamp(1.0 - (t / 0.45), 0.0, 1.0);
                rgb = mix(rgb, TEX2D(uTexCard, cardUv).rgb, cardAlpha);
            }
        }

        // 2. Soft analytical elevation drop shadow during flight
        float cornerRadius = uTargetRadius * (1.0 - t);
        float shadowFactor = (t < 0.25) ? clamp(t / 0.25, 0.0, 1.0)
                                        : clamp((1.0 - t) / 0.75, 0.0, 1.0);
        if (shadowFactor > 0.001) {
            vec2 shPos = morphPos + vec2(2.0, 3.0);
            vec2 shSize = max(vec2(1.0), morphSize + vec2(-4.0, 0.0));
            float dSh = sdRoundedBox(px - (shPos + 0.5 * shSize), 0.5 * shSize, cornerRadius + 2.0);
            float shCov = 1.0 - smoothstep(-2.0, 6.0, dSh);
            rgb = mix(rgb, vec3(0.0), (48.0 / 255.0) * shadowFactor * shCov);
        }

        // 3. Morphing target viewer with analytical SDF rounded corners
        float dMorph = sdRoundedBox(px - morphCenter, morphHalf, cornerRadius);
        float morphMask = 1.0 - smoothstep(-0.5 * aa, 0.5 * aa, dMorph);
        if (morphMask > 0.0005) {
            vec2 localUv = clamp((px - morphPos) / morphSize, vec2(0.0), vec2(1.0));
            vec3 targetRgb = sampleAspectPreserved(uTexTarget, uTargetLogicalSize, localUv, morphSize, 1.0 - t);
            float targetAlpha = clamp(t * 1.40, 0.0, 1.0);
            vec3 innerRgb = mix(rgb, targetRgb, targetAlpha);

            if (t < 0.42) {
                float thumbAlpha = clamp(1.0 - (t / 0.42), 0.0, 1.0);
                vec3 thumbRgb = TEX2D(uTexThumb, localUv).rgb;
                innerRgb = mix(innerRgb, thumbRgb, thumbAlpha);
            }
            rgb = mix(rgb, innerRgb, morphMask);
        }
    } else {
        // ZoomOutToGallery
        // 1. Target gallery background with spatial depth dimmer
        rgb = TEX2D(uTexTarget, vUv).rgb;
        if (t < 0.45) {
            float dimAlpha = (36.0 / 255.0) * (1.0 - (t / 0.45));
            rgb = mix(rgb, vec3(0.0), dimAlpha);
        }

        // Card frame & label materialize smoothly in the target slot
        if (uHasCardTex > 0.5 && t > 0.20 && uCardRect.z > 0.5 && uCardRect.w > 0.5) {
            vec2 cardUv = (px - uCardRect.xy) / uCardRect.zw;
            if (cardUv.x >= 0.0 && cardUv.x <= 1.0 && cardUv.y >= 0.0 && cardUv.y <= 1.0) {
                float cardFrameAlpha = clamp((t - 0.20) / 0.70, 0.0, 1.0);
                rgb = mix(rgb, TEX2D(uTexCard, cardUv).rgb, cardFrameAlpha);
            }
        }

        // 2. Soft analytical elevation drop shadow landing smoothly to 0
        float cornerRadius = uTargetRadius * t;
        float shadowFactor = (t < 0.20) ? clamp(t / 0.20, 0.0, 1.0)
                                        : clamp((1.0 - t) / 0.80, 0.0, 1.0);
        if (shadowFactor > 0.001) {
            float spread = 6.0 * (1.0 - t);
            vec2 shPos = morphPos + vec2(-spread * 0.3, 2.0);
            vec2 shSize = max(vec2(1.0), morphSize + vec2(spread * 0.6, 2.0 + spread * 0.6));
            float dSh = sdRoundedBox(px - (shPos + 0.5 * shSize), 0.5 * shSize, cornerRadius + 2.0);
            float shCov = 1.0 - smoothstep(-2.0, 6.0, dSh);
            rgb = mix(rgb, vec3(0.0), (52.0 / 255.0) * shadowFactor * shCov);
        }

        // 3. Shrinking viewer resolving seamlessly into exact thumbnail/icon slot
        float dMorph = sdRoundedBox(px - morphCenter, morphHalf, cornerRadius);
        float morphMask = 1.0 - smoothstep(-0.5 * aa, 0.5 * aa, dMorph);
        if (morphMask > 0.0005) {
            vec2 localUv = clamp((px - morphPos) / morphSize, vec2(0.0), vec2(1.0));
            vec3 innerRgb = rgb;

            float viewerAlpha = clamp(1.0 - (t - 0.30) / 0.60, 0.0, 1.0);
            if (viewerAlpha > 0.001) {
                vec3 viewerRgb = sampleAspectPreserved(uTexSource, uSourceLogicalSize, localUv, morphSize, min(1.0, t * 1.15));
                innerRgb = mix(innerRgb, viewerRgb, viewerAlpha);
            }

            float thumbAlpha = clamp((t - 0.35) / 0.55, 0.0, 1.0);
            if (thumbAlpha > 0.001) {
                vec3 thumbRgb = TEX2D(uTexThumb, localUv).rgb;
                innerRgb = mix(innerRgb, thumbRgb, thumbAlpha);
            }
            rgb = mix(rgb, innerRgb, morphMask);
        }
    }

    // Preserve frameless window 1.6px Liquid Glass rim along outer window edge during opaque morph
    if (uWinCornerRadius > 0.5) {
        float halfAa = min(0.4, 0.5 * aa);
        float rimDist = abs(dWin + 0.85);
        float rimCov = 1.0 - smoothstep(0.8 - halfAa, 0.8 + halfAa, rimDist);
        if (rimCov > 0.001) {
            vec2 winPx = uOverlayWinOffset + px;
            float wy = clamp(winPx.y / max(1.0, uWindowSize.y), 0.0, 1.0);
            vec3 rimRgb;
            float rimAlpha;
            if (uIsLightTheme > 0.5) {
                rimRgb = (wy < 0.25) ? mix(vec3(1.0), vec3(15.0 / 255.0, 23.0 / 255.0, 42.0 / 255.0), wy / 0.25)
                                     : vec3(15.0 / 255.0, 23.0 / 255.0, 42.0 / 255.0);
                rimAlpha = (wy < 0.25) ? mix(220.0 / 255.0, 35.0 / 255.0, wy / 0.25)
                                       : mix(35.0 / 255.0, 55.0 / 255.0, (wy - 0.25) / 0.75);
            } else {
                rimRgb = vec3(1.0);
                rimAlpha = (wy < 0.35) ? mix(58.0 / 255.0, 28.0 / 255.0, wy / 0.35)
                                       : mix(28.0 / 255.0, 16.0 / 255.0, (wy - 0.35) / 0.65);
            }
            rgb = mix(rgb, rimRgb, rimAlpha * rimCov);
        }
    }

    FRAG_OUT = vec4(rgb * winMask, winMask);
}
)";

    auto prog = std::make_unique<QOpenGLShaderProgram>();
    if (!prog->addShaderFromSourceCode(QOpenGLShader::Vertex, vertHeader + kVertBody)) {
        return false;
    }
    if (!prog->addShaderFromSourceCode(QOpenGLShader::Fragment, fragHeader + kFragBody)) {
        return false;
    }
    if (!prog->link()) {
        return false;
    }

    m_program = std::move(prog);
    return true;
}

GLuint GpuTransitionOverlay::uploadPixmapTexture(const QPixmap &pix, bool generateMipmaps, QSizeF *outLogicalSize)
{
    if (pix.isNull()) {
        if (outLogicalSize) *outLogicalSize = QSizeF(1.0, 1.0);
        return 0;
    }

    const qreal dpr = qMax(0.01, pix.devicePixelRatio());
    if (outLogicalSize) {
        *outLogicalSize = QSizeF(pix.width() / dpr, pix.height() / dpr);
    }

    QImage img = pix.toImage();
    if (img.isNull() || img.width() <= 0 || img.height() <= 0) {
        return 0;
    }

    GLenum pixelFormat = GL_RGBA;
    const QImage::Format fmt = img.format();
    if (m_supportsBgra &&
        (fmt == QImage::Format_RGB32 ||
         fmt == QImage::Format_ARGB32 ||
         fmt == QImage::Format_ARGB32_Premultiplied)) {
        // Direct zero-copy BGRA DMA upload on desktop OpenGL
        pixelFormat = kGlBgra;
    } else if (fmt != QImage::Format_RGBA8888 && fmt != QImage::Format_RGBA8888_Premultiplied && fmt != QImage::Format_RGBX8888) {
        img = img.convertToFormat(QImage::Format_RGBA8888);
    }

    const int tightBytes = img.width() * 4;
    bool usedRowLength = false;
    if (img.bytesPerLine() != tightBytes) {
        if (m_supportsUnpackRowLength && (img.bytesPerLine() % 4 == 0)) {
            glPixelStorei(kGlUnpackRowLength, img.bytesPerLine() / 4);
            usedRowLength = true;
        } else {
            img = img.copy();
        }
    }

    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);

    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, img.width(), img.height(), 0,
                 pixelFormat, GL_UNSIGNED_BYTE, img.constBits());

    if (usedRowLength) {
        glPixelStorei(kGlUnpackRowLength, 0);
    }

    if (generateMipmaps && m_supportsMipmaps) {
        // Trilinear mipmaps eliminate high-frequency shimmering when shrinking full-window views to 76px thumbnails
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glGenerateMipmap(GL_TEXTURE_2D);
    } else {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    }

    glBindTexture(GL_TEXTURE_2D, 0);
    return tex;
}

void GpuTransitionOverlay::uploadPendingTexturesInCurrentContext()
{
    destroyTexturesInCurrentContext();

    if (!m_pending.dirty) {
        return;
    }

    const bool mipmapMain = (m_mode == Mode::GalleryMorph);
    if (!m_pending.source.isNull()) {
        m_texSource = uploadPixmapTexture(m_pending.source, mipmapMain, &m_sourceLogicalSize);
    }
    if (!m_pending.target.isNull()) {
        m_texTarget = uploadPixmapTexture(m_pending.target, mipmapMain, &m_targetLogicalSize);
    }
    if (!m_pending.card.isNull()) {
        m_texCard = uploadPixmapTexture(m_pending.card, false, nullptr);
    }
    if (!m_pending.thumb.isNull()) {
        m_texThumb = uploadPixmapTexture(m_pending.thumb, false, nullptr);
        m_ownsTexThumb = true;
    } else if (m_texCard != 0) {
        m_texThumb = m_texCard;
        m_ownsTexThumb = false;
    }

    // Release CPU pixmap references immediately now that textures reside in VRAM
    m_pending = PendingTextures{};
}

void GpuTransitionOverlay::destroyTexturesInCurrentContext()
{
    if (m_ownsTexThumb && m_texThumb != 0) {
        glDeleteTextures(1, &m_texThumb);
    }
    m_texThumb = 0;
    m_ownsTexThumb = false;

    if (m_texCard != 0) {
        glDeleteTextures(1, &m_texCard);
        m_texCard = 0;
    }
    if (m_texTarget != 0) {
        glDeleteTextures(1, &m_texTarget);
        m_texTarget = 0;
    }
    if (m_texSource != 0) {
        glDeleteTextures(1, &m_texSource);
        m_texSource = 0;
    }
}

void GpuTransitionOverlay::holdFrozenFrame(const QPixmap &framePix, const QRect &overlayGeom)
{
    m_watchdogTimer->stop();

    if (m_gpuFailed || !m_gpuEnabled || framePix.isNull() || overlayGeom.isEmpty()) {
        return;
    }

    m_mode = Mode::FrozenFrame;
    m_pending = PendingTextures{};
    m_pending.dirty = true;
    m_pending.source = framePix;

    if (isValid() && m_glInitialized) {
        makeCurrent();
        uploadPendingTexturesInCurrentContext();
        doneCurrent();
    }

    if (!isVisible()) {
        show();
    }
    setGeometry(overlayGeom);
    raise();
    update();
}

void GpuTransitionOverlay::startFileTransition(const QPixmap &oldPix,
                                               const QColor &bgColor,
                                               TransitionEffect effect,
                                               bool forward,
                                               int durationMs,
                                               QEasingCurve::Type easing,
                                               const QRect &overlayGeom)
{
    m_watchdogTimer->stop();

    if (m_gpuFailed || !m_gpuEnabled || oldPix.isNull() || overlayGeom.isEmpty()) {
        stop();
        emit fileTransitionFinished();
        return;
    }

    m_mode = Mode::FileSwitch;
    m_fileEffect = effect;
    m_fileForward = forward;
    m_fileHasTargetTex = false;
    m_bgColor = bgColor.isValid() ? bgColor : QColor(0x22, 0x26, 0x2b);
    m_durationNs = static_cast<qint64>(qMax(60, durationMs)) * 1000000LL;
    m_easing = QEasingCurve(easing);

    m_pending = PendingTextures{};
    m_pending.dirty = true;
    m_pending.source = oldPix;

    if (isValid() && m_glInitialized) {
        makeCurrent();
        uploadPendingTexturesInCurrentContext();
        doneCurrent();
    }

    m_elapsed.start();
    m_lastSwapNs = 0;
    m_watchdogTimer->start();

    if (!isVisible()) {
        show();
    }
    setGeometry(overlayGeom);
    raise();
    update();
}

void GpuTransitionOverlay::startFileSlide(const QPixmap &oldPix,
                                          const QPixmap &newPix,
                                          const QColor &bgColor,
                                          TransitionEffect effect,
                                          bool forward,
                                          int durationMs,
                                          QEasingCurve::Type easing,
                                          const QRect &overlayGeom)
{
    m_watchdogTimer->stop();

    if (m_gpuFailed || !m_gpuEnabled || oldPix.isNull() || newPix.isNull() || overlayGeom.isEmpty()) {
        stop();
        emit fileTransitionFinished();
        return;
    }

    m_mode = Mode::FileSwitch;
    m_fileEffect = effect;
    m_fileForward = forward;
    m_fileHasTargetTex = true;
    m_bgColor = bgColor.isValid() ? bgColor : QColor(0x22, 0x26, 0x2b);
    m_durationNs = static_cast<qint64>(qMax(80, durationMs)) * 1000000LL;
    m_easing = QEasingCurve(easing);

    m_pending = PendingTextures{};
    m_pending.dirty = true;
    m_pending.source = oldPix;
    m_pending.target = newPix;

    if (isValid() && m_glInitialized) {
        makeCurrent();
        uploadPendingTexturesInCurrentContext();
        doneCurrent();
    }

    m_elapsed.start();
    m_lastSwapNs = 0;
    m_watchdogTimer->start();

    if (!isVisible()) {
        show();
    }
    setGeometry(overlayGeom);
    raise();
    update();
}

void GpuTransitionOverlay::startGalleryMorph(const QPixmap &sourcePix,
                                             const QPixmap &targetPix,
                                             const QRect &cardRect,
                                             GalleryZoomTransition::Direction direction,
                                             int durationMs,
                                             const QPixmap &cardThumbnail,
                                             const QRect &thumbRect,
                                             const QPixmap &thumbPixmap,
                                             const QRect &viewerRect,
                                             const QColor &backdropColor,
                                             const QRect &overlayGeom)
{
    m_watchdogTimer->stop();

    if (m_gpuFailed || !m_gpuEnabled || sourcePix.isNull() || targetPix.isNull() || overlayGeom.isEmpty()) {
        stop();
        emit galleryMorphFinished();
        return;
    }

    // Do NOT shrink/lower to 1x1 when transitioning directly from FrozenFrame -> GalleryMorph
    m_mode = Mode::GalleryMorph;
    m_morphDirection = direction;
    m_backdropColor = backdropColor.isValid() ? backdropColor : QColor(0x17, 0x19, 0x1c);
    m_durationNs = static_cast<qint64>(qMax(80, durationMs)) * 1000000LL;
    m_easing = QEasingCurve(QEasingCurve::OutCubic);

    QRect resolvedCard = cardRect;
    if (!resolvedCard.isValid() || resolvedCard.width() <= 0 || resolvedCard.height() <= 0) {
        const int cw = 148;
        const int ch = 152;
        resolvedCard = QRect((overlayGeom.width() - cw) / 2, (overlayGeom.height() - ch) / 2, cw, ch);
    }
    m_cardRect = resolvedCard;

    const bool hasThumbTarget = thumbRect.isValid() && thumbRect.width() > 0 && thumbRect.height() > 0;
    const QRect effectiveTargetRect = hasThumbTarget ? thumbRect : resolvedCard;
    const QRect fullLocalRect(0, 0, overlayGeom.width(), overlayGeom.height());
    const QRect effectiveViewerRect = (viewerRect.isValid() && !viewerRect.isEmpty()) ? viewerRect : fullLocalRect;

    m_targetRadius = hasThumbTarget ? 10.0 : 16.0;
    m_startRect = (direction == GalleryZoomTransition::Direction::ZoomInToViewer) ? effectiveTargetRect : effectiveViewerRect;
    m_endRect   = (direction == GalleryZoomTransition::Direction::ZoomInToViewer) ? effectiveViewerRect : effectiveTargetRect;
    m_hasCardTex = !cardThumbnail.isNull();

    // Resolve thumbnail fallback once on setup so the shader always samples a clean 0..1 texture
    QPixmap resolvedThumb = thumbPixmap;
    if (resolvedThumb.isNull() && cardThumbnail.isNull()) {
        const QPixmap &fallbackSrc = (direction == GalleryZoomTransition::Direction::ZoomInToViewer) ? sourcePix : targetPix;
        resolvedThumb = cropLogicalSubPixmap(fallbackSrc, effectiveTargetRect);
    }

    m_pending = PendingTextures{};
    m_pending.dirty = true;
    m_pending.source = sourcePix;
    m_pending.target = targetPix;
    m_pending.card = cardThumbnail;
    m_pending.thumb = resolvedThumb;

    if (isValid() && m_glInitialized) {
        makeCurrent();
        uploadPendingTexturesInCurrentContext();
        doneCurrent();
    }

    m_elapsed.start();
    m_lastSwapNs = 0;
    m_watchdogTimer->start();

    if (!isVisible()) {
        show();
    }
    setGeometry(overlayGeom);
    raise();
    update();
}

void GpuTransitionOverlay::parkIdleSurface()
{
    m_watchdogTimer->stop();
    m_mode = Mode::Idle;
    m_pending = PendingTextures{};

    if (isValid() && m_glInitialized) {
        makeCurrent();
        destroyTexturesInCurrentContext();
        doneCurrent();
    }

    if (m_gpuEnabled && !m_gpuFailed) {
        // Shrink FBO back to 1x1 transparent warm pixel (frees full-window FBO VRAM immediately)
        setGeometry(0, 0, 1, 1);
        lower();
        update();
    } else {
        hide();
    }
}

void GpuTransitionOverlay::stop()
{
    if (m_mode == Mode::Idle && !m_pending.dirty) {
        return;
    }
    parkIdleSurface();
}

void GpuTransitionOverlay::finishActiveTransition()
{
    const Mode finishedMode = m_mode;
    parkIdleSurface();
    if (finishedMode == Mode::GalleryMorph) {
        emit galleryMorphFinished();
    } else if (finishedMode == Mode::FileSwitch) {
        emit fileTransitionFinished();
    }
}

qreal GpuTransitionOverlay::currentEasedProgress() const
{
    if (!m_elapsed.isValid() || m_durationNs <= 0) {
        return 1.0;
    }
    const qreal linear = qBound(0.0, static_cast<qreal>(m_elapsed.nsecsElapsed()) / static_cast<qreal>(m_durationNs), 1.0);
    return qBound(0.0, m_easing.valueForProgress(linear), 1.0);
}

void GpuTransitionOverlay::resizeGL(int, int)
{
    // Viewport is managed per-frame by QOpenGLWidget's HiDPI-aware FBO binding
}

void GpuTransitionOverlay::paintGL()
{
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);

    if (m_mode == Mode::Idle || m_gpuFailed || !m_program) {
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        return;
    }

    if (m_pending.dirty) {
        uploadPendingTexturesInCurrentContext();
    }

    if (m_texSource == 0) {
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        return;
    }

    const qreal easedT = currentEasedProgress();
    const qreal dpr = qMax(1.0, devicePixelRatioF());

    // Query outer frameless window geometry so bottom 18px rounded corners remain clipped & bordered
    float winCornerRadius = 0.0f;
    QVector2D winSizeVec(static_cast<float>(width()), static_cast<float>(height()));
    QVector2D winOffsetVec(0.0f, 0.0f);
    if (const QWidget *win = window()) {
        winSizeVec = QVector2D(static_cast<float>(win->width()), static_cast<float>(win->height()));
        const QPoint mapped = mapTo(win, QPoint(0, 0));
        winOffsetVec = QVector2D(static_cast<float>(mapped.x()), static_cast<float>(mapped.y()));
        const bool framelessRounded = (win->windowFlags() & Qt::FramelessWindowHint) &&
                                      !win->isMaximized() && !win->isFullScreen() &&
                                      win->width() > 24 && win->height() > 24;
        if (framelessRounded) {
            winCornerRadius = 18.0f;
        }
    }
    const bool isLight = ThemeManager::isLight(ThemeManager::effectivePreset(ThemeManager::currentPreset()));

    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    m_program->bind();
    QOpenGLVertexArrayObject::Binder vaoBinder(&m_vao);
    m_vbo.bind();

    // Bind valid 2D textures to all 4 sampler units (reusing m_texSource for unused slots)
    const GLuint safeTarget = (m_texTarget != 0) ? m_texTarget : m_texSource;
    const GLuint safeCard   = (m_texCard   != 0) ? m_texCard   : m_texSource;
    const GLuint safeThumb  = (m_texThumb  != 0) ? m_texThumb  : safeCard;

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_texSource);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, safeTarget);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, safeCard);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, safeThumb);
    glActiveTexture(GL_TEXTURE0);

    m_program->setUniformValue("uTexSource", 0);
    m_program->setUniformValue("uTexTarget", 1);
    m_program->setUniformValue("uTexCard", 2);
    m_program->setUniformValue("uTexThumb", 3);

    m_program->setUniformValue("uMode", static_cast<int>(m_mode));
    m_program->setUniformValue("uProgress", static_cast<float>(easedT));
    m_program->setUniformValue("uOverlaySize", QVector2D(static_cast<float>(width()), static_cast<float>(height())));
    m_program->setUniformValue("uDpr", static_cast<float>(dpr));
    m_program->setUniformValue("uWindowSize", winSizeVec);
    m_program->setUniformValue("uOverlayWinOffset", winOffsetVec);
    m_program->setUniformValue("uWinCornerRadius", winCornerRadius);
    m_program->setUniformValue("uIsLightTheme", isLight ? 1.0f : 0.0f);

    if (m_mode == Mode::FileSwitch) {
        int effectId = 2;
        if (m_fileEffect == TransitionEffect::ZoomFade) effectId = 0;
        else if (m_fileEffect == TransitionEffect::ParallaxSlide) effectId = 1;
        m_program->setUniformValue("uFileEffect", effectId);
        m_program->setUniformValue("uForward", m_fileForward ? 1.0f : 0.0f);
        m_program->setUniformValue("uHasTargetTex", (m_fileHasTargetTex && m_texTarget != 0) ? 1.0f : 0.0f);
        m_program->setUniformValue("uBgColor", QVector3D(m_bgColor.redF(), m_bgColor.greenF(), m_bgColor.blueF()));
    } else if (m_mode == Mode::GalleryMorph) {
        const int dirId = (m_morphDirection == GalleryZoomTransition::Direction::ZoomInToViewer) ? 0 : 1;
        m_program->setUniformValue("uMorphDir", dirId);
        m_program->setUniformValue("uStartRect", QVector4D(m_startRect.x(), m_startRect.y(), m_startRect.width(), m_startRect.height()));
        m_program->setUniformValue("uEndRect", QVector4D(m_endRect.x(), m_endRect.y(), m_endRect.width(), m_endRect.height()));
        m_program->setUniformValue("uCardRect", QVector4D(m_cardRect.x(), m_cardRect.y(), m_cardRect.width(), m_cardRect.height()));
        m_program->setUniformValue("uTargetRadius", static_cast<float>(m_targetRadius));
        m_program->setUniformValue("uHasCardTex", (m_hasCardTex && m_texCard != 0) ? 1.0f : 0.0f);
        m_program->setUniformValue("uSourceLogicalSize", QVector2D(static_cast<float>(m_sourceLogicalSize.width()), static_cast<float>(m_sourceLogicalSize.height())));
        m_program->setUniformValue("uTargetLogicalSize", QVector2D(static_cast<float>(m_targetLogicalSize.width()), static_cast<float>(m_targetLogicalSize.height())));
        m_program->setUniformValue("uBackdropColor", QVector3D(m_backdropColor.redF(), m_backdropColor.greenF(), m_backdropColor.blueF()));
    }

    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    m_vbo.release();
    m_program->release();
}

void GpuTransitionOverlay::onFrameSwapped()
{
    if (m_mode == Mode::Idle || m_mode == Mode::FrozenFrame) {
        return;
    }

    const qint64 elapsedNs = m_elapsed.nsecsElapsed();
    m_lastSwapNs = elapsedNs;

    if (elapsedNs >= m_durationNs) {
        finishActiveTransition();
    } else {
        // Schedule next frame immediately on hardware VSync callback (60/120/144/240 Hz native)
        update();
    }
}

void GpuTransitionOverlay::onWatchdogTick()
{
    if (m_mode == Mode::Idle || m_mode == Mode::FrozenFrame) {
        m_watchdogTimer->stop();
        return;
    }

    const qint64 elapsedNs = m_elapsed.nsecsElapsed();
    if (elapsedNs >= m_durationNs + 25000000LL) {
        finishActiveTransition();
        return;
    }

    // Nudge repaint if compositor throttled frameSwapped for >28ms
    if (elapsedNs - m_lastSwapNs > 28000000LL) {
        update();
    }
}
