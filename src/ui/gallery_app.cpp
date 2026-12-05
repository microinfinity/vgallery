/// @file gallery_app.cpp
/// @brief VAXP Gallery — Cubit/BlocBuilder Reactive Photo Gallery with 60fps GPU Spring Zoom/Rotate/Pan,
///        Floating Island Albums Sidebar, Lightbox Filmstrip, Slideshow, and Sovereign Transparent CSD.

#include "ui/gallery_app.hpp"
#include "ui/gallery_canvas.hpp"
#include "core/global_menu_exporter.hpp"
#include "services/native_file_dialog.hpp"
#include "state/gallery_cubit.hpp"

#include "enki/animation/ticker.hpp"
#include "enki/app/app.hpp"
#include "enki/app/theme.hpp"
#include "enki/platform/platform.hpp"
#include "enki/rendering/canvas.hpp"
#include "enki/rendering/color.hpp"
#include "enki/rendering/paint.hpp"
#include "enki/state/bloc_builder.hpp"
#include "enki/state/bloc_provider.hpp"
#include "enki/widgets/container.hpp"
#include "enki/widgets/flexbox.hpp"
#include "enki/widgets/gesture_detector.hpp"
#include "enki/widgets/scroll_view.hpp"
#include "enki/widgets/stack.hpp"
#include "enki/widgets/text.hpp"
#include "enki/widgets/tooltip.hpp"
#include "enki/widgets/window_frame.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace vgallery {

using namespace enki;

namespace {

WidgetPtr makeEllipsisText(std::string str, TextStyle style, TextAlign align = TextAlign::Start) {
    auto t = std::make_shared<Text>(std::move(str), std::move(style));
    t->max_lines  = 1;
    t->overflow   = TextOverflow::Ellipsis;
    t->soft_wrap  = false;
    t->text_align = align;
    return t;
}

TooltipOptions transparentTooltipStyle(const ThemeData& theme) {
    TooltipOptions opts;
    opts.background_color = Colors::Transparent;
    opts.border_color     = Colors::Transparent;
    opts.border_width     = 0.0f;
    opts.elevation        = 0.0f;
    opts.shadow_color     = Colors::Transparent;
    opts.arrow_size       = 0.0f;
    opts.text_color       = theme.text;
    opts.font_size        = 11.5f;
    return opts;
}

// ── 4-Axis GPU Spring Reveal RenderBox for Floating Island Albums Sidebar ──

class RenderSidebarSpring : public RenderBox {
public:
    float progress_   = 1.0f;
    float full_width_ = 232.0f;

    RenderSidebarSpring(float p, float fw) : progress_(p), full_width_(fw) {
        applyWidth();
    }

    void update(float p, float fw) {
        if (std::abs(progress_ - p) > 1e-4f || std::abs(full_width_ - fw) > 0.1f) {
            progress_   = p;
            full_width_ = fw;
            applyWidth();
            markNeedsLayout();
            markNeedsPaint();
        }
    }

    bool hitTest(HitTestResult& result, Point localPoint) override {
        if (progress_ < 0.05f) return false;
        return RenderBox::hitTest(result, localPoint);
    }

    bool hitTestChildren(HitTestResult& result, Point localPoint) override {
        if (progress_ < 0.05f) return false;
        return RenderBox::hitTestChildren(result, localPoint);
    }

    void paint(PaintContext& ctx) override {
        if (progress_ <= 0.002f || size_.width <= 0.5f || size_.height <= 0.5f) return;

        const float p     = std::clamp(progress_, 0.0f, 1.08f);
        const float alpha = std::clamp(p * 1.15f, 0.0f, 1.0f);
        const float dx    = (p - 1.0f) * 32.0f;
        const float sc    = 0.93f + 0.07f * p;

        const Rect clip_rect{ctx.offset.x, ctx.offset.y, size_.width + 4.0f, size_.height};
        const float px = ctx.offset.x + full_width_ * 0.5f;
        const float py = ctx.offset.y + size_.height * 0.5f;

        auto& c = ctx.canvas;
        c.save();
        c.clipRect(clip_rect, true);
        if (alpha < 0.995f) c.saveLayerAlpha(alpha, &clip_rect);
        if (std::abs(dx) > 0.05f || std::abs(sc - 1.0f) > 0.001f) {
            c.translate(px + dx, py);
            c.scale(sc, sc);
            c.translate(-px, -py);
        }
        for (auto* child : children_) {
            if (child) {
                auto child_ctx = ctx.withOffset(child->offset());
                child->paint(child_ctx);
            }
        }
        if (alpha < 0.995f) c.restore();
        c.restore();
    }

private:
    void applyWidth() {
        FlexboxStyle st;
        st.width  = StyleValue::point(std::max(0.0f, full_width_ * std::clamp(progress_, 0.0f, 1.0f)));
        st.height = StyleValue::percent(100.0f);
        applyFlexboxStyle(anuNode(), st);
    }
};

class SidebarSpringWidget : public SingleChildRenderObjectWidget {
public:
    float progress;
    float full_width;

    SidebarSpringWidget(float p, float fw, WidgetPtr child)
        : SingleChildRenderObjectWidget(Key::string("vgal_sidebar_spring"), std::move(child)),
          progress(p), full_width(fw) {}

