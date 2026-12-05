/// @file storage_service.cpp
/// @brief Non-blocking filesystem photo scanner, Skia thumbnail cache, and favorites store.

#include "services/storage_service.hpp"

#include <include/core/SkCanvas.h>
#include <include/core/SkData.h>
#include <include/core/SkEncodedImageFormat.h>
#include <include/core/SkImage.h>
#include <include/core/SkPaint.h>
#include <include/core/SkSamplingOptions.h>
#include <include/core/SkSurface.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <unordered_set>

namespace fs = std::filesystem;

namespace vgallery {

namespace {

std::string getConfigDir() {
    const char* home = std::getenv("HOME");
    std::string dir = (home && home[0]) ? (std::string(home) + "/.config/vaxp-gallery") : "/tmp/vaxp-gallery";
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir;
}

std::string formatModTime(const fs::file_time_type& ft, uint64_t& out_epoch) {
    auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        ft - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
    std::time_t tt = std::chrono::system_clock::to_time_t(sctp);
    out_epoch = (tt > 0) ? static_cast<uint64_t>(tt) : 0;
    std::tm tm_val{};
    localtime_r(&tt, &tm_val);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tm_val);
    return buf;
}

} // namespace

std::string StorageService::getThumbnailCacheDir() {
    const char* home = std::getenv("HOME");
    std::string dir = (home && home[0])
                          ? (std::string(home) + "/.cache/vaxp-gallery/thumbnails")
                          : "/tmp/vaxp-gallery-thumbs";
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir;
}

std::unordered_set<std::string> StorageService::loadFavorites() {
    std::unordered_set<std::string> favs;
    std::ifstream ifs(getConfigDir() + "/favorites.txt");
    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty()) favs.insert(line);
    }
    return favs;
}

void StorageService::saveFavorites(const std::unordered_set<std::string>& favs) {
    std::ofstream ofs(getConfigDir() + "/favorites.txt", std::ios::trunc);
    if (!ofs.is_open()) return;
    for (const auto& p : favs) {
        ofs << p << "\n";
    }
}

bool StorageService::deletePhotoFile(const std::string& path) {
    std::error_code ec;
    if (!fs::exists(path, ec)) return false;
    return fs::remove(path, ec) && !ec;
}

ThumbnailResult StorageService::getOrCreateThumbnail(const std::string& original_path) {
    ThumbnailResult res;
    try {
        size_t path_hash = std::hash<std::string>{}(original_path);
        fs::path thumb_path = fs::path(getThumbnailCacheDir()) / ("thumb_" + std::to_string(path_hash) + ".jpg");

        std::error_code ec;
        bool has_cached = fs::exists(thumb_path, ec) && fs::file_size(thumb_path, ec) > 0;

        auto data = SkData::MakeFromFileName(original_path.c_str());
        if (!data) {
            res.thumb_path = has_cached ? thumb_path.string() : original_path;
            return res;
        }
        auto orig_img = SkImage::MakeFromEncoded(data);
        if (!orig_img) {
            res.thumb_path = has_cached ? thumb_path.string() : original_path;
            return res;
        }

        res.width  = orig_img->width();
        res.height = orig_img->height();
        if (has_cached) {
            res.thumb_path = thumb_path.string();
            return res;
        }

        if (res.width <= 0 || res.height <= 0) {
            res.thumb_path = original_path;
            return res;
        }

        float scale = std::min(1.0f, 340.0f / static_cast<float>(std::max(res.width, res.height)));
        int dst_w = std::max(1, static_cast<int>(res.width * scale));
        int dst_h = std::max(1, static_cast<int>(res.height * scale));

        auto surface = SkSurface::MakeRasterN32Premul(dst_w, dst_h);
        if (!surface) {
            res.thumb_path = original_path;
            return res;
        }

        SkCanvas* canvas = surface->getCanvas();
        SkPaint paint;
        SkSamplingOptions sampling(SkFilterMode::kLinear, SkMipmapMode::kLinear);
        canvas->drawImageRect(orig_img, SkRect::MakeWH(static_cast<float>(dst_w), static_cast<float>(dst_h)),
                              sampling, &paint);

        auto snap = surface->makeImageSnapshot();
        if (!snap) {
            res.thumb_path = original_path;
            return res;
        }
        auto encoded = snap->encodeToData(SkEncodedImageFormat::kJPEG, 82);
        if (!encoded) {
            res.thumb_path = original_path;
            return res;
        }

        std::ofstream ofs(thumb_path, std::ios::binary);
        if (ofs.is_open()) {
            ofs.write(reinterpret_cast<const char*>(encoded->data()),
                      static_cast<std::streamsize>(encoded->size()));
            ofs.close();
            res.thumb_path = thumb_path.string();
            return res;
        }
        res.thumb_path = original_path;
        return res;
    } catch (...) {
        res.thumb_path = original_path;
        return res;
    }
}

