// Brender's window: opens a .blend file, edits its render settings and shows the render.
#include <windows.h>

#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>

#include "BUI_kit.h"
#include "RenderJob.h"
#include "SavedJob.h"
#include "Updater.h"
#include "Viewport.h"
#include "render/Images.h"

namespace fs = std::filesystem;
using namespace brw;

namespace {

BKNode *make(const char *type, BKNode *parent = nullptr)
{
  BKNode *n = BK_node_new(type);
  if (parent) {
    BK_node_add(parent, n, -1);
  }
  return n;
}

std::string timeText(double s)
{
  char b[32];
  const int cs = int(std::max(s, 0.0) * 100 + 0.5);
  snprintf(b, sizeof(b), "%02d:%02d.%02d", cs / 6000, cs / 100 % 60, cs % 100);
  return cs >= 360000 ? std::to_string(cs / 360000) + ":" + std::string(b) : b;
}

class App {
 public:
  App(std::string shaderDir, std::string colorConfig);
  ~App();
  int run(const std::string &file, bool render);
  bool screenshot(const std::string &path, const std::string &file, int w, int h);

 private:
  using Action = std::function<void()>;

  // Interface.
  void build();
  BKNode *buildMenus();
  BKNode *buildStart();
  void buildProperties(BKNode *column);
  BKNode *panel(BKNode *parent, const char *title, const char *icon, bool collapsed = false);
  BKNode *row(BKNode *panel, const char *label, BKNode *control, const char *tip);
  BKNode *number(BKNode *panel, const char *label, int *value, double min, double max, const char *tip);
  BKNode *number(BKNode *panel, const char *label, float *value, double min, double max, double step, int precision, const char *tip);
  BKNode *check(BKNode *panel, const char *label, bool *value, const char *tip);
  BKNode *choice(BKNode *panel, const char *label, int *value, std::vector<const char *> names, const char *tip);
  BKNode *button(BKNode *parent, const char *text, const char *icon, const char *tip, Action action);
  void menuButton(BKNode *parent, const char *text, std::vector<BKMenuSpec> items);
  BKMenuSpec item(const char *text, const char *icon, const char *shortcut, Action action);
  static void setItems(BKNode *dropdown, const std::vector<std::string> &items, const std::string &value);
  static void enable(BKNode *n, bool on) { BK_set_num(n, "enabled", on); }

  // State to widgets.
  void sync();
  void refresh();
  void updateLooks();

  // Actions.
  void askOpen();
  void open(const std::string &path);
  void askSave();
  void askOutput();
  void render(bool animation);
  void togglePreview();
  void schedulePreview();
  void tickPreview();
  bool afterPreview(Action action);
  void addQueue(bool range);
  void editQueue(int move);
  void updateQueue(bool persist);
  void runQueue();
  void checkQueue(const RenderState &s);
  void startQueueItem();
  void showRequest(const RenderRequest &r);
  RenderRequest request() const;
  void resume();
  void findResume();
  void cancel();
  void useFileSampling();
  void update();
  void showUpdate();
  void saveSettings();
  void message(const std::string &text, bool error = false);
  void addRecent(const std::string &path);
  void rebuildRecent();
  bool closing();

  static LRESULT CALLBACK dropProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data);

  static App *self_;
  std::string colorConfig_;
  RenderJob job_;
  Viewport view_;
  BKNode *root_ = nullptr, *start_ = nullptr, *recentBox_ = nullptr, *status_ = nullptr, *statusRight_ = nullptr;
  BKNode *fileLabel_ = nullptr, *zoomLabel_ = nullptr;
  BKNode *renderButton_ = nullptr, *animationButton_ = nullptr, *resumeButton_ = nullptr, *cancelButton_ = nullptr, *progress_ = nullptr, *samplesNode_ = nullptr;
  BKNode *thresholdNode_ = nullptr, *minSamplesNode_ = nullptr, *viewNode_ = nullptr, *lookNode_ = nullptr, *outputNode_ = nullptr;
  BKNode *warningsPanel_ = nullptr;
  BKNode *prefilterNode_ = nullptr, *temporalNode_ = nullptr;
  std::vector<BKNode *> denoiseNodes_, oidnNodes_;
  std::vector<BKNode *> needFile_;  // Usable once a file is open and nothing renders.
  BKContext *ctx_ = nullptr;
  BKWindow *window_ = nullptr;
  std::map<BKNode *, Action> onChange_, onClick_;
  std::deque<Action> actions_;  // Menu items and shortcuts; their addresses are the references.
  std::vector<Action> sync_;
  fs::path recentFile_;
  std::vector<std::string> recent_;

  // Edited values. The file's own ones are in `original_`.
  std::string file_;
  Settings original_, settings_;
  int frame_ = 1, first_ = 1, last_ = 250, step_ = 1;
  std::string output_, format_ = "png";
  bool compositor_ = true, matchLoss_ = true;
  int device_ = 1;
  bool extraPasses_ = false;
  BKNode *passNode_ = nullptr, *previewButton_ = nullptr;
  std::vector<std::string> displayedPasses_;
  std::string previewPass_;
  std::vector<BKNode *> previewInputs_, colorInputs_;
  int previewSamples_ = 32, previewScale_ = 25;
  bool live_ = false, previewJob_ = false, previewPending_ = false;
  ULONGLONG previewDue_ = 0, nextFileCheck_ = 0;
  fs::file_time_type previewWrite_{};
  Action deferred_;
  static constexpr UINT_PTR previewTimer = 0x4252;
  RenderQueue queue_;
  std::string queueFile_;
  bool queueRunning_ = false, pauseQueue_ = false;
  int queueIndex_ = 0, queueSaved_ = 0;
  BKNode *queueList_ = nullptr, *queueStart_ = nullptr, *queueEdit_ = nullptr;
  BKNode *queueUp_ = nullptr, *queueDown_ = nullptr, *queuePath_ = nullptr;
  size_t warningCount_ = 0;
  bool wasRunning_ = false;
  std::string jobFolder_;            // Records of unfinished animations.
  RenderRequest resume_;             // What Resume Animation would go on with.
  std::string resumeKey_;            // What it was found for.
  bool canResume_ = false, hasRecord_ = false, animation_ = false;
  Updater updater_;
  Updater::Step updateStep_ = Updater::Step::None;  // The last one that was told to the user.
  BKNode *updateButton_ = nullptr;
  fs::path settingsFile_;            // Of the program itself, not of renders.
  bool checkUpdates_ = true;
};

App *App::self_ = nullptr;

App::App(std::string shaderDir, std::string colorConfig)
    : colorConfig_(colorConfig), job_(std::move(shaderDir), colorConfig, [] { BK_window_wake(); }), updater_([] { BK_window_wake(); })
{
  self_ = this;
  if (const char *dir = getenv("APPDATA")) {
    recentFile_ = fs::path(dir) / "Brender" / "recent-files.txt";
    queueFile_ = (fs::path(dir) / "Brender" / "queue.txt").string();
    queue_ = loadQueue(queueFile_);
    jobFolder_ = (fs::path(dir) / "Brender" / "animations").string();
    settingsFile_ = fs::path(dir) / "Brender" / "settings.txt";
    std::ifstream settings(settingsFile_);
    for (std::string line; std::getline(settings, line);) {
      if (line == "check-updates=0") checkUpdates_ = false;
    }
    const fs::path former = fs::path(dir) / "Blender Rewrite" / "recent-files.txt";  // From before the app was renamed.
    std::error_code none;
    std::ifstream in(fs::exists(recentFile_, none) ? recentFile_ : former);
    for (std::string line; std::getline(in, line);) {
      std::error_code ec;
      if (fs::exists(line, ec)) {
        recent_.push_back(line);
      }
    }
  }
  settings_.samples = Settings::defaultSamples;
  settings_.adaptive = false;
  build();
}

App::~App()
{
  BK_window_free(window_);
  BK_context_free(ctx_);
  BK_node_free(root_);
}

// Widgets ---------------------------------------------------------------------------------------