    [[nodiscard]] std::string_view typeName() const override { return "SidebarSpringWidget"; }
    [[nodiscard]] std::unique_ptr<RenderObject> createRenderObject(BuildContext&) override {
        return std::make_unique<RenderSidebarSpring>(progress, full_width);
    }
    void updateRenderObject(BuildContext&, RenderObject& ro) override {
        static_cast<RenderSidebarSpring&>(ro).update(progress, full_width);
    }
};

// ── Main Gallery Application State (drives 60fps springs + delegates state to GalleryCubit) ──

class GalleryAppState : public State {
public:
    void initState() override {
        State::initState();
        last_tick_ = std::chrono::steady_clock::now();
        menu_exporter_.start(currentMenuState());

        if (auto* plat = Platform::instance()) {
            text_slot_ = plat->onTextInput().connect([this](std::string_view utf8) {
                if (!mounted() || !search_open_ || !cubit_ || utf8.empty()) return;
                if (static_cast<unsigned char>(utf8[0]) < 0x20) return;
                std::string q = cubit_->state().search_query;
                if (q.size() < 48) {
                    q += std::string(utf8);
                    cubit_->setSearchQuery(q);
                }
            });

            key_slot_ = plat->onKeyDown().connect([this](int key, int mods) {
                if (!mounted() || !cubit_) return;
                const bool ctrl  = (mods & 2) != 0 || (mods & 4) != 0;
                const bool shift = (mods & 1) != 0;
                const auto st    = cubit_->state();

                if (ctrl) {
                    char ch = static_cast<char>(std::tolower(static_cast<unsigned char>(key & 0xFF)));
                    if (ch == 'o') {
                        if (shift) triggerAddFolder();
                        else       triggerOpenPhotos();
                        return;
                    }
                    if (ch == 'r') { cubit_->rescanLibrary(); return; }
                    if (ch == 'b') { toggleSidebar(); return; }
                    if (ch == 'f') { toggleSearch(); return; }
                    if (ch == 'q') {
                        if (App::instance()) App::instance()->quit();
                        return;
                    }
                }

                if (key == 0xff1b || key == 256) { // Escape
                    if (confirm_delete_) {
                        setState([this]() { confirm_delete_ = false; });
                    } else if (st.active_viewer_index.has_value()) {
                        cubit_->closeViewer();
                    } else if (search_open_) {
                        setState([this]() { search_open_ = false; });
                        cubit_->setSearchQuery("");
                    }
                    return;
                }

                if (search_open_) {
                    if (key == 0xff08 || key == 0x08 || key == 259) { // Backspace
                        std::string q = st.search_query;
                        if (!q.empty()) {
                            while (!q.empty() && (static_cast<unsigned char>(q.back()) & 0xC0) == 0x80) {
                                q.pop_back();
                            }
                            if (!q.empty()) q.pop_back();
                            cubit_->setSearchQuery(q);
                        }
                    }
                    return;
                }

                if (st.active_viewer_index.has_value()) {
                    if (key == 0xff53 || key == 262) { // Right arrow
                        photo_anim_dir_ = 1.0f;
                        photo_anim_p_   = 0.0f;
                        confirm_delete_ = false;
                        cubit_->nextPhoto();
                    } else if (key == 0xff51 || key == 263) { // Left arrow
                        photo_anim_dir_ = -1.0f;
                        photo_anim_p_   = 0.0f;
                        confirm_delete_ = false;
                        cubit_->prevPhoto();
                    } else if (key == '+' || key == '=' || key == 0xffab) {
                        cubit_->zoomBy(1.25f);
                    } else if (key == '-' || key == 0xffad) {
                        cubit_->zoomBy(0.80f);
                    } else if (key == '0') {
                        cubit_->resetTransform();
                    } else if (key == 'r' || key == 'R') {
                        cubit_->rotateRight();
                    } else if (key == 'i' || key == 'I') {
                        cubit_->toggleInfoPanel();
                    } else if (key == ' ') {
                        cubit_->toggleSlideshow();
                    } else if (key == 'f' || key == 'F') {
                        auto idxs = st.filteredIndices();
                        int vi = *st.active_viewer_index;
                        if (vi >= 0 && vi < static_cast<int>(idxs.size())) {
                            cubit_->toggleFavoriteByPath(st.photos[idxs[static_cast<size_t>(vi)]].path);
                        }
                    }
                } else if (key == 0xffc2 || key == 294) { // F5 slideshow
                    cubit_->toggleSlideshow();
                }
            });
        }

        // 60fps Master Animation Heartbeat (ONLY triggers setState when an animation is active!)
        frame_cb_ = SchedulerBinding::instance().addFrameCallback([this]() {
            if (!mounted()) return;

            auto now = std::chrono::steady_clock::now();
            float dt = std::chrono::duration<float>(now - last_tick_).count();
            last_tick_ = now;
            dt = std::clamp(dt, 0.001f, 0.05f);

            bool needs_rebuild = false;
            const bool in_viewer = cubit_ && cubit_->state().active_viewer_index.has_value();

            // 1. 4-axis Floating Island Sidebar spring (stiffness=340, damping=26.5)
            const float sb_target = (show_sidebar_ && !in_viewer) ? 1.0f : 0.0f;
            if (std::abs(sb_target - sidebar_pos_) > 0.0008f || std::abs(sidebar_vel_) > 0.002f) {
                const float sb_force = (sb_target - sidebar_pos_) * 340.0f - sidebar_vel_ * 26.5f;
                sidebar_vel_ += sb_force * dt;
                sidebar_pos_ += sidebar_vel_ * dt;
                if (std::abs(sb_target - sidebar_pos_) < 0.0008f && std::abs(sidebar_vel_) < 0.002f) {
                    sidebar_pos_ = sb_target;
                    sidebar_vel_ = 0.0f;
                }
                needs_rebuild = true;
            }

            // 2. Drain background Cubit scan/thumbnail updates (batched every ~120ms for smooth scroll)
            if (cubit_) {
                thumb_drain_accum_ += dt;
                if (thumb_drain_accum_ >= 0.12f) {
                    thumb_drain_accum_ = 0.0f;
                    cubit_->drainPendingUpdates();
                }

                const auto& st = cubit_->state();

                // Track window resize so edge-to-edge grid & centered CSD stay exact
                if (App::instance()) {
                    Size wsz = App::instance()->window().getSize();
                    if (wsz.width > 200.0f && std::abs(wsz.width - last_win_w_) > 1.0f) {
                        last_win_w_   = wsz.width;
                        needs_rebuild = true;
                    }
                }

                // 3. Smooth 60fps Lightbox Zoom / Pan / Rotation springs (only while in viewer)
                if (in_viewer) {
                    const float k = 1.0f - std::exp(-14.0f * dt);
                    if (std::abs(st.zoom_level - smooth_zoom_) > 0.001f ||
                        std::abs(st.pan_x - smooth_pan_x_) > 0.25f ||
                        std::abs(st.pan_y - smooth_pan_y_) > 0.25f ||
                        std::abs(st.rotation_deg - smooth_rot_) > 0.08f) {
                        smooth_zoom_  += (st.zoom_level - smooth_zoom_) * k;
                        smooth_pan_x_ += (st.pan_x - smooth_pan_x_) * k;
                        smooth_pan_y_ += (st.pan_y - smooth_pan_y_) * k;
                        smooth_rot_   += (st.rotation_deg - smooth_rot_) * k;
                        needs_rebuild  = true;
                    } else {
                        smooth_zoom_  = st.zoom_level;
                        smooth_pan_x_ = st.pan_x;
                        smooth_pan_y_ = st.pan_y;
                        smooth_rot_   = st.rotation_deg;
                    }
                }

                // 4. Slideshow timer (3.5 seconds per slide)
                if (st.slideshow_active && st.active_viewer_index.has_value()) {
                    slideshow_elapsed_ += dt;
                    if (slideshow_elapsed_ >= 3.5f) {
                        slideshow_elapsed_ = 0.0f;
                        photo_anim_dir_    = 1.0f;
                        photo_anim_p_      = 0.0f;
                        cubit_->nextPhoto();
                    }
                } else {
                    slideshow_elapsed_ = 0.0f;
                }

                menu_exporter_.sync_state(currentMenuState());
            }

            // 5. Photo flip transition progress
            if (photo_anim_p_ < 1.0f) {
                photo_anim_p_ = std::min(1.0f, photo_anim_p_ + dt * 4.2f);
                needs_rebuild = true;
            }

            // 6. Subtle cursor blink only when search bar is open
            if (search_open_) {
                blink_accum_ += dt;
                if (blink_accum_ >= 0.5f) {
                    blink_accum_  = 0.0f;
                    needs_rebuild = true;
                }
            }

            processMenuActions();

            if (needs_rebuild) {
                setState([this, dt]() {
                    anim_time_ += static_cast<double>(dt);
                });
            } else {
                anim_time_ += static_cast<double>(dt);
            }
        });
    }

