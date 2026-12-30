/**
 * @file gpu_image_canvas.cpp
 * @brief Implementation of GpuImageViewport OpenGL photo rendering and live GLSL grading.
 */

#include "gpu_image_canvas.h"

#include <QOpenGLContext>
#include <QOpenGLShaderProgram>
#include <QSurfaceFormat>
#include <QVector2D>
#include <QVector3D>
#include <QVector4D>
#include <QtMath>

namespace {

constexpr GLenum kGlBgra = 0x80E1;
constexpr GLenum kGlRgba8 = 0x8058;
constexpr GLenum kGlUnpackRowLength = 0x0CF2;

} // namespace

GpuImageViewport::GpuImageViewport(QWidget *parent)
    : QOpenGLWidget(parent)
    , m_vbo(QOpenGLBuffer::VertexBuffer)
{
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setAutoFillBackground(false);

    QSurfaceFormat fmt = QSurfaceFormat::defaultFormat();
    fmt.setAlphaBufferSize(8);
    fmt.setDepthBufferSize(0);
    fmt.setStencilBufferSize(0);
    fmt.setSwapBehavior(QSurfaceFormat::DoubleBuffer);
    fmt.setSwapInterval(1);
    setFormat(fmt);
    setTextureFormat(kGlRgba8);
    setUpdateBehavior(QOpenGLWidget::NoPartialUpdate);
}

GpuImageViewport::~GpuImageViewport()
{
    if (isValid()) {
        makeCurrent();
        destroyTextureInCurrentContext();
        m_vbo.destroy();
        m_vao.destroy();
        m_program.reset();
        doneCurrent();
    }
}

void GpuImageViewport::setImage(const QImage &image)
{
    m_hasAlpha = !image.isNull() && image.hasAlphaChannel();
    m_pendingImage = image;
    m_pendingDirty = true;

    if (isValid() && m_glInitialized) {
        makeCurrent();
        uploadPendingImageInCurrentContext();
        doneCurrent();
    }
    update();
}

void GpuImageViewport::setViewTransform(const QRectF &imgRect, double zoomFactor)
{
    m_imgRect = imgRect;
    m_zoomFactor = qMax(0.005, zoomFactor);
    update();
}

void GpuImageViewport::setStageStyle(const QColor &gradTop,
                                     const QColor &gradMid,
                                     const QColor &gradBot,
                                     const QColor &stageFlat,
                                     bool isDark,
                                     int transparencyMode)
{
    m_gradTop = gradTop;
    m_gradMid = gradMid;
    m_gradBot = gradBot;
    m_stageFlat = stageFlat;
    m_isDark = isDark;
    m_transparencyMode = transparencyMode;
    update();
}

void GpuImageViewport::setAdjustments(const ImageAdjustments &adjustments)
{
    m_adjustments = adjustments;
    update();
}

void GpuImageViewport::setCropOverlay(bool cropActive, const QRectF &cropVpRect)
{
    m_cropActive = cropActive;
    m_cropVpRect = cropVpRect;
    update();
}

void GpuImageViewport::initializeGL()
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

    GLint maxTex = 8192;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTex);
    m_maxTextureSize = qMax(2048, static_cast<int>(maxTex));

    if (!buildShaderProgram()) {
        m_gpuFailed = true;
        return;
    }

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

    if (m_pendingDirty) {
        uploadPendingImageInCurrentContext();
    }
}

bool GpuImageViewport::buildShaderProgram()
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
    vUv = vec2(aPos.x * 0.5 + 0.5, 0.5 - aPos.y * 0.5);
    gl_Position = vec4(aPos, 0.0, 1.0);
}
)";

    static const char *kFragBody = R"(
FRAG_IN vec2 vUv;

uniform vec2 uViewportSize;      // Logical viewport width, height
uniform float uDpr;              // Device pixel ratio
uniform float uHasImage;
uniform sampler2D uTexImage;
uniform vec2 uTexSize;           // Uploaded GPU texture width, height
uniform vec4 uImgRect;           // (x, y, w, h) in viewport logical pixels
uniform float uZoomFactor;
uniform float uHasAlpha;
uniform int uTransparencyMode;   // 0=White, 1=Checkerboard, 2=Theme, 3=Black