BKNode *App::panel(BKNode *parent, const char *title, const char *icon, bool collapsed)
{
  BKNode *p = make("panel", parent);
  BK_set_str(p, "text", title);
  if (icon) {
    BK_set_str(p, "icon", icon);
  }
  if (collapsed) {
    BK_set_num(p, "collapsed", 1);
  }
  return BK_node_child(p, 0);  // The body.
}

// Blender's property split: label on the right of its column, then the control.
BKNode *App::row(BKNode *panel, const char *label, BKNode *control, const char *tip)
{
  BKNode *split = make("split", panel);
  BKNode *l = make("label", split);
  BK_set_str(l, "text", label);
  BK_set_str(l, "text_align", "right");
  BK_set_num(l, "weight", 0.4);
  BK_set_num(control, "weight", 0.6);
  BK_node_add(split, control, -1);
  if (tip) {
    BK_set_str(control, "description", tip);
  }
  return control;
}

BKNode *App::number(BKNode *panel, const char *label, int *value, double min, double max, const char *tip)
{
  BKNode *n = make("number");
  BK_set_num(n, "integer", 1);
  BK_set_num(n, "min", min);
  BK_set_num(n, "max", max);
  BK_set_num(n, "step", 1);
  BK_set_num(n, "precision", 0);
  onChange_[n] = [this, n, value] {
    *value = int(std::lround(BK_get_num(n, "value")));
    refresh();
  };
  sync_.push_back([n, value] {
    BK_set_num(n, "value", *value);
    BK_set_num(n, "default", *value);
  });
  return row(panel, label, n, tip);
}

BKNode *App::number(BKNode *panel, const char *label, float *value, double min, double max, double step, int precision, const char *tip)
{
  BKNode *n = make("number");
  BK_set_num(n, "min", min);
  BK_set_num(n, "max", max);
  BK_set_num(n, "step", step);
  BK_set_num(n, "precision", precision);
  onChange_[n] = [this, n, value] {
    *value = float(BK_get_num(n, "value"));
    refresh();
  };
  sync_.push_back([n, value] {
    BK_set_num(n, "value", *value);
    BK_set_num(n, "default", *value);
  });
  return row(panel, label, n, tip);
}

BKNode *App::check(BKNode *panel, const char *label, bool *value, const char *tip)
{
  BKNode *n = make("checkbox");
  BK_set_str(n, "label", label);
  onChange_[n] = [this, n, value] {
    *value = BK_get_num(n, "value") != 0;
    refresh();
  };
  sync_.push_back([n, value] {
    BK_set_num(n, "value", *value);
    BK_set_num(n, "default", *value);
  });
  return row(panel, "", n, tip);
}

BKNode *App::choice(BKNode *panel, const char *label, int *value, std::vector<const char *> names, const char *tip)
{
  BKNode *n = make("dropdown");
  BK_set_strs(n, "items", names.data(), int(names.size()));
  onChange_[n] = [this, n, value] {
    *value = int(BK_get_num(n, "value"));
    refresh();
  };
  sync_.push_back([n, value] {
    BK_set_num(n, "value", *value);
    BK_set_num(n, "default", *value);
  });
  return row(panel, label, n, tip);
}

BKNode *App::button(BKNode *parent, const char *text, const char *icon, const char *tip, Action action)
{
  BKNode *b = make("button", parent);
  BK_set_str(b, "text", text);
  if (icon) {
    BK_set_str(b, "icon", icon);
  }
  if (tip) {
    BK_set_str(b, "description", tip);
  }
  onClick_[b] = std::move(action);
  return b;
}

BKMenuSpec App::item(const char *text, const char *icon, const char *shortcut, Action action)
{
  actions_.push_back(std::move(action));
  BKMenuSpec m{};
  m.text = text;
  m.icon = icon ? BK_icon_id(icon) : 0;
  m.shortcut = shortcut;
  m.checked = -1;
  m.enabled = 1;
  m.ref = &actions_.back();
  return m;
}

void App::menuButton(BKNode *parent, const char *text, std::vector<BKMenuSpec> items)
{
  BKNode *m = make("menubutton", parent);
  BK_set_str(m, "text", text);
  BK_menubutton_set_items(m, items.data(), int(items.size()));
}

void App::setItems(BKNode *dropdown, const std::vector<std::string> &items, const std::string &value)
{
  std::vector<const char *> names;
  int index = 0;
  for (const std::string &s : items) {
    if (s == value) {
      index = int(names.size());
    }
    names.push_back(s.c_str());
  }
  BK_set_strs(dropdown, "items", names.data(), int(names.size()));
  BK_set_num(dropdown, "value", index);
  BK_set_num(dropdown, "default", index);
}

// Layout ----------------------------------------------------------------------------------------

BKNode *App::buildMenus()
{
  BKNode *bar = make("menubar");
  const BKMenuSpec line{};
  menuButton(bar, "File",
             {item("Open...", "FILE_FOLDER", "Ctrl O", [this] { askOpen(); }), line,
              item("Save Image As...", "FILE_TICK", "Shift Alt S", [this] { askSave(); }), line,
              item("Quit", "QUIT", "Ctrl Q", [this] { if (closing()) BK_window_close(window_); })});
  menuButton(bar, "Render",
             {item("Render Image", "RENDER_STILL", "F12", [this] { render(false); }), item("Render Animation", "RENDER_ANIMATION", "Ctrl F12", [this] { render(true); }),
              item("Live Preview", "RENDER_STILL", "F11", [this] { togglePreview(); }), line,
              item("Add Frame to Queue", nullptr, nullptr, [this] { addQueue(false); }),
              item("Add Range to Queue", nullptr, nullptr, [this] { addQueue(true); }),
              item("Start / Pause Queue", nullptr, nullptr, [this] { runQueue(); }), line,
              item("Resume Animation", "PLAY", nullptr, [this] { resume(); }), line,
              item("Cancel Render", "CANCEL", "Esc", [this] { cancel(); })});
  menuButton(bar, "View",
             {item("Fit in View", nullptr, "Home", [this] { view_.fit(); }), item("Zoom 1:1", nullptr, "1", [this] { view_.setZoom(1); }), item("Zoom 2:1", nullptr, nullptr, [this] { view_.setZoom(2); })});
  menuButton(bar, "Help",
             {item("Check for Updates", "IMPORT", nullptr, [this] {
                updateStep_ = Updater::Step::None;  // Tell the result even when it is the same as before.
                updater_.check(true);
                refresh();
              }),
              item("What's New", "WORLD", nullptr, [] { ShellExecuteA(nullptr, "open", Updater::page(), nullptr, nullptr, SW_SHOWNORMAL); })});
  return bar;
}

BKNode *App::buildStart()
{
  BKNode *box = make("box");
  BK_set_num(box, "padding", 16 * BK_scale());
  BK_set_num(box, "spacing", 6 * BK_scale());
  BKNode *title = make("label", box);
  BK_set_str(title, "text", "Brender");
  BK_set_num(title, "font_scale", 1.8);
  BKNode *sub = make("label", box);
  BK_set_str(sub, "text", "Open a .blend file to render it, or drop one on this window.");
  make("separator", box);
  BKNode *b = button(box, "Open .blend File...", "FILE_FOLDER", "Choose the file to render", [this] { askOpen(); });
  BK_set_num(b, "height", 1.5);
  recentBox_ = make("column", box);
  rebuildRecent();
  return box;
}

void App::rebuildRecent()
{
  while (BK_node_child_count(recentBox_)) {
    BKNode *c = BK_node_child(recentBox_, 0);
    onClick_.erase(c);
    BK_node_remove(recentBox_, c);
    BK_node_free(c);
  }
  if (recent_.empty()) {
    return;
  }
  make("separator", recentBox_);
  BKNode *l = make("label", recentBox_);
  BK_set_str(l, "text", "Recent Files");
  for (size_t i = 0; i < std::min<size_t>(recent_.size(), 6); i++) {
    const std::string path = recent_[i];
    BKNode *b = button(recentBox_, fs::path(path).filename().string().c_str(), "FILE_BLEND", path.c_str(), [this, path] { open(path); });
    BK_set_str(b, "text_align", "left");
    BK_set_num(b, "emboss", 0);
  }
}