    void dispose() override {
        if (frame_cb_ != 0) {
            SchedulerBinding::instance().removeFrameCallback(frame_cb_);
            frame_cb_ = 0;
        }
        if (auto* plat = Platform::instance()) {
            if (key_slot_ != 0)  plat->onKeyDown().disconnect(key_slot_);
            if (text_slot_ != 0) plat->onTextInput().disconnect(text_slot_);
        }
        menu_exporter_.stop();
        State::dispose();
    }

    WidgetPtr build(BuildContext& ctx) override {
        cubit_ = BlocProvider<GalleryCubit>::tryOf(ctx);

        return themeBuilder([this](BuildContext&, const ThemeData& theme) -> WidgetPtr {
            return bloc_builder<GalleryCubit>(
                [this, theme](BuildContext&, const GalleryState& st) -> WidgetPtr {
                    return buildRootFrame(st, theme);
                });
        });
    }

private:
    WidgetPtr buildRootFrame(const GalleryState& st, const ThemeData& theme) {
        const bool dark      = theme.is_dark;
        const bool in_viewer = st.active_viewer_index.has_value();
        const auto filtered  = st.filteredIndices();

        const PhotoItem* active_photo = nullptr;
        int active_vidx = -1;
        if (in_viewer) {
            active_vidx = *st.active_viewer_index;
            if (active_vidx >= 0 && active_vidx < static_cast<int>(filtered.size())) {
                active_photo = &st.photos[filtered[static_cast<size_t>(active_vidx)]];
            }
        }

        auto circleBtn = [&](WidgetPtr icon, const char* tip, std::function<void()> cb,
                             bool highlighted = false, Color accent_override = 0) -> WidgetPtr {
            const Color ac = (accent_override != 0) ? accent_override : theme.accent;
            WidgetPtr box = container({
                .color = highlighted
                             ? theme_colors::withAlpha(ac, dark ? 0.25f : 0.16f)
                             : (dark ? 0x1AFFFFFF : 0x10000000),
                .border_radius = BorderRadius::circular(14.0f),
                .border = Border(highlighted ? theme_colors::withAlpha(ac, 0.50f)
                                             : (dark ? 0x1FFFFFFF : 0x16000000), 1.0f),
                .align = Alignment::Center,
                .width = 28_px,
                .height = 28_px,
                .child = std::move(icon),
            });
            if (tip && tip[0] != '\0') {
                box = tooltip(std::move(box), tip, transparentTooltipStyle(theme));
            }
            return gestureDetector({
                .child = std::move(box),
                .on_tap = std::move(cb),
            });
        };

        // ── Leading Titlebar Area (fixed max width so window controls NEVER get pushed!) ──
        WidgetPtr leading;
        if (in_viewer && active_photo) {
            std::string counter = std::to_string(active_vidx + 1) + "/" + std::to_string(filtered.size());
            leading = container({
                .max_width = 216_px,
                .child = row({
                    .align_items = Align::Center,
                    .gap = 8.0f,
                    .children = {
                        gestureDetector({
                            .child = container({
                                .color = dark ? 0x1AFFFFFF : 0x10000000,
                                .border_radius = BorderRadius::circular(14.0f),
                                .border = Border(dark ? 0x1FFFFFFF : 0x16000000, 1.0f),
                                .align = Alignment::Center,
                                .height = 28_px,
                                .padding = StyleInsets::symmetric(0.0f, 10.0f),
                                .child = row({
                                    .align_items = Align::Center,
                                    .gap = 5.0f,
                                    .children = {
                                        gfx::backGlyph(theme.text, 12.0f),
                                        text("Grid", {.color = theme.text, .font_size = 12.0f, .font_weight = FontWeight::Bold}),
                                    },
                                }),
                            }),
                            .on_tap = [this]() {
                                confirm_delete_ = false;
                                if (cubit_) cubit_->closeViewer();
                            },
                        }),
                        container({
                            .max_width = 96_px,
                            .child = makeEllipsisText(active_photo->title, {
                                .color = theme.text,
                                .font_size = 12.0f,
                                .font_weight = FontWeight::Bold,
                            }),
                        }),
                        text(counter, {.color = theme.disabled_text, .font_size = 11.0f}),
                    },
                }),
            });
        } else {
            leading = row({
                .align_items = Align::Center,
                .gap = 10.0f,
                .children = {
                    // Sidebar toggle — intentionally NO tooltip
                    gestureDetector({
                        .child = container({
                            .color = show_sidebar_
                                         ? theme_colors::withAlpha(theme.accent, dark ? 0.22f : 0.14f)
                                         : (dark ? 0x16FFFFFF : 0x0E000000),
                            .border_radius = BorderRadius::circular(8.0f),
                            .align = Alignment::Center,
                            .width = 30_px,
                            .height = 28_px,
                            .child = gfx::sidebarGlyph(show_sidebar_ ? theme.accent : theme.text, 15.0f),
                        }),
                        .on_tap = [this]() { toggleSidebar(); },
                    }),
                    text("Gallery", {
                        .color = theme.text,
                        .font_size = 14.0f,
                        .font_weight = FontWeight::Bold,
                    }),
                },
            });
        }

        // ── Centered CSD Controls Cluster ──
        WidgetPtr controls_cluster;
        if (in_viewer && active_photo) {
            char zbuf[16];
            std::snprintf(zbuf, sizeof(zbuf), "%.0f%%", st.zoom_level * 100.0f);
            controls_cluster = row({
                .align_items = Align::Center,
                .gap = 7.0f,
                .children = {
                    circleBtn(gfx::minusGlyph(theme.text, 12.0f), "Zoom Out", [this]() {
                        if (cubit_) cubit_->zoomBy(0.80f);
                    }),
                    gestureDetector({
                        .child = tooltip(
                            container({
                                .color = dark ? 0x1AFFFFFF : 0x10000000,
                                .border_radius = BorderRadius::circular(14.0f),
                                .border = Border(dark ? 0x1FFFFFFF : 0x16000000, 1.0f),
                                .align = Alignment::Center,
                                .height = 28_px,
                                .padding = StyleInsets::symmetric(0.0f, 10.0f),
                                .child = text(zbuf, {.color = theme.text, .font_size = 11.5f, .font_weight = FontWeight::Bold}),
                            }),
                            "Reset Zoom & Rotation (0)",
                            transparentTooltipStyle(theme)),
                        .on_tap = [this]() { if (cubit_) cubit_->resetTransform(); },
                    }),
                    circleBtn(gfx::plusGlyph(theme.text, 12.0f), "Zoom In", [this]() {
                        if (cubit_) cubit_->zoomBy(1.25f);
                    }),
                    circleBtn(gfx::rotateRightGlyph(theme.text, 13.5f), "Rotate 90° (R)", [this]() {
                        if (cubit_) cubit_->rotateRight();
                    }),
                    circleBtn(gfx::flipHGlyph(st.flipped_h ? theme.accent : theme.text, 13.5f), "Flip Horizontal", [this]() {
                        if (cubit_) cubit_->toggleFlipH();
                    }, st.flipped_h),
                    circleBtn(gfx::heartGlyph(active_photo->is_favorite,
                                              active_photo->is_favorite ? 0xFFF43F5E : theme.text, 13.5f),
                              "Toggle Favorite (F)", [this, path = active_photo->path]() {
                                  if (cubit_) cubit_->toggleFavoriteByPath(path);
                              }, active_photo->is_favorite, 0xFFF43F5E),
                    circleBtn(st.slideshow_active ? gfx::pauseGlyph(theme.accent, 12.0f)
                                                  : gfx::playGlyph(theme.text, 12.0f),
                              "Slideshow (Space)", [this]() {
                                  if (cubit_) cubit_->toggleSlideshow();
                              }, st.slideshow_active),
                    circleBtn(gfx::infoGlyph(st.show_info_panel ? theme.accent : theme.text, 13.5f),
                              "Photo Details (I)", [this]() {
                                  if (cubit_) cubit_->toggleInfoPanel();
                              }, st.show_info_panel),
                    circleBtn(gfx::trashGlyph(0xFFEF4444, 13.5f), "Delete Photo", [this]() {
                        setState([this]() { confirm_delete_ = !confirm_delete_; });
                    }, confirm_delete_, 0xFFEF4444),
                },
            });
        } else {
            controls_cluster = row({
                .align_items = Align::Center,
                .gap = 8.0f,
                .children = {
                    circleBtn(gfx::searchGlyph(search_open_ ? theme.accent : theme.text, 13.5f),
                              "Search Photos (Ctrl+F)", [this]() { toggleSearch(); }, search_open_),
                    circleBtn(gfx::minusGlyph(theme.text, 12.0f), "Smaller Thumbnails", [this, ts = st.thumb_size]() {
                        if (cubit_) cubit_->setThumbSize(ts - 22.0f);
                    }),
                    circleBtn(gfx::plusGlyph(theme.text, 12.0f), "Larger Thumbnails", [this, ts = st.thumb_size]() {
                        if (cubit_) cubit_->setThumbSize(ts + 22.0f);
                    }),
                    circleBtn(gfx::playGlyph(theme.text, 12.0f), "Start Slideshow (F5)", [this]() {
                        if (cubit_) cubit_->toggleSlideshow();
                    }),
                    circleBtn(gfx::refreshGlyph(st.is_scanning ? theme.accent : theme.text, 13.5f),
                              "Rescan Library (Ctrl+R)", [this]() {
                                  if (cubit_) cubit_->rescanLibrary();
                              }),
                    gestureDetector({
                        .child = tooltip(
                            container({
                                .color = theme.accent,
                                .border_radius = BorderRadius::circular(14.0f),
                                .align = Alignment::Center,
                                .height = 28_px,
                                .padding = StyleInsets::symmetric(0.0f, 11.0f),
                                .child = row({
                                    .align_items = Align::Center,
                                    .gap = 5.0f,
                                    .children = {
                                        gfx::plusGlyph(0xFFFFFFFF, 11.0f),
                                        text("Add Folder", {
                                            .color = 0xFFFFFFFF,
                                            .font_size = 11.5f,
                                            .font_weight = FontWeight::Bold,
                                        }),
                                    },
                                }),
                            }),
                            "Import Photo Folder (Ctrl+Shift+O)",
                            transparentTooltipStyle(theme)),
                        .on_tap = [this]() { triggerAddFolder(); },
                    }),
                },
            });
        }

        // Mathematically centered titlebar row with guaranteed margin for right window buttons
        float cur_w = 1140.0f;
        if (App::instance()) {
            Size wsz = App::instance()->window().getSize();
            if (wsz.width > 300.0f) cur_w = wsz.width;
        }
        // Leading (~216px in viewer / ~130px in grid) + right window buttons (~132px) + safety padding
        const float reserved_w = in_viewer ? 400.0f : 290.0f;
        const float avail_w = std::max(280.0f, cur_w - reserved_w);

        auto make_drag_zone = []() -> WidgetPtr {
            GestureDetectorProps gp;
            gp.hit_test_behavior = HitTestBehavior::Opaque;
            gp.child = container(ContainerProps{.height = StyleValue::percent(100.0f)});
            gp.on_tap_down = [](const TapDownDetails& d) {
                if (App::instance()) {
                    App::instance()->window().beginMove(d.global_position.x, d.global_position.y, 1);
                }
            };
            gp.on_double_tap = []() {
                if (App::instance()) {
                    auto& w = App::instance()->window();
                    w.setMaximized(!w.isMaximized());
                }
            };
            return expanded({.child = std::make_shared<GestureDetector>(gp)});
        };

        WidgetPtr centered_bar = row({
            .align_items = Align::Center,
            .width = StyleValue::point(avail_w),
            .height = StyleValue::percent(100.0f),
            .children = {make_drag_zone(), controls_cluster, make_drag_zone()},
        });

        // ── Body: Grid View or Lightbox Viewer ──
        WidgetPtr main_content = in_viewer && active_photo
                                     ? buildLightboxView(st, filtered, active_vidx, *active_photo, theme)
                                     : buildGridView(st, filtered, theme);

        WidgetPtr sidebar_w = std::make_shared<SidebarSpringWidget>(
            sidebar_pos_, 232.0f, buildAlbumsSidebar(st, theme));

        WidgetPtr foreground = row({
            .width = StyleValue::percent(100.0f),
            .height = StyleValue::percent(100.0f),
            .children = {sidebar_w, expanded({.child = main_content})},
        });

        WidgetPtr body = Stack{
            .fit = StackFit::Expand,
            .width = StyleValue::percent(100.0f),
            .height = StyleValue::percent(100.0f),
            .children = {
                gfx::liveGalleryBackdrop(in_viewer, anim_time_, theme),
                positioned({
                    .child = foreground,
                    .top = 0_px,
                    .right = 0_px,
                    .bottom = 0_px,
                    .left = 0_px,
                }),
            },
        };

        return windowFrame({
            .window = App::instance() ? &App::instance()->window() : nullptr,
            .content = body,
            .titlebar_leading = leading,
            .titlebar_title_widget = centered_bar,
            .title = "Gallery",
            .border_color = dark ? 0x26FFFFFFu : 0x20000000u,
            .background_color = theme.background,
            .titlebar_background_color = Colors::Transparent,
            .titlebar_inactive_background_color = Colors::Transparent,
            .titlebar_height = 46.0f,
            .titlebar_style = TitleBarStyle::Sovereign,
        });
    }

