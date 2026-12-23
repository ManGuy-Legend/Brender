#include "Evaluator.h"

#include "../../eval/Stream.h"

#include <filesystem>

#include "SceneBuild.h"

namespace fs = std::filesystem;

namespace brw {

static fs::path programPath()
{
  char exe[MAX_PATH];
  GetModuleFileNameA(nullptr, exe, MAX_PATH);
  return fs::path(exe).parent_path() / "evaluation" / "brender-eval.exe";
}

struct Evaluator::Process {
  HANDLE pipe = INVALID_HANDLE_VALUE, process = nullptr, job = nullptr;

  Process()
  {
    static std::atomic<int> count = 0;
    const std::string name = "\\\\.\\pipe\\brender-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(count++);
    pipe = CreateNamedPipeA(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS, 1, 1 << 20, 1 << 20, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) {
      throw std::runtime_error("cannot create a pipe for the scene evaluation");
    }
    const std::string exe = programPath().string();
    std::string command = "\"" + exe + "\" " + name;
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    // The evaluation ends with this program, whatever happens to it.
    job = CreateJobObjectA(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof(limit));
    const DWORD show = getenv("BRENDER_EVAL_LOG") ? 0 : CREATE_NO_WINDOW;
    if (!CreateProcessA(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED | show, nullptr, nullptr, &si, &pi)) {
      CloseHandle(pipe);
      CloseHandle(job);
      throw std::runtime_error("cannot start " + exe);
    }
    AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    process = pi.hProcess;
    OVERLAPPED o{};
    o.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    bool connected = ConnectNamedPipe(pipe, &o) || GetLastError() == ERROR_PIPE_CONNECTED;
    if (!connected && GetLastError() == ERROR_IO_PENDING) {
      const HANDLE wait[2] = {o.hEvent, process};
      connected = WaitForMultipleObjects(2, wait, FALSE, 60000) == WAIT_OBJECT_0;
      if (!connected) {
        CancelIo(pipe);
      }
    }
    CloseHandle(o.hEvent);
    if (!connected) {
      stop();
      throw std::runtime_error("the scene evaluation did not start");
    }
  }
  ~Process() { stop(); }

  void stop()
  {
    if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
    if (process) {
      if (WaitForSingleObject(process, 300) != WAIT_OBJECT_0) TerminateProcess(process, 1);
      CloseHandle(process);
    }
    if (job) CloseHandle(job);
    pipe = INVALID_HANDLE_VALUE;
    process = job = nullptr;
  }

