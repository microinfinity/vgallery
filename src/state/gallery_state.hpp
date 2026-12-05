#pragma once
/// @file gallery_state.hpp
/// @brief Reactive Cubit state for VAXP Gallery (Grid, Lightbox, Zoom/Rotate/Flip, Slideshow, Albums).

#include "models/photo_item.hpp"

#include <optional>
#include <string>
#include <vector>

namespace vgallery {

struct GalleryState {
    std::vector<PhotoItem>   photos;
    std::vector<std::string> custom_dirs;
    std::string              selected_album = "All Photos"; // "All Photos", "Favorites", or folder name
    std::string              search_query;
    std::optional<int>       active_viewer_index = std::nullopt; // index into filteredPhotos()

    // Viewer transform state (animated smoothly by 60fps spring engine in UI)
    float zoom_level       = 1.0f;
    float pan_x            = 0.0f;
    float pan_y            = 0.0f;
    float rotation_deg     = 0.0f; // 0, 90, 180, 270, ...
    bool  flipped_h        = false;
    bool  slideshow_active = false;
    bool  show_info_panel  = false;

    // Grid & status
    float       thumb_size     = 176.0f;
    bool        is_scanning    = true;
    std::string status_message = "Scanning photo library...";
    int         scan_version   = 0;

    bool operator==(const GalleryState& other) const = default;

    [[nodiscard]] std::vector<size_t> filteredIndices() const;
    [[nodiscard]] std::vector<std::string> albumNames() const;
};

} // namespace vgallery

