#pragma once
/// @file gallery_canvas.hpp
/// @brief 60fps Skia GPU photo lightbox viewport (zoom/pan/rotate/flip), cover-fit thumbnails,
///        ambient gallery backdrop, and custom vector toolbar glyphs.

#include "enki/app/theme.hpp"
#include "enki/rendering/canvas.hpp"
#include "enki/rendering/color.hpp"
#include "enki/rendering/image.hpp"
#include "enki/rendering/paint.hpp"
#include "enki/rendering/path.hpp"
#include "enki/widgets/detail/canvas_painter.hpp"
#include "enki/widgets/image.hpp"

#include <algorithm>
#include <cmath>
#include <string>

namespace vgallery::gfx {

using namespace enki;

inline Paint makeFill(Color c) {
    Paint p;
    p.setAntiAlias(true);
    p.setStyle(PaintStyle::Fill);
    p.setColor(c);
    return p;
}

inline Paint makeStroke(Color c, float w = 1.45f) {
    Paint p;
    p.setAntiAlias(true);
    p.setStyle(PaintStyle::Stroke);
    p.setStrokeWidth(w);
    p.setStrokeCap(StrokeCap::Round);
    p.setStrokeJoin(StrokeJoin::Round);
    p.setColor(c);
    return p;
}

// ── 1. Full-Window 60fps Ambient Gallery Backdrop ──

inline WidgetPtr liveGalleryBackdrop(bool in_viewer, double t, const ThemeData& theme) {
    return detail::canvasPainter({
        .painter = [in_viewer, t, theme](Canvas& c, Size sz) {
            if (sz.width <= 4.0f || sz.height <= 4.0f) return;
            const bool dark = theme.is_dark;
            const Rect full{0.0f, 0.0f, sz.width, sz.height};

            Paint bg;
            bg.setAntiAlias(true);
            bg.setShader(Gradient::linear(
                Point{sz.width * 0.5f, 0.0f}, Point{sz.width * 0.5f, sz.height},
                {Colors::Transparent,
                 theme_colors::withAlpha(theme.accent, in_viewer ? (dark ? 0.16f : 0.08f) : (dark ? 0.11f : 0.06f)),
                 theme_colors::withAlpha(theme.accent, dark ? 0.05f : 0.02f)},
                {0.0f, 0.45f, 1.0f}));
            c.drawRect(full, bg);

            float pulse = 1.0f + 0.07f * std::sin(static_cast<float>(t) * 1.1f);
            Point orb{sz.width * 0.80f + std::cos(static_cast<float>(t) * 0.35f) * 18.0f,
                      sz.height * 0.22f + std::sin(static_cast<float>(t) * 0.45f) * 14.0f};
            Paint glow;
            glow.setAntiAlias(true);
            glow.setShader(Gradient::radial(
                orb, 190.0f * pulse,
                {theme_colors::withAlpha(theme.accent, dark ? 0.15f : 0.09f), Colors::Transparent},
                {0.0f, 1.0f}));
            c.drawCircle(orb, 190.0f * pulse, glow);
        },
        .width  = StyleValue::percent(100.0f),
        .height = StyleValue::percent(100.0f),
    });
}

// ── 2. Cover-Fit Rounded Photo Thumbnail Canvas ──

inline WidgetPtr photoThumbCanvas(const std::string& img_path, float w, float h,
                                  float radius, bool is_favorite, bool active_ring,
                                  double t, const ThemeData& theme) {
    return detail::canvasPainter({
        .painter = [img_path, radius, is_favorite, active_ring, t, theme](Canvas& c, Size sz) {
            const Rect dst{0.0f, 0.0f, sz.width, sz.height};
            const BorderRadius rad = BorderRadius::circular(radius);
            const bool dark = theme.is_dark;

            c.save();
            c.clipRRect(dst, rad, true);
            c.drawRect(dst, makeFill(dark ? 0x1EFFFFFF : 0x12000000));

            auto img = img_path.empty() ? nullptr : ImageCache::getOrLoad(img_path);
            if (img && img->getWidth() > 0 && img->getHeight() > 0) {
                const float iw = static_cast<float>(img->getWidth());
                const float ih = static_cast<float>(img->getHeight());
                const float scale = std::max(sz.width / iw, sz.height / ih);
                const float crop_w = sz.width / scale;
                const float crop_h = sz.height / scale;
                const Rect src{(iw - crop_w) * 0.5f, (ih - crop_h) * 0.5f, crop_w, crop_h};
                Paint p;
                p.setAntiAlias(true);
                c.drawImageRect(img, src, dst, &p);
            } else {
                // Smooth animated shimmer while thumbnail decodes
                float sh = 0.08f + 0.05f * std::sin(static_cast<float>(t) * 3.0f);
                c.drawRect(dst, makeFill(theme_colors::withAlpha(theme.accent, sh)));
            }

            if (is_favorite) {
                Point hc{sz.width - 16.0f, 16.0f};
                c.drawCircle(hc, 10.0f, makeFill(0x99000000));
                c.drawCircle(hc, 4.2f, makeFill(0xFFF43F5E));
            }
            c.restore();

            if (active_ring) {
                c.drawRRect(Rect{1.0f, 1.0f, sz.width - 2.0f, sz.height - 2.0f},
                            rad, makeStroke(theme.accent, 2.2f));
            } else {
                c.drawRRect(Rect{0.5f, 0.5f, sz.width - 1.0f, sz.height - 1.0f},
                            rad, makeStroke(dark ? 0x1EFFFFFF : 0x18000000, 1.0f));
            }
        },
        .width  = StyleValue::point(w),
        .height = StyleValue::point(h),
    });
}

// ── 3. 60fps Hardware-Accelerated Lightbox Viewport (Zoom, Pan, Rotate, Flip, Transition) ──

inline WidgetPtr lightboxViewportCanvas(const std::string& img_path,
                                        float zoom, float pan_x, float pan_y,
                                        float rot_deg, bool flip_h,
                                        float flip_anim_p, float flip_anim_dir,
                                        const ThemeData& theme) {
    return detail::canvasPainter({
        .painter = [img_path, zoom, pan_x, pan_y, rot_deg, flip_h, flip_anim_p, flip_anim_dir, theme](Canvas& c, Size sz) {
            if (sz.width <= 10.0f || sz.height <= 10.0f) return;
            auto img = img_path.empty() ? nullptr : ImageCache::getOrLoad(img_path);
            if (!img || img->getWidth() <= 0 || img->getHeight() <= 0) {
                std::string msg = "Loading full-resolution image...";
                float tw = c.measureText(msg, 13.0f, nullptr, false);
                c.drawText(msg, Point{(sz.width - tw) * 0.5f, sz.height * 0.5f},
                           makeFill(theme.disabled_text), 13.0f, nullptr, false);
                return;
            }

            const float iw = static_cast<float>(img->getWidth());
            const float ih = static_cast<float>(img->getHeight());

            const float pad = 18.0f;
            const float avail_w = std::max(40.0f, sz.width - pad * 2.0f);
            const float avail_h = std::max(40.0f, sz.height - pad * 2.0f);

            // Fit-to-viewport base scale
            const float fit_scale = std::min(avail_w / iw, avail_h / ih);
            const float draw_w = iw * fit_scale;
            const float draw_h = ih * fit_scale;

            const float p = std::clamp(flip_anim_p, 0.0f, 1.0f);
            const float eased = 1.0f - std::pow(1.0f - p, 3.0f);
            const float slide_x = (1.0f - eased) * 42.0f * flip_anim_dir;
            const float enter_s = 0.96f + 0.04f * eased;
            const float alpha   = std::clamp(0.15f + 0.85f * eased, 0.0f, 1.0f);

            const Rect clip_bounds{0.0f, 0.0f, sz.width, sz.height};
            c.save();
            c.clipRect(clip_bounds, true);
            if (alpha < 0.995f) c.saveLayerAlpha(alpha, &clip_bounds);

            const float cx = sz.width * 0.5f + pan_x + slide_x;
            const float cy = sz.height * 0.5f + pan_y;
            c.translate(cx, cy);
            c.scale(zoom * enter_s * (flip_h ? -1.0f : 1.0f), zoom * enter_s);
            if (std::abs(rot_deg) > 0.01f) {
                c.rotate(rot_deg);
            }

            const Rect dst{-draw_w * 0.5f, -draw_h * 0.5f, draw_w, draw_h};
            const Rect src{0.0f, 0.0f, iw, ih};
            Paint ip;
            ip.setAntiAlias(true);
            c.drawImageRect(img, src, dst, &ip);

            if (alpha < 0.995f) c.restore();
            c.restore();
        },
        .width  = StyleValue::percent(100.0f),
        .height = StyleValue::percent(100.0f),
    });
}

// ── Vector Toolbar Icons ──

inline WidgetPtr sidebarGlyph(Color color, float size = 15.0f) {
    return detail::canvasPainter({
        .painter = [color](Canvas& c, Size sz) {
            Rect r{1.5f, 2.5f, sz.width - 3.0f, sz.height - 5.0f};
            c.drawRRect(r, BorderRadius::circular(2.5f), makeStroke(color, 1.35f));
            float sx = r.x + r.width * 0.36f;
            c.drawLine(Point{sx, r.y}, Point{sx, r.bottom()}, makeStroke(color, 1.35f));
        },
        .width = StyleValue::point(size), .height = StyleValue::point(size),
    });
}

inline WidgetPtr backGlyph(Color color, float size = 14.0f) {
    return detail::canvasPainter({
        .painter = [color](Canvas& c, Size sz) {
            Path p;
            p.moveTo(sz.width * 0.65f, sz.height * 0.18f);
            p.lineTo(sz.width * 0.30f, sz.height * 0.50f);
            p.lineTo(sz.width * 0.65f, sz.height * 0.82f);
            c.drawPath(p, makeStroke(color, 1.6f));
        },
        .width = StyleValue::point(size), .height = StyleValue::point(size),
    });
}

inline WidgetPtr chevronRightGlyph(Color color, float size = 14.0f) {
    return detail::canvasPainter({
        .painter = [color](Canvas& c, Size sz) {
            Path p;
            p.moveTo(sz.width * 0.35f, sz.height * 0.18f);
            p.lineTo(sz.width * 0.70f, sz.height * 0.50f);
            p.lineTo(sz.width * 0.35f, sz.height * 0.82f);
            c.drawPath(p, makeStroke(color, 1.6f));
        },
        .width = StyleValue::point(size), .height = StyleValue::point(size),
    });
}

inline WidgetPtr plusGlyph(Color color, float size = 13.0f) {
    return detail::canvasPainter({
        .painter = [color](Canvas& c, Size sz) {
            const float cx = sz.width * 0.5f, cy = sz.height * 0.5f, r = sz.width * 0.34f;
            Path p;
            p.moveTo(cx - r, cy); p.lineTo(cx + r, cy);
            p.moveTo(cx, cy - r); p.lineTo(cx, cy + r);
            c.drawPath(p, makeStroke(color, 1.5f));
        },
        .width = StyleValue::point(size), .height = StyleValue::point(size),
    });
}

inline WidgetPtr minusGlyph(Color color, float size = 13.0f) {
    return detail::canvasPainter({
        .painter = [color](Canvas& c, Size sz) {
            const float cx = sz.width * 0.5f, cy = sz.height * 0.5f, r = sz.width * 0.34f;
            c.drawLine(Point{cx - r, cy}, Point{cx + r, cy}, makeStroke(color, 1.5f));
        },
        .width = StyleValue::point(size), .height = StyleValue::point(size),
    });
}

inline WidgetPtr refreshGlyph(Color color, float size = 14.0f) {
    return detail::canvasPainter({
        .painter = [color](Canvas& c, Size sz) {
            Rect r{2.5f, 2.5f, sz.width - 5.0f, sz.height - 5.0f};
            c.drawArc(r, -60.0f, 285.0f, false, makeStroke(color, 1.35f));
            Path ah;
            ah.moveTo(sz.width * 0.72f, sz.height * 0.14f);
            ah.lineTo(sz.width * 0.76f, sz.height * 0.38f);
            ah.lineTo(sz.width * 0.52f, sz.height * 0.34f);
            c.drawPath(ah, makeStroke(color, 1.35f));
        },
        .width = StyleValue::point(size), .height = StyleValue::point(size),
    });
}

inline WidgetPtr searchGlyph(Color color, float size = 14.0f) {
    return detail::canvasPainter({
        .painter = [color](Canvas& c, Size sz) {
            Paint p = makeStroke(color, 1.4f);
            c.drawCircle(Point{sz.width * 0.44f, sz.height * 0.44f}, sz.width * 0.28f, p);
            c.drawLine(Point{sz.width * 0.65f, sz.height * 0.65f}, Point{sz.width * 0.86f, sz.height * 0.86f}, p);
        },
        .width = StyleValue::point(size), .height = StyleValue::point(size),
    });
}

inline WidgetPtr rotateRightGlyph(Color color, float size = 14.0f) {
    return detail::canvasPainter({
        .painter = [color](Canvas& c, Size sz) {
            Rect r{2.5f, 2.5f, sz.width - 5.0f, sz.height - 5.0f};
            c.drawArc(r, -120.0f, 265.0f, false, makeStroke(color, 1.4f));
            Path ah;
            ah.moveTo(sz.width * 0.68f, sz.height * 0.14f);
            ah.lineTo(sz.width * 0.82f, sz.height * 0.34f);
            ah.lineTo(sz.width * 0.58f, sz.height * 0.36f);
            c.drawPath(ah, makeStroke(color, 1.4f));
        },
        .width = StyleValue::point(size), .height = StyleValue::point(size),
    });
}

inline WidgetPtr flipHGlyph(Color color, float size = 14.0f) {
    return detail::canvasPainter({
        .painter = [color](Canvas& c, Size sz) {
            Paint p = makeStroke(color, 1.35f);
            c.drawLine(Point{sz.width * 0.5f, sz.height * 0.15f}, Point{sz.width * 0.5f, sz.height * 0.85f}, p);
            Path l;
            l.moveTo(sz.width * 0.36f, sz.height * 0.28f);
            l.lineTo(sz.width * 0.14f, sz.height * 0.72f);
            l.lineTo(sz.width * 0.36f, sz.height * 0.72f);
            l.close();
            c.drawPath(l, p);
            Path r;
            r.moveTo(sz.width * 0.64f, sz.height * 0.28f);
            r.lineTo(sz.width * 0.86f, sz.height * 0.72f);
            r.lineTo(sz.width * 0.64f, sz.height * 0.72f);
            r.close();
            c.drawPath(r, p);
        },
        .width = StyleValue::point(size), .height = StyleValue::point(size),
    });
}

inline WidgetPtr heartGlyph(bool filled, Color color, float size = 14.0f) {
    return detail::canvasPainter({
        .painter = [filled, color](Canvas& c, Size sz) {
            Path p;
            const float w = sz.width, h = sz.height;
            p.moveTo(w * 0.50f, h * 0.82f);
            p.cubicTo(w * 0.12f, h * 0.58f, w * 0.10f, h * 0.24f, w * 0.32f, h * 0.22f);
            p.cubicTo(w * 0.42f, h * 0.21f, w * 0.48f, h * 0.28f, w * 0.50f, h * 0.35f);
            p.cubicTo(w * 0.52f, h * 0.28f, w * 0.58f, h * 0.21f, w * 0.68f, h * 0.22f);
            p.cubicTo(w * 0.90f, h * 0.24f, w * 0.88f, h * 0.58f, w * 0.50f, h * 0.82f);
            p.close();
            c.drawPath(p, filled ? makeFill(color) : makeStroke(color, 1.35f));
        },
        .width = StyleValue::point(size), .height = StyleValue::point(size),
    });
}

inline WidgetPtr playGlyph(Color color, float size = 13.0f) {
    return detail::canvasPainter({
        .painter = [color](Canvas& c, Size sz) {
            Path p;
            p.moveTo(sz.width * 0.28f, sz.height * 0.18f);
            p.lineTo(sz.width * 0.82f, sz.height * 0.50f);
            p.lineTo(sz.width * 0.28f, sz.height * 0.82f);
            p.close();
            c.drawPath(p, makeFill(color));
        },
        .width = StyleValue::point(size), .height = StyleValue::point(size),
    });
}

inline WidgetPtr pauseGlyph(Color color, float size = 13.0f) {
    return detail::canvasPainter({
        .painter = [color](Canvas& c, Size sz) {
            Paint p = makeFill(color);
            c.drawRRect(Rect{sz.width * 0.24f, sz.height * 0.20f, sz.width * 0.18f, sz.height * 0.60f},
                        BorderRadius::circular(1.5f), p);
            c.drawRRect(Rect{sz.width * 0.58f, sz.height * 0.20f, sz.width * 0.18f, sz.height * 0.60f},
                        BorderRadius::circular(1.5f), p);
        },
        .width = StyleValue::point(size), .height = StyleValue::point(size),
    });
}

inline WidgetPtr infoGlyph(Color color, float size = 14.0f) {
    return detail::canvasPainter({
        .painter = [color](Canvas& c, Size sz) {
            c.drawCircle(Point{sz.width * 0.5f, sz.height * 0.5f}, sz.width * 0.38f, makeStroke(color, 1.35f));
            c.drawCircle(Point{sz.width * 0.5f, sz.height * 0.33f}, 1.1f, makeFill(color));
            c.drawLine(Point{sz.width * 0.5f, sz.height * 0.46f}, Point{sz.width * 0.5f, sz.height * 0.70f},
                       makeStroke(color, 1.4f));
        },
        .width = StyleValue::point(size), .height = StyleValue::point(size),
    });
}

inline WidgetPtr trashGlyph(Color color, float size = 14.0f) {
    return detail::canvasPainter({
        .painter = [color](Canvas& c, Size sz) {
            Paint p = makeStroke(color, 1.3f);
            c.drawLine(Point{sz.width * 0.20f, sz.height * 0.28f}, Point{sz.width * 0.80f, sz.height * 0.28f}, p);
            c.drawLine(Point{sz.width * 0.38f, sz.height * 0.16f}, Point{sz.width * 0.62f, sz.height * 0.16f}, p);
            c.drawRRect(Rect{sz.width * 0.26f, sz.height * 0.28f, sz.width * 0.48f, sz.height * 0.56f},
                        BorderRadius::circular(2.0f), p);
            c.drawLine(Point{sz.width * 0.42f, sz.height * 0.42f}, Point{sz.width * 0.42f, sz.height * 0.72f}, p);
            c.drawLine(Point{sz.width * 0.58f, sz.height * 0.42f}, Point{sz.width * 0.58f, sz.height * 0.72f}, p);
        },
        .width = StyleValue::point(size), .height = StyleValue::point(size),
    });
}

} // namespace vgallery::gfx

