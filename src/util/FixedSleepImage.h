#pragma once

#include <string>

// The sleep image chosen to be shown on every sleep, kept as the path of the image: choosing one
// moves or renames nothing.
namespace fixed_sleep_image {

// The chosen image's path, or empty when none is chosen or the chosen file is gone.
std::string path();

// Chooses the image at `imagePath`; an empty path chooses none.
bool setPath(const std::string& imagePath);

}  // namespace fixed_sleep_image
