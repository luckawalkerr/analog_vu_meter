#pragma once

#include <QFont>
#include <QWidget>

#include "VUMeterScale.h"
#include "VUMeterSkin.h"

class QPaintEvent;
class QPainter;
class QRectF;
class QString;

// VU Meter visual styles
enum class VUMeterStyle {
    Original, // Current/default style
    Sony,     // Larger text, Sony-inspired
    Vintage,  // Warm vintage colors
    Modern,   // Clean modern look
    Black,    // Modern style with inverted black/white colors
    Skin      // Image based graphics
};

class StereoVUMeterWidget final : public QWidget {
    Q_OBJECT

  public:
    explicit StereoVUMeterWidget(QWidget* parent = nullptr);
    void setLevels(float leftVuDb, float rightVuDb);
    void setStyle(VUMeterStyle style);
    VUMeterStyle style() const { return style_; }

    void clearSkin();

    void setSkinPackage(const VUSkinPackage& skin,
                        const VUMeterScaleTable& singleScale,
                        const VUMeterScaleTable& leftScale,
                        const VUMeterScaleTable& rightScale);

    // Altura/largura do widget para as quais o conteúdo preenche a área
    // interna sem faixas (mesma geometria usada em paintEvent).
    qreal preferredHeightForWidth(qreal width) const;
    qreal preferredWidthForHeight(qreal height) const;

  protected:
    void paintEvent(QPaintEvent* event) override;

  private:
    float left_ = -20.0f;
    float right_ = -20.0f;
    VUMeterStyle style_ = VUMeterStyle::Skin;
    QString sonyFontFamily_; // Font family name for SONY logo

    //QPixmap meterFace_;
    // Cached pre-scaled skin pixmaps: downscale once with SmoothTransformation
    // instead of rescaling the full-size PNGs on every 60fps paint.
    struct SkinRenderCache {
        QPixmap face;
        QPixmap needle;
        QPixmap cap;
        QSize targetSize;
        qreal cachedDpr = 1.0;
        QPointF pivot;
        int skinGen = -1;
        bool valid = false;
    };
    qreal contentAspect() const;
    qreal outerPadForWidth(qreal width) const;
    qreal meterGapForInnerWidth(qreal innerWidth) const;
    void computeSkinRects(QRectF* leftRect, QRectF* rightRect) const;
    void ensureSkinCache(SkinRenderCache* cache, const VUMeterSkin& skin, const QRectF& targetRect);
    void drawMeterImageOnly(QPainter& p,
                            const QRectF& rect,
                            float vuDb,
                            VUMeterSkin& skin,
                            SkinRenderCache& cache,
                            const VUMeterScaleTable& scaleTable);
    void drawMeter(QPainter& p, const QRectF& rect, float vuDb);
    VUMeterScaleTable singleScaleTable_;
    VUMeterScaleTable leftScaleTable_;
    VUMeterScaleTable rightScaleTable_;

    // Style-dependent parameters
    struct StyleParams {
        qreal labelSizeFactor;  // Font size factor for tick labels
        qreal vuTextSizeFactor; // Font size factor for "VU" text
        qreal vuTextRadius;     // Radius multiplier for VU text position
        bool singleVuText;      // Draw single centered VU vs two angled
        QColor faceColorTop;    // Face gradient top color
        QColor faceColorBottom; // Face gradient bottom color
        QColor labelColor;      // Color for labels (non-red zone)
        QColor redZoneColor;    // Color for red zone elements
    };

    StyleParams getStyleParams() const;

    // Decomposição de drawMeter. Cada helper equilibra save()/restore() próprio;
    // a ordem de desenho é definida pela sequência de chamadas em drawMeter.
    void drawBackground(QPainter& p, const QRectF& rect, const QRectF& face, qreal frameRadius,
                        qreal faceRadius, const StyleParams& sp);
    void drawNeedle(QPainter& p, const QRectF& rect, const QRectF& face, qreal faceRadius,
                    const QPointF& pivot, qreal radius, float theta);
    void drawBezel(QPainter& p, const QRectF& rect, qreal frameRadius);
    void drawArcs(QPainter& p, const QRectF& rect, const QPointF& pivot, qreal radius, const StyleParams& sp);
    void drawTicks(QPainter& p, const QRectF& rect, const QPointF& pivot, qreal radius, const StyleParams& sp);
    void drawVuTexts(QPainter& p, const QRectF& rect, const QRectF& face, const QPointF& pivot,
                     qreal radius, const StyleParams& sp);
    void drawSonyLogo(QPainter& p, const QRectF& rect, const QRectF& face, const StyleParams& sp);

    VUSkinPackage skin_;
    void loadDefaultSkin();

    SkinRenderCache leftCache_;
    SkinRenderCache rightCache_;
    int skinGen_ = 0;
};
