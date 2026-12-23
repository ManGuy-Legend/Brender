// Finds, downloads and starts newer versions of the program.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace brw {

// A release holds update.txt next to its setup file, made by tools/release.ps1. The file starts with a signature of the
// rest of it, which names the version and the checksum of the setup file. Nothing is run unless both are right, so
// neither the connection nor the place the files come from has to be trusted.
class Updater {
 public:
  enum class Step { None, Checking, Current, Available, Downloading, Ready, Failed };
  struct State {
    Step step = Step::None;
    std::string version, notes, error;  // Of the newer version.
    float progress = 0;                 // Of the download.
    bool asked = false;                 // The user started the check, so tell them about any result.
  };

  explicit Updater(std::function<void()> changed);  // Called on other threads.
  ~Updater();
  State state() const;
  void check(bool asked);
  void download();
  // Starts the setup file, which waits for this program to end and opens it again, with `file` if there is one.
  bool install(const std::string &file, std::string &error);

  static const char *version();
  static bool isInstalled();  // Not unpacked from the portable zip, which cannot be replaced by the setup file.
  static const char *page();  // Where the releases are.

 private:
  struct Shared;
  std::shared_ptr<Shared> shared_;  // Outlives this object as long as a thread waits for the network.
};

}  // namespace brw
