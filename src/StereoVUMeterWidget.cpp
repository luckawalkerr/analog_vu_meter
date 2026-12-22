#include "StereoVUMeterWidget.h"

#include <algorithm>
#include <cmath>

#include <QElapsedTimer>
#include <QDebug>
#include <QFontDatabase>
#include <QPainter>
#include <QPainterPath>
#include <qnamespace.h>
#include <qpixmap.h>
#include <qtypes.h>

#include "VUMeterScale.h"

static constexpr float kPi = 3.14159265358979323846f;

static QPointF polarFromBottomPivot(const QPointF& pivot, float radius, float thetaDeg) {
    const float theta = thetaDeg * (kPi / 180.0f);
    const float sx = std::sin(theta);
    const float cy = std::cos(theta);
    return QPointF(pivot.x() + radius * sx, pivot.y() - radius * cy);
}

void StereoVUMeterWidget::setSkinPackage(const VUSkinPackage& skin,
                                        const VUMeterScaleTable& singleScale,
                                        const VUMeterScaleTable& leftScale,
                                        const VUMeterScaleTable& rightScale) {
    skin_ = skin;
    singleScaleTable_ = singleScale;
    leftScaleTable_ = leftScale;
    rightScaleTable_ = rightScale;
    ++skinGen_;
    update();
}

void StereoVUMeterWidget::clearSkin() {
    loadDefaultSkin();
    update();
}

StereoVUMeterWidget::StereoVUMeterWidget(QWidget* parent) : QWidget(parent) {
    setAttribute(Qt::WA_OpaquePaintEvent);
    setAttribute(Qt::WA_NoSystemBackground);

    loadDefaultSkin();
    // Load the SONY logo font from resources
    int fontId = QFontDatabase::addApplicationFont(":/fonts/clarendon_regular.otf");
    if (fontId != -1) {
        QStringList families = QFontDatabase::applicationFontFamilies(fontId);
        if (!families.isEmpty()) {
            sonyFontFamily_ = families.first();
        }
    }
}

void StereoVUMeterWidget::setStyle(VUMeterStyle style) {
    if (style_ != style) {
        style_ = style;
        update();
    }
}

StereoVUMeterWidget::StyleParams StereoVUMeterWidget::getStyleParams() const {
    StyleParams params;

    switch (style_) {
    case VUMeterStyle::Original:
    default:
        params.labelSizeFactor = 0.050;
        params.vuTextSizeFactor = 0.070;
        params.vuTextRadius = 1.29;
        params.singleVuText = false;
        params.faceColorTop = QColor(250, 246, 226);
        params.faceColorBottom = QColor(236, 230, 200);
        params.labelColor = QColor(0, 0, 0, 220);
        params.redZoneColor = QColor(170, 20, 20);
        break;

    case VUMeterStyle::Sony:
        params.labelSizeFactor = 0.065;
        params.vuTextSizeFactor = 0.095;
        params.vuTextRadius = 0.85;
        params.singleVuText = true;
        params.faceColorTop = QColor(235, 230, 200);
        params.faceColorBottom = QColor(220, 215, 185);
        params.labelColor = QColor(0, 0, 0, 230);
        params.redZoneColor = QColor(140, 20, 20);
        break;

    case VUMeterStyle::Vintage:
        params.labelSizeFactor = 0.070;
        params.vuTextSizeFactor = 0.080;
        params.vuTextRadius = 1.29;
        params.singleVuText = false;
        params.faceColorTop = QColor(255, 248, 220);
        params.faceColorBottom = QColor(240, 230, 195);
        params.labelColor = QColor(60, 40, 20, 230);
        params.redZoneColor = QColor(180, 50, 30);
        break;

    case VUMeterStyle::Modern:
        params.labelSizeFactor = 0.060;
        params.vuTextSizeFactor = 0.090;
        params.vuTextRadius = 0.85;
        params.singleVuText = true;
        params.faceColorTop = QColor(245, 245, 248);
        params.faceColorBottom = QColor(235, 235, 240);
        params.labelColor = QColor(40, 40, 45, 230);
        params.redZoneColor = QColor(220, 50, 50);
        break;

    case VUMeterStyle::Black:
        params.labelSizeFactor = 0.060;
        params.vuTextSizeFactor = 0.090;
        params.vuTextRadius = 0.85;
        params.singleVuText = true;
        params.faceColorTop = QColor(20, 20, 22);
        params.faceColorBottom = QColor(30, 30, 35);
        params.labelColor = QColor(235, 235, 240, 230);
        params.redZoneColor = QColor(220, 50, 50);
        break;

    case VUMeterStyle::Skin:
        // Skin mode ignores all vector-drawing parameters.
        params.labelSizeFactor = 0.0;
        params.vuTextSizeFactor = 0.0;
        params.vuTextRadius = 0.0;
        params.singleVuText = true;
        params.faceColorTop = Qt::black;
        params.faceColorBottom = Qt::black;
        params.labelColor = Qt::black;
        params.redZoneColor = Qt::red;
        break;
    }

    return params;
}