    // ── Floating Island Albums Sidebar ──

    WidgetPtr buildAlbumsSidebar(const GalleryState& st, const ThemeData& theme) {
        const bool dark = theme.is_dark;
        const Color island_bg = dark ? 0x56101520 : 0xBCFFFFFF;
        const Color island_bd = dark ? 0x1EFFFFFF : 0x1A000000;

        auto albums = st.albumNames();
        std::vector<WidgetPtr> rows;
        for (const auto& alb : albums) {
            const bool active = (st.selected_album == alb);
            size_t count = 0;
            if (alb == "All Photos") {
                count = st.photos.size();
            } else if (alb == "Favorites") {
                for (const auto& p : st.photos) if (p.is_favorite) count++;
            } else {
                for (const auto& p : st.photos) if (p.folder_name == alb) count++;
            }

            const Color ac = (alb == "Favorites") ? 0xFFF43F5E : theme.accent;
            rows.push_back(gestureDetector({
                .child = container({
                    .color = active ? theme_colors::withAlpha(ac, dark ? 0.22f : 0.14f) : Colors::Transparent,
                    .border_radius = BorderRadius::circular(10.0f),
                    .border = Border(active ? theme_colors::withAlpha(ac, 0.42f) : Colors::Transparent, 1.0f),
                    .width = StyleValue::percent(100.0f),
                    .padding = StyleInsets::only(7.0f, 10.0f, 7.0f, 6.0f),
                    .child = row({
                        .align_items = Align::Center,
                        .gap = 8.0f,
                        .children = {
                            container({
                                .color = active ? ac : Colors::Transparent,
                                .border_radius = BorderRadius::circular(2.0f),
                                .width = 3_px,
                                .height = 20_px,
                            }),
                            expanded({
                                .child = makeEllipsisText(alb, {
                                    .color = theme.text,
                                    .font_size = 12.5f,
                                    .font_weight = active ? FontWeight::Bold : FontWeight::Medium,
                                }),
                            }),
                            container({
                                .color = dark ? 0x14FFFFFF : 0x0C000000,
                                .border_radius = BorderRadius::circular(8.0f),
                                .padding = StyleInsets::symmetric(2.0f, 7.0f),
                                .child = text(std::to_string(count), {
                                    .color = active ? ac : theme.disabled_text,
                                    .font_size = 10.5f,
                                    .font_weight = FontWeight::Bold,
                                }),
                            }),
                        },
                    }),
                }),
                .on_tap = [this, alb]() {
                    if (cubit_) cubit_->setAlbum(alb);
                },
            }));
        }

        return container({
            .width = StyleValue::point(232.0f),
            .height = StyleValue::percent(100.0f),
            .padding = StyleInsets::only(4.0f, 4.0f, 12.0f, 10.0f),
            .child = container({
                .color = island_bg,
                .border_radius = BorderRadius::circular(16.0f),
                .border = Border(island_bd, 1.0f),
                .clip_content = true,
                .width = StyleValue::percent(100.0f),
                .height = StyleValue::percent(100.0f),
                .padding = StyleInsets::only(12.0f, 10.0f, 10.0f, 10.0f),
                .child = column({
                    .gap = 10.0f,
                    .width = StyleValue::percent(100.0f),
                    .height = StyleValue::percent(100.0f),
                    .children = {
                        text("ALBUMS", {
                            .color = theme.disabled_text,
                            .font_size = 10.5f,
                            .font_weight = FontWeight::Bold,
                        }),
                        expanded({
                            .child = scrollView({
                                .child = column({
                                    .gap = 3.0f,
                                    .width = StyleValue::percent(100.0f),
                                    .children = std::move(rows),
                                }),
                            }),
                        }),
                        text(st.status_message, {
                            .color = theme.disabled_text,
                            .font_size = 10.5f,
                        }),
                    },
                }),
            }),
        });
    }