// Stage styling
uniform vec3 uGradTop;
uniform vec3 uGradMid;
uniform vec3 uGradBot;
uniform vec3 uStageFlat;
uniform float uIsDark;

// Non-destructive grading uniforms
uniform float uHasAdjustments;
uniform vec4 uToneA;             // x=exposure, y=brightness, z=contrast, w=highlights
uniform vec4 uToneB;             // x=shadows, y=whites, z=blacks, w=clarity
uniform vec4 uColorA;            // x=temperature, y=tint, z=vibrance, w=saturation
uniform vec4 uOpticsA;           // x=sharpen, y=vignette, z=grain, w=presetAmount
uniform int uPresetId;
uniform float uSplitCompare;
uniform float uSplitPos;

// Interactive crop overlay
uniform float uCropActive;
uniform vec4 uCropRect;          // (x, y, w, h) in viewport logical pixels

// Outer frameless window 18px rounded corner preservation
uniform vec2 uWindowSize;
uniform vec2 uViewportWinOffset;
uniform float uWinCornerRadius;

float sdRoundedBox(vec2 p, vec2 b, float r) {
    float rad = clamp(r, 0.0, min(b.x, b.y));
    vec2 q = abs(p) - b + vec2(rad);
    return min(max(q.x, q.y), 0.0) + length(max(q, vec2(0.0))) - rad;
}

float hash12(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}

vec3 sampleStraightTexel(vec2 uv) {
    vec4 t = TEX2D(uTexImage, clamp(uv, vec2(0.0), vec2(1.0)));
    return (t.a > 0.001) ? clamp(t.rgb / t.a, vec3(0.0), vec3(1.0)) : vec3(0.0);
}

vec3 applyPresetLook(vec3 c, int pid) {
    float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
    if (pid == 1) {
        // Warm Analog / Kodak Portra inspired
        vec3 lifted = mix(vec3(0.035, 0.028, 0.024), vec3(1.0, 0.985, 0.955), c);
        return clamp(mix(vec3(luma), lifted, 1.08), 0.0, 1.0);
    } else if (pid == 2) {
        // Cinema Teal & Orange
        vec3 sh = vec3(0.0, 0.045, 0.065) * (1.0 - luma);
        vec3 hi = vec3(0.06, 0.025, -0.03) * luma;
        vec3 s = c * c * (3.0 - 2.0 * c);
        return clamp(mix(c, s, 0.35) + sh + hi, 0.0, 1.0);
    } else if (pid == 3) {
        // Crisp Nordic / Fuji Cool
        vec3 cool = c * vec3(0.96, 0.99, 1.04);
        vec3 s = cool * cool * (3.0 - 2.0 * cool);
        return clamp(mix(cool, s, 0.28), 0.0, 1.0);
    } else if (pid == 4) {
        // Silver B&W Classic (Ilford HP5 contrast)
        float bw = dot(c, vec3(0.299, 0.587, 0.114));
        float sc = bw * bw * (3.0 - 2.0 * bw);
        return vec3(clamp(mix(bw, sc, 0.42), 0.0, 1.0));
    } else if (pid == 5) {
        // Matte Faded Film
        vec3 matte = vec3(0.06) + c * 0.88;
        return clamp(mix(vec3(luma), matte, 0.86), 0.0, 1.0);
    }
    return c;
}