void App::buildProperties(BKNode *column)
{
  Settings &s = settings_;

  updateButton_ = button(column, "", "IMPORT", "", [this] { update(); });
  BK_set_num(updateButton_, "height", 1.4);
  BK_set_num(updateButton_, "visible", 0);

  BKNode *top = make("row", column);
  BK_set_num(top, "align", 1);
  renderButton_ = button(top, "Render Image", "RENDER_STILL", "Render the current frame (F12)", [this] { render(false); });
  animationButton_ = button(top, "Render Animation", "RENDER_ANIMATION", "Render from the start to the end frame and save every image (Ctrl F12)", [this] { render(true); });
  progress_ = make("progress", top);
  BK_set_num(progress_, "weight", 5);
  cancelButton_ = button(top, "Cancel", "CANCEL", "Stop rendering (Esc)", [this] { cancel(); });
  BK_set_num(cancelButton_, "weight", 2);
  for (BKNode *b : {renderButton_, animationButton_, cancelButton_, progress_}) {
    BK_set_num(b, "height", 1.4);
  }

  resumeButton_ = button(column, "Resume Animation", "PLAY", "Go on with the animation that was stopped, with the settings it was started with.\nFrames that are saved already are kept", [this] { resume(); });
  BK_set_num(resumeButton_, "height", 1.4);

  previewButton_ = button(column, "Live Preview", "RENDER_STILL", "Refresh a draft when settings, frame or the .blend file change (F11)", [this] { togglePreview(); });

  // As in Blender's render properties: the engine, and what it runs on.
  BKNode *engine = make("column", column);
  static int engineIndex = 0;  // The only one so far.
  needFile_.push_back(choice(engine, "Render Engine", &engineIndex, {"Sloples"}, "Engine to use for rendering"));
  needFile_.push_back(choice(engine, "Device", &device_, {"CPU", "GPU", "All GPUs"}, "All GPUs splits every frame into horizontal bands. Each card must fit the scene"));

  BKNode *p = panel(column, "Render Queue", "RENDER_ANIMATION", queue_.empty());
  BKNode *add = make("row", p);
  needFile_.push_back(button(add, "Add Frame", nullptr, "Save the current frame using the Output path", [this] { addQueue(false); }));
  needFile_.push_back(button(add, "Add Range", nullptr, "Queue the frame range with a copy of these settings", [this] { addQueue(true); }));
  queueList_ = make("dropdown", p);
  onChange_[queueList_] = [this] {
    queueIndex_ = int(BK_get_num(queueList_, "value"));
    updateQueue(false);
  };
  queuePath_ = make("label", p);
  queueEdit_ = make("row", p);
  queueUp_ = button(queueEdit_, "Up", nullptr, "Move earlier", [this] { editQueue(-1); });
  queueDown_ = button(queueEdit_, "Down", nullptr, "Move later", [this] { editQueue(1); });
  button(queueEdit_, "Remove", "CANCEL", "Remove from queue. Keep any saved frames", [this] { editQueue(0); });
  queueStart_ = button(p, "Start Queue", "PLAY", "Render in order. Pause after this item or press Esc to stop now", [this] { runQueue(); });
  updateQueue(false);

  p = panel(column, "Preview & Passes", "RENDER_RESULT", true);
  needFile_.push_back(number(p, "Preview %", &previewScale_, 1, 100, "Percentage of final resolution for live preview"));
  needFile_.push_back(number(p, "Sample Limit", &previewSamples_, 1, 4096, "Maximum samples per pixel in live preview"));
  needFile_.push_back(check(p, "Depth and Normal", &extraPasses_, "Also collect depth and normals if the file does not request them"));

  p = panel(column, "Frame Range", "TIME");
  needFile_.push_back(number(p, "Current Frame", &frame_, -1048574, 1048574, "Frame for Render Image"));
  needFile_.push_back(number(p, "Frame Start", &first_, 0, 1048574, "First frame of the animation"));
  needFile_.push_back(number(p, "End", &last_, 0, 1048574, "Final frame of the animation"));
  needFile_.push_back(number(p, "Step", &step_, 1, 10000, "Frames to advance between two images"));

  p = panel(column, "Sampling", "RENDERLAYERS");
  {
    BKNode *split = make("split", p);
    BKNode *on = make("checkbox", split);
    BK_set_str(on, "label", "Noise Threshold");
    BK_set_num(on, "weight", 0.4);
    BK_set_str(on, "description", "Stop sampling pixels once their noise is below the threshold.\nOff: every pixel takes all samples");
    onChange_[on] = [this, on] {
      settings_.adaptive = BK_get_num(on, "value") != 0;
      refresh();
    };
    sync_.push_back([this, on] {
      BK_set_num(on, "value", settings_.adaptive);
      BK_set_num(on, "default", 0);
    });
    thresholdNode_ = make("number", split);
    BK_set_num(thresholdNode_, "weight", 0.6);
    BK_set_num(thresholdNode_, "min", 0.0001);
    BK_set_num(thresholdNode_, "max", 1);
    BK_set_num(thresholdNode_, "step", 0.01);
    BK_set_num(thresholdNode_, "precision", 4);
    BK_set_str(thresholdNode_, "description", "Lower values have less noise and take longer");
    onChange_[thresholdNode_] = [this] { settings_.adaptiveThreshold = float(BK_get_num(thresholdNode_, "value")); };
    sync_.push_back([this] {
      BK_set_num(thresholdNode_, "value", settings_.adaptiveThreshold);
      BK_set_num(thresholdNode_, "default", settings_.adaptiveThreshold);
    });
    needFile_.push_back(on);
  }
  samplesNode_ = number(p, "Samples", &s.samples, 1, 1 << 24, "Samples per pixel");
  needFile_.push_back(samplesNode_);
  minSamplesNode_ = number(p, "Min Samples", &s.adaptiveMinSamples, 0, 4096, "Samples before a pixel may stop. 0 picks a number from the threshold");
  needFile_.push_back(row(p, "", button(nullptr, "Use Settings From File", "FILE_BLEND", nullptr, [this] { useFileSampling(); }), "Take the sample count and noise threshold stored in the .blend file"));

  {
    BKNode *d = panel(p, "Denoise", nullptr);
    BKNode *on = make("checkbox");
    BK_node_add(BK_node_parent(d), on, -1);
    BK_set_str(on, "description", "Remove the remaining noise from finished frames");
    onChange_[on] = [this, on] {
      settings_.denoise = BK_get_num(on, "value") != 0;
      refresh();
    };
    sync_.push_back([this, on] {
      BK_set_num(on, "value", settings_.denoise);
      BK_set_num(on, "default", settings_.denoise);
    });
    needFile_.push_back(on);
    denoiseNodes_.push_back(choice(d, "Denoiser", &s.denoiser, {"OpenImageDenoise", "OptiX"}, "OpenImageDenoise: better quality, on any device.\nOptiX: faster, needs an NVIDIA graphics card"));
    denoiseNodes_.push_back(choice(d, "Passes", &s.denoisePasses, {"None", "Albedo", "Albedo and Normal"}, "Passes that help the denoiser to tell noise from detail"));
    prefilterNode_ = choice(d, "Prefilter", &s.denoisePrefilter, {"None", "Fast", "Accurate"},
                            "None: use when the passes are free of noise.\nFast: denoise the image and the noisy passes together.\nAccurate: denoise the passes first");
    temporalNode_ = check(d, "Temporal Denoising", &s.denoiseTemporal, "Animations: also use the frames before, which evens out blotches and flicker.\nReflections, glass, water and fire are left to the denoiser");
    oidnNodes_.push_back(choice(d, "Quality", &s.denoiseQuality, {"High", "Balanced", "Fast"}, nullptr));
    oidnNodes_.push_back(check(d, "Use GPU", &s.denoiseGpu, "Much faster than the processor, with the same quality"));
  }

  p = panel(column, "Volumes", "VOLUME_DATA");
  needFile_.push_back(check(p, "Cheaper Volumes", &s.cheapVolumes, "Approximate smoke and fire where the camera does not look at them directly: in shadows, reflections and bounced light.\nFaster, with small differences in brightness"));

  p = panel(column, "Format", "OUTPUT");
  needFile_.push_back(number(p, "Resolution X", &s.width, 4, 65536, "Width of the image in pixels"));
  needFile_.push_back(number(p, "Y", &s.height, 4, 65536, "Height of the image in pixels"));
  BKNode *percent = number(p, "%", &s.percentage, 1, 400, "Scale of the resolution");
  BK_set_str(percent, "suffix", "%");
  needFile_.push_back(percent);

  BKNode *formatNode;
  p = panel(column, "Output", "FILE_FOLDER");
  {
    BKNode *line = make("row");
    BK_set_num(line, "align", 1);
    outputNode_ = make("text", line);
    BK_set_num(outputNode_, "weight", 1);
    BK_set_str(outputNode_, "description", "Where animations are saved. #### is the frame number, which goes to the end when there is none");
    onChange_[outputNode_] = [this] {
      const char *v = BK_get_str(outputNode_, "value");
      output_ = v ? v : "";
    };
    sync_.push_back([this] { BK_set_str(outputNode_, "value", output_.c_str()); });
    BKNode *browse = button(line, "", "FILE_FOLDER", "Choose where to save", [this] { askOutput(); });
    BK_set_num(browse, "weight", 0);
    needFile_.push_back(browse);
    row(p, "Path", line, nullptr);
    needFile_.push_back(outputNode_);
  }
  {
    static const char *names[] = {"PNG", "JPEG", "OpenEXR", "TIFF"};
    static const char *extensions[] = {"png", "jpg", "exr", "tif"};
    BKNode *f = formatNode = make("dropdown");
    BK_set_strs(f, "items", names, 4);
    onChange_[f] = [this, f] { format_ = extensions[std::clamp(int(BK_get_num(f, "value")), 0, 3)]; };
    sync_.push_back([this, f] {
      for (int i = 0; i < 4; i++) {
        if (format_ == extensions[i]) {
          BK_set_num(f, "value", i);
          BK_set_num(f, "default", i);
        }
      }
    });
    needFile_.push_back(row(p, "File Format", f, "OpenEXR keeps scene linear values, the others have the view transform applied"));
  }

  p = panel(column, "Light Paths", "LIGHT", true);
  needFile_.push_back(number(p, "Max Bounces", &s.maxBounces, 0, 1024, "Total number of bounces"));
  needFile_.push_back(number(p, "Diffuse", &s.diffuseBounces, 0, 1024, nullptr));
  needFile_.push_back(number(p, "Glossy", &s.glossyBounces, 0, 1024, nullptr));
  needFile_.push_back(number(p, "Transmission", &s.transmissionBounces, 0, 1024, nullptr));
  needFile_.push_back(number(p, "Volume", &s.volumeBounces, 0, 1024, nullptr));
  needFile_.push_back(number(p, "Transparent", &s.transparentBounces, 0, 1024, nullptr));
  needFile_.push_back(number(p, "Clamp Direct", &s.clampDirect, 0, 1e6, 1, 2, "Limit for the brightness of direct light samples, 0 turns it off"));
  needFile_.push_back(number(p, "Clamp Indirect", &s.clampIndirect, 0, 1e6, 1, 2, "Limit for the brightness of indirect light samples, 0 turns it off"));
  needFile_.push_back(check(p, "Reflective Caustics", &s.causticsReflective, nullptr));
  needFile_.push_back(check(p, "Refractive Caustics", &s.causticsRefractive, nullptr));
  needFile_.push_back(check(p, "Match Cycles Brightness", &matchLoss_, "Leave out the light that Cycles loses to clamping and Russian roulette.\nOff is closer to the correct result but brighter than Blender"));

  p = panel(column, "Film", "CAMERA_DATA", true);
  needFile_.push_back(number(p, "Exposure", &s.filmExposure, 0, 10, 0.1, 3, "Brightness of the render before color management"));
  needFile_.push_back(number(p, "Filter Width", &s.filterWidth, 0.01, 10, 0.1, 2, "Pixel filter width"));
  needFile_.push_back(check(p, "Compositing", &compositor_, "Run the compositor of the file on the finished image"));

  // Display-only edits, pass selection and queue navigation never invalidate a draft.
  for (const auto &[node, action] : onChange_) {
    if (node != queueList_ && node != outputNode_ && node != passNode_ && node != formatNode)
      previewInputs_.push_back(node);
  }
  p = panel(column, "Color Management", "COLOR", true);
  viewNode_ = make("dropdown");
  onChange_[viewNode_] = [this] {
    settings_.viewTransform = BK_strs_get(viewNode_, "items", int(BK_get_num(viewNode_, "value")));
    updateLooks();
    job_.setView(settings_);
  };
  row(p, "View", viewNode_, "View transform to the display");
  lookNode_ = make("dropdown");
  onChange_[lookNode_] = [this] {
    settings_.look = BK_strs_get(lookNode_, "items", int(BK_get_num(lookNode_, "value")));
    job_.setView(settings_);
  };
  row(p, "Look", lookNode_, "Artistic adjustment before the view transform");
  sync_.push_back([this] {
    setItems(viewNode_, viewNames(colorConfig_, settings_.display), settings_.viewTransform);
    updateLooks();
  });
  colorInputs_ = {viewNode_, lookNode_,
                  number(p, "Exposure", &s.viewExposure, -32, 32, 0.1, 3, "Exposure in stops, applied before the view transform"),
                  number(p, "Gamma", &s.viewGamma, 0, 5, 0.01, 3, "Gamma, applied after the view transform")};

  p = panel(column, "Program", "PREFERENCES", true);
  {
    BKNode *l = make("label");
    BK_set_str(l, "text", (std::string("Brender ") + Updater::version()).c_str());
    row(p, "Version", l, nullptr);
    BKNode *on = check(p, "Check for Updates at Start", &checkUpdates_, "Ask GitHub for the newest version when the program starts.\nNothing is downloaded or installed without a click");
    const Action changed = onChange_[on];
    onChange_[on] = [this, changed] {
      changed();
      saveSettings();
    };
  }

  warningsPanel_ = panel(column, "Warnings", "ERROR");
  BK_set_num(BK_node_parent(warningsPanel_), "visible", 0);
}

