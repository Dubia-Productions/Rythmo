#pragma once
#include <QColor>
#include <QImage>
#include <QImageReader>
#include <QLinearGradient>
#include <QPainter>
#include <QPointF>
#include <QRadialGradient>
#include <QRect>
#include <QSize>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace rythmo {
inline QSize fullscreenBackdropSize(QSize canvas, qreal device_pixel_ratio = 1.0) {
    if (canvas.isEmpty()) return {};
    const int target_width = std::clamp(qRound(canvas.width() * device_pixel_ratio / 3.0), 160, 1280);
    return {target_width, std::max(1, qRound(target_width * canvas.height() / static_cast<double>(canvas.width())))};
}

inline int fullscreenBackdropBlurRadius(int target_width) {
    return std::clamp(target_width / 110, 2, 16);
}

inline QRect fittedSourceVideoRect(QSize canvas, QSize source) {
    if (canvas.isEmpty()) return {};
    if (source.isEmpty()) return QRect(QPoint(0, 0), canvas);
    const qreal scale = std::min(canvas.width() / static_cast<qreal>(source.width()),
                                 canvas.height() / static_cast<qreal>(source.height()));
    const QSize fitted(std::max(1, qRound(source.width() * scale)),
                       std::max(1, qRound(source.height() * scale)));
    return QRect((canvas.width() - fitted.width()) / 2,
                 (canvas.height() - fitted.height()) / 2,
                 fitted.width(), fitted.height());
}