vec3 applyStudioGrading(vec3 srcRgb, vec2 imgUv, vec2 sampleUv) {
    vec3 c = srcRgb;

    // 1. White Balance (Temperature & Tint in perceptual RGB ratios)
    float temp = uColorA.x;
    float tint = uColorA.y;
    if (abs(temp) > 0.0001 || abs(tint) > 0.0001) {
        vec3 wb = vec3(1.0 + temp * 0.22 + tint * 0.08,
                       1.0 - tint * 0.14,
                       1.0 - temp * 0.22 + tint * 0.08);
        c = clamp(c * wb, 0.0, 1.0);
    }

    // 2. Exposure (linear-light EV stops) & Brightness lift
    float expEv = uToneA.x;
    if (abs(expEv) > 0.0001) {
        vec3 lin = pow(max(c, vec3(0.0)), vec3(2.2));
        lin *= exp2(expEv);
        // Soft shoulder highlight roll-off above 1.0 before gamma encode
        lin = lin / (vec3(1.0) + max(vec3(0.0), lin - vec3(0.85)) * 0.35);
        c = clamp(pow(max(lin, vec3(0.0)), vec3(1.0 / 2.2)), 0.0, 1.0);
    }
    float br = uToneA.y;
    if (abs(br) > 0.0001) {
        // Gamma-style midtone lift that preserves true black & white endpoints
        c = clamp(c + br * 0.35 * (1.0 - c * 0.45), 0.0, 1.0);
    }

    // 3. Shadows / Highlights / Whites / Blacks tonal zones
    float hi = uToneA.w;
    float sh = uToneB.x;
    float wh = uToneB.y;
    float bl = uToneB.z;
    if (abs(hi) > 0.0001 || abs(sh) > 0.0001 || abs(wh) > 0.0001 || abs(bl) > 0.0001) {
        float lum = dot(c, vec3(0.2126, 0.7152, 0.0722));
        float shMask = (1.0 - smoothstep(0.0, 0.55, lum));
        float hiMask = smoothstep(0.45, 1.0, lum);
        float blMask = (1.0 - smoothstep(0.0, 0.25, lum));
        float whMask = smoothstep(0.75, 1.0, lum);

        float delta = sh * 0.32 * shMask
                    + hi * 0.32 * hiMask
                    + wh * 0.24 * whMask
                    + bl * 0.22 * blMask;
        c = clamp(c + vec3(delta), 0.0, 1.0);
    }

    // 4. Contrast (smooth S-curve around 0.5 pivot)
    float ct = uToneA.z;
    if (abs(ct) > 0.0001) {
        float gain = (ct >= 0.0) ? (1.0 + ct * 1.35) : (1.0 + ct * 0.65);
        c = clamp((c - vec3(0.5)) * gain + vec3(0.5), 0.0, 1.0);
    }

    // 5. Clarity & Fine Sharpen (unsharp neighborhood tap in texture space)
    float clarity = uToneB.w;
    float sharp = uOpticsA.x;
    if (abs(clarity) > 0.0001 || sharp > 0.0001) {
        vec2 texStep = vec2(1.0) / max(uTexSize, vec2(1.0));
        vec2 rClarity = texStep * 2.5;
        vec3 blurC = 0.25 * (
            sampleStraightTexel(sampleUv + vec2( rClarity.x,  rClarity.y)) +
            sampleStraightTexel(sampleUv + vec2(-rClarity.x,  rClarity.y)) +
            sampleStraightTexel(sampleUv + vec2( rClarity.x, -rClarity.y)) +
            sampleStraightTexel(sampleUv + vec2(-rClarity.x, -rClarity.y))
        );
        float lum = dot(c, vec3(0.2126, 0.7152, 0.0722));
        float midMask = 4.0 * lum * (1.0 - lum);
        c = clamp(c + (c - blurC) * (clarity * 0.85 * midMask + sharp * 1.10), 0.0, 1.0);
    }

    // 6. Vibrance (skin/high-sat protected) & Global Saturation
    float vib = uColorA.z;
    float sat = uColorA.w;
    if (abs(vib) > 0.0001 || abs(sat) > 0.0001) {
        float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
        float maxC = max(c.r, max(c.g, c.b));
        float minC = min(c.r, min(c.g, c.b));
        float curSat = maxC - minC;
        float vibWeight = 1.0 + vib * (1.0 - curSat);
        float satWeight = 1.0 + sat;
        c = clamp(mix(vec3(luma), c, max(0.0, vibWeight * satWeight)), 0.0, 1.0);
    }

    // 7. Film / Color Preset blend
    if (uPresetId > 0 && uOpticsA.w > 0.0001) {
        c = mix(c, applyPresetLook(c, uPresetId), clamp(uOpticsA.w, 0.0, 1.0));
    }

    // 8. Optical Vignette
    float vig = uOpticsA.y;
    if (abs(vig) > 0.0001) {
        vec2 d = (imgUv - vec2(0.5)) * 2.0;
        float r2 = dot(d, d);
        float mask = smoothstep(0.35, 1.85, r2);
        vec3 target = (vig < 0.0) ? vec3(0.0) : vec3(1.0);
        c = mix(c, target, min(1.0, abs(vig) * 0.78 * mask));
    }

    // 9. Analog Film Grain
    float gr = uOpticsA.z;
    if (gr > 0.0001) {
        float n = hash12(floor(imgUv * max(uTexSize, vec2(512.0)))) - 0.5;
        float lum = dot(c, vec3(0.2126, 0.7152, 0.0722));
        float grainMask = 1.0 - 0.55 * abs(2.0 * lum - 1.0);
        c = clamp(c + vec3(n * gr * 0.16 * grainMask), 0.0, 1.0);
    }

    return c;
}