void StereoVUMeterWidget::setLevels(float leftVuDb, float rightVuDb) {
    left_ = leftVuDb;
    right_ = rightVuDb;
    update();
}

void StereoVUMeterWidget::paintEvent(QPaintEvent*) {
    // --- INÍCIO DO CONTADOR DE FPS ---
    static QElapsedTimer fpsTimer;
    static int frameCount = 0;
    if (!fpsTimer.isValid()) {
        fpsTimer.start();
    }
    frameCount++;
    if (fpsTimer.elapsed() >= 1000) {
        qDebug() << "FPS Atual:" << frameCount;
        frameCount = 0;
        fpsTimer.restart();
    }
    // --- FIM DO CONTADOR DE FPS ---

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);

    const QRectF r = rect();

    // --- Common layout calculations (shared by all styles) ---
    const qreal outerPad = std::max<qreal>(14.0, r.width() * 0.02);
    const QRectF inner = r.adjusted(outerPad, outerPad, -outerPad, -outerPad);

    // Default aspect ratio for vector-drawn styles
    qreal aspect = 1.75;

    // Skin mode uses the image's aspect ratio
    if (style_ == VUMeterStyle::Skin) {
        if (!skin_.single.face.isNull() && skin_.single.face.height() > 0) {
            aspect = qreal(skin_.single.face.width()) / qreal(skin_.single.face.height());
        }
    }

    const qreal gap =
        (style_ == VUMeterStyle::Skin && skin_.isStereo) ? 0.0 : std::max<qreal>(16.0, inner.width() * 0.03);

    qreal meterW = (inner.width() - gap) / 2.0;
    qreal meterH = meterW / aspect;

    if (meterH > inner.height()) {
        meterH = inner.height();
        meterW = meterH * aspect;
    }

    const qreal y = inner.center().y() - meterH / 2.0;

    const QRectF leftRect(inner.left(), y, meterW, meterH);
    const QRectF rightRect(leftRect.right() + gap, y, meterW, meterH);

    // --- Mode switch ---
    if (style_ != VUMeterStyle::Skin) {
        // All vector-drawn styles (Original, Sony, Vintage, Modern, Black)

        // Background gradient
        QLinearGradient bg(r.topLeft(), r.bottomRight());
        bg.setColorAt(0.0, QColor(20, 20, 22));
        bg.setColorAt(1.0, QColor(6, 6, 7));
        p.fillRect(r, bg);

        // Vector-drawn meters
        drawMeter(p, leftRect, left_);
        drawMeter(p, rightRect, right_);
    } else {
        // --- Skin mode (cached pre-scaled pixmaps, drawn 1:1) ---
        p.fillRect(r, Qt::black);

        QRectF skinLeft;
        QRectF skinRight;
        computeSkinRects(&skinLeft, &skinRight);

        ensureSkinCache(&leftCache_, skin_.left, skinLeft);
        ensureSkinCache(&rightCache_, skin_.right, skinRight);

        // Draw needles + caps (face drawn inside drawMeterImageOnly)
        drawMeterImageOnly(p, skinLeft, left_, skin_.left, leftCache_, leftScaleTable_);
        drawMeterImageOnly(p, skinRight, right_, skin_.right, rightCache_, rightScaleTable_);
    }
}

