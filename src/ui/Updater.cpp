#include "Updater.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <bcrypt.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>
#include <vector>

#include "version.h"

namespace brw {

namespace fs = std::filesystem;

static const char FEED[] = "https://github.com/ManGuy-Legend/Brender/releases/latest/download/update.txt";
static const char PAGE[] = "https://github.com/ManGuy-Legend/Brender/releases/latest";
// The public half of the signing key (ECDSA, P-256): x and y. tools/release.ps1 has the other one.
static const char KEY[] = "f5a5b9eda8c6947da63d76ad2f999d336c6b5f7866f98bdbe4d9d01f4ec11e255cd01ec3b813a682fe5287bf2c433da8d9105f61604cb93680dde88583aa5017";

namespace {

struct Release {
  std::string version, url, sha256, notes;
  uint64_t size = 0;
};

std::wstring wide(const std::string &s)
{
  std::wstring r(size_t(MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0)), 0);
  MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), r.data(), int(r.size()));
  return r;
}

std::vector<uint8_t> fromHex(const std::string &s)
{
  const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
  std::vector<uint8_t> r;
  for (size_t i = 0; i + 1 < s.size(); i += 2) {
    const int a = digit(s[i]), b = digit(s[i + 1]);
    if (a < 0 || b < 0) return {};
    r.push_back(uint8_t(a << 4 | b));
  }
  return s.size() % 2 ? std::vector<uint8_t>() : r;
}

class Sha256 {
 public:
  Sha256() { ok_ = BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash_, nullptr, 0, nullptr, 0, 0) >= 0; }
  ~Sha256()
  {
    if (hash_) BCryptDestroyHash(hash_);
  }
  Sha256(const Sha256 &) = delete;
  void add(const void *data, size_t size) { ok_ = ok_ && BCryptHashData(hash_, PUCHAR(data), ULONG(size), 0) >= 0; }
  std::vector<uint8_t> finish()  // Empty after an error.
  {
    std::vector<uint8_t> r(32);
    ok_ = ok_ && BCryptFinishHash(hash_, r.data(), ULONG(r.size()), 0) >= 0;
    return ok_ ? r : std::vector<uint8_t>();
  }

 private:
  BCRYPT_HASH_HANDLE hash_ = nullptr;
  bool ok_ = false;
};

bool isSigned(const std::string &text, const std::string &signature)
{
  Sha256 h;
  h.add(text.data(), text.size());
  std::vector<uint8_t> digest = h.finish(), sign = fromHex(signature);
  const std::vector<uint8_t> point = fromHex(KEY);
  if (digest.empty() || sign.size() != 64 || point.size() != 64) {
    return false;
  }
  std::vector<uint8_t> blob(sizeof(BCRYPT_ECCKEY_BLOB));
  *reinterpret_cast<BCRYPT_ECCKEY_BLOB *>(blob.data()) = {BCRYPT_ECDSA_PUBLIC_P256_MAGIC, 32};
  blob.insert(blob.end(), point.begin(), point.end());
  BCRYPT_KEY_HANDLE key = nullptr;
  if (BCryptImportKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key, blob.data(), ULONG(blob.size()), 0) < 0) {
    return false;
  }
  const bool good = BCryptVerifySignature(key, nullptr, digest.data(), ULONG(digest.size()), sign.data(), ULONG(sign.size()), 0) == 0;
  BCryptDestroyKey(key);
  return good;
}

// Numbers separated by dots. Anything else is not a version.
std::optional<std::array<int, 4>> parseVersion(const std::string &s)
{
  std::array<int, 4> r{};
  size_t part = 0, digits = 0;
  for (const char c : s) {
    if (c == '.' && digits && part < 3) {
      part++;
      digits = 0;
    }
    else if (c >= '0' && c <= '9' && ++digits < 6) {
      r[part] = r[part] * 10 + (c - '0');
    }
    else {
      return std::nullopt;
    }
  }
  return digits ? std::optional(r) : std::nullopt;
}

std::optional<Release> parseFeed(const std::string &text, std::string &error)
{
  const size_t end = text.find('\n');
  const std::string first = text.substr(0, end), name = "signature=";
  if (end == std::string::npos || first.rfind(name, 0) != 0) {
    error = "the server sent something else than expected";
    return std::nullopt;
  }
  const std::string body = text.substr(end + 1);
  if (!isSigned(body, first.substr(name.size()))) {
    error = "the update is not signed by Brender's author and was ignored";
    return std::nullopt;
  }
  Release r;
  std::istringstream lines(body);
  for (std::string line; std::getline(lines, line);) {
    const size_t at = line.find('=');
    const std::string key = line.substr(0, at), value = at == std::string::npos ? "" : line.substr(at + 1);
    if (key == "version") r.version = value;
    else if (key == "url") r.url = value;
    else if (key == "sha256") r.sha256 = value;
    else if (key == "size") r.size = strtoull(value.c_str(), nullptr, 10);
    else if (key == "note") r.notes += (r.notes.empty() ? "" : "\n") + value;
  }
  if (!parseVersion(r.version) || r.url.rfind(std::string(FEED).substr(0, 5), 0) != 0 || r.sha256.size() != 64 || !r.size) {
    error = "the update information is incomplete";
    return std::nullopt;
  }
  return r;
}