void main() {
    float aa = 1.0 / max(1.0, uDpr);
    vec2 px = vUv * uViewportSize;

    // Preserve outer frameless window 18px rounded corners at the bottom edges
    float winMask = 1.0;
    if (uWinCornerRadius > 0.5) {
        vec2 winPx = uViewportWinOffset + px;
        float dWin = sdRoundedBox(winPx - 0.5 * uWindowSize, 0.5 * uWindowSize, uWinCornerRadius);
        winMask = 1.0 - smoothstep(-0.5 * aa, 0.5 * aa, dWin);
        if (winMask <= 0.0005) {
            FRAG_OUT = vec4(0.0);
            return;
        }
    }

    // 1. Diagonal stage gradient background (matches BubezView theme canvas)
    float diagT = clamp((vUv.x + vUv.y) * 0.5, 0.0, 1.0);
    vec3 stageRgb = (diagT < 0.5) ? mix(uGradTop, uGradMid, diagT * 2.0)
                                  : mix(uGradMid, uGradBot, (diagT - 0.5) * 2.0);

    if (uHasImage < 0.5 || uImgRect.z < 0.5 || uImgRect.w < 0.5) {
        FRAG_OUT = vec4(stageRgb * winMask, winMask);
        return;
    }

    vec2 imgPos = uImgRect.xy;
    vec2 imgSize = uImgRect.zw;
    vec2 imgCenter = imgPos + 0.5 * imgSize;
    vec2 imgHalf = 0.5 * imgSize;
    float cardRadius = 12.0;

    float dCard = sdRoundedBox(px - imgCenter, imgHalf, cardRadius);

    // Subtle soft stage drop shadow around floating photo card
    if (dCard > -1.0 && dCard < 16.0) {
        float dSh = sdRoundedBox(px - (imgCenter + vec2(0.0, 3.0)), imgHalf, cardRadius);
        float shAlpha = (1.0 - smoothstep(-1.0, 14.0, dSh)) * ((uIsDark > 0.5) ? 0.36 : 0.14);
        stageRgb = mix(stageRgb, vec3(0.0), shAlpha);
    }

    float cardMask = 1.0 - smoothstep(-0.5 * aa, 0.5 * aa, dCard);
    vec3 rgb = stageRgb;

    if (cardMask > 0.0005) {
        vec2 imgUv = clamp((px - imgPos) / imgSize, vec2(0.0), vec2(1.0));
        vec2 sampleUv = imgUv;

        // Crisp anti-aliased pixel-grid sampling when zoomed past 350%
        float physZoom = uZoomFactor * uDpr;
        if (physZoom >= 3.5 && uTexSize.x > 1.0 && uTexSize.y > 1.0) {
            vec2 tx = imgUv * uTexSize - vec2(0.5);
            vec2 base = floor(tx);
            vec2 f = fract(tx);
            vec2 seam = clamp((f - vec2(0.5)) * physZoom + vec2(0.5), vec2(0.0), vec2(1.0));
            sampleUv = clamp((base + seam + vec2(0.5)) / uTexSize, vec2(0.0), vec2(1.0));
        }

        vec4 texel = TEX2D(uTexImage, sampleUv);

        // Apply live non-destructive grading (respecting Before/After split curtain)
        bool applyGrade = (uHasAdjustments > 0.5);
        if (applyGrade && uSplitCompare > 0.5) {
            if (imgUv.x < uSplitPos) {
                applyGrade = false;
            }
        }

        if (applyGrade && texel.a > 0.001) {
            vec3 straight = clamp(texel.rgb / texel.a, vec3(0.0), vec3(1.0));
            straight = applyStudioGrading(straight, imgUv, sampleUv);
            texel.rgb = straight * texel.a;
        }

        // Alpha backdrop (Checkerboard / White / Theme / Black)
        vec3 alphaBg = stageRgb;
        if (uHasAlpha > 0.5) {
            if (uTransparencyMode == 0) {
                alphaBg = vec3(1.0);
            } else if (uTransparencyMode == 1) {
                vec2 cell = floor((px - imgPos) / 8.0);
                float chk = mod(cell.x + cell.y, 2.0);
                alphaBg = mix(vec3(205.0 / 255.0), vec3(240.0 / 255.0), chk);
            } else if (uTransparencyMode == 2) {
                alphaBg = uStageFlat;
            } else {
                alphaBg = vec3(0.0);
            }
        }

        vec3 photoRgb = alphaBg * (1.0 - texel.a) + texel.rgb;

        // Crisp 1.5px Before/After split-curtain divider line
        if (uSplitCompare > 0.5) {
            float splitX = imgPos.x + uSplitPos * imgSize.x;
            float dLine = abs(px.x - splitX);
            float lineCov = 1.0 - smoothstep(0.75 - 0.5 * aa, 0.75 + 0.5 * aa, dLine);
            photoRgb = mix(photoRgb, vec3(1.0), lineCov * 0.92);
        }

        rgb = mix(stageRgb, photoRgb, cardMask);

        // Subtle 1px rounded framing border
        float halfAa = min(0.4, 0.5 * aa);
        float borderCov = 1.0 - smoothstep(0.5 - halfAa, 0.5 + halfAa, abs(dCard + 0.5));
        vec3 borderColor = (uIsDark > 0.5) ? vec3(1.0) : vec3(15.0 / 255.0, 23.0 / 255.0, 42.0 / 255.0);
        rgb = mix(rgb, borderColor, borderCov * (32.0 / 255.0));
    }

    // Interactive Crop Overlay (dim exterior + border + rule-of-thirds + 4 corner handles)
    if (uCropActive > 0.5 && cardMask > 0.0005) {
        if (uCropRect.z > 1.5 && uCropRect.w > 1.5) {
            vec2 cMin = uCropRect.xy;
            vec2 cMax = uCropRect.xy + uCropRect.zw;
            bool insideCrop = (px.x >= cMin.x && px.x <= cMax.x && px.y >= cMin.y && px.y <= cMax.y);
            if (!insideCrop) {
                rgb = mix(rgb, vec3(0.0), (140.0 / 255.0) * cardMask);
            } else {
                // Subtle Rule-of-Thirds composition guides
                float gX = min(abs(px.x - (cMin.x + uCropRect.z / 3.0)), abs(px.x - (cMin.x + 2.0 * uCropRect.z / 3.0)));
                float gY = min(abs(px.y - (cMin.y + uCropRect.w / 3.0)), abs(px.y - (cMin.y + 2.0 * uCropRect.w / 3.0)));
                if (min(gX, gY) < 0.65) {
                    rgb = mix(rgb, vec3(1.0), 0.28);
                }

                // Dashed white 1px crop selection border
                float edgeDist = min(min(px.x - cMin.x, cMax.x - px.x), min(px.y - cMin.y, cMax.y - px.y));
                if (edgeDist < 1.1) {
                    float dash = mod(floor(((px.x - cMin.x) + (px.y - cMin.y)) / 5.0), 2.0);
                    rgb = mix(vec3(0.0), vec3(1.0), dash);
                }
            }

            // 4 crisp corner handles (6x6 logical px, white center with 1px dark rim)
            vec2 c0 = cMin;
            vec2 c1 = vec2(cMax.x, cMin.y);
            vec2 c2 = vec2(cMin.x, cMax.y);
            vec2 c3 = cMax;
            float hDist = min(min(max(abs(px.x - c0.x), abs(px.y - c0.y)),
                                  max(abs(px.x - c1.x), abs(px.y - c1.y))),
                              min(max(abs(px.x - c2.x), abs(px.y - c2.y)),
                                  max(abs(px.x - c3.x), abs(px.y - c3.y))));
            if (hDist <= 4.0) {
                rgb = (hDist <= 3.0) ? vec3(1.0) : vec3(0.05);
            }
        } else {
            rgb = mix(rgb, vec3(0.0), (75.0 / 255.0) * cardMask);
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

void GpuImageViewport::uploadPendingImageInCurrentContext()
{
    destroyTextureInCurrentContext();
    m_pendingDirty = false;

    if (m_pendingImage.isNull() || m_pendingImage.width() <= 0 || m_pendingImage.height() <= 0) {
        m_pendingImage = QImage();
        return;
    }

    QImage img = m_pendingImage;
    m_pendingImage = QImage();

    // Respect GPU hardware GL_MAX_TEXTURE_SIZE safely for giant panoramas
    if (img.width() > m_maxTextureSize || img.height() > m_maxTextureSize) {
        img = img.scaled(m_maxTextureSize, m_maxTextureSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }

    // Use premultiplied alpha formats so trilinear mipmaps never produce dark fringes on PNG/WebP borders
    GLenum pixelFormat = GL_RGBA;
    if (m_supportsBgra) {
        if (img.hasAlphaChannel()) {
            if (img.format() != QImage::Format_ARGB32_Premultiplied) {
                img = img.convertToFormat(QImage::Format_ARGB32_Premultiplied);
            }
        } else if (img.format() != QImage::Format_RGB32 && img.format() != QImage::Format_ARGB32_Premultiplied) {
            img = img.convertToFormat(QImage::Format_RGB32);
        }
        pixelFormat = kGlBgra;
    } else {
        if (img.hasAlphaChannel()) {
            if (img.format() != QImage::Format_RGBA8888_Premultiplied) {
                img = img.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
            }
        } else if (img.format() != QImage::Format_RGBA8888 && img.format() != QImage::Format_RGBX8888) {
            img = img.convertToFormat(QImage::Format_RGBA8888);
        }
        pixelFormat = GL_RGBA;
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

    glGenTextures(1, &m_texImage);
    glBindTexture(GL_TEXTURE_2D, m_texImage);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, img.width(), img.height(), 0,
                 pixelFormat, GL_UNSIGNED_BYTE, img.constBits());

    if (usedRowLength) {
        glPixelStorei(kGlUnpackRowLength, 0);
    }

    if (m_supportsMipmaps) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glGenerateMipmap(GL_TEXTURE_2D);
    } else {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    }

    glBindTexture(GL_TEXTURE_2D, 0);
    m_texPixelSize = img.size();
}

void GpuImageViewport::destroyTextureInCurrentContext()
{
    if (m_texImage != 0) {
        glDeleteTextures(1, &m_texImage);
        m_texImage = 0;
    }
    m_texPixelSize = QSize();
}

void GpuImageViewport::resizeGL(int, int)
{
}

void GpuImageViewport::paintGL()
{
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);

    if (m_gpuFailed || !m_program) {
        glClearColor(m_stageFlat.redF(), m_stageFlat.greenF(), m_stageFlat.blueF(), 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        return;
    }

    if (m_pendingDirty) {
        uploadPendingImageInCurrentContext();
    }

    const qreal dpr = qMax(1.0, devicePixelRatioF());
    const bool hasImg = (m_texImage != 0 && m_texPixelSize.width() > 0 && m_texPixelSize.height() > 0);
    const bool hasAdj = hasImg && !m_adjustments.bypassAll && !m_adjustments.isIdentity();

    m_program->bind();
    QOpenGLVertexArrayObject::Binder vaoBinder(&m_vao);
    m_vbo.bind();

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_texImage);

    m_program->setUniformValue("uTexImage", 0);
    m_program->setUniformValue("uViewportSize", QVector2D(static_cast<float>(width()), static_cast<float>(height())));
    m_program->setUniformValue("uDpr", static_cast<float>(dpr));
    m_program->setUniformValue("uHasImage", hasImg ? 1.0f : 0.0f);
    m_program->setUniformValue("uTexSize", QVector2D(static_cast<float>(m_texPixelSize.width()), static_cast<float>(m_texPixelSize.height())));
    m_program->setUniformValue("uImgRect", QVector4D(static_cast<float>(m_imgRect.x()),
                                                     static_cast<float>(m_imgRect.y()),
                                                     static_cast<float>(m_imgRect.width()),
                                                     static_cast<float>(m_imgRect.height())));
    m_program->setUniformValue("uZoomFactor", static_cast<float>(m_zoomFactor));
    m_program->setUniformValue("uHasAlpha", m_hasAlpha ? 1.0f : 0.0f);
    m_program->setUniformValue("uTransparencyMode", m_transparencyMode);

    m_program->setUniformValue("uGradTop", QVector3D(m_gradTop.redF(), m_gradTop.greenF(), m_gradTop.blueF()));
    m_program->setUniformValue("uGradMid", QVector3D(m_gradMid.redF(), m_gradMid.greenF(), m_gradMid.blueF()));
    m_program->setUniformValue("uGradBot", QVector3D(m_gradBot.redF(), m_gradBot.greenF(), m_gradBot.blueF()));
    m_program->setUniformValue("uStageFlat", QVector3D(m_stageFlat.redF(), m_stageFlat.greenF(), m_stageFlat.blueF()));
    m_program->setUniformValue("uIsDark", m_isDark ? 1.0f : 0.0f);

    m_program->setUniformValue("uHasAdjustments", hasAdj ? 1.0f : 0.0f);
    if (hasAdj) {
        m_program->setUniformValue("uToneA", QVector4D(m_adjustments.exposure,
                                                       m_adjustments.brightness,
                                                       m_adjustments.contrast,
                                                       m_adjustments.highlights));
        m_program->setUniformValue("uToneB", QVector4D(m_adjustments.shadows,
                                                       m_adjustments.whites,
                                                       m_adjustments.blacks,
                                                       m_adjustments.clarity));
        m_program->setUniformValue("uColorA", QVector4D(m_adjustments.temperature,
                                                        m_adjustments.tint,
                                                        m_adjustments.vibrance,
                                                        m_adjustments.saturation));
        m_program->setUniformValue("uOpticsA", QVector4D(m_adjustments.sharpen,
                                                         m_adjustments.vignette,
                                                         m_adjustments.grain,
                                                         m_adjustments.presetAmount));
        m_program->setUniformValue("uPresetId", m_adjustments.presetId);
    }
    m_program->setUniformValue("uSplitCompare", (hasAdj && m_adjustments.splitCompare) ? 1.0f : 0.0f);
    m_program->setUniformValue("uSplitPos", qBound(0.0f, m_adjustments.splitPosition, 1.0f));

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

    m_program->setUniformValue("uWindowSize", winSizeVec);
    m_program->setUniformValue("uViewportWinOffset", winOffsetVec);
    m_program->setUniformValue("uWinCornerRadius", winCornerRadius);

    m_program->setUniformValue("uCropActive", m_cropActive ? 1.0f : 0.0f);
    m_program->setUniformValue("uCropRect", QVector4D(static_cast<float>(m_cropVpRect.x()),
                                                      static_cast<float>(m_cropVpRect.y()),
                                                      static_cast<float>(m_cropVpRect.width()),
                                                      static_cast<float>(m_cropVpRect.height())));

    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    m_vbo.release();
    m_program->release();
}