    // ── Responsive Photo Grid View ──

    WidgetPtr buildGridView(const GalleryState& st, const std::vector<size_t>& filtered,
                            const ThemeData& theme) {
        const bool dark = theme.is_dark;
        const Color card_bg = dark ? 0x48101520 : 0xB8FFFFFF;
        const Color card_bd = dark ? 0x1EFFFFFF : 0x18000000;

        std::vector<WidgetPtr> items;

        if (search_open_) {
            const bool blink = std::fmod(anim_time_, 1.0) < 0.55;
            std::string q_disp = st.search_query.empty()
                                     ? "Type to filter photos by name or folder..."
                                     : (st.search_query + (blink ? "|" : ""));
            items.push_back(container({
                .color = card_bg,
                .border_radius = BorderRadius::circular(12.0f),
                .border = Border(theme_colors::withAlpha(theme.accent, 0.50f), 1.0f),
                .width = StyleValue::percent(100.0f),
                .padding = StyleInsets::symmetric(8.0f, 14.0f),
                .child = row({
                    .align_items = Align::Center,
                    .gap = 8.0f,
                    .width = StyleValue::percent(100.0f),
                    .children = {
                        gfx::searchGlyph(theme.accent, 14.0f),
                        expanded({
                            .child = makeEllipsisText(q_disp, {
                                .color = st.search_query.empty() ? theme.disabled_text : theme.text,
                                .font_size = 12.5f,
                            }),
                        }),
                        text(std::to_string(filtered.size()) + " items", {
                            .color = theme.disabled_text,
                            .font_size = 11.0f,
                        }),
                    },
                }),
            }));
        }

        if (filtered.empty()) {
            items.push_back(container({
                .color = card_bg,
                .border_radius = BorderRadius::circular(18.0f),
                .border = Border(card_bd, 1.0f),
                .align = Alignment::Center,
                .width = StyleValue::percent(100.0f),
                .height = 280_px,
                .child = column({
                    .align_items = Align::Center,
                    .gap = 10.0f,
                    .children = {
                        text(st.is_scanning ? "Scanning Photo Library..." : "No Photos Found", {
                            .color = theme.text,
                            .font_size = 18.0f,
                            .font_weight = FontWeight::Bold,
                        }),
                        text("Click Add Folder above to browse images from any directory.", {
                            .color = theme.disabled_text,
                            .font_size = 12.5f,
                        }),
                    },
                }),
            }));
        } else {
            // Compute exact responsive column count & card width so every row fills 100% edge-to-edge!
            float cur_w = 1140.0f;
            if (App::instance()) {
                Size wsz = App::instance()->window().getSize();
                if (wsz.width > 300.0f) cur_w = wsz.width;
            }
            const float sb_w = 232.0f * std::clamp(sidebar_pos_, 0.0f, 1.0f);
            const float grid_avail_w = std::max(320.0f, cur_w - sb_w - 34.0f);
            const float gap = 12.0f;
            const int cols = std::max(2, static_cast<int>((grid_avail_w + gap) / (st.thumb_size + 12.0f + gap)));
            const float card_w = std::floor((grid_avail_w - gap * static_cast<float>(cols - 1)) / static_cast<float>(cols));
            const float tw = std::max(96.0f, card_w - 12.0f);
            const float th = std::round(tw * 0.76f);

            std::vector<WidgetPtr> cards;
            cards.reserve(filtered.size());

            for (size_t i = 0; i < filtered.size(); ++i) {
                const auto& p = st.photos[filtered[i]];
                // Use ONLY cached lightweight thumbnail in grid (never block UI decoding full-res 4K files!)
                const std::string& preview_path = p.thumb_path;
                std::string meta = p.file_size;
                if (p.width > 0 && p.height > 0) {
                    meta = std::to_string(p.width) + "×" + std::to_string(p.height) + " • " + p.file_size;
                }

                cards.push_back(gestureDetector({
                    .child = container({
                        .color = card_bg,
                        .border_radius = BorderRadius::circular(14.0f),
                        .border = Border(card_bd, 1.0f),
                        .width = StyleValue::point(card_w),
                        .padding = StyleInsets::all(6.0f),
                        .child = column({
                            .gap = 6.0f,
                            .width = StyleValue::percent(100.0f),
                            .children = {
                                gfx::photoThumbCanvas(preview_path, tw, th, 10.0f, p.is_favorite, false, anim_time_, theme),
                                column({
                                    .gap = 1.0f,
                                    .padding = StyleInsets::symmetric(0.0f, 3.0f),
                                    .children = {
                                        makeEllipsisText(p.title, {
                                            .color = theme.text,
                                            .font_size = 12.0f,
                                            .font_weight = FontWeight::Medium,
                                        }),
                                        makeEllipsisText(meta, {
                                            .color = theme.disabled_text,
                                            .font_size = 10.0f,
                                        }),
                                    },
                                }),
                            },
                        }),
                    }),
                    .on_tap = [this, i]() {
                        photo_anim_dir_ = 1.0f;
                        photo_anim_p_   = 0.0f;
                        confirm_delete_ = false;
                        if (cubit_) cubit_->openViewer(static_cast<int>(i));
                    },
                }));
            }

            items.push_back(wrap({
                .gap = 12.0f,
                .width = StyleValue::percent(100.0f),
                .children = std::move(cards),
            }));
        }

        return scrollView({
            .child = container({
                .width = StyleValue::percent(100.0f),
                .padding = StyleInsets::only(6.0f, 16.0f, 22.0f, 12.0f),
                .child = column({
                    .gap = 12.0f,
                    .width = StyleValue::percent(100.0f),
                    .children = std::move(items),
                }),
            }),
        });
    }