// Reads a file from the web in pieces. `sink` gets each of them and the size of the whole, and stops by returning false.
bool fetch(const std::string &url, const std::function<bool(const char *, size_t)> &sink, std::string &error)
{
  struct Handle {
    HINTERNET h;
    ~Handle()
    {
      if (h) WinHttpCloseHandle(h);
    }
  };
  const std::wstring address = wide(url);
  URL_COMPONENTS u{sizeof(u)};
  u.dwHostNameLength = u.dwUrlPathLength = u.dwExtraInfoLength = DWORD(-1);
  if (!WinHttpCrackUrl(address.c_str(), 0, 0, &u)) {
    error = "the address is wrong";
    return false;
  }
  const std::wstring host(u.lpszHostName, u.dwHostNameLength), path = std::wstring(u.lpszUrlPath, u.dwUrlPathLength) + std::wstring(u.lpszExtraInfo, u.dwExtraInfoLength);
  const Handle session{WinHttpOpen(L"Brender/" BRENDER_VERSION_TEXT, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
  if (session.h) WinHttpSetTimeouts(session.h, 10000, 10000, 15000, 30000);
  const Handle connection{session.h ? WinHttpConnect(session.h, host.c_str(), u.nPort, 0) : nullptr};
  const Handle request{connection.h ? WinHttpOpenRequest(connection.h, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : nullptr};
  if (!request.h || !WinHttpSendRequest(request.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) || !WinHttpReceiveResponse(request.h, nullptr)) {
    error = "there is no connection to the server";
    return false;
  }
  DWORD status = 0, size = sizeof(status);
  WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
  if (status != 200) {
    error = "the server answered with error " + std::to_string(status);
    return false;
  }
  std::vector<char> buffer(1 << 18);
  for (;;) {
    DWORD n = 0;
    if (!WinHttpReadData(request.h, buffer.data(), DWORD(buffer.size()), &n)) {
      error = "the connection was lost";
      return false;
    }
    if (!n) {
      return true;
    }
    if (!sink(buffer.data(), n)) {
      return false;
    }
  }
}

fs::path folder() { return fs::temp_directory_path() / "Brender-update"; }

fs::path programFolder()
{
  wchar_t exe[MAX_PATH * 4] = L"";
  GetModuleFileNameW(nullptr, exe, DWORD(std::size(exe)));
  return fs::path(exe).parent_path();
}

// Other windows and command line renders of the same installation, which the setup file would close.
bool othersRun()
{
  const fs::path here = programFolder();
  const HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  PROCESSENTRY32W p{sizeof(p)};
  bool found = false;
  for (BOOL more = Process32FirstW(list, &p); more && !found; more = Process32NextW(list, &p)) {
    if (p.th32ProcessID == GetCurrentProcessId() || (_wcsicmp(p.szExeFile, L"Brender.exe") && _wcsicmp(p.szExeFile, L"brender-cli.exe"))) {
      continue;
    }
    if (const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p.th32ProcessID)) {
      wchar_t path[MAX_PATH * 4] = L"";
      DWORD n = DWORD(std::size(path));
      std::error_code ec;
      found = QueryFullProcessImageNameW(process, 0, path, &n) && fs::equivalent(fs::path(path).parent_path(), here, ec);
      CloseHandle(process);
    }
  }
  CloseHandle(list);
  return found;
}

}  // namespace

struct Updater::Shared {
  std::mutex mutex;
  State state;
  Release release;
  std::function<void()> changed;  // Empty once the window is gone.

  template<typename F> bool update(const F &f)  // False when nobody waits for the result anymore.
  {
    const std::lock_guard lock(mutex);
    if (!changed) {
      return false;
    }
    f(state);
    changed();
    return true;
  }
  void fail(const std::string &error)
  {
    update([&](State &s) {
      s.step = Step::Failed;
      s.error = error;
    });
  }
};

Updater::Updater(std::function<void()> changed) : shared_(std::make_shared<Shared>())
{
  shared_->changed = std::move(changed);
}

Updater::~Updater()
{
  const std::lock_guard lock(shared_->mutex);
  shared_->changed = nullptr;
}

Updater::State Updater::state() const
{
  const std::lock_guard lock(shared_->mutex);
  return shared_->state;
}

const char *Updater::version() { return BRENDER_VERSION_TEXT; }
const char *Updater::page() { return PAGE; }

bool Updater::isInstalled()
{
  std::error_code ec;
  return fs::exists(programFolder() / "unins000.exe", ec);
}

void Updater::check(bool asked)
{
  {
    const std::lock_guard lock(shared_->mutex);
    State &s = shared_->state;
    if (s.step == Step::Checking || s.step == Step::Downloading || s.step == Step::Ready) {
      s.asked |= asked;
      return;
    }
    s = {};
    s.step = Step::Checking;
    s.asked = asked;
  }
  std::thread([shared = shared_] {
    std::error_code ec;
    if (!othersRun()) {
      fs::remove_all(folder(), ec);  // The setup file of the last update.
    }
    std::string text, error;
    if (!fetch(FEED, [&](const char *data, size_t n) { return text.append(data, n).size() < 65536; }, error)) {
      return shared->fail(error.empty() ? "the server sent something else than expected" : error);
    }
    const std::optional<Release> r = parseFeed(text, error);
    if (!r) {
      return shared->fail(error);
    }
    shared->update([&](State &s) {
      shared->release = *r;
      s.version = r->version;
      s.notes = r->notes;
      s.step = *parseVersion(r->version) > *parseVersion(BRENDER_VERSION_TEXT) ? Step::Available : Step::Current;
    });
  }).detach();
}

// Opens the file so that nobody can change it, and compares it with what was signed.
static HANDLE openVerified(const fs::path &path, const Release &r)
{
  const HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
  if (f == INVALID_HANDLE_VALUE) {
    return f;
  }
  Sha256 h;
  uint64_t size = 0;
  std::vector<char> buffer(1 << 20);
  for (DWORD n = 0; ReadFile(f, buffer.data(), DWORD(buffer.size()), &n, nullptr) && n;) {
    h.add(buffer.data(), n);
    size += n;
  }
  const std::vector<uint8_t> digest = h.finish();
  if (digest.empty() || size != r.size || digest != fromHex(r.sha256)) {
    CloseHandle(f);
    return INVALID_HANDLE_VALUE;
  }
  return f;
}

static fs::path setupPath(const Release &r) { return folder() / ("Brender-Setup-" + r.version + ".exe"); }

void Updater::download()
{
  Release r;
  {
    const std::lock_guard lock(shared_->mutex);
    if (shared_->state.step != Step::Available && !(shared_->state.step == Step::Failed && shared_->release.size)) {
      return;
    }
    r = shared_->release;
    shared_->state.step = Step::Downloading;
    shared_->state.progress = 0;
    shared_->state.asked = true;
    shared_->state.error.clear();
  }
  std::thread([shared = shared_, r] {
    std::error_code ec;
    fs::create_directories(folder(), ec);
    const fs::path path = setupPath(r);
    const HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
      return shared->fail("the update cannot be saved in the temporary folder");
    }
    std::string error;
    uint64_t done = 0;
    int shown = -1;
    const bool complete = fetch(
        r.url,
        [&](const char *data, size_t n) {
          DWORD written = 0;
          done += n;
          if (done > r.size) {
            error = "the file is not the one that was announced";
            return false;
          }
          if (!WriteFile(f, data, DWORD(n), &written, nullptr) || written != n) {
            error = "there is not enough space for the update";
            return false;
          }
          const int percent = int(done * 100 / r.size);
          return percent == shown || shared->update([&](State &s) { s.progress = float(shown = percent) / 100; });
        },
        error);
    CloseHandle(f);
    const HANDLE good = complete ? openVerified(path, r) : INVALID_HANDLE_VALUE;
    if (good == INVALID_HANDLE_VALUE) {
      fs::remove(path, ec);
      return shared->fail(complete ? "the downloaded file is damaged or was changed, it has been deleted" : error);
    }
    CloseHandle(good);
    shared->update([](State &s) { s.step = Step::Ready; });
  }).detach();
}

