#include "platform/voice/voice_model_manager.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <cwchar>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "platform/win32/win32_utils.hpp"

namespace wd::platform {

namespace {

constexpr const wchar_t* kSenseVoiceArchiveUrl =
    L"https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/"
    L"sherpa-onnx-sense-voice-zh-en-ja-ko-yue-int8-2024-07-17.tar.bz2";
constexpr const wchar_t* kSileroVadUrl =
    L"https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/silero_vad.onnx";

constexpr const wchar_t* kSenseVoiceDirName = L"sense-voice";
constexpr const wchar_t* kSenseVoiceModelFile = L"model.int8.onnx";
constexpr const wchar_t* kSenseVoiceTokensFile = L"tokens.txt";
constexpr const wchar_t* kSileroVadFile = L"silero_vad.onnx";
constexpr const wchar_t* kTempDirName = L"_tmp";
constexpr const wchar_t* kArchiveTempFile = L"sense-voice.tar.bz2.part";
constexpr const wchar_t* kVadTempFile = L"silero_vad.onnx.part";
constexpr const wchar_t* kExtractSubDir = L"extract_sv";

constexpr int kResolveTimeoutMs = 15000;
constexpr int kConnectTimeoutMs = 15000;
constexpr int kSendTimeoutMs = 30000;
constexpr int kReceiveTimeoutMs = 60000;
constexpr DWORD kChunkBytes = 64 * 1024;
constexpr DWORD kTarPollMs = 100;
constexpr float kDownloadProgressWeight = 0.90f;

class WinHttpHandle {
 public:
  explicit WinHttpHandle(HINTERNET h = nullptr) : handle_(h) {}
  ~WinHttpHandle() { reset(); }
  WinHttpHandle(const WinHttpHandle&) = delete;
  WinHttpHandle& operator=(const WinHttpHandle&) = delete;

  HINTERNET get() const { return handle_; }
  explicit operator bool() const { return handle_ != nullptr; }
  void reset(HINTERNET h = nullptr) {
    if (handle_ != nullptr) {
      WinHttpCloseHandle(handle_);
    }
    handle_ = h;
  }

 private:
  HINTERNET handle_{nullptr};
};

bool isNonEmptyRegularFile(const std::filesystem::path& path) {
  if (path.empty()) return false;
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec) || ec) return false;
  const auto sz = std::filesystem::file_size(path, ec);
  return !ec && sz > 0;
}

bool moveFileReplace(const std::filesystem::path& src, const std::filesystem::path& dst) {
  std::error_code ec;
  std::filesystem::create_directories(dst.parent_path(), ec);
  if (ec) return false;

  if (MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
    return true;
  }
  return false;
}

std::filesystem::path systemTarExePath() {
  wchar_t sysDir[MAX_PATH]{};
  const UINT len = GetSystemDirectoryW(sysDir, MAX_PATH);
  if (len > 0 && len < MAX_PATH) {
    std::filesystem::path candidate = std::filesystem::path(std::wstring(sysDir, len)) / L"tar.exe";
    if (isNonEmptyRegularFile(candidate)) {
      return candidate;
    }
  }
  return std::filesystem::path(L"tar.exe");
}