    // ── Full Lightbox Viewer with Spring Zoom/Pan/Rotate, Info Card & Filmstrip ──

    WidgetPtr buildLightboxView(const GalleryState& st, const std::vector<size_t>& filtered,
                                int active_vidx, const PhotoItem& photo, const ThemeData& theme) {
        const bool dark = theme.is_dark;
        const Color card_bg = dark ? 0x88101520 : 0xD8FFFFFF;
        const Color card_bd = dark ? 0x24FFFFFF : 0x1A000000;

        // Interactive GPU viewport (wheel zoom, drag pan, double-tap zoom)
        GestureDetectorProps vp_gp;
        vp_gp.hit_test_behavior = HitTestBehavior::Opaque;
        vp_gp.child = gfx::lightboxViewportCanvas(
            photo.path, smooth_zoom_, smooth_pan_x_, smooth_pan_y_,
            smooth_rot_, st.flipped_h, photo_anim_p_, photo_anim_dir_, theme);
        vp_gp.on_scroll = [this](float, float dy) {
            if (!cubit_) return;
            cubit_->zoomBy(dy < 0.0f ? 1.15f : 0.87f);
        };
        vp_gp.on_pan_update = [this](const DragUpdateDetails& d) {
            if (cubit_) cubit_->panBy(d.delta.x, d.delta.y);
        };
        vp_gp.on_double_tap = [this, z = st.zoom_level]() {
            if (!cubit_) return;
            if (z > 1.2f) cubit_->resetTransform();
            else          cubit_->zoomBy(2.2f);
        };

        std::vector<WidgetPtr> stage_layers;
        stage_layers.push_back(std::make_shared<GestureDetector>(vp_gp));

        // Floating Prev / Next buttons
        if (filtered.size() > 1) {
            stage_layers.push_back(positioned({
                .child = gestureDetector({
                    .child = container({
                        .color = dark ? 0x70000000 : 0xB8FFFFFF,
                        .border_radius = BorderRadius::circular(20.0f),
                        .border = Border(card_bd, 1.0f),
                        .align = Alignment::Center,
                        .width = 40_px,
                        .height = 40_px,
                        .child = gfx::backGlyph(theme.text, 16.0f),
                    }),
                    .on_tap = [this]() {
                        photo_anim_dir_ = -1.0f;
                        photo_anim_p_   = 0.0f;
                        confirm_delete_ = false;
                        if (cubit_) cubit_->prevPhoto();
                    },
                }),
                .top = StyleValue::percent(46.0f),
                .left = 14_px,
            }));

            stage_layers.push_back(positioned({
                .child = gestureDetector({
                    .child = container({
                        .color = dark ? 0x70000000 : 0xB8FFFFFF,
                        .border_radius = BorderRadius::circular(20.0f),
                        .border = Border(card_bd, 1.0f),
                        .align = Alignment::Center,
                        .width = 40_px,
                        .height = 40_px,
                        .child = gfx::chevronRightGlyph(theme.text, 16.0f),
                    }),
                    .on_tap = [this]() {
                        photo_anim_dir_ = 1.0f;
                        photo_anim_p_   = 0.0f;
                        confirm_delete_ = false;
                        if (cubit_) cubit_->nextPhoto();
                    },
                }),
                .top = StyleValue::percent(46.0f),
                .right = 14_px,
            }));
        }

        // Inline Delete Confirmation Banner
        if (confirm_delete_) {
            stage_layers.push_back(positioned({
                .child = container({
                    .color = card_bg,
                    .border_radius = BorderRadius::circular(12.0f),
                    .border = Border(0x88EF4444, 1.0f),
                    .padding = StyleInsets::symmetric(8.0f, 14.0f),
                    .child = row({
                        .align_items = Align::Center,
                        .gap = 10.0f,
                        .children = {
                            text("Delete this photo permanently?", {.color = 0xFFEF4444, .font_size = 12.0f, .font_weight = FontWeight::Bold}),
                            gestureDetector({
                                .child = container({
                                    .color = 0xFFEF4444,
                                    .border_radius = BorderRadius::circular(8.0f),
                                    .padding = StyleInsets::symmetric(4.0f, 10.0f),
                                    .child = text("Delete", {.color = 0xFFFFFFFF, .font_size = 11.5f, .font_weight = FontWeight::Bold}),
                                }),
                                .on_tap = [this, path = photo.path]() {
                                    confirm_delete_ = false;
                                    if (cubit_) cubit_->deletePhotoByPath(path);
                                },
                            }),
                            gestureDetector({
                                .child = container({
                                    .color = dark ? 0x1AFFFFFF : 0x10000000,
                                    .border_radius = BorderRadius::circular(8.0f),
                                    .padding = StyleInsets::symmetric(4.0f, 10.0f),
                                    .child = text("Cancel", {.color = theme.text, .font_size = 11.5f}),
                                }),
                                .on_tap = [this]() { setState([this]() { confirm_delete_ = false; }); },
                            }),
                        },
                    }),
                }),
                .top = 12_px,
                .right = 18_px,
            }));
        }

        // Optional Photo Info Glass Card
        if (st.show_info_panel) {
            std::string dims = (photo.width > 0 && photo.height > 0)
                                   ? (std::to_string(photo.width) + " × " + std::to_string(photo.height) + " px")
                                   : "Unknown";
            auto infoRow = [&](const char* k, const std::string& v) -> WidgetPtr {
                return row({
                    .justify_content = Justify::SpaceBetween,
                    .gap = 10.0f,
                    .width = StyleValue::percent(100.0f),
                    .children = {
                        text(k, {.color = theme.disabled_text, .font_size = 11.0f}),
                        expanded({
                            .child = makeEllipsisText(v, {.color = theme.text, .font_size = 11.0f, .font_weight = FontWeight::Medium}, TextAlign::End),
                        }),
                    },
                });
            };
            stage_layers.push_back(positioned({
                .child = container({
                    .color = card_bg,
                    .border_radius = BorderRadius::circular(14.0f),
                    .border = Border(card_bd, 1.0f),
                    .width = 270_px,
                    .padding = StyleInsets::symmetric(12.0f, 14.0f),
                    .child = column({
                        .gap = 6.0f,
                        .width = StyleValue::percent(100.0f),
                        .children = {
                            text("PHOTO DETAILS", {.color = theme.disabled_text, .font_size = 10.0f, .font_weight = FontWeight::Bold}),
                            infoRow("Title", photo.title),
                            infoRow("Dimensions", dims),
                            infoRow("Format", photo.extension),
                            infoRow("Size", photo.file_size),
                            infoRow("Modified", photo.modified_date),
                            infoRow("Album", photo.folder_name),
                            infoRow("Path", photo.path),
                        },
                    }),
                }),
                .right = 18_px,
                .bottom = 14_px,
            }));
        }

        WidgetPtr stage = expanded({
            .child = Stack{
                .fit = StackFit::Expand,
                .width = StyleValue::percent(100.0f),
                .height = StyleValue::percent(100.0f),
                .children = std::move(stage_layers),
            },
        });

        // Bottom Filmstrip Quick-Jump Strip (window of up to 11 thumbnails around active photo)
        std::vector<WidgetPtr> strip_thumbs;
        const int n = static_cast<int>(filtered.size());
        const int start_i = std::max(0, active_vidx - 5);
        const int end_i   = std::min(n, start_i + 11);
        for (int i = start_i; i < end_i; ++i) {
            const auto& p = st.photos[filtered[static_cast<size_t>(i)]];
            const bool is_cur = (i == active_vidx);
            const std::string& pth = p.thumb_path.empty() ? p.path : p.thumb_path;
            strip_thumbs.push_back(gestureDetector({
                .child = gfx::photoThumbCanvas(pth, is_cur ? 64.0f : 52.0f, is_cur ? 48.0f : 42.0f,
                                               8.0f, false, is_cur, anim_time_, theme),
                .on_tap = [this, i, active_vidx]() {
                    photo_anim_dir_ = (i >= active_vidx) ? 1.0f : -1.0f;
                    photo_anim_p_   = 0.0f;
                    confirm_delete_ = false;
                    if (cubit_) cubit_->openViewer(i);
                },
            }));
        }

        WidgetPtr filmstrip = container({
            .align = Alignment::Center,
            .width = StyleValue::percent(100.0f),
            .padding = StyleInsets::only(6.0f, 14.0f, 12.0f, 14.0f),
            .child = container({
                .color = card_bg,
                .border_radius = BorderRadius::circular(14.0f),
                .border = Border(card_bd, 1.0f),
                .padding = StyleInsets::symmetric(6.0f, 10.0f),
                .child = row({
                    .align_items = Align::Center,
                    .gap = 6.0f,
                    .children = std::move(strip_thumbs),
                }),
            }),
        });

        return column({
            .width = StyleValue::percent(100.0f),
            .height = StyleValue::percent(100.0f),
            .children = {stage, filmstrip},
        });
    }

