/// @file gallery_cubit.cpp
/// @brief Implementation of GalleryCubit and GalleryState filtering helpers.

#include "state/gallery_cubit.hpp"
#include "services/storage_service.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <set>
#include <thread>
#include <unordered_set>

namespace vgallery {

namespace {

std::string toLowerCopy(const std::string& s) {
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

} // namespace

std::vector<size_t> GalleryState::filteredIndices() const {
    std::vector<size_t> out;
    const std::string q = toLowerCopy(search_query);
    for (size_t i = 0; i < photos.size(); ++i) {
        const auto& p = photos[i];
        if (selected_album == "Favorites") {
            if (!p.is_favorite) continue;
        } else if (selected_album != "All Photos") {
            if (p.folder_name != selected_album) continue;
        }
        if (!q.empty()) {
            if (toLowerCopy(p.title).find(q) == std::string::npos &&
                toLowerCopy(p.folder_name).find(q) == std::string::npos) {
                continue;
            }
        }
        out.push_back(i);
    }
    return out;
}

std::vector<std::string> GalleryState::albumNames() const {
    std::set<std::string> unique_folders;
    for (const auto& p : photos) {
        if (!p.folder_name.empty()) unique_folders.insert(p.folder_name);
    }
    std::vector<std::string> list = {"All Photos", "Favorites"};
    for (const auto& f : unique_folders) {
        if (f != "All Photos" && f != "Favorites") list.push_back(f);
    }
    return list;
}

GalleryCubit::GalleryCubit(std::vector<std::string> initial_paths)
    : enki::Cubit<GalleryState>(createInitialState()) {
    if (!initial_paths.empty()) {
        addPaths(initial_paths, true);
    } else {
        rescanLibrary();
    }
}

GalleryCubit::~GalleryCubit() {
    current_job_id_++;
}

GalleryState GalleryCubit::createInitialState() {
    GalleryState s;
    s.selected_album = "All Photos";
    s.is_scanning    = true;
    s.status_message = "Scanning photo library...";
    return s;
}

void GalleryCubit::rescanLibrary() {
    auto s = state();
    s.is_scanning    = true;
    s.status_message = "Scanning photo library...";
    s.scan_version++;
    emit(s);
    startAsyncScan();
}

void GalleryCubit::addPaths(const std::vector<std::string>& paths, bool open_first_if_file) {
    auto s = state();
    std::string open_target;
    std::error_code ec;
    for (const auto& p : paths) {
        if (p.empty()) continue;
        if (open_first_if_file && open_target.empty() && std::filesystem::is_regular_file(p, ec)) {
            open_target = p;
        }
        if (std::find(s.custom_dirs.begin(), s.custom_dirs.end(), p) == s.custom_dirs.end()) {
            s.custom_dirs.push_back(p);
        }
    }
    s.is_scanning    = true;
    s.status_message = "Importing photos...";
    s.scan_version++;
    emit(s);
    startAsyncScan(std::move(open_target));
}

void GalleryCubit::enqueueAddPaths(std::vector<std::string> paths, bool open_first_if_file) {
    if (paths.empty()) return;
    std::lock_guard<std::mutex> lk(async_mu_);
    for (auto& p : paths) pending_add_paths_.push_back(std::move(p));
    pending_add_open_first_ = pending_add_open_first_ || open_first_if_file;
    has_pending_add_        = true;
}

void GalleryCubit::drainPendingUpdates() {
    // 1. Handle any paths queued from background file-picker threads
    std::vector<std::string> queued_add;
    bool open_first = false;
    {
        std::lock_guard<std::mutex> lk(async_mu_);
        if (has_pending_add_) {
            queued_add.swap(pending_add_paths_);
            open_first       = pending_add_open_first_;
            has_pending_add_ = false;
            pending_add_open_first_ = false;
        }
    }
    if (!queued_add.empty()) {
        addPaths(queued_add, open_first);
    }

    // 2. Drain scanned metadata & thumbnail results onto UI thread
    bool got_scan = false;
    std::vector<PhotoItem> scanned;
    std::string open_target;
    std::vector<PendingThumb> thumbs;
    {
        std::lock_guard<std::mutex> lk(async_mu_);
        if (has_pending_scan_) {
            scanned.swap(pending_scan_);
            open_target.swap(pending_open_target_);
            has_pending_scan_ = false;
            got_scan = true;
        }
        if (!pending_thumbs_.empty()) {
            thumbs.swap(pending_thumbs_);
        }
    }

    if (!got_scan && thumbs.empty()) return;

    auto s = state();
    bool changed = false;

    if (got_scan) {
        s.photos         = std::move(scanned);
        s.is_scanning    = false;
        s.status_message = std::to_string(s.photos.size()) + " photos ready";
        s.scan_version++;
        if (!open_target.empty()) {
            s.selected_album = "All Photos";
            auto idxs = s.filteredIndices();
            for (size_t i = 0; i < idxs.size(); ++i) {
                if (s.photos[idxs[i]].path == open_target) {
                    s.active_viewer_index = static_cast<int>(i);
                    break;
                }
            }
        }
        changed = true;
    }

    if (!thumbs.empty()) {
        for (const auto& t : thumbs) {
            for (auto& p : s.photos) {
                if (p.path == t.path) {
                    if (!t.thumb_path.empty() && p.thumb_path != t.thumb_path) {
                        p.thumb_path = t.thumb_path;
                        changed = true;
                    }
                    if (t.width > 0 && (p.width != t.width || p.height != t.height)) {
                        p.width  = t.width;
                        p.height = t.height;
                        changed  = true;
                    }
                    break;
                }
            }
        }
    }

    if (changed) emit(s);
}

void GalleryCubit::startAsyncScan(std::string open_path_after) {
    int job = ++current_job_id_;
    std::vector<std::string> extra = state().custom_dirs;

    std::thread([this, job, extra = std::move(extra), open_target = std::move(open_path_after)]() {
        auto scanned = StorageService::scanPhotosMetadata(extra, 240);
        if (job != current_job_id_.load()) return;

        {
            std::lock_guard<std::mutex> lk(async_mu_);
            pending_scan_        = scanned;
            pending_open_target_ = open_target;
            has_pending_scan_    = true;
        }

        // Generate Skia thumbnails & read exact pixel dimensions asynchronously
        for (size_t i = 0; i < scanned.size(); ++i) {
            if (job != current_job_id_.load()) return;
            auto tr = StorageService::getOrCreateThumbnail(scanned[i].path);
            if (job != current_job_id_.load()) return;

            std::lock_guard<std::mutex> lk(async_mu_);
            pending_thumbs_.push_back(PendingThumb{
                scanned[i].path,
                std::move(tr.thumb_path),
                tr.width,
                tr.height,
            });
        }
    }).detach();
}

void GalleryCubit::setAlbum(const std::string& album) {
    auto s = state();
    s.selected_album      = album;
    s.active_viewer_index = std::nullopt;
    s.slideshow_active    = false;
    emit(s);
}

void GalleryCubit::setSearchQuery(const std::string& query) {
    auto s = state();
    s.search_query        = query;
    s.active_viewer_index = std::nullopt;
    emit(s);
}

void GalleryCubit::setThumbSize(float size) {
    auto s = state();
    s.thumb_size = std::clamp(size, 124.0f, 260.0f);
    emit(s);
}

void GalleryCubit::openViewer(int filtered_index) {
    auto s = state();
    auto idxs = s.filteredIndices();
    if (filtered_index < 0 || filtered_index >= static_cast<int>(idxs.size())) return;
    s.active_viewer_index = filtered_index;
    s.zoom_level          = 1.0f;
    s.pan_x               = 0.0f;
    s.pan_y               = 0.0f;
    s.rotation_deg        = 0.0f;
    s.flipped_h           = false;
    s.slideshow_active    = false;
    emit(s);
}

void GalleryCubit::closeViewer() {
    auto s = state();
    s.active_viewer_index = std::nullopt;
    s.slideshow_active    = false;
    s.zoom_level          = 1.0f;
    s.pan_x               = 0.0f;
    s.pan_y               = 0.0f;
    s.rotation_deg        = 0.0f;
    s.flipped_h           = false;
    emit(s);
}

void GalleryCubit::nextPhoto() {
    auto s = state();
    if (!s.active_viewer_index.has_value()) return;
    auto idxs = s.filteredIndices();
    if (idxs.empty()) return;
    int next = (*s.active_viewer_index + 1) % static_cast<int>(idxs.size());
    s.active_viewer_index = next;
    s.zoom_level          = 1.0f;
    s.pan_x               = 0.0f;
    s.pan_y               = 0.0f;
    s.rotation_deg        = 0.0f;
    s.flipped_h           = false;
    emit(s);
}

void GalleryCubit::prevPhoto() {
    auto s = state();
    if (!s.active_viewer_index.has_value()) return;
    auto idxs = s.filteredIndices();
    if (idxs.empty()) return;
    int n = static_cast<int>(idxs.size());
    int prev = (*s.active_viewer_index - 1 + n) % n;
    s.active_viewer_index = prev;
    s.zoom_level          = 1.0f;
    s.pan_x               = 0.0f;
    s.pan_y               = 0.0f;
    s.rotation_deg        = 0.0f;
    s.flipped_h           = false;
    emit(s);
}

void GalleryCubit::zoomBy(float factor) {
    auto s = state();
    s.zoom_level = std::clamp(s.zoom_level * factor, 0.25f, 6.0f);
    if (s.zoom_level <= 1.02f) {
        s.pan_x = 0.0f;
        s.pan_y = 0.0f;
    }
    emit(s);
}

void GalleryCubit::resetTransform() {
    auto s = state();
    s.zoom_level   = 1.0f;
    s.pan_x        = 0.0f;
    s.pan_y        = 0.0f;
    s.rotation_deg = 0.0f;
    s.flipped_h    = false;
    emit(s);
}

void GalleryCubit::panBy(float dx, float dy) {
    auto s = state();
    if (s.zoom_level <= 1.01f) return;
    s.pan_x = std::clamp(s.pan_x + dx, -1200.0f, 1200.0f);
    s.pan_y = std::clamp(s.pan_y + dy, -1200.0f, 1200.0f);
    emit(s);
}

void GalleryCubit::rotateLeft() {
    auto s = state();
    s.rotation_deg -= 90.0f;
    emit(s);
}

void GalleryCubit::rotateRight() {
    auto s = state();
    s.rotation_deg += 90.0f;
    emit(s);
}

void GalleryCubit::toggleFlipH() {
    auto s = state();
    s.flipped_h = !s.flipped_h;
    emit(s);
}

void GalleryCubit::toggleSlideshow() {
    auto s = state();
    if (!s.active_viewer_index.has_value()) {
        auto idxs = s.filteredIndices();
        if (idxs.empty()) return;
        s.active_viewer_index = 0;
        s.slideshow_active    = true;
    } else {
        s.slideshow_active = !s.slideshow_active;
    }
    emit(s);
}

void GalleryCubit::toggleInfoPanel() {
    auto s = state();
    s.show_info_panel = !s.show_info_panel;
    emit(s);
}

void GalleryCubit::toggleFavoriteByPath(const std::string& path) {
    auto s = state();
    std::unordered_set<std::string> favs;
    for (auto& p : s.photos) {
        if (p.path == path) p.is_favorite = !p.is_favorite;
        if (p.is_favorite) favs.insert(p.path);
    }
    StorageService::saveFavorites(favs);
    emit(s);
}

void GalleryCubit::deletePhotoByPath(const std::string& path) {
    if (!StorageService::deletePhotoFile(path)) return;
    auto s = state();
    s.photos.erase(
        std::remove_if(s.photos.begin(), s.photos.end(),
                       [&](const PhotoItem& p) { return p.path == path; }),
        s.photos.end());

    auto idxs = s.filteredIndices();
    if (s.active_viewer_index.has_value()) {
        if (idxs.empty()) {
            s.active_viewer_index = std::nullopt;
            s.slideshow_active    = false;
        } else if (*s.active_viewer_index >= static_cast<int>(idxs.size())) {
            s.active_viewer_index = static_cast<int>(idxs.size()) - 1;
        }
    }
    s.status_message = "Photo removed";
    emit(s);
}

} // namespace vgallery