bool extractTarBz2Hidden(
    const std::filesystem::path& archivePath,
    const std::filesystem::path& destDir,
    const std::atomic<bool>& cancelRequested) {
  std::error_code ec;
  std::filesystem::remove_all(destDir, ec);
  ec.clear();
  std::filesystem::create_directories(destDir, ec);
  if (ec) return false;

  const std::filesystem::path tarExe = systemTarExePath();
  std::wstring cmdLine = L"\"" + tarExe.wstring() + L"\" -xjf \"" + archivePath.wstring() +
                         L"\" -C \"" + destDir.wstring() + L"\"";

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESHOWWINDOW;
  si.wShowWindow = SW_HIDE;

  PROCESS_INFORMATION pi{};
  const BOOL created = CreateProcessW(
      nullptr,
      cmdLine.data(),
      nullptr,
      nullptr,
      FALSE,
      CREATE_NO_WINDOW,
      nullptr,
      nullptr,
      &si,
      &pi);
  if (!created) {
    return false;
  }

  bool cancelled = false;
  DWORD exitCode = 1;
  for (;;) {
    if (cancelRequested.load(std::memory_order_acquire)) {
      cancelled = true;
      TerminateProcess(pi.hProcess, 1);
      WaitForSingleObject(pi.hProcess, 2000);
      break;
    }
    const DWORD waitRes = WaitForSingleObject(pi.hProcess, kTarPollMs);
    if (waitRes == WAIT_OBJECT_0) {
      GetExitCodeProcess(pi.hProcess, &exitCode);
      break;
    }
    if (waitRes == WAIT_FAILED) {
      break;
    }
  }

  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return !cancelled && exitCode == 0;
}

std::filesystem::path findFileRecursive(const std::filesystem::path& root, const wchar_t* targetFileName) {
  std::error_code ec;
  if (!std::filesystem::exists(root, ec) || ec) return {};

  std::filesystem::recursive_directory_iterator it(
      root, std::filesystem::directory_options::skip_permission_denied, ec);
  std::filesystem::recursive_directory_iterator end;
  for (; !ec && it != end; it.increment(ec)) {
    std::error_code entryEc;
    if (!it->is_regular_file(entryEc) || entryEc) continue;
    const std::wstring name = it->path().filename().wstring();
    if (_wcsicmp(name.c_str(), targetFileName) == 0) {
      return it->path();
    }
  }
  return {};
}

struct ProgressAccumulator {
  std::uint64_t completedBytes{0};
  std::uint64_t completedTotal{0};
};

}  // namespace

bool VoiceModelPaths::senseVoiceReady() const {
  return isNonEmptyRegularFile(senseVoiceModel) && isNonEmptyRegularFile(senseVoiceTokens);
}

bool VoiceModelPaths::vadReady() const {
  return isNonEmptyRegularFile(sileroVad);
}

struct VoiceModelManager::Impl {
  explicit Impl(std::wstring folder) : dataSubFolder(std::move(folder)) {}

  std::wstring dataSubFolder;
  mutable std::mutex statusMutex;
  VoiceModelDownloadStatus currentStatus{};
  std::atomic<bool> cancelRequested{false};
  std::atomic<bool> workerRunning{false};
  std::thread worker;

  std::filesystem::path userModelsDir() const {
    return localAppDataDir(dataSubFolder) / L"models";
  }

  VoiceModelPaths resolvePaths() const {
    VoiceModelPaths out;
    const std::filesystem::path bundledBase = executableDir() / L"assets" / L"asr";
    const std::filesystem::path userBase = userModelsDir();

    const std::filesystem::path bundledSvDir = bundledBase / kSenseVoiceDirName;
    const std::filesystem::path bundledSvModel = bundledSvDir / kSenseVoiceModelFile;
    const std::filesystem::path bundledSvTokens = bundledSvDir / kSenseVoiceTokensFile;

    const std::filesystem::path userSvDir = userBase / kSenseVoiceDirName;
    const std::filesystem::path userSvModel = userSvDir / kSenseVoiceModelFile;
    const std::filesystem::path userSvTokens = userSvDir / kSenseVoiceTokensFile;

    if (isNonEmptyRegularFile(bundledSvModel) && isNonEmptyRegularFile(bundledSvTokens)) {
      out.senseVoiceModel = bundledSvModel;
      out.senseVoiceTokens = bundledSvTokens;
    } else if (isNonEmptyRegularFile(userSvModel) && isNonEmptyRegularFile(userSvTokens)) {
      out.senseVoiceModel = userSvModel;
      out.senseVoiceTokens = userSvTokens;
    }

    const std::filesystem::path bundledVad = bundledBase / kSileroVadFile;
    const std::filesystem::path userVad = userBase / kSileroVadFile;
    if (isNonEmptyRegularFile(bundledVad)) {
      out.sileroVad = bundledVad;
    } else if (isNonEmptyRegularFile(userVad)) {
      out.sileroVad = userVad;
    }

    return out;
  }

