#pragma once
/// @file gallery_app.hpp
/// @brief VAXP Gallery — Sovereign ENKI Cubit-powered reactive photo gallery root widget.

#include "enki/tree/widget.hpp"
#include "enki/state/state.hpp"

#include <memory>
#include <string_view>

namespace vgallery {

class GalleryApp : public enki::StatefulWidget {
public:
    GalleryApp() : StatefulWidget(enki::Key::string("vgallery_root")) {}

    [[nodiscard]] std::unique_ptr<enki::State> createState() override;
    [[nodiscard]] std::string_view typeName() const override { return "GalleryApp"; }
};

} // namespace vgallery