void App::updateLooks()
{
  const std::vector<std::string> looks = lookNames(colorConfig_, settings_.viewTransform);
  if (std::find(looks.begin(), looks.end(), settings_.look) == looks.end()) {
    settings_.look = "None";
  }
  setItems(lookNode_, looks, settings_.look);
}

void App::build()
{
  root_ = make("frame");
  BKNode *statusBar = make("areaheader", root_);
  BK_geom_set_manager(statusBar, BK_GEOM_PACK);
  BK_geom_set(statusBar, "side", 1);
  BK_geom_set(statusBar, "fill", 1);
  status_ = make("label", statusBar);
  BKNode *spacer = make("separator", statusBar);
  BK_set_num(spacer, "weight", 1);
  statusRight_ = make("label", statusBar);

  BKNode *screen = make("screen", root_);
  BK_set_str(screen, "ops", "resize");
  BK_geom_set_manager(screen, BK_GEOM_PACK);
  BK_geom_set(screen, "fill", 3);
  BK_geom_set(screen, "expand", 1);

  BKNode *image = make("area", screen);
  BK_set_str(image, "editor", "Image Editor");
  {
    BKNode *h = make("areaheader", image);
    BKNode *title = make("label", h);
    BK_set_str(title, "icon", "RENDER_RESULT");
    BK_set_str(title, "text", "Render Result");
    passNode_ = make("dropdown", h);
    BK_set_num(passNode_, "width", 11);
    BK_set_str(passNode_, "description", "Inspect the final image or a pass of the last completed frame");
    onChange_[passNode_] = [this] {
      const int index = int(BK_get_num(passNode_, "value"));
      if (live_ && size_t(index) < displayedPasses_.size()) previewPass_ = displayedPasses_[index];
      job_.selectPass(index);
      refresh();
    };
    fileLabel_ = make("label", h);
    BKNode *space = make("separator", h);
    BK_set_num(space, "weight", 1);
    zoomLabel_ = make("label", h);
    BKNode *zoom = make("row", h);
    BK_set_num(zoom, "align", 1);
    button(zoom, "", "ZOOM_OUT", "Zoom out", [this] { view_.setZoom(view_.zoom() / 1.25f); });
    button(zoom, "", "ZOOM_IN", "Zoom in", [this] { view_.setZoom(view_.zoom() * 1.25f); });
    button(h, "Fit", "ZOOM_ALL", "Show the whole image (Home)", [this] { view_.fit(); });
    button(h, "Save As...", "FILE_TICK", "Save the final image regardless of the displayed pass (Shift Alt S)", [this] { askSave(); });

    BKNode *stack = make("frame", image);
    BK_node_add(stack, view_.node(), -1);
    BK_geom_set_manager(view_.node(), BK_GEOM_PLACE);
    BK_geom_set(view_.node(), "relwidth", 1);
    BK_geom_set(view_.node(), "relheight", 1);
    start_ = buildStart();
    BK_node_add(stack, start_, -1);
    BK_geom_set_manager(start_, BK_GEOM_PLACE);
    BK_geom_set(start_, "relx", 0.5);
    BK_geom_set(start_, "rely", 0.45);
    BK_geom_set(start_, "anchor", 16);  // No side: centered.
    BK_geom_set(start_, "width", 420 * BK_scale());
  }

  ctx_ = BK_context_new(root_);
  BK_context_set_header(ctx_, buildMenus());

  BKNode *properties = BK_area_split(image, BK_AXIS_V, 0.74f);
  if (properties) {
    BK_set_str(properties, "editor", "Properties");
    BKNode *h = make("areaheader", properties);
    BKNode *title = make("label", h);
    BK_set_str(title, "icon", "SCENE");
    BK_set_str(title, "text", "Render Properties");
    BKNode *scroll = make("scroll", properties);
    BKNode *column = make("column", scroll);
    BK_set_num(column, "padding", 8 * BK_scale());
    BK_set_num(column, "spacing", 2 * BK_scale());
    buildProperties(column);
  }

  auto bind = [&](const char *keys, Action a) {
    actions_.push_back(std::move(a));
    BK_bind(ctx_, keys, &actions_.back());
  };
  bind("ctrl+o", [this] { askOpen(); });
  bind("shift+alt+s", [this] { askSave(); });
  bind("ctrl+q", [this] { if (closing()) BK_window_close(window_); });
  bind("f11", [this] { togglePreview(); });
  bind("f12", [this] { render(false); });
  bind("ctrl+f12", [this] { render(true); });
  bind("escape", [this] { cancel(); });
  bind("home", [this] { view_.fit(); });

  BKHost host{};
  host.data = this;
  host.emit = [](void *data, BKNode *node, int kind, void *ref, double, double) {
    App &a = *static_cast<App *>(data);
    // Copies, as actions may rebuild the widgets they belong to.
    if (kind == BK_EV_CALL && ref) {
      const Action f = *static_cast<Action *>(ref);
      f();
    }
    else if (kind == BK_EV_CHANGE || kind == BK_EV_CLICK) {
      auto &map = kind == BK_EV_CHANGE ? a.onChange_ : a.onClick_;
      if (const auto it = map.find(node); it != map.end()) {
        const Action f = it->second;
        f();
        if (kind == BK_EV_CHANGE && std::find(a.previewInputs_.begin(), a.previewInputs_.end(), node) != a.previewInputs_.end())
          a.schedulePreview();
      }
    }
  };
  BK_context_set_host(ctx_, &host);

  view_.zoomChanged = [this] {
    char b[32];
    snprintf(b, sizeof(b), "%.0f%%", view_.zoom() * 100);
    BK_set_str(zoomLabel_, "text", job_.state().picture ? b : "");
  };
  sync();
  message("Open a .blend file to start");
}