  // Waits for one part of a message, watching for a cancelled render and for the end of the program.
  void transfer(void *p, size_t n, bool write, const std::atomic<bool> *cancel)
  {
    uint8_t *b = static_cast<uint8_t *>(p);
    const HANDLE event = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    while (n) {
      const DWORD part = DWORD(std::min<size_t>(n, 1u << 26));
      OVERLAPPED o{};
      o.hEvent = event;
      ResetEvent(event);
      const BOOL started = write ? WriteFile(pipe, b, part, nullptr, &o) : ReadFile(pipe, b, part, nullptr, &o);
      DWORD done = 0;
      bool ok = started || GetLastError() == ERROR_IO_PENDING;
      while (ok && WaitForSingleObject(event, 50) == WAIT_TIMEOUT) {
        if (cancel && *cancel) {
          CancelIoEx(pipe, &o);
          GetOverlappedResult(pipe, &o, &done, TRUE);
          CloseHandle(event);
          throw RenderCancelled{};
        }
      }
      ok = ok && GetOverlappedResult(pipe, &o, &done, TRUE) && done;
      if (!ok) {
        CloseHandle(event);
        throw std::runtime_error("the scene evaluation ended unexpectedly");
      }
      b += done;
      n -= done;
    }
    CloseHandle(event);
  }
  void send(stream::Writer &w)
  {
    uint64_t n = w.data.size();
    transfer(&n, sizeof(n), true, nullptr);
    transfer(w.data.data(), w.data.size(), true, nullptr);
  }
  stream::Reader receive(const std::atomic<bool> *cancel)
  {
    uint64_t n = 0;
    transfer(&n, sizeof(n), false, cancel);
    std::vector<uint8_t> d(static_cast<size_t>(n));
    transfer(d.data(), d.size(), false, nullptr);
    stream::Reader r(std::move(d));
    if (r.kind == stream::FAILED) {
      throw std::runtime_error(r.str());
    }
    return r;
  }
};

Evaluator::Evaluator() = default;

Evaluator::~Evaluator()
{
  process_.reset();
  file_.reset();
  std::error_code ec;
  if (!folder_.empty()) {
    fs::remove_all(folder_, ec);
  }
}

bool Evaluator::available()
{
  std::error_code ec;
  return fs::exists(programPath(), ec);
}

static std::vector<std::string> strings(stream::Reader &r)
{
  std::vector<std::string> v(r.get<uint32_t>());
  for (std::string &s : v) {
    s = r.str();
  }
  return v;
}

void Evaluator::open(const std::string &path)
{
  const std::string full = fs::absolute(path).string();
  std::error_code ec;
  const int64_t time = fs::last_write_time(full, ec).time_since_epoch().count();
  if (ec) {
    throw std::runtime_error("cannot open " + full);
  }
  if (process_ && file_ && full == path_ && time == time_) {
    return;
  }
  file_.reset();
  if (folder_.empty()) {
    static std::atomic<int> count = 0;
    folder_ = (fs::temp_directory_path() / ("brender_" + std::to_string(GetCurrentProcessId()) + "_" + std::to_string(count++))).string() + "\\";
    fs::create_directories(folder_);
  }
  try {
    if (!process_) {
      process_ = std::make_unique<Process>();
    }
    const std::string copy = copyPath();
    stream::Writer w(stream::OPEN);
    w.str(full);
    w.str(copy);
    w.str(folder_);
    // Blender 5.3 files name one node tree for the compositor. The newer evaluation takes some of them for
    // files of its own kind, with a list of effects, and would drop it.
    std::string currentScene;
    std::vector<std::pair<std::string, std::string>> trees;
    try {
      BlendFile f;
      f.open(full);
      if (const Ref current = f.global().ptr("curscene")) currentScene = current.idName();
      for (const Ref &sc : f.ids("SC")) {
        if (const Ref tree = sc.has("compositor_effects") ? Ref() : sc.ptr("compositing_node_group")) {
          trees.emplace_back("SC" + sc.idName(), "NT" + tree.idName());
        }
      }
    }
    catch (const std::exception &) {
      // The evaluation reports what is wrong with the file, or reads it all the same.
    }
    w.put(uint32_t(trees.size()));
    for (const auto &[scene, tree] : trees) {
      w.str(scene);
      w.str(tree);
    }
    process_->send(w);
    stream::Reader r = process_->receive(cancel);
    warnings_ = strings(r);
    file_ = std::make_shared<BlendFile>();
    file_->open(copy);
    // The stripped evaluation copy can have a different current scene.
    Ref sc = file_->idByName("SC", currentScene);
    if (!sc) sc = file_->global().ptr("curscene");
    if (!sc && !file_->ids("SC").empty()) {
      sc = file_->ids("SC")[0];
    }
    if (!sc) {
      throw std::runtime_error("no scene in file");
    }
    scene_ = "SC" + sc.idName();
    frame_ = sc.sub("r").i("cfra");
  }
  catch (...) {
    process_.reset();
    file_.reset();
    throw;
  }
  path_ = full;
  time_ = time;
}

Evaluator::Image Evaluator::render(int frame, const Settings &size, bool postprocess, bool animation, const RenderLayer &layer)
{
  stream::Writer w(stream::RENDER);
  w.str(scene_);
  w.put(int32_t(frame));
  w.put(int32_t(size.width));
  w.put(int32_t(size.height));
  w.put(int32_t(size.percentage));
  w.put(uint8_t(postprocess));
  w.put(uint8_t(animation));
  w.str(size.cameraOverride);
  bool stopped = false;
  try {
    process_->send(w);
    while (true) {
      stream::Reader r = process_->receive(cancel);
      if (r.kind == stream::IMAGE) {
        Image image;
        image.width = r.get<int32_t>();
        image.height = r.get<int32_t>();
        image.pixels = r.array<vec4>();
        image.warnings = strings(r);
        return image;
      }
      std::vector<Pass> passes;
      int width = 0, height = 0;
      {
        Scene s = buildScene(file_, r);
        r = stream::Reader({});  // Large, and no longer needed.
        try {
          passes = layer(s);
        }
        catch (const RenderCancelled &) {
          // Let the render pipeline end, so that the file stays open for the next render.
          stream::Writer stop(stream::CANCEL);
          process_->send(stop);
          try {
            while (process_->receive(nullptr).kind != stream::IMAGE) {
            }
          }
          catch (const std::exception &) {
          }
          stopped = true;
          throw;
        }
        width = std::max(s.settings.width * s.settings.percentage / 100, 1);
        height = std::max(s.settings.height * s.settings.percentage / 100, 1);
      }
      stream::Writer a(stream::PASSES);
      a.put(int32_t(width));
      a.put(int32_t(height));
      a.put(uint32_t(passes.size()));
      for (const Pass &p : passes) {
        a.str(p.name);
        a.put(int32_t(p.channels));
        a.array(p.values.data(), p.values.size(), sizeof(float));
      }
      process_->send(a);
    }
  }
  catch (...) {
    if (stopped) {
      throw;
    }
    // Its state is unknown. The next render starts it again.
    process_.reset();
    file_.reset();
    throw;
  }
}

}  // namespace brw
