// Remembers an animation that is being rendered, so that it can go on after it was cancelled or the program ended.
#pragma once
#include <deque>
#include <optional>
#include <string>

#include "RenderJob.h"

namespace brw {

// `folder` keeps one record for each .blend file. All of these are quiet about errors: without a record, an animation
// goes on with the current settings.
void saveJob(const std::string &folder, const RenderRequest &request);
std::optional<RenderRequest> loadJob(const std::string &folder, const std::string &file);
void removeJob(const std::string &folder, const std::string &file);

// One pending render per selected .blend. first advances after a successful write.
using RenderQueue = std::deque<RenderRequest>;
void queueBlendFile(RenderQueue &queue, const std::string &path);
bool saveQueue(const std::string &path, const RenderQueue &queue);
RenderQueue loadQueue(const std::string &path);

// Frames of an animation that are finished, out of all of them. Files from before RenderRequest::started do not count.
struct FrameCount { int finished = 0, total = 0; };
FrameCount countFrames(const RenderRequest &request);

}  // namespace brw