// State to widgets ------------------------------------------------------------------------------

void App::sync()
{
  for (const Action &f : sync_) {
    f();
  }
  refresh();
}

void App::message(const std::string &text, bool error)
{
  BK_set_str(status_, "text", text.c_str());
  BK_set_str(status_, "icon", error ? "ERROR" : "INFO");
}

void App::refresh()
{
  RenderState s = job_.state();
  if (!s.running && deferred_) {
    Action action = std::move(deferred_);
    deferred_ = {};
    action();
    s = job_.state();
  }
  if (queueRunning_) {
    checkQueue(s);
    s = job_.state();
  }
  const bool ready = !file_.empty() && (!s.running || live_) && !queueRunning_;
  enable(previewButton_, ready);
  BK_set_str(previewButton_, "text", live_ ? "Stop Live Preview" : "Live Preview");
  enable(queueStart_, !queue_.empty() && (!s.running || live_ || queueRunning_));
  for (auto *control : colorInputs_) enable(control, !queueRunning_);
  if (live_ && !s.running && !previewPass_.empty() && !s.selectedPass && s.passNames.size() > 1) {
    const auto pass = std::find(s.passNames.begin() + 1, s.passNames.end(), previewPass_);
    if (pass != s.passNames.end()) {
      job_.selectPass(int(pass - s.passNames.begin()));
      s = job_.state();
    }
  }
  if (displayedPasses_ != s.passNames) {
    displayedPasses_ = s.passNames;
    if (!displayedPasses_.empty()) setItems(passNode_, displayedPasses_, displayedPasses_.front());
  }
  BK_set_num(passNode_, "visible", !s.running && displayedPasses_.size() > 1);
  BK_set_num(passNode_, "value", s.selectedPass);
  for (BKNode *n : needFile_) {
    enable(n, ready);
  }
  enable(cancelButton_, !s.cancelling);
  enable(thresholdNode_, ready && settings_.adaptive);
  enable(minSamplesNode_, ready && settings_.adaptive);
  for (BKNode *n : denoiseNodes_) {
    enable(n, ready && settings_.denoise);
  }
  for (BKNode *n : oidnNodes_) {
    enable(n, ready && settings_.denoise && settings_.denoiser == 0);
  }
  enable(prefilterNode_, ready && settings_.denoise && settings_.denoiser == 0 && settings_.denoisePasses > 0);
  enable(temporalNode_, ready && settings_.denoise);
  enable(renderButton_, ready);
  enable(animationButton_, ready);
  if (!s.running) {
    findResume();
  }
  BK_set_num(resumeButton_, "visible", canResume_ && !s.running);
  BK_set_num(renderButton_, "visible", !s.running || live_);
  BK_set_num(animationButton_, "visible", !s.running || live_);
  BK_set_num(progress_, "visible", s.running && !live_);
  BK_set_num(cancelButton_, "visible", s.running && !live_);
  BK_set_num(start_, "visible", file_.empty());
  job_.setView(settings_);

  if (!file_.empty()) {
    char b[96];
    snprintf(b, sizeof(b), "%d x %d   %d samples%s%s", std::max(settings_.width * settings_.percentage / 100, 1), std::max(settings_.height * settings_.percentage / 100, 1), settings_.samples,
             settings_.adaptive ? ", adaptive" : "", settings_.denoise ? ", denoised" : "");
    BK_set_str(statusRight_, "text", b);
  }

  view_.setPicture(s.picture, previewJob_);
  std::string info;
  const float done = s.samples ? float(s.sample) / float(s.samples) : 0;
  if (s.running) {
    info = "Frame:" + std::to_string(s.frame);
    if (s.frameCount > 1) {
      info += " (" + std::to_string(s.frameIndex + 1) + "/" + std::to_string(s.frameCount) + ")";
    }
    std::string bar;
    if (s.cancelling) {
      info += " | " + (bar = "Cancelling...");
    }
    else if (!s.stage.empty()) {
      info += (s.sample ? " | Time:" + timeText(s.seconds) : "") + " | " + s.stage;
      bar = s.stage;
    }
    else {
      info += " | Time:" + timeText(s.seconds);
      if (s.sample) {
        info += " | Remaining:" + timeText(s.seconds * (s.samples - s.sample) / s.sample);
      }
      bar = "Sample " + std::to_string(s.sample) + "/" + std::to_string(s.samples);
      info += " | " + bar;
    }
    const float total = (float(s.frameIndex) + done) / float(std::max(s.frameCount, 1));
    BK_set_num(progress_, "factor", total);
    BK_set_str(progress_, "text", bar.c_str());
    if (window_) {
      BK_window_set_progress(window_, s.stage.empty() ? BK_PROGRESS_NORMAL : BK_PROGRESS_INDETERMINATE, total);
    }
    message(info);
  }
  else if (!s.error.empty()) {
    info = "Error: " + s.error;
  }
  else if (s.cancelled) {
    info = "Frame:" + std::to_string(s.frame) + " | Cancelled at sample " + std::to_string(s.sample) + "/" + std::to_string(s.samples);
  }
  else if (s.averageSamples > 0) {
    char b[160];
    snprintf(b, sizeof(b), "Frame:%d | Time:%s | %d x %d | %.0f samples%s", s.frame, timeText(s.seconds).c_str(), s.width, s.height, s.averageSamples, settings_.adaptive ? " on average" : "");
    info = b;
    if (s.denoiseSeconds > 0) {
      info += " | Denoised in " + timeText(s.denoiseSeconds);
    }
  }
  if (info.empty() && !file_.empty()) {
    info = "Press F12 or Render Image to render frame " + std::to_string(frame_);
  }
  if (previewJob_) info = std::string(live_ ? "Live Preview  |  " : "Preview  |  ") + info;
  if (queueRunning_) info = "Queue (" + std::to_string(queue_.size()) + " left)  |  " + info;
  view_.setInfo(info, !s.error.empty());

  if (wasRunning_ && !s.running) {
    if (window_) {
      BK_window_set_progress(window_, BK_PROGRESS_NONE, 0);
    }
    if (!s.error.empty()) {
      message(s.error, true);
    }
    else if (s.cancelled) {
      message("Render cancelled");
    }
    else {
      message(s.saved.empty() ? "Finished in " + timeText(s.seconds) : "Saved " + s.saved);
    }
  }
  showUpdate();

  if (wasRunning_ && !s.running && animation_) {
    if (s.error.empty() && !s.cancelled) {
      removeJob(jobFolder_, file_);
    }
    resumeKey_.clear();
    findResume();
    BK_set_num(resumeButton_, "visible", canResume_);
  }
  wasRunning_ = s.running;

  if (s.warnings.size() != warningCount_) {
    warningCount_ = s.warnings.size();
    while (BK_node_child_count(warningsPanel_)) {
      BKNode *c = BK_node_child(warningsPanel_, 0);
      BK_node_remove(warningsPanel_, c);
      BK_node_free(c);
    }
    for (const std::string &w : s.warnings) {
      BKNode *l = make("label", warningsPanel_);
      BK_set_str(l, "text", w.c_str());
      BK_set_str(l, "description", w.c_str());
    }
    BK_set_num(BK_node_parent(warningsPanel_), "visible", warningCount_ > 0);
  }
}

