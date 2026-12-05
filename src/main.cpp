/// @file main.cpp
/// @brief VAXP Gallery entry point with root BlocProvider<GalleryCubit>.

#include "enki/app/app.hpp"
#include "enki/rendering/color.hpp"
#include "enki/state/bloc_provider.hpp"
#include "state/gallery_cubit.hpp"
#include "ui/gallery_app.hpp"

#include <memory>
#include <string>
#include <vector>

int main(int argc, char* argv[]) {
    std::vector<std::string> initial_paths;
    for (int i = 1; i < argc; ++i) {
        if (argv[i] && argv[i][0] != '\0') {
            initial_paths.emplace_back(argv[i]);
        }
    }

    enki::AppConfig config;
    config.title       = "Gallery";
    config.app_id      = "org.vaxp.gallery";
    config.width       = 1140;
    config.height      = 760;
    config.enable_csd  = true;
    config.enable_blur = true;
    config.clear_color = enki::Colors::Transparent;

    auto root = enki::bloc_provider<vgallery::GalleryCubit>(
        [initial_paths]() { return std::make_shared<vgallery::GalleryCubit>(initial_paths); },
        std::make_shared<vgallery::GalleryApp>());

    return enki::runApp(root, config);
}