    // ── Helpers ──

    GlobalMenuState currentMenuState() const {
        GlobalMenuState s;
        s.show_sidebar = show_sidebar_;
        s.slideshow    = cubit_ ? cubit_->state().slideshow_active : false;
        s.show_info    = cubit_ ? cubit_->state().show_info_panel : false;
        s.theme_mode   = theme_mode_;
        return s;
    }

    void toggleSidebar() {
        setState([this]() { show_sidebar_ = !show_sidebar_; });
        menu_exporter_.sync_state(currentMenuState());
    }

    void toggleSearch() {
        setState([this]() { search_open_ = !search_open_; });
        if (!search_open_ && cubit_) cubit_->setSearchQuery("");
    }

    void triggerOpenPhotos() {
        openImagesDialog([this](std::vector<std::string> files) {
            if (!files.empty() && cubit_) {
                cubit_->enqueueAddPaths(std::move(files), true);
            }
        });
    }

    void triggerAddFolder() {
        openFolderDialog([this](std::string folder) {
            if (!folder.empty() && cubit_) {
                cubit_->enqueueAddPaths({std::move(folder)}, false);
            }
        });
    }

    void processMenuActions() {
        auto actions = menu_exporter_.take_pending_actions();
        for (auto act : actions) {
            switch (act) {
                case GlobalMenuAction::OpenPhotos:     triggerOpenPhotos(); break;
                case GlobalMenuAction::AddFolder:      triggerAddFolder(); break;
                case GlobalMenuAction::RefreshLibrary: if (cubit_) cubit_->rescanLibrary(); break;
                case GlobalMenuAction::QuitApp:
                    if (App::instance()) App::instance()->quit();
                    break;
                case GlobalMenuAction::ToggleSidebar:   toggleSidebar(); break;
                case GlobalMenuAction::ToggleSlideshow: if (cubit_) cubit_->toggleSlideshow(); break;
                case GlobalMenuAction::ToggleInfo:      if (cubit_) cubit_->toggleInfoPanel(); break;
                case GlobalMenuAction::ThemeSystem:
                    theme_mode_ = 0;
                    ThemeManager::setMode(ThemeMode::System);
                    menu_exporter_.sync_state(currentMenuState());
                    break;
                case GlobalMenuAction::ThemeLight:
                    theme_mode_ = 1;
                    ThemeManager::setMode(ThemeMode::Light);
                    menu_exporter_.sync_state(currentMenuState());
                    break;
                case GlobalMenuAction::ThemeDark:
                    theme_mode_ = 2;
                    ThemeManager::setMode(ThemeMode::Dark);
                    menu_exporter_.sync_state(currentMenuState());
                    break;
                case GlobalMenuAction::ThemeLive:
                    theme_mode_ = 3;
                    ThemeManager::setMode(ThemeMode::Live);
                    menu_exporter_.sync_state(currentMenuState());
                    break;
                default: break;
            }
        }
    }