// Actions ---------------------------------------------------------------------------------------

void App::addRecent(const std::string &path)
{
  recent_.erase(std::remove(recent_.begin(), recent_.end(), path), recent_.end());
  recent_.insert(recent_.begin(), path);
  recent_.resize(std::min<size_t>(recent_.size(), 10));
  std::error_code ec;
  fs::create_directories(recentFile_.parent_path(), ec);
  std::ofstream out(recentFile_);
  for (const std::string &r : recent_) {
    out << r << "\n";
  }
  BK_shell_add_recent(path.c_str());
}

void App::open(const std::string &path)
{
  if (afterPreview([this, path] { open(path); })) return;
  if (queueRunning_ || job_.state().running) {
    message("Cancel the render before opening another file", true);
    return;
  }
  try {
    const std::string full = fs::absolute(path).string();
    const Scene s = loadScene(full, INT_MIN, true);
    job_.clearResult();
    previewJob_ = false;
    file_ = full;
    original_ = settings_ = s.settings;
    settings_.samples = Settings::defaultSamples;
    settings_.adaptive = false;
    settings_.adaptiveMinSamples = 0;
    frame_ = s.frame;
    first_ = s.frameStart;
    last_ = s.frameEnd;
    step_ = s.frameStep;
    output_ = s.outputPath;
    format_ = s.outputFormat;
    compositor_ = true;
    const std::string name = fs::path(full).filename().string();
    BK_set_str(fileLabel_, "text", name.c_str());
    if (window_) {
      BK_window_set_title(window_, (name + " - Brender").c_str());
    }
    addRecent(full);
    message("Opened " + full);
    sync();
  }
  catch (const std::exception &e) {
    message("Cannot open " + path + ": " + e.what(), true);
  }
}

void App::askOpen()
{
  const std::string dir = !file_.empty() ? fs::path(file_).parent_path().string() : !recent_.empty() ? fs::path(recent_[0]).parent_path().string() : getenv("USERPROFILE") ? std::string(getenv("USERPROFILE")) : "C:\\";
  const char *filters[] = {"Blender Files\t*.blend", "All Files\t*"};
  char **paths = nullptr;
  if (BK_file_dialog("Open Blender File", 0, dir.c_str(), nullptr, filters, 2, 0, &paths) > 0) {
    const std::string path = paths[0];
    BK_file_dialog_free(paths);
    open(path);
  }
}

void App::askSave()
{
  if (!job_.hasResult()) {
    message("There is no finished render to save", true);
    return;
  }
  const RenderState s = job_.state();
  const std::string dir = fs::path(file_).parent_path().string(), name = fs::path(file_).stem().string() + framePath("_", format_, s.frame);
  const char *filters[] = {"Images\t*.png *.jpg *.exr *.tif", "All Files\t*"};
  char **paths = nullptr;
  if (BK_file_dialog("Save Image", 1, dir.c_str(), name.c_str(), filters, 2, 0, &paths) > 0) {
    std::string path = paths[0], error;
    BK_file_dialog_free(paths);
    if (fs::path(path).extension().empty()) {
      path += "." + format_;
    }
    const bool ok = job_.save(path, error);
    message(ok ? "Saved " + path : "Cannot save: " + error, !ok);
  }
}

void App::askOutput()
{
  const fs::path now(output_);
  std::error_code ec;
  const std::string dir = fs::exists(now.parent_path(), ec) ? now.parent_path().string() : fs::path(file_).parent_path().string();
  char **paths = nullptr;
  if (BK_file_dialog("Output Path", 1, dir.c_str(), now.filename().empty() ? "####" : now.filename().string().c_str(), nullptr, 0, 0, &paths) > 0) {
    output_ = paths[0];
    BK_file_dialog_free(paths);
    BK_set_str(outputNode_, "value", output_.c_str());
  }
}

void App::useFileSampling()
{
  settings_.samples = original_.samples;
  settings_.adaptive = original_.adaptive;
  settings_.adaptiveThreshold = original_.adaptiveThreshold;
  settings_.adaptiveMinSamples = original_.adaptiveMinSamples;
  schedulePreview();
  sync();
}

// Preview edits are coalesced on the window thread. The render thread owns
// the evaluator throughout, including during cancellation and shader builds.
void App::schedulePreview()
{
  if (!live_) return;
  previewDue_ = GetTickCount64() + 300;
  previewPending_ = true;
  if (job_.state().running) job_.cancel();
}

void App::togglePreview()
{
  if (live_) {
    cancel();
    return;
  }
  if (file_.empty() || job_.state().running || queueRunning_) return;
  BK_focus_node(ctx_, nullptr);
  live_ = true;
  previewPass_.clear();
  std::error_code ec;
  previewWrite_ = fs::last_write_time(file_, ec);
  if (window_ && !SetTimer(HWND(BK_window_handle(window_)), previewTimer, 100, nullptr)) {
    live_ = false;
    message("Could not start the preview timer", true);
    return;
  }
  schedulePreview();
  previewDue_ = 0;
  tickPreview();
}

void App::tickPreview()
{
  if (!live_) return;
  const auto now = GetTickCount64();
  if (now >= nextFileCheck_) {
    nextFileCheck_ = now + 750;
    std::error_code ec;
    auto stamp = fs::last_write_time(file_, ec);
    if (!ec && stamp != previewWrite_) {
      previewWrite_ = stamp;
      schedulePreview();
    }
  }
  if (!previewPending_ || now < previewDue_ || job_.state().running) return;
  RenderRequest r = request();
  r.first = r.last = frame_;
  r.save = false;
  r.preview = true;
  r.settings.samples = std::min(previewSamples_, settings_.samples);
  r.settings.percentage = std::max(1, settings_.percentage * previewScale_ / 100);
  previewPending_ = false;
  previewJob_ = true;
  animation_ = false;
  job_.start(r);
  refresh();
}