qreal StereoVUMeterWidget::contentAspect() const {
    if (style_ == VUMeterStyle::Skin && !skin_.single.face.isNull() && skin_.single.face.height() > 0) {
        return qreal(skin_.single.face.width()) / qreal(skin_.single.face.height());
    }
    return 1.75;
}

qreal StereoVUMeterWidget::outerPadForWidth(qreal width) const {
    return std::max<qreal>(14.0, width * 0.02);
}

qreal StereoVUMeterWidget::meterGapForInnerWidth(qreal innerWidth) const {
    if (style_ == VUMeterStyle::Skin && skin_.isStereo) {
        return 0.0;
    }
    return std::max<qreal>(16.0, innerWidth * 0.03);
}

qreal StereoVUMeterWidget::preferredHeightForWidth(qreal width) const {
    if (width <= 0.0) {
        return 0.0;
    }
    const qreal pad = outerPadForWidth(width);
    const qreal innerWidth = std::max<qreal>(0.0, width - 2.0 * pad);
    const qreal meterW = std::max<qreal>(0.0, (innerWidth - meterGapForInnerWidth(innerWidth)) / 2.0);
    return meterW / contentAspect() + 2.0 * pad;
}

qreal StereoVUMeterWidget::preferredWidthForHeight(qreal height) const {
    if (height <= 0.0) {
        return 0.0;
    }
    const qreal aspect = contentAspect();
    qreal width = std::max<qreal>(1.0, 2.0 * aspect * height);
    for (int i = 0; i < 16; ++i) {
        const qreal pad = outerPadForWidth(width);
        const qreal innerWidth = std::max<qreal>(0.0, width - 2.0 * pad);
        const qreal next =
            2.0 * aspect * std::max<qreal>(0.0, height - 2.0 * pad) + 2.0 * pad + meterGapForInnerWidth(innerWidth);
        if (std::fabs(next - width) < 0.01) {
            return next;
        }
        width = next;
    }
    return width;
}

void StereoVUMeterWidget::computeSkinRects(QRectF* leftRect, QRectF* rightRect) const {
    const QRectF r = rect();
    const qreal outerPad = outerPadForWidth(r.width());
    const QRectF inner = r.adjusted(outerPad, outerPad, -outerPad, -outerPad);
    const qreal aspect = contentAspect();
    const qreal gap = meterGapForInnerWidth(inner.width());

    qreal meterW = (inner.width() - gap) / 2.0;
    qreal meterH = meterW / aspect;

    if (meterH > inner.height()) {
        meterH = inner.height();
        meterW = meterH * aspect;
    }

    const qreal y = inner.center().y() - meterH / 2.0;

    *leftRect = QRectF(inner.left(), y, meterW, meterH);
    *rightRect = QRectF(leftRect->right() + gap, y, meterW, meterH);
}

