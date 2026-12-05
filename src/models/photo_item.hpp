#pragma once
/// @file photo_item.hpp
/// @brief PhotoItem data model and image format utilities for VAXP Gallery.

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <string>

namespace vgallery {

struct PhotoItem {
    std::string id;
    std::string title;
    std::string path;
    std::string thumb_path;
    std::string folder_name;
    std::string file_size;
    std::string modified_date;
    std::string extension;
    uint64_t    mtime_epoch = 0;
    uint64_t    size_bytes  = 0;
    int         width       = 0;
    int         height      = 0;
    bool        is_favorite = false;

    bool operator==(const PhotoItem& other) const = default;
};

inline std::string formatFileSize(uint64_t bytes) {
    char buf[32];
    if (bytes >= 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.2f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
        return buf;
    }
    if (bytes >= 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
        return buf;
    }
    return std::to_string(bytes) + " B";
}

inline bool isImageExtension(const std::string& ext) {
    std::string lower = ext;
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return lower == ".png" || lower == ".jpg" || lower == ".jpeg" ||
           lower == ".webp" || lower == ".bmp" || lower == ".gif";
}

} // namespace vgallery