bool App::afterPreview(Action action)
{
  if (!live_ && !previewJob_) return false;
  live_ = previewPending_ = false;
  if (window_) KillTimer(HWND(BK_window_handle(window_)), previewTimer);
  if (!job_.state().running) return false;
  deferred_ = std::move(action);
  job_.cancel();
  return true;
}

void App::addQueue(bool range)
{
  if (file_.empty() || queueRunning_ || (job_.state().running && !live_)) return;
  BK_focus_node(ctx_, nullptr);
  RenderRequest r = request();
  if (!range) r.first = r.last = frame_;
  if (r.output.empty() || r.last < r.first) {
    message("Set an output path and a valid frame range first", true);
    return;
  }
  // Refuse overlapping frame sets for the same output pattern, including
  // a single still inside a range. Different steps can be interleaved.
  for (const auto &q : queue_) {
    int first = std::max(q.first, r.first), end = std::min(q.last, r.last);
    if (end < first) continue;
    auto path = [first](const RenderRequest &a) {
      return fs::path(framePath(a.output, a.format, first)).lexically_normal().wstring();
    };
    if (_wcsicmp(path(q).c_str(), path(r).c_str()) != 0) continue;
    for (int frame = first; frame <= end; ++frame) {
      if ((frame - q.first) % q.step || (frame - r.first) % r.step) continue;
      message("Another queued item writes frame " + std::to_string(frame) + " here. Change Output first", true);
      return;
    }
  }
  queueIndex_ = int(queue_.size());
  queue_.push_back(std::move(r));
  BK_set_num(BK_node_parent(BK_node_parent(queueList_)), "collapsed", 0);
  message("Added to render queue");
  updateQueue(true);
}

void App::editQueue(int move)
{
  if (queueRunning_ || queue_.empty()) return;
  if (!move) queue_.erase(queue_.begin() + queueIndex_);
  else if (size_t(queueIndex_ + move) < queue_.size()) {
    std::swap(queue_[queueIndex_], queue_[queueIndex_ + move]);
    queueIndex_ += move;
  }
  updateQueue(true);
}

void App::updateQueue(bool persist)
{
  const int count = int(queue_.size());
  queueIndex_ = std::clamp(queueIndex_, 0, std::max(0, count - 1));
  std::vector<std::string> items;
  for (const auto &r : queue_) {
    const auto range = std::to_string(r.first) + (r.first == r.last ? "" : "-" + std::to_string(r.last));
    items.push_back(std::to_string(items.size() + 1) + ". " + fs::path(r.file).filename().string() + "  |  " + range);
  }
  if (!count) items.push_back("Queue empty");
  setItems(queueList_, items, items[queueIndex_]);
  enable(queueList_, count && !queueRunning_);
  enable(queueUp_, queueIndex_ > 0);
  enable(queueDown_, queueIndex_ + 1 < count);
  BK_set_num(queueEdit_, "visible", count && !queueRunning_);
  BK_set_num(queuePath_, "visible", count != 0);
  if (count) {
    const auto &r = queue_[queueIndex_];
    const auto path = framePath(r.output, r.format, r.first);
    const auto detail = r.file + "\n" + path + "\n" + std::to_string(r.settings.samples) + " samples";
    BK_set_str(queuePath_, "text", path.c_str());
    BK_set_str(queuePath_, "description", detail.c_str());
    BK_set_str(queueList_, "description", detail.c_str());
  }
  const auto text = queueRunning_ ? std::string(pauseQueue_ ? "Continue Queue" : "Pause After Item") :
                                  "Start Queue (" + std::to_string(count) + ")";
  BK_set_str(queueStart_, "text", text.c_str());
  enable(queueStart_, count && (!job_.state().running || live_ || queueRunning_));
  if (persist && !saveQueue(queueFile_, queue_)) message("Could not save render queue to disk", true);
}

void App::showRequest(const RenderRequest &r)
{
  settings_ = r.settings;
  first_ = r.first;
  last_ = r.last;
  step_ = r.step;
  output_ = r.output;
  format_ = r.format;
  compositor_ = r.compositor;
  matchLoss_ = r.matchLoss;
  device_ = r.cpu ? 0 : r.multiGpu ? 2 : 1;
  extraPasses_ = r.extraPasses;
}

void App::runQueue()
{
  if (queueRunning_) {
    pauseQueue_ = !pauseQueue_;
    updateQueue(false);
    return;
  }
  if (queue_.empty() || afterPreview([this] { runQueue(); }) || job_.state().running) return;
  queueRunning_ = true;
  pauseQueue_ = false;
  startQueueItem();
  sync();
}

void App::startQueueItem()
{
  const auto &r = queue_.front();
  queueIndex_ = queueSaved_ = 0;
  file_ = r.file;
  original_ = r.original;
  frame_ = r.first;
  showRequest(r);
  const auto name = fs::path(file_).filename().string();
  BK_set_str(fileLabel_, "text", name.c_str());
  if (window_) BK_window_set_title(window_, (name + " - Brender").c_str());
  previewJob_ = animation_ = false;
  job_.start(r);
  updateQueue(false);
}

void App::checkQueue(const RenderState &s)
{
  if (s.running && s.savedFrames == queueSaved_) return;
  auto &item = queue_.front();
  item.first += (s.savedFrames - queueSaved_) * item.step;
  queueSaved_ = s.savedFrames;
  const bool finished = item.first > item.last;
  if (!s.running) {
    if (finished) queue_.pop_front();
    queueRunning_ = !queue_.empty() && finished && !pauseQueue_ && !s.cancelled && s.error.empty();
    resumeKey_.clear();
    if (queueRunning_) {
      startQueueItem();
      for (const auto &f : sync_) f();
    }
  }
  // A save notification can arrive before the worker announces completion.
  if (!finished || !s.running) updateQueue(true);
}

void App::render(bool animation)
{
  if (queueRunning_ || afterPreview([this, animation] { render(animation); })) return;
  if (job_.state().running) {
    return;
  }
  if (file_.empty()) {
    message("Open a .blend file first", true);
    return;
  }
  BK_focus_node(ctx_, nullptr);  // Takes a value that is still being typed.
  RenderRequest r = request();
  if (animation) {
    saveJob(jobFolder_, r);
  }
  else {
    r.first = r.last = frame_;
    r.save = false;
  }
  previewJob_ = false;
  animation_ = animation;
  job_.start(r);
  refresh();
}

// The animation with the current settings.
RenderRequest App::request() const
{
  RenderRequest r;
  r.file = file_;
  r.first = first_;
  r.last = last_;
  r.step = step_;
  r.save = true;
  r.output = output_;
  r.format = format_;
  r.original = original_;
  r.settings = settings_;
  r.compositor = compositor_;
  r.matchLoss = matchLoss_;
  r.cpu = device_ == 0;
  r.multiGpu = device_ == 2;
  r.extraPasses = extraPasses_;
  r.started = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  return r;
}

// Looks for an animation of the open file that is not complete: the last one that was started here, or else one whose
// frames are where the current settings would save them.
void App::findResume()
{
  const std::string key = file_ + "\n" + output_ + "\n" + format_ + "\n" + std::to_string(first_) + " " + std::to_string(last_) + " " + std::to_string(step_);
  if (file_.empty() || key == resumeKey_) {
    return;
  }
  resumeKey_ = key;
  const std::optional<RenderRequest> saved = loadJob(jobFolder_, file_);
  hasRecord_ = saved.has_value();
  if (saved) {
    resume_ = *saved;
  }
  else {
    resume_ = request();
    resume_.started = 0;
  }
  const FrameCount c = countFrames(resume_);
  canResume_ = c.finished < c.total && (saved || c.finished > 0);
  BK_set_str(resumeButton_, "text", ("Resume Animation (" + std::to_string(c.finished) + " of " + std::to_string(c.total) + " done)").c_str());
}