void StereoVUMeterWidget::ensureSkinCache(SkinRenderCache* cache, const VUMeterSkin& skin, const QRectF& targetRect) {
    if (!cache)
        return;
    if (skin.face.isNull() || skin.needle.isNull() || skin.cap.isNull()) {
        cache->valid = false;
        return;
    }

    const QSize targetSize(qMax(1, qRound(targetRect.width())), qMax(1, qRound(targetRect.height())));
    const qreal dpr = devicePixelRatioF();

    if (cache->valid && cache->targetSize == targetSize && qFuzzyCompare(cache->cachedDpr, dpr) &&
        cache->skinGen == skinGen_) {
        return;
    }

    const QSize deviceSize(qMax(1, qRound(targetRect.width() * dpr)), qMax(1, qRound(targetRect.height() * dpr)));
    auto smoothScale = [&](const QPixmap& src) {
        QPixmap out = src.scaled(deviceSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        out.setDevicePixelRatio(dpr);
        return out;
    };

    cache->face = smoothScale(skin.face);
    cache->needle = smoothScale(skin.needle);
    cache->cap = smoothScale(skin.cap);

    const qreal scaleX = targetRect.width() / qreal(skin.face.width());
    const qreal scaleY = targetRect.height() / qreal(skin.face.height());
    cache->pivot =
        QPointF(targetRect.left() + skin.calib.pivotX * scaleX, targetRect.top() + skin.calib.pivotY * scaleY);

    cache->targetSize = targetSize;
    cache->cachedDpr = dpr;
    cache->skinGen = skinGen_;
    cache->valid = !cache->face.isNull();
}

void StereoVUMeterWidget::drawMeterImageOnly(QPainter& p,
                                             const QRectF& rect,
                                             float vuDb,
                                             VUMeterSkin& skin,
                                             SkinRenderCache& cache,
                                             const VUMeterScaleTable& scaleTable) {
    if (skin.face.isNull() || skin.needle.isNull() || skin.cap.isNull() ||
        skin.face.width() <= 0 || skin.face.height() <= 0) {
        return;
    }

    if (!cache.valid) {
        // Fallback: direct draw if cache could not be built.
        p.drawPixmap(rect, skin.face, skin.face.rect());
        p.save();
        const qreal scaleX = rect.width() / skin.face.width();
        const qreal scaleY = rect.height() / skin.face.height();
        const QPointF pivot(rect.left() + skin.calib.pivotX * scaleX, rect.top() + skin.calib.pivotY * scaleY);
        p.translate(pivot);
        p.rotate(vuToAngleDeg(vuDb, scaleTable));
        p.translate(-pivot);
        p.drawPixmap(rect, skin.needle, skin.needle.rect());
        p.restore();
        p.drawPixmap(rect, skin.cap, skin.cap.rect());
        return;
    }

    p.save();

    // --- Static face: already at target size, no resampling ---
    p.drawPixmap(rect.topLeft(), cache.face);

    // --- Rotate ONLY the needle (smooth rotation on small cached image) ---
    {
        p.save();

        p.translate(cache.pivot);
        p.rotate(vuToAngleDeg(vuDb, scaleTable));
        p.translate(-cache.pivot);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        p.drawPixmap(rect.topLeft(), cache.needle);

        p.restore();
    }

    // --- Draw cap overlay (no rotation, no resampling) ---
    p.drawPixmap(rect.topLeft(), cache.cap);

    p.restore();
}

static bool isMajorTick(float v) {
    static constexpr float kMajorTicks[] = {-20.0f, -10.0f, -7.0f, -5.0f, -3.0f, -2.0f,
                                            -1.0f,  0.0f,  1.0f, 2.0f,  3.0f};
    return std::find(std::begin(kMajorTicks), std::end(kMajorTicks), v) != std::end(kMajorTicks);
}

void StereoVUMeterWidget::drawBackground(QPainter& p, const QRectF& rect, const QRectF& face,
                                         qreal frameRadius, qreal faceRadius, const StyleParams& sp) {
    // --- Frame ---
    QLinearGradient frameGrad(rect.topLeft(), rect.bottomRight());
    frameGrad.setColorAt(0.0, QColor(60, 62, 66));
    frameGrad.setColorAt(0.5, QColor(26, 27, 29));
    frameGrad.setColorAt(1.0, QColor(10, 10, 11));

    p.setPen(QPen(QColor(0, 0, 0, 160), 2.0));
    p.setBrush(frameGrad);
    p.drawRoundedRect(rect, frameRadius, frameRadius);

    // --- Face ---
    QLinearGradient faceGrad(face.topLeft(), face.bottomLeft());
    faceGrad.setColorAt(0.0, sp.faceColorTop);
    faceGrad.setColorAt(1.0, sp.faceColorBottom);

    p.setPen(QPen(QColor(0, 0, 0, 90), 1.5));
    p.setBrush(faceGrad);
    p.drawRoundedRect(face, faceRadius, faceRadius);
}

void StereoVUMeterWidget::drawNeedle(QPainter& p, const QRectF& rect, const QRectF& face, qreal faceRadius,
                                     const QPointF& pivot, qreal radius, float theta) {
    // --- Draw needle with clipping to face area ---
    // This makes the needle visible only within the face, hiding the pivot area
    p.save();

    // Create clipping path for the face (rounded rectangle)
    QPainterPath clipPath;
    clipPath.addRoundedRect(face, faceRadius, faceRadius);
    p.setClipPath(clipPath);

    // --- Needle shadow ---
    const QPointF needleTip = polarFromBottomPivot(pivot, radius * 0.98, theta);
    const QPointF shadowTip = needleTip + QPointF(2.0, 2.0);

    // For Black style, use lighter shadow; for others, dark shadow
    QColor shadowColor = (style_ == VUMeterStyle::Black) ? QColor(0, 0, 0, 120) : QColor(0, 0, 0, 80);
    p.setPen(QPen(shadowColor, std::max<qreal>(3.0, rect.width() * 0.008), Qt::SolidLine, Qt::RoundCap));
    p.drawLine(pivot + QPointF(2.0, 2.0), shadowTip);

    // --- Needle ---
    // For Black style, use white needle; for others, black needle
    QColor needleColor = (style_ == VUMeterStyle::Black) ? QColor(235, 235, 240) : QColor(10, 10, 10);
    p.setPen(QPen(needleColor, std::max<qreal>(3.0, rect.width() * 0.008), Qt::SolidLine, Qt::RoundCap));
    p.drawLine(pivot, needleTip);

    p.restore();  // Restore clipping
}

void StereoVUMeterWidget::drawBezel(QPainter& p, const QRectF& rect, qreal frameRadius) {
    // --- Bezel (drawn after needle so it appears on top) ---
    const qreal bezelInset = std::max<qreal>(6.0, rect.width() * 0.02);
    const QRectF bezel = rect.adjusted(bezelInset, bezelInset, -bezelInset, -bezelInset);
    p.setPen(QPen(QColor(0, 0, 0, 45), 1.0));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(bezel, frameRadius * 0.85, frameRadius * 0.85);
}

void StereoVUMeterWidget::drawArcs(QPainter& p, const QRectF& rect, const QPointF& pivot, qreal radius,
                                   const StyleParams& sp) {
    // --- Arc geometry ---
    const qreal blackWidth = 2.0;
    const qreal redWidth = std::max<qreal>(3.0, rect.width() * 0.018);

    const qreal arcR = radius * 0.98;

    // Adjust red radius so INNER edge aligns with black arc
    const qreal redArcR = arcR - (blackWidth - redWidth) / 2.0;

    // Arc rectangles
    const QRectF blackRect(pivot.x() - arcR, pivot.y() - arcR, arcR * 2.0, arcR * 2.0);
    const QRectF redRect(pivot.x() - redArcR, pivot.y() - redArcR, redArcR * 2.0, redArcR * 2.0);

    // Scale angles
    const float aMin = -48.0f;
    const float a0 = vuToAngleDeg(0.0f, singleScaleTable_); // +18°
    const float a3 = vuToAngleDeg(3.0f, singleScaleTable_); // +47°

    auto arcStart = [](float logicalEndDeg) { return int((90.0f - logicalEndDeg) * 16.0f); };
    auto arcSpan = [](float logicalStartDeg, float logicalEndDeg) {
        return int((logicalEndDeg - logicalStartDeg) * 16.0f);
    };

    // --- Black arc: -48° → +18° (white for Black style) ---
    QColor arcColor = (style_ == VUMeterStyle::Black) ? QColor(235, 235, 240, 200) : QColor(0, 0, 0, 200);
    p.setPen(QPen(arcColor, blackWidth, Qt::SolidLine, Qt::FlatCap));
    p.drawArc(blackRect, arcStart(a0), arcSpan(aMin, a0));

    // --- Red arc: +18° → +47° ---
    p.setPen(QPen(sp.redZoneColor, redWidth, Qt::SolidLine, Qt::FlatCap));
    p.drawArc(redRect, arcStart(a3), arcSpan(a0, a3));
}

void StereoVUMeterWidget::drawTicks(QPainter& p, const QRectF& rect, const QPointF& pivot, qreal radius,
                                    const StyleParams& sp) {
    // --- Tick radii ---
    const qreal tickR1 = radius * 0.98;
    const qreal tickR2Major = radius * 1.10;
    const qreal tickR2Minor = radius * 1.06;

    // --- Tick values (major + minor) ---
    const QList<float> labels = {-22.0f, -20.0f, -10.0f, -7.0f, -6.0f, -5.0f, -4.0f, -3.0f,
                                 -2.0f,  -1.0f,  -0.5f,  0.0f,  0.5f,  1.0f,  2.0f,  3.0f};

    // --- Tick marks ---
    for (float v : labels) {
        const bool major = isMajorTick(v);

        const float a = vuToAngleDeg(v, singleScaleTable_);

        const QPointF p1 = polarFromBottomPivot(pivot, tickR1, a);
        const QPointF p2 = polarFromBottomPivot(pivot, major ? tickR2Major : tickR2Minor, a);

        QPen pen(sp.labelColor, major ? 2.2 : 1.4, Qt::SolidLine, Qt::RoundCap);
        if (v > 0.0f) {
            pen.setColor(sp.redZoneColor);
        }
        p.setPen(pen);
        p.drawLine(p1, p2);

        // --- Major tick labels only ---
        if (major) {
            QString t = (v > 0.0f) ? QString("+%1").arg(static_cast<int>(v)) : QString::number(static_cast<int>(v));

            QFont tf = p.font();
            tf.setBold(true);
            tf.setStretch(92);
            tf.setLetterSpacing(QFont::PercentageSpacing, 92);
            tf.setPointSizeF(rect.height() * sp.labelSizeFactor);
            p.setFont(tf);

            // Scale label bounding box with font size
            const qreal labelBoxScale = sp.labelSizeFactor / 0.033;  // Relative to original
            const QPointF pt = polarFromBottomPivot(pivot, radius * 1.17, a);
            const QRectF tr(pt.x() - 18.0 * labelBoxScale, pt.y() - 10.0 * labelBoxScale,
                           36.0 * labelBoxScale, 20.0 * labelBoxScale);

            p.setPen(v > 0.0f ? sp.redZoneColor : sp.labelColor);
            p.drawText(tr, Qt::AlignCenter, t);
        }
    }
}

void StereoVUMeterWidget::drawVuTexts(QPainter& p, const QRectF& rect, const QRectF& face,
                                      const QPointF& pivot, qreal radius, const StyleParams& sp) {
    // --- VU text ---
    auto drawVuTextAt = [&](float angleDeg, float radiusMul, qreal fontSize) {
        // Compute position on arc
        const qreal r = radius * radiusMul;
        const QPointF pos = polarFromBottomPivot(pivot, r, angleDeg);

        p.save();
        p.translate(pos);
        p.rotate(angleDeg);

        QFont vuFont = p.font();
        vuFont.setBold(true);
        vuFont.setStretch(90);
        vuFont.setLetterSpacing(QFont::PercentageSpacing, 95);
        vuFont.setPointSizeF(fontSize);
        p.setFont(vuFont);

        p.setPen(sp.labelColor);

        // Scale text rect with font size
        const qreal vuBoxScale = fontSize / (rect.height() * 0.045);
        const QRectF vuRect(-face.width() * 0.20 * vuBoxScale, -face.height() * 0.06 * vuBoxScale,
                           face.width() * 0.40 * vuBoxScale, face.height() * 0.12 * vuBoxScale);

        p.drawText(vuRect, Qt::AlignCenter, "VU");
        p.restore();
    };

    const qreal vuFontSize = rect.height() * sp.vuTextSizeFactor;

    if (sp.singleVuText) {
        // Single centered VU text (Sony/Modern style)
        drawVuTextAt(0.0f, sp.vuTextRadius, vuFontSize);
    } else {
        // Two angled VU texts (Original/Vintage style)
        drawVuTextAt(-33.0f, sp.vuTextRadius, vuFontSize);
        drawVuTextAt(33.0f, sp.vuTextRadius, vuFontSize);
    }
}

void StereoVUMeterWidget::drawSonyLogo(QPainter& p, const QRectF& rect, const QRectF& face,
                                       const StyleParams& sp) {
    // --- SONY logo for Sony style ---
    if (style_ == VUMeterStyle::Sony && !sonyFontFamily_.isEmpty()) {
        p.save();

        QFont sonyFont(sonyFontFamily_);
        sonyFont.setPointSizeF(rect.height() * 0.075);  // Adjust size as needed
        sonyFont.setBold(false);
        p.setFont(sonyFont);
        p.setPen(sp.labelColor);

        // Position in top-left corner of face with some padding
        const qreal padding = face.width() * 0.04;
        const qreal sonyX = face.left() + padding;
        const qreal sonyY = face.top() + padding;

        // Apply vertical compression (0.80 = 20% shorter height)
        p.translate(sonyX, sonyY);
        p.scale(1.0, 0.80);

        // Draw at origin since we've already translated
        const QRectF sonyRect(0, 0, face.width() * 0.25, face.height() * 0.15 / 0.80);
        p.drawText(sonyRect, Qt::AlignLeft | Qt::AlignTop, "SONY");

        p.restore();
    }
}

void StereoVUMeterWidget::drawMeter(QPainter& p, const QRectF& rect, float vuDb) {
    p.save();

    // Get style-dependent parameters
    const StyleParams sp = getStyleParams();

    // --- Geometry (cálculo puro; ordem de desenho fixada pelas chamadas abaixo) ---
    const qreal frameRadius = std::min(rect.width(), rect.height()) * 0.06;

    const qreal inset = std::max<qreal>(10.0, rect.width() * 0.04);
    const QRectF face = rect.adjusted(inset, inset, -inset, -inset);
    const qreal faceRadius = frameRadius * 0.75;

    const QPointF pivot(face.center().x(), face.bottom() + face.height() * 0.35);
    const qreal radius = std::min(face.width(), face.height()) * 1.00;

    const float theta = vuToAngleDeg(vuDb, singleScaleTable_);

    // Ordem de desenho: fundo (frame+face), agulha, bezel, arcos, ticks, textos VU, logo.
    drawBackground(p, rect, face, frameRadius, faceRadius, sp);
    drawNeedle(p, rect, face, faceRadius, pivot, radius, theta);
    drawBezel(p, rect, frameRadius);
    drawArcs(p, rect, pivot, radius, sp);
    drawTicks(p, rect, pivot, radius, sp);
    drawVuTexts(p, rect, face, pivot, radius, sp);
    drawSonyLogo(p, rect, face, sp);

    // --- Pivot cap (no longer needed since needle is clipped, but keep the line) ---
    const qreal capR = std::max<qreal>(10.0, rect.width() * 0.04);

    p.restore();
}

void StereoVUMeterWidget::loadDefaultSkin() {
    // Hard-coded single meter skin for now
    skin_.isStereo = false;

    VUMeterSkin s;

    s.face.load(":/images/model_702w/0.png");
    s.needle.load(":/images/model_702w/1.png");
    s.cap.load(":/images/model_702w/2.png");

    s.calib.minAngle = -47;
    s.calib.minLevel = -20;
    s.calib.zeroAngle = 20;
    s.calib.zeroLevel = 0;
    s.calib.maxAngle = 47;
    s.calib.maxLevel = 3;

    s.calib.pivotX = 310;
    s.calib.pivotY = 362;

    s.calib.mobilityNeg = 0.05;
    s.calib.mobilityPos = 0.10;

    // Store single meter
    skin_.single = s;

    // Duplicate into stereo (your rule)
    skin_.left = s;
    skin_.right = s;

    singleScaleTable_ = builtInDefaultScaleTable();
    leftScaleTable_ = singleScaleTable_;
    rightScaleTable_ = singleScaleTable_;
    ++skinGen_;
}