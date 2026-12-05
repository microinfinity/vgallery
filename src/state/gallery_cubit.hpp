#pragma once
/// @file gallery_cubit.hpp
/// @brief ENKI Cubit<GalleryState> managing library scanning, thumbnails, viewer transforms,
///        favorites persistence, album filtering, slideshow, and safe deletion.

#include "enki/state/cubit.hpp"
#include "state/gallery_state.hpp"

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace vgallery {

class GalleryCubit : public enki::Cubit<GalleryState> {
public:
    explicit GalleryCubit(std::vector<std::string> initial_paths = {});
    ~GalleryCubit() override;

    /// Must be called on the UI thread (e.g. from SchedulerBinding frame callback)
    /// to safely apply background scan & thumbnail results via emit().
    void drainPendingUpdates();

    void rescanLibrary();
    void addPaths(const std::vector<std::string>& paths, bool open_first_if_file = false);
    /// Thread-safe: can be called from background file-dialog threads.
    void enqueueAddPaths(std::vector<std::string> paths, bool open_first_if_file = false);

    // Navigation & Filtering
    void setAlbum(const std::string& album);
    void setSearchQuery(const std::string& query);
    void setThumbSize(float size);

    // Lightbox Viewer Controls
    void openViewer(int filtered_index);
    void closeViewer();
    void nextPhoto();
    void prevPhoto();
    void zoomBy(float factor);
    void resetTransform();
    void panBy(float dx, float dy);
    void rotateLeft();
    void rotateRight();
    void toggleFlipH();
    void toggleSlideshow();
    void toggleInfoPanel();

    // Photo Actions
    void toggleFavoriteByPath(const std::string& path);
    void deletePhotoByPath(const std::string& path);

private:
    struct PendingThumb {
        std::string path;
        std::string thumb_path;
        int width  = 0;
        int height = 0;
    };

    static GalleryState createInitialState();
    void startAsyncScan(std::string open_path_after = "");

    std::atomic<int> current_job_id_{0};
    std::mutex async_mu_;
    bool has_pending_scan_ = false;
    std::vector<PhotoItem> pending_scan_;
    std::string pending_open_target_;
    std::vector<PendingThumb> pending_thumbs_;
    bool has_pending_add_ = false;
    std::vector<std::string> pending_add_paths_;
    bool pending_add_open_first_ = false;
};

} // namespace vgallery