bool Updater::install(const std::string &file, std::string &error)
{
  Release r;
  {
    const std::lock_guard lock(shared_->mutex);
    r = shared_->release;
  }
  if (othersRun()) {
    error = "Close the other Brender windows and renders first";
    return false;
  }
  const fs::path path = setupPath(r);
  const HANDLE f = openVerified(path, r);  // Stays open until the setup file runs.
  if (f == INVALID_HANDLE_VALUE) {
    shared_->fail("the downloaded file is damaged or was changed");
    error = "The downloaded file is damaged or was changed";
    return false;
  }
  std::wstring arguments = L"/SP- /SILENT /NORESTART /CLOSEAPPLICATIONS /UPDATE=1";
  if (!file.empty() && file.find('"') == std::string::npos) {
    arguments += L" \"/REOPEN=" + wide(file) + L"\"";
  }
  SHELLEXECUTEINFOW x{sizeof(x)};
  x.fMask = SEE_MASK_NOASYNC;
  x.lpFile = path.c_str();
  x.lpParameters = arguments.c_str();
  x.nShow = SW_SHOWNORMAL;
  const bool started = ShellExecuteExW(&x);
  CloseHandle(f);
  if (!started) {
    error = "The setup file could not be started";
  }
  return started;
}

}  // namespace brw
