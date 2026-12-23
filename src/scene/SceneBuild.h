// Turns the evaluation of a view layer into a Scene.
#pragma once
#include "../../eval/Stream.h"
#include "Scene.h"

namespace brw {

// `file` is the copy written by the evaluation. Settings, node trees and images are read from there.
Scene buildScene(std::shared_ptr<BlendFile> file, stream::Reader &r);

}  // namespace brw