void App::resume()
{
  if (queueRunning_ || afterPreview([this] { resume(); })) return;
  if (job_.state().running) {
    return;
  }
  resumeKey_.clear();  // Files may have changed since.
  findResume();
  if (file_.empty() || !canResume_) {
    message("There is no unfinished animation to resume", true);
    return;
  }
  RenderRequest r = resume_;
  if (hasRecord_) {
    showRequest(r);
  }
  else {
    r = request();
    r.started = 0;
    saveJob(jobFolder_, r);
  }
  previewJob_ = false;
  r.resume = true;
  animation_ = true;
  job_.start(r);
  sync();
}

// The button follows what the updater does, results are told once.
void App::showUpdate()
{
  using Step = Updater::Step;
  const Updater::State u = updater_.state();
  const bool idle = !job_.state().running;
  std::string text, tip;
  if (u.step == Step::Available) {
    text = "Update to " + u.version;
    tip = Updater::isInstalled() ? "Download the new version. It is installed when you click again" : "Open the page with the new version";
  }
  else if (u.step == Step::Downloading) {
    text = "Downloading Update: " + std::to_string(int(u.progress * 100)) + "%";
  }
  else if (u.step == Step::Ready) {
    text = "Restart and Update to " + u.version;
    tip = "Brender closes, is updated and opens again with this file.\nSettings that you changed here go back to those of the file";
  }
  else if (u.step == Step::Failed && !u.version.empty()) {
    text = "Try Update Again";
    tip = u.error;
  }
  if (!u.notes.empty() && !text.empty()) {
    tip += (tip.empty() ? "" : "\n\n") + ("New in " + u.version) + ":\n" + u.notes;
  }
  BK_set_str(updateButton_, "text", text.c_str());
  BK_set_str(updateButton_, "description", tip.c_str());
  BK_set_num(updateButton_, "visible", !text.empty());
  enable(updateButton_, idle && u.step != Step::Downloading);
  if (u.step == updateStep_) {
    return;
  }
  updateStep_ = u.step;
  if (!idle) {
    return;  // The render has the status bar.
  }
  if (u.step == Step::Ready) {
    message("The update is downloaded, restart to install it");
  }
  else if (u.asked && u.step == Step::Checking) {
    message("Checking for updates...");
  }
  else if (u.asked && u.step == Step::Current) {
    message(std::string("Brender ") + Updater::version() + " is the newest version");
  }
  else if (u.asked && u.step == Step::Available) {
    message("Brender " + u.version + " is available");
  }
  else if (u.asked && u.step == Step::Failed) {
    message("Update: " + u.error, true);
  }
}

void App::update()
{
  const Updater::Step step = updater_.state().step;
  if (job_.state().running) {
    return;
  }
  if (step == Updater::Step::Ready) {
    std::string error;
    if (!updater_.install(file_, error)) {
      message(error, true);
      refresh();
    }
    else if (closing()) {
      BK_window_close(window_);
    }
  }
  else if (!Updater::isInstalled()) {
    ShellExecuteA(nullptr, "open", Updater::page(), nullptr, nullptr, SW_SHOWNORMAL);
  }
  else {
    updater_.download();
    refresh();
  }
}

void App::saveSettings()
{
  std::error_code ec;
  fs::create_directories(settingsFile_.parent_path(), ec);
  std::ofstream(settingsFile_) << "check-updates=" << (checkUpdates_ ? 1 : 0) << "\n";
}

void App::cancel()
{
  deferred_ = {};
  live_ = previewPending_ = false;
  if (window_) KillTimer(HWND(BK_window_handle(window_)), previewTimer);
  if (queueRunning_) pauseQueue_ = true;
  if (job_.state().running) job_.cancel();
  refresh();
}

// Shaders may still be compiling, which cannot be interrupted, so the wait is limited.
bool App::closing()
{
  pauseQueue_ = true;
  live_ = false;
  deferred_ = {};
  job_.cancel();
  if (!job_.wait(0.3)) {
    ShowWindow(HWND(BK_window_handle(window_)), SW_HIDE);
    if (!job_.wait(5)) {
      TerminateProcess(GetCurrentProcess(), 0);
    }
  }
  if (queueRunning_ && !job_.state().running) checkQueue(job_.state());
  return true;
}

LRESULT CALLBACK App::dropProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data)
{
  if (msg == WM_TIMER && wp == previewTimer) {
    reinterpret_cast<App *>(data)->tickPreview();
    return 0;
  }
  if (msg == WM_DROPFILES) {
    char path[4096] = "";
    DragQueryFileA(HDROP(wp), 0, path, sizeof(path));
    DragFinish(HDROP(wp));
    reinterpret_cast<App *>(data)->open(path);
    return 0;
  }
  return DefSubclassProc(hwnd, msg, wp, lp);
}

int App::run(const std::string &file, bool startRender)
{
  BK_window_wake_init([] { self_->refresh(); });
  window_ = BK_window_new(ctx_, "Brender", 1360, 820);
  if (!window_) {
    return 1;
  }
  BKWindowCallbacks cb{};
  cb.data = this;
  cb.on_close = [](void *data, BKWindow *) { return int(static_cast<App *>(data)->closing()); };
  BK_window_set_callbacks(window_, &cb);
  BK_window_wm(window_, "minsize", 800, 500);
  const HWND hwnd = HWND(BK_window_handle(window_));
  for (const auto &[kind, metric] : {std::pair(ICON_BIG, SM_CXICON), std::pair(ICON_SMALL, SM_CXSMICON)}) {
    const int size = GetSystemMetricsForDpi(metric, GetDpiForWindow(hwnd));
    SendMessageW(hwnd, WM_SETICON, WPARAM(kind), LPARAM(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, LR_SHARED)));
  }
  const BOOL dark = TRUE;
  DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
  SetWindowSubclass(hwnd, dropProc, 1, DWORD_PTR(this));
  DragAcceptFiles(hwnd, TRUE);
  if (!file.empty()) {
    open(file);
  }
  BK_window_show(window_);
  if (checkUpdates_) {
    updater_.check(false);
  }
  if (startRender) {
    render(false);
  }
  BK_window_run();
  return 0;
}

// Draws the window without opening one, for tests.
bool App::screenshot(const std::string &path, const std::string &file, int w, int h)
{
  if (!file.empty()) {
    open(file);
  }
  BuiRaster *r = BUI_raster_create(w, h);
  BK_render(ctx_, r, w, h, 1);
  const uint32_t *px = BUI_raster_pixels(r);
  std::vector<vec4> image(size_t(w) * size_t(h));
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      const uint32_t c = px[size_t(y) * size_t(w) + size_t(x)];
      image[size_t(h - 1 - y) * size_t(w) + size_t(x)] = vec4(float(c >> 16 & 255), float(c >> 8 & 255), float(c & 255), 255) / 255.0f;
    }
  }
  std::string error;
  const bool ok = writeImage(path, w, h, image, true, error);
  return ok;  // The context keeps the raster until the program ends.
}

}  // namespace

// Brender [file.blend] [--render] [--screenshot image.png]
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
  std::string file, shot;
  bool render = false;
  for (int i = 1; i < __argc; i++) {
    const std::string a = __argv[i];
    if (a == "--render") {
      render = true;
    }
    else if (a == "--screenshot" && i + 1 < __argc) {
      shot = __argv[++i];
    }
    else {
      file = a;
    }
  }
  char exe[MAX_PATH];
  GetModuleFileNameA(nullptr, exe, MAX_PATH);
  const fs::path dir = fs::path(exe).parent_path();
  const std::string shaders = fs::exists(dir / "shaders") ? (dir / "shaders").string() : SHADER_DIR;
  BK_set_theme("dark");
  BK_set_scale(std::max(1.0f, float(GetDpiForSystem()) / 96));  // Before the widgets are made, some take sizes in pixels.
  App app(shaders, (dir / "colormanagement" / "config.ocio").string());
  if (!shot.empty()) {
    return app.screenshot(shot, file, 1360, 820) ? 0 : 1;
  }
  return app.run(file, render);
}