// Renders a strictly square watermark image with configurable opacity (0-100%)
// anchored flush in the bottom-right corner of the fitted source video rectangle.
inline QImage renderSquareCornerWatermark(const QString& image_path, QSize canvas, QSize source,
                                          int opacity_percent, QRect* out_rect = nullptr) {
    if (out_rect) *out_rect = QRect{};
    if (image_path.isEmpty() || canvas.isEmpty()) return {};
    const QRect frame_rect = fittedSourceVideoRect(canvas, source);
    if (frame_rect.isEmpty()) return {};

    const int min_dim = std::min(frame_rect.width(), frame_rect.height());
    const int side = std::clamp(qRound(min_dim * 0.085), 24, std::max(24, min_dim / 3));

    QImageReader reader(image_path);
    reader.setAutoTransform(true);
    const QSize orig_size = reader.size();
    if (reader.supportsOption(QImageIOHandler::ScaledSize) && orig_size.isValid() && !orig_size.isEmpty()) {
        reader.setScaledSize(orig_size.scaled(side, side, Qt::KeepAspectRatio));
    }
    QImage loaded = reader.read();
    if (loaded.isNull()) return {};

    QImage square(side, side, QImage::Format_RGBA8888);
    if (square.isNull()) return {};
    square.fill(Qt::transparent);

    const QImage scaled = (loaded.size() == QSize(side, side))
        ? loaded
        : loaded.scaled(side, side, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    const int dx = (side - scaled.width()) / 2;
    const int dy = (side - scaled.height()) / 2;

    QPainter painter(&square);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.setOpacity(std::clamp(opacity_percent, 0, 100) / 100.0);
    painter.drawImage(dx, dy, scaled);
    painter.end();

    if (out_rect) {
        *out_rect = QRect(frame_rect.x() + frame_rect.width() - side,
                          frame_rect.y() + frame_rect.height() - side,
                          side, side);
    }
    return square;
}

// Shared by the fullscreen canvas and video export so dimming, vignette,
// fitted-frame geometry, and the narrow side shadows cannot drift apart.
inline QImage fullscreenVideoOverlay(QSize canvas, QSize source, bool include_shadow = true) {
    if (canvas.isEmpty()) return {};
    QImage overlay(canvas, QImage::Format_ARGB32_Premultiplied);
    if (overlay.isNull()) return {};
    overlay.fill(Qt::transparent);
    QPainter painter(&overlay);
    painter.fillRect(QRect(QPoint(0, 0), canvas), QColor(0, 0, 0, 78));
    QRadialGradient vignette(QPointF(canvas.width() / 2.0, canvas.height() / 2.0),
                             std::max(canvas.width(), canvas.height()) * 0.76);
    vignette.setColorAt(0.0, QColor(0, 0, 0, 0));
    vignette.setColorAt(0.72, QColor(0, 0, 0, 20));
    vignette.setColorAt(1.0, QColor(0, 0, 0, 112));
    painter.fillRect(QRect(QPoint(0, 0), canvas), vignette);

    if (include_shadow && !source.isEmpty()) {
        const qreal scale = std::min(canvas.width() / static_cast<qreal>(source.width()),
                                     canvas.height() / static_cast<qreal>(source.height()));
        const QSize fitted(qRound(source.width() * scale), qRound(source.height() * scale));
        const QRect frame_rect((canvas.width() - fitted.width()) / 2,
                               (canvas.height() - fitted.height()) / 2,
                               fitted.width(), fitted.height());
        const int shadow_width = std::max(12, canvas.width() / 100);
        QLinearGradient left_shadow(frame_rect.left() - shadow_width, 0,
                                    frame_rect.left(), 0);
        left_shadow.setColorAt(0.0, QColor(0, 0, 0, 0));
        left_shadow.setColorAt(1.0, QColor(0, 0, 0, 105));
        painter.fillRect(QRect(frame_rect.left() - shadow_width, frame_rect.top(),
                               shadow_width, frame_rect.height()), left_shadow);
        QLinearGradient right_shadow(frame_rect.right(), 0,
                                     frame_rect.right() + shadow_width, 0);
        right_shadow.setColorAt(0.0, QColor(0, 0, 0, 105));
        right_shadow.setColorAt(1.0, QColor(0, 0, 0, 0));
        painter.fillRect(QRect(frame_rect.right(), frame_rect.top(),
                               shadow_width, frame_rect.height()), right_shadow);
    }
    painter.end();
    return overlay;
}

// Three sliding box passes approximate a Gaussian. Uses two-stage decimation +
// cache-friendly transpose + fixed-point reciprocal so low-end x86/ARM CPUs avoid
// full-4K SmoothTransformation and per-pixel integer division.
inline QImage softVideoBackdrop(const QImage& source, QSize target) {
    if (source.isNull() || target.isEmpty()) return {};
    QImage image;
    if (source.size() == target && source.format() == QImage::Format_RGB32) {
        image = source.copy();
    } else {
        QImage pre_scaled = source;
        if (source.width() > target.width() * 3 || source.height() > target.height() * 3) {
            pre_scaled = source.scaled(target * 2, Qt::KeepAspectRatioByExpanding, Qt::FastTransformation);
        }
        QImage scaled = pre_scaled.scaled(target, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
        image = scaled.copy((scaled.width() - target.width()) / 2,
                            (scaled.height() - target.height()) / 2,
                            target.width(), target.height()).convertToFormat(QImage::Format_RGB32);
    }
    if (image.isNull()) return {};

    const int w = image.width();
    const int h = image.height();
    QImage transposed(h, w, QImage::Format_RGB32);
    if (transposed.isNull()) return {};

    const int radius = fullscreenBackdropBlurRadius(w);
    const std::uint32_t divisor = static_cast<std::uint32_t>(radius * 2 + 1);
    const std::uint32_t inv_mul = ((1u << 22) + divisor - 1u) / divisor;
    const std::uint32_t round_bias = divisor / 2u;

    // Blur horizontally AND transpose into output so BOTH axes read sequentially in L1 cache!
    auto blur_and_transpose = [radius, inv_mul, round_bias](const QImage& src, QImage& dst) {
        const int length = src.width();
        const int lines = src.height();
        const int dst_stride = dst.bytesPerLine() / 4;
        auto* dst_bits = reinterpret_cast<QRgb*>(dst.bits());
        for (int y = 0; y < lines; ++y) {
            const auto* row = reinterpret_cast<const QRgb*>(src.constScanLine(y));
            std::uint32_t r = 0, g = 0, b = 0;
            for (int k = -radius; k <= radius; ++k) {
                const QRgb px = row[std::clamp(k, 0, length - 1)];
                r += static_cast<std::uint32_t>(qRed(px));
                g += static_cast<std::uint32_t>(qGreen(px));
                b += static_cast<std::uint32_t>(qBlue(px));
            }
            QRgb* out_col = dst_bits + y;
            for (int x = 0; x < length; ++x) {
                const int rr = std::min(255, static_cast<int>(((r + round_bias) * inv_mul) >> 22));
                const int gg = std::min(255, static_cast<int>(((g + round_bias) * inv_mul) >> 22));
                const int bb = std::min(255, static_cast<int>(((b + round_bias) * inv_mul) >> 22));
                out_col[x * dst_stride] = qRgb(rr, gg, bb);
                const QRgb leave = row[std::clamp(x - radius, 0, length - 1)];
                const QRgb enter = row[std::clamp(x + radius + 1, 0, length - 1)];
                r = r + static_cast<std::uint32_t>(qRed(enter)) - static_cast<std::uint32_t>(qRed(leave));
                g = g + static_cast<std::uint32_t>(qGreen(enter)) - static_cast<std::uint32_t>(qGreen(leave));
                b = b + static_cast<std::uint32_t>(qBlue(enter)) - static_cast<std::uint32_t>(qBlue(leave));
            }
        }
    };

    for (int pass = 0; pass < 3; ++pass) {
        blur_and_transpose(image, transposed);
        blur_and_transpose(transposed, image);
    }
    return image;
}
} // namespace rythmo