  void updateStatus(
      VoiceModelDownloadState state,
      float progress,
      std::uint64_t bytesDone,
      std::uint64_t bytesTotal,
      std::string errorId = {}) {
    std::lock_guard<std::mutex> lock(statusMutex);
    currentStatus.state = state;
    currentStatus.progress = std::clamp(progress, 0.0f, 1.0f);
    currentStatus.bytesDone = bytesDone;
    currentStatus.bytesTotal = bytesTotal;
    currentStatus.errorId = std::move(errorId);
  }

  bool downloadFile(
      const wchar_t* url,
      const std::filesystem::path& destTempPath,
      ProgressAccumulator& acc,
      bool hasExtractionStage) {
    if (cancelRequested.load(std::memory_order_acquire)) return false;

    std::error_code ec;
    std::filesystem::create_directories(destTempPath.parent_path(), ec);
    if (ec) return false;

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t hostBuf[256]{};
    wchar_t pathBuf[2048]{};
    wchar_t extraBuf[1024]{};
    uc.lpszHostName = hostBuf;
    uc.dwHostNameLength = static_cast<DWORD>(std::size(hostBuf));
    uc.lpszUrlPath = pathBuf;
    uc.dwUrlPathLength = static_cast<DWORD>(std::size(pathBuf));
    uc.lpszExtraInfo = extraBuf;
    uc.dwExtraInfoLength = static_cast<DWORD>(std::size(extraBuf));

    const DWORD urlLen = static_cast<DWORD>(std::wcslen(url));
    if (!WinHttpCrackUrl(url, urlLen, 0, &uc)) {
      return false;
    }

    std::wstring pathAndQuery(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength > 0) {
      pathAndQuery.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    }
    std::wstring host(uc.lpszHostName, uc.dwHostNameLength);

    WinHttpHandle hSession(WinHttpOpen(
        L"WristDesk/1.0",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0));
    if (!hSession) return false;

    WinHttpSetTimeouts(
        hSession.get(), kResolveTimeoutMs, kConnectTimeoutMs, kSendTimeoutMs, kReceiveTimeoutMs);

    WinHttpHandle hConnect(WinHttpConnect(hSession.get(), host.c_str(), uc.nPort, 0));
    if (!hConnect) return false;

    const DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    WinHttpHandle hRequest(WinHttpOpenRequest(
        hConnect.get(),
        L"GET",
        pathAndQuery.c_str(),
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        flags));
    if (!hRequest) return false;

    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(
        hRequest.get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

    if (!WinHttpSendRequest(
            hRequest.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
      return false;
    }
    if (!WinHttpReceiveResponse(hRequest.get(), nullptr)) {
      return false;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    if (!WinHttpQueryHeaders(
            hRequest.get(),
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &statusCode,
            &statusSize,
            WINHTTP_NO_HEADER_INDEX)) {
      return false;
    }
    if (statusCode < 200 || statusCode >= 300) {
      return false;
    }

    std::uint64_t contentLength = 0;
    wchar_t lenBuf[64]{};
    DWORD lenBufBytes = sizeof(lenBuf);
    if (WinHttpQueryHeaders(
            hRequest.get(),
            WINHTTP_QUERY_CONTENT_LENGTH,
            WINHTTP_HEADER_NAME_BY_INDEX,
            lenBuf,
            &lenBufBytes,
            WINHTTP_NO_HEADER_INDEX)) {
      wchar_t* endPtr = nullptr;
      contentLength = std::wcstoull(lenBuf, &endPtr, 10);
    }

    std::ofstream out(destTempPath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return false;

    std::vector<char> buffer(kChunkBytes);
    std::uint64_t fileDone = 0;
    const float maxDlProgress = hasExtractionStage ? kDownloadProgressWeight : 1.0f;

    for (;;) {
      if (cancelRequested.load(std::memory_order_acquire)) {
        out.close();
        return false;
      }

      DWORD available = 0;
      if (!WinHttpQueryDataAvailable(hRequest.get(), &available)) {
        out.close();
        return false;
      }
      if (available == 0) {
        break;
      }

      const DWORD toRead = std::min<DWORD>(available, kChunkBytes);
      DWORD bytesRead = 0;
      if (!WinHttpReadData(hRequest.get(), buffer.data(), toRead, &bytesRead)) {
        out.close();
        return false;
      }
      if (bytesRead == 0) {
        break;
      }

      out.write(buffer.data(), static_cast<std::streamsize>(bytesRead));
      if (!out.good()) {
        out.close();
        return false;
      }

      fileDone += bytesRead;
      const std::uint64_t totalDone = acc.completedBytes + fileDone;
      const std::uint64_t totalExpected = acc.completedTotal + contentLength;
      float progress = 0.0f;
      if (totalExpected > 0) {
        progress = static_cast<float>(static_cast<double>(totalDone) / static_cast<double>(totalExpected)) * maxDlProgress;
      }
      updateStatus(VoiceModelDownloadState::Downloading, progress, totalDone, totalExpected);
    }

    out.flush();
    const bool writeOk = out.good();
    out.close();
    if (!writeOk) return false;
    if (contentLength > 0 && fileDone < contentLength) return false;

    acc.completedBytes += fileDone;
    acc.completedTotal += (contentLength > 0) ? contentLength : fileDone;
    return true;
  }

  void runDownloadJob() {
    const VoiceModelPaths existing = resolvePaths();
    const bool needSv = !existing.senseVoiceReady();
    const bool needVad = !existing.vadReady();

    if (!needSv && !needVad) {
      updateStatus(VoiceModelDownloadState::Ready, 1.0f, 0, 0);
      workerRunning.store(false, std::memory_order_release);
      return;
    }

    const std::filesystem::path modelsDir = userModelsDir();
    const std::filesystem::path tmpDir = modelsDir / kTempDirName;
    std::error_code ec;
    std::filesystem::create_directories(tmpDir, ec);
    if (ec) {
      updateStatus(VoiceModelDownloadState::Failed, 0.0f, 0, 0, "voice.download_failed");
      workerRunning.store(false, std::memory_order_release);
      return;
    }

    auto cleanupTmp = [&tmpDir]() {
      std::error_code rmEc;
      std::filesystem::remove_all(tmpDir, rmEc);
    };

    ProgressAccumulator acc{};
    updateStatus(VoiceModelDownloadState::Downloading, 0.0f, 0, 0);

    const std::filesystem::path archivePath = tmpDir / kArchiveTempFile;
    if (needSv) {
      if (!downloadFile(kSenseVoiceArchiveUrl, archivePath, acc, true)) {
        cleanupTmp();
        const std::string err = cancelRequested.load(std::memory_order_acquire)
                                    ? "voice.download_cancelled"
                                    : "voice.download_failed";
        updateStatus(VoiceModelDownloadState::Failed, 0.0f, acc.completedBytes, acc.completedTotal, err);
        workerRunning.store(false, std::memory_order_release);
        return;
      }
    }

    if (needVad) {
      const std::filesystem::path vadTempPath = tmpDir / kVadTempFile;
      if (!downloadFile(kSileroVadUrl, vadTempPath, acc, needSv)) {
        cleanupTmp();
        const std::string err = cancelRequested.load(std::memory_order_acquire)
                                    ? "voice.download_cancelled"
                                    : "voice.download_failed";
        updateStatus(VoiceModelDownloadState::Failed, 0.0f, acc.completedBytes, acc.completedTotal, err);
        workerRunning.store(false, std::memory_order_release);
        return;
      }
      if (!moveFileReplace(vadTempPath, modelsDir / kSileroVadFile)) {
        cleanupTmp();
        updateStatus(VoiceModelDownloadState::Failed, 0.0f, acc.completedBytes, acc.completedTotal, "voice.extract_failed");
        workerRunning.store(false, std::memory_order_release);
        return;
      }
    }

    if (needSv) {
      updateStatus(VoiceModelDownloadState::Extracting, kDownloadProgressWeight, acc.completedBytes, acc.completedTotal);
      const std::filesystem::path extractDir = tmpDir / kExtractSubDir;
      if (!extractTarBz2Hidden(archivePath, extractDir, cancelRequested)) {
        cleanupTmp();
        const std::string err = cancelRequested.load(std::memory_order_acquire)
                                    ? "voice.download_cancelled"
                                    : "voice.extract_failed";
        updateStatus(VoiceModelDownloadState::Failed, kDownloadProgressWeight, acc.completedBytes, acc.completedTotal, err);
        workerRunning.store(false, std::memory_order_release);
        return;
      }

      const std::filesystem::path foundModel = findFileRecursive(extractDir, kSenseVoiceModelFile);
      const std::filesystem::path foundTokens = findFileRecursive(extractDir, kSenseVoiceTokensFile);
      if (foundModel.empty() || foundTokens.empty()) {
        cleanupTmp();
        updateStatus(VoiceModelDownloadState::Failed, kDownloadProgressWeight, acc.completedBytes, acc.completedTotal, "voice.extract_failed");
        workerRunning.store(false, std::memory_order_release);
        return;
      }

      const std::filesystem::path targetSvDir = modelsDir / kSenseVoiceDirName;
      if (!moveFileReplace(foundModel, targetSvDir / kSenseVoiceModelFile) ||
          !moveFileReplace(foundTokens, targetSvDir / kSenseVoiceTokensFile)) {
        cleanupTmp();
        updateStatus(VoiceModelDownloadState::Failed, kDownloadProgressWeight, acc.completedBytes, acc.completedTotal, "voice.extract_failed");
        workerRunning.store(false, std::memory_order_release);
        return;
      }
    }

    cleanupTmp();

    if (!resolvePaths().allReady()) {
      updateStatus(VoiceModelDownloadState::Failed, 0.0f, acc.completedBytes, acc.completedTotal, "voice.extract_failed");
    } else {
      updateStatus(VoiceModelDownloadState::Ready, 1.0f, acc.completedBytes, acc.completedTotal);
    }
    workerRunning.store(false, std::memory_order_release);
  }
};

VoiceModelManager::VoiceModelManager(std::wstring dataSubFolder)
    : impl_(std::make_unique<Impl>(std::move(dataSubFolder))) {}

VoiceModelManager::~VoiceModelManager() {
  cancelDownload();
}

VoiceModelPaths VoiceModelManager::resolvePaths() const {
  return impl_->resolvePaths();
}

std::filesystem::path VoiceModelManager::userModelsDir() const {
  return impl_->userModelsDir();
}

bool VoiceModelManager::startDownloadAsync() {
  if (impl_->workerRunning.load(std::memory_order_acquire)) {
    return false;
  }

  if (impl_->worker.joinable()) {
    impl_->worker.join();
  }

  if (impl_->resolvePaths().allReady()) {
    impl_->updateStatus(VoiceModelDownloadState::Ready, 1.0f, 0, 0);
    return true;
  }

  impl_->cancelRequested.store(false, std::memory_order_release);
  impl_->workerRunning.store(true, std::memory_order_release);
  impl_->updateStatus(VoiceModelDownloadState::Downloading, 0.0f, 0, 0);

  impl_->worker = std::thread([this]() { impl_->runDownloadJob(); });
  return true;
}

void VoiceModelManager::cancelDownload() {
  if (!impl_) return;
  impl_->cancelRequested.store(true, std::memory_order_release);
  if (impl_->worker.joinable()) {
    impl_->worker.join();
  }
  impl_->workerRunning.store(false, std::memory_order_release);
}

VoiceModelDownloadStatus VoiceModelManager::status() const {
  std::lock_guard<std::mutex> lock(impl_->statusMutex);
  return impl_->currentStatus;
}

}  // namespace wd::platform
