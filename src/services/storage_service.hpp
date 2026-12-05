#pragma once
/// @file storage_service.hpp
/// @brief Non-blocking photo library scanner, Skia thumbnail cache, and persistent favorites store.

#include "models/photo_item.hpp"

#include <string>
#include <unordered_set>
#include <vector>

namespace vgallery {

struct ThumbnailResult {
    std::string thumb_path;
    int width  = 0;
    int height = 0;
};

class StorageService {
public:
    static std::vector<PhotoItem> scanPhotosMetadata(
        const std::vector<std::string>& extra_dirs = {},
        size_t max_photos = 240);

    static std::string getThumbnailCacheDir();
    static ThumbnailResult getOrCreateThumbnail(const std::string& original_path);

    static std::unordered_set<std::string> loadFavorites();
    static void saveFavorites(const std::unordered_set<std::string>& favs);

    static bool deletePhotoFile(const std::string& path);
};

} // namespace vgallery

