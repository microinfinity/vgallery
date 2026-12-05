#pragma once
/// @file native_file_dialog.hpp
/// @brief Asynchronous native OS image & folder picker via XDG Desktop Portal (D-Bus)
///        with automatic zenity / kdialog fallback.

#include <functional>
#include <string>
#include <vector>

namespace vgallery {

void openImagesDialog(std::function<void(std::vector<std::string>)> on_done);
void openFolderDialog(std::function<void(std::string)> on_done);

} // namespace vgallery