std::vector<PhotoItem> StorageService::scanPhotosMetadata(const std::vector<std::string>& extra_dirs,
                                                          size_t max_photos) {
    std::vector<PhotoItem> found;
    std::vector<std::string> search_dirs = extra_dirs;

    if (const char* home = std::getenv("HOME")) {
        std::string h(home);
        search_dirs.push_back(h + "/Pictures");
        search_dirs.push_back(h + "/Downloads");
    }

    const std::string cache_dir = getThumbnailCacheDir();
    const auto favs = loadFavorites();
    std::unordered_set<std::string> seen;
    int seq = 1;

    auto addFile = [&](const fs::path& fp) {
        if (found.size() >= max_photos) return;
        std::error_code ec;
        if (!fs::is_regular_file(fp, ec)) return;
        std::string ext = fp.extension().string();
        if (!isImageExtension(ext)) return;

        std::string full_path = fp.string();
        if (!seen.insert(full_path).second) return;

        PhotoItem item;
        item.id          = "p_" + std::to_string(seq++);
        item.title       = fp.stem().string();
        item.path        = full_path;
        item.folder_name = fp.parent_path().filename().string();
        if (item.folder_name.empty()) item.folder_name = "Photos";
        item.extension   = ext;
        if (!item.extension.empty() && item.extension[0] == '.') {
            item.extension.erase(0, 1);
            for (char& c : item.extension) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }

        auto fsz = fs::file_size(fp, ec);
        item.size_bytes = ec ? 0 : static_cast<uint64_t>(fsz);
        item.file_size  = formatFileSize(item.size_bytes);

        auto ft = fs::last_write_time(fp, ec);
        if (!ec) {
            item.modified_date = formatModTime(ft, item.mtime_epoch);
        }

        item.is_favorite = (favs.find(full_path) != favs.end());

        size_t h = std::hash<std::string>{}(full_path);
        fs::path cached = fs::path(cache_dir) / ("thumb_" + std::to_string(h) + ".jpg");
        if (fs::exists(cached, ec) && fs::file_size(cached, ec) > 0) {
            item.thumb_path = cached.string();
        }
        found.push_back(std::move(item));
    };

    for (const auto& entry_str : search_dirs) {
        std::error_code ec;
        fs::path p(entry_str);
        if (!fs::exists(p, ec)) continue;
        if (fs::is_regular_file(p, ec)) {
            addFile(p);
            continue;
        }
        if (!fs::is_directory(p, ec)) continue;

        fs::recursive_directory_iterator it(p, fs::directory_options::skip_permission_denied, ec);
        fs::recursive_directory_iterator end;
        while (!ec && it != end && found.size() < max_photos) {
            if (it.depth() > 2) {
                it.disable_recursion_pending();
            }
            if (it->is_regular_file(ec)) {
                addFile(it->path());
            }
            it.increment(ec);
        }
    }

    // Sort newest first
    std::sort(found.begin(), found.end(), [](const PhotoItem& a, const PhotoItem& b) {
        return a.mtime_epoch > b.mtime_epoch;
    });
    return found;
}

} // namespace vgallery