    // ── State Members ──
    GalleryCubit* cubit_ = nullptr;
    std::chrono::steady_clock::time_point last_tick_{};
    double anim_time_ = 0.0;
    SlotId key_slot_  = 0;
    SlotId text_slot_ = 0;
    size_t frame_cb_  = 0;

    // Sidebar spring
    bool  show_sidebar_ = true;
    float sidebar_pos_  = 1.0f;
    float sidebar_vel_  = 0.0f;

    // Lightbox 60fps smooth spring transforms
    float smooth_zoom_       = 1.0f;
    float smooth_pan_x_      = 0.0f;
    float smooth_pan_y_      = 0.0f;
    float smooth_rot_        = 0.0f;
    float photo_anim_p_      = 1.0f;
    float photo_anim_dir_    = 1.0f;
    float slideshow_elapsed_ = 0.0f;

    bool  search_open_       = false;
    bool  confirm_delete_    = false;
    int   theme_mode_        = 0;
    float thumb_drain_accum_ = 0.0f;
    float blink_accum_       = 0.0f;
    float last_win_w_        = 1140.0f;

    GlobalMenuExporter menu_exporter_;
};

} // namespace

std::unique_ptr<State> GalleryApp::createState() {
    return std::make_unique<GalleryAppState>();
}

} // namespace vgallery
