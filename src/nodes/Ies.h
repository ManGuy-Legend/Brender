// Photometric files of the IES Texture node.
#pragma once
#include <string>
#include <vector>

#include "scene/Scene.h"

namespace brw {

// Number of horizontal and vertical angles, the angles, then intensities. Empty when the text is not valid.
std::vector<vec4> parseIes(const std::string &text);

}  // namespace brw
