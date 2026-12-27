#include "platform/storage/json_store.hpp"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>

#include <nlohmann/json.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace wd::platform {

namespace {

const char* levelName(app::LogLevel lvl) {
  switch (lvl) {
    case app::LogLevel::Debug: return "DEBUG";
    case app::LogLevel::Info: return "INFO";
    case app::LogLevel::Warn: return "WARN";
    case app::LogLevel::Error: return "ERROR";
    default: return "INFO";
  }
}

std::string timestampUtc() {
  using namespace std::chrono;
  const auto now = system_clock::now();
  const auto t = system_clock::to_time_t(now);
  std::tm tmUtc{};
  gmtime_s(&tmUtc, &t);
  std::ostringstream oss;
  oss << std::put_time(&tmUtc, "%Y-%m-%dT%H:%M:%SZ");
  return oss.str();
}

const char* handToStr(domain::Hand h) {
  return (h == domain::Hand::Right) ? "right" : "left";
}

domain::Hand strToHand(const std::string& s) {
  if (s == "right") return domain::Hand::Right;
  return domain::Hand::Left;
}

const char* inputModeToStr(domain::InputMode m) {
  return (m == domain::InputMode::Mouse) ? "mouse" : "touch";
}

domain::InputMode strToInputMode(const std::string& s) {
  return (s == "mouse") ? domain::InputMode::Mouse : domain::InputMode::Touch;
}

const char* outputTargetToStr(domain::KeyboardOutputTarget t) {
  return (t == domain::KeyboardOutputTarget::VrcOsc) ? "vrc_osc" : "desktop";
}

domain::KeyboardOutputTarget strToOutputTarget(const std::string& s) {
  if (s == "vrc_osc") return domain::KeyboardOutputTarget::VrcOsc;
  return domain::KeyboardOutputTarget::Desktop;
}

const char* presetToStr(app::PerformancePreset p) {
  switch (p) {
    case app::PerformancePreset::Saver: return "saver";
    case app::PerformancePreset::Clear: return "clear";
    case app::PerformancePreset::Balanced:
    default: return "balanced";
  }
}

app::PerformancePreset strToPreset(const std::string& s) {
  if (s == "saver") return app::PerformancePreset::Saver;
  if (s == "clear") return app::PerformancePreset::Clear;
  return app::PerformancePreset::Balanced;
}

}  // namespace

RotatingLogger::RotatingLogger(std::filesystem::path logDir, bool verbose)
    : logDir_(std::move(logDir)), verbose_(verbose) {
  std::error_code ec;
  std::filesystem::create_directories(logDir_, ec);
  logPath_ = logDir_ / "wristdesk.log";
}

void RotatingLogger::setVerbose(bool verbose) {
  std::lock_guard<std::mutex> lock(mutex_);
  verbose_ = verbose;
}

void RotatingLogger::rotateIfNeeded(std::uintmax_t incomingBytes) {
  std::error_code ec;
  if (!std::filesystem::exists(logPath_, ec)) return;
  const auto sz = std::filesystem::file_size(logPath_, ec);
  if (ec || (sz + incomingBytes) <= kMaxFileBytes) return;

  for (int i = kMaxFiles - 1; i >= 1; --i) {
    const auto src = (i == 1) ? logPath_ : (logDir_ / ("wristdesk." + std::to_string(i - 1) + ".log"));
    const auto dst = logDir_ / ("wristdesk." + std::to_string(i) + ".log");
    std::filesystem::remove(dst, ec);
    if (std::filesystem::exists(src, ec)) {
      std::filesystem::rename(src, dst, ec);
    }
  }
}

void RotatingLogger::log(app::LogLevel level, const char* category, const std::string& message) {
  if (level == app::LogLevel::Debug && !verbose_) return;
  std::lock_guard<std::mutex> lock(mutex_);
  const std::string line =
      timestampUtc() + " [" + levelName(level) + "] [" + (category ? category : "app") + "] " +
      message + "\n";
  rotateIfNeeded(line.size());
  std::ofstream ofs(logPath_, std::ios::binary | std::ios::app);
  if (ofs.is_open()) {
    ofs.write(line.data(), static_cast<std::streamsize>(line.size()));
  }
}

JsonSettingsStore::JsonSettingsStore(std::filesystem::path filePath)
    : filePath_(std::move(filePath)) {
  backupPath_ = filePath_;
  backupPath_ += ".bak";
}

domain::Result<app::Settings, domain::Error> JsonSettingsStore::load() {
  loadedFromBackup_ = false;
  std::error_code ec;
  if (!std::filesystem::exists(filePath_, ec)) {
    return app::makeDefaultSettings();
  }

  const auto size = std::filesystem::file_size(filePath_, ec);
  if (ec || size > kMaxSettingsBytes) {
    return domain::Error::make(
        domain::ErrorDomain::Settings, "settings.file_too_large", static_cast<std::int32_t>(ec.value()),
        domain::RecoveryKind::FallbackMode);
  }

  std::ifstream ifs(filePath_, std::ios::binary);
  if (!ifs.is_open()) {
    return domain::Error::make(
        domain::ErrorDomain::Settings, "settings.open_failed", 0,
        domain::RecoveryKind::FallbackMode);
  }

  std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
  nlohmann::json j = nlohmann::json::parse(raw, nullptr, false);
  if (j.is_discarded() || !j.is_object() ||
      (j.contains("schemaVersion") && !j["schemaVersion"].is_number_unsigned())) {
    // Preserve corrupt copy for diagnostics, then attempt recovery from validated .bak (fixes M07/R24/D08!).
    std::filesystem::path corrupt = filePath_;
    corrupt += ".corrupt";
    std::filesystem::copy_file(filePath_, corrupt, std::filesystem::copy_options::overwrite_existing, ec);
    bool recovered = false;
    if (std::filesystem::exists(backupPath_, ec)) {
      const auto bsize = std::filesystem::file_size(backupPath_, ec);
      if (!ec && bsize > 0 && bsize <= kMaxSettingsBytes) {
        std::ifstream bfs(backupPath_, std::ios::binary);
        if (bfs.is_open()) {
          std::string braw((std::istreambuf_iterator<char>(bfs)), std::istreambuf_iterator<char>());
          nlohmann::json bj = nlohmann::json::parse(braw, nullptr, false);
          if (!bj.is_discarded() && bj.is_object() &&
              (!bj.contains("schemaVersion") || bj["schemaVersion"].is_number_unsigned())) {
            j = std::move(bj);
            recovered = true;
            loadedFromBackup_ = true;
          }
        }
      }
    }
    if (!recovered) {
      return domain::Error::make(
          domain::ErrorDomain::Settings, "settings.parse_corrupt", 0,
          domain::RecoveryKind::FallbackMode);
    }
  }

  app::Settings s = app::makeDefaultSettings();
  if (j.contains("schemaVersion") && j["schemaVersion"].is_number_unsigned()) {
    s.schemaVersion = j["schemaVersion"].get<std::uint32_t>();
  }
  if (s.schemaVersion > 1) {
    // Unknown higher version: open read-only, never overwrite on save (spec Ch. 16).
    s.readOnlyUnknownVersion = true;
    return s;
  }

  if (j.contains("locale") && j["locale"].is_string()) {
    s.locale = j["locale"].get<std::string>();
  }
  if (j.contains("watch") && j["watch"].is_object()) {
    const auto& w = j["watch"];
    if (w.contains("hand") && w["hand"].is_string()) {
      s.watch.hand = strToHand(w["hand"].get<std::string>());
    }
    if (w.contains("widthMeters") && w["widthMeters"].is_number()) {
      s.watch.widthMeters = w["widthMeters"].get<float>();
    }
    if (w.contains("previewWidthMeters") && w["previewWidthMeters"].is_number()) {
      s.watch.previewWidthMeters = w["previewWidthMeters"].get<float>();
    }
    if (w.contains("allowPreviewInput") && w["allowPreviewInput"].is_boolean()) {
      s.watch.allowPreviewInput = w["allowPreviewInput"].get<bool>();
    }
    auto loadCalibrationMap = [](const nlohmann::json& obj,
                                 std::map<std::string, domain::CalibrationEntry>& dst) {
      for (const auto& [k, v] : obj.items()) {
        if (!v.is_object()) continue;
        if (!v.contains("positionMeters") || !v["positionMeters"].is_array() ||
            v["positionMeters"].size() != 3) continue;
        if (!v.contains("rotationXyzw") || !v["rotationXyzw"].is_array() ||
            v["rotationXyzw"].size() != 4) continue;
        bool okNums = true;
        for (const auto& n : v["positionMeters"]) okNums = okNums && n.is_number();
        for (const auto& n : v["rotationXyzw"]) okNums = okNums && n.is_number();
        if (!okNums) continue;

        domain::CalibrationEntry entry{};
        entry.wristFromPanel.position = {
            v["positionMeters"][0].get<float>(),
            v["positionMeters"][1].get<float>(),
            v["positionMeters"][2].get<float>(),
        };
        entry.wristFromPanel.rotation = {
            v["rotationXyzw"][0].get<float>(),
            v["rotationXyzw"][1].get<float>(),
            v["rotationXyzw"][2].get<float>(),
            v["rotationXyzw"][3].get<float>(),
        };
        if (v.contains("modelVersion") && v["modelVersion"].is_number_unsigned()) {
          entry.modelVersion = v["modelVersion"].get<std::uint32_t>();
        }
        dst[k] = entry;
      }
    };
    if (w.contains("calibrationByController") && w["calibrationByController"].is_object()) {
      loadCalibrationMap(w["calibrationByController"], s.watch.calibrationByController);
    }
    if (w.contains("previewCalibrationByController") && w["previewCalibrationByController"].is_object()) {
      loadCalibrationMap(w["previewCalibrationByController"], s.watch.previewCalibrationByController);
    }
  }

  if (j.contains("desktop") && j["desktop"].is_object()) {
    const auto& d = j["desktop"];
    if (d.contains("monitorDevicePath")) {
      if (d["monitorDevicePath"].is_string()) {
        s.desktop.monitorDevicePath = d["monitorDevicePath"].get<std::string>();
      } else if (d["monitorDevicePath"].is_null()) {
        s.desktop.monitorDevicePath.reset();
      }
    }
    if (d.contains("widthMeters") && d["widthMeters"].is_number()) {
      s.desktop.widthMeters = d["widthMeters"].get<float>();
    }
    if (d.contains("distanceMeters") && d["distanceMeters"].is_number()) {
      s.desktop.distanceMeters = d["distanceMeters"].get<float>();
    }
    if (d.contains("inputMode") && d["inputMode"].is_string()) {
      s.desktop.inputMode = strToInputMode(d["inputMode"].get<std::string>());
    }
  }

  if (j.contains("keyboard") && j["keyboard"].is_object()) {
    const auto& kb = j["keyboard"];
    if (kb.contains("widthMeters") && kb["widthMeters"].is_number()) {
      s.keyboard.widthMeters = kb["widthMeters"].get<float>();
    }
    if (kb.contains("language") && kb["language"].is_string()) {
      s.keyboard.language = kb["language"].get<std::string>();
    }
    if (kb.contains("schema") && kb["schema"].is_string()) {
      s.keyboard.schema = kb["schema"].get<std::string>();
    }
    if (kb.contains("learnPersonalWords") && kb["learnPersonalWords"].is_boolean()) {
      s.keyboard.learnPersonalWords = kb["learnPersonalWords"].get<bool>();
    }
    if (kb.contains("outputTarget") && kb["outputTarget"].is_string()) {
      s.keyboard.outputTarget = strToOutputTarget(kb["outputTarget"].get<std::string>());
    }
    if (kb.contains("vrcOscHost") && kb["vrcOscHost"].is_string()) {
      s.keyboard.vrcOscHost = kb["vrcOscHost"].get<std::string>();
    }
    if (kb.contains("vrcOscPort") && kb["vrcOscPort"].is_number_unsigned()) {
      const auto p = kb["vrcOscPort"].get<std::uint64_t>();
      s.keyboard.vrcOscPort = (p <= 65535u) ? static_cast<std::uint16_t>(p) : std::uint16_t{9000};
    }
    if (kb.contains("vrcOscAutoDiscover") && kb["vrcOscAutoDiscover"].is_boolean()) {
      s.keyboard.vrcOscAutoDiscover = kb["vrcOscAutoDiscover"].get<bool>();
    }
    if (kb.contains("voiceMicDeviceId") && kb["voiceMicDeviceId"].is_string()) {
      s.keyboard.voiceMicDeviceId = kb["voiceMicDeviceId"].get<std::string>();
    }
  }

  if (j.contains("performance") && j["performance"].is_object()) {
    const auto& p = j["performance"];
    if (p.contains("preset") && p["preset"].is_string()) {
      s.performance.preset = strToPreset(p["preset"].get<std::string>());
    }
    if (p.contains("adaptive") && p["adaptive"].is_boolean()) {
      s.performance.adaptive = p["adaptive"].get<bool>();
    }
    if (p.contains("customFps") && p["customFps"].is_number_unsigned()) {
      s.performance.customFps = p["customFps"].get<std::uint32_t>();
    }
    if (p.contains("customMaxLongEdgePx") && p["customMaxLongEdgePx"].is_number_unsigned()) {
      s.performance.customMaxLongEdgePx = p["customMaxLongEdgePx"].get<std::uint32_t>();
    }
  }

  if (j.contains("interaction") && j["interaction"].is_object()) {
    const auto& ia = j["interaction"];
    if (ia.contains("haptics") && ia["haptics"].is_boolean()) {
      s.interaction.haptics = ia["haptics"].get<bool>();
    }
    if (ia.contains("viewOnly") && ia["viewOnly"].is_boolean()) {
      s.interaction.viewOnly = ia["viewOnly"].get<bool>();
    }
  }

  if (j.contains("diagnostics") && j["diagnostics"].is_object()) {
    const auto& dg = j["diagnostics"];
    if (dg.contains("verbose") && dg["verbose"].is_boolean()) {
      s.diagnostics.verbose = dg["verbose"].get<bool>();
    }
  }

  return app::clampSettings(std::move(s));
}

domain::VoidResult JsonSettingsStore::save(const app::Settings& raw) {
  if (raw.readOnlyUnknownVersion) {
    return domain::Error::make(
        domain::ErrorDomain::Settings, "settings.readonly_higher_version", 0,
        domain::RecoveryKind::UserActionRequired);
  }
  const app::Settings s = app::clampSettings(raw);

  auto serializeCalibrationMap = [](const std::map<std::string, domain::CalibrationEntry>& src) {
    nlohmann::json obj = nlohmann::json::object();
    for (const auto& [k, entry] : src) {
      obj[k] = {
          {"positionMeters", {entry.wristFromPanel.position.x,
                              entry.wristFromPanel.position.y,
                              entry.wristFromPanel.position.z}},
          {"rotationXyzw", {entry.wristFromPanel.rotation.x,
                            entry.wristFromPanel.rotation.y,
                            entry.wristFromPanel.rotation.z,
                            entry.wristFromPanel.rotation.w}},
          {"modelVersion", entry.modelVersion},
      };
    }
    return obj;
  };
  nlohmann::json calObj = serializeCalibrationMap(s.watch.calibrationByController);
  nlohmann::json previewCalObj = serializeCalibrationMap(s.watch.previewCalibrationByController);

  nlohmann::json j = {
      {"schemaVersion", 1},
      {"locale", s.locale},
      {"watch", {
          {"hand", handToStr(s.watch.hand)},
          {"widthMeters", s.watch.widthMeters},
          {"previewWidthMeters", s.watch.previewWidthMeters},
          {"allowPreviewInput", s.watch.allowPreviewInput},
          {"calibrationByController", calObj},
          {"previewCalibrationByController", previewCalObj},
      }},
      {"desktop", {
          {"monitorDevicePath", s.desktop.monitorDevicePath
                                    ? nlohmann::json(*s.desktop.monitorDevicePath)
                                    : nlohmann::json(nullptr)},
          {"widthMeters", s.desktop.widthMeters},
          {"distanceMeters", s.desktop.distanceMeters},
          {"inputMode", inputModeToStr(s.desktop.inputMode)},
      }},
      {"keyboard", {
          {"widthMeters", s.keyboard.widthMeters},
          {"language", s.keyboard.language},
          {"schema", s.keyboard.schema},
          {"learnPersonalWords", s.keyboard.learnPersonalWords},
          {"outputTarget", outputTargetToStr(s.keyboard.outputTarget)},
          {"vrcOscHost", s.keyboard.vrcOscHost},
          {"vrcOscPort", s.keyboard.vrcOscPort},
          {"vrcOscAutoDiscover", s.keyboard.vrcOscAutoDiscover},
          {"voiceMicDeviceId", s.keyboard.voiceMicDeviceId},
      }},
      {"performance", {
          {"preset", presetToStr(s.performance.preset)},
          {"adaptive", s.performance.adaptive},
          {"customFps", s.performance.customFps},
          {"customMaxLongEdgePx", s.performance.customMaxLongEdgePx},
      }},
      {"interaction", {
          {"haptics", s.interaction.haptics},
          {"viewOnly", s.interaction.viewOnly},
      }},
      {"diagnostics", {
          {"verbose", s.diagnostics.verbose},
      }},
  };

  const std::string payload = j.dump(2);
  if (payload.size() > kMaxSettingsBytes) {
    return domain::Error::make(domain::ErrorDomain::Settings, "settings.payload_too_large");
  }

  std::error_code ec;
  if (filePath_.has_parent_path()) {
    std::filesystem::create_directories(filePath_.parent_path(), ec);
  }

  std::filesystem::path tmpPath = filePath_;
  tmpPath += ".tmp";

  {
    std::ofstream ofs(tmpPath, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
      return domain::Error::make(domain::ErrorDomain::Io, "settings.temp_open_failed");
    }
    ofs.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    ofs.flush();
    if (!ofs.good()) {
      return domain::Error::make(domain::ErrorDomain::Io, "settings.temp_write_failed");
    }
  }

  // D08: NEVER overwrite a good .bak with a corrupt primary file!
  // Only rotate primary -> .bak if primary exists AND passes size + JSON + schema validation.
  if (std::filesystem::exists(filePath_, ec)) {
    bool primaryValid = false;
    if (!loadedFromBackup_) {
      const auto psz = std::filesystem::file_size(filePath_, ec);
      if (!ec && psz > 0 && psz <= kMaxSettingsBytes) {
        std::ifstream pfs(filePath_, std::ios::binary);
        if (pfs.is_open()) {
          std::string praw((std::istreambuf_iterator<char>(pfs)), std::istreambuf_iterator<char>());
          nlohmann::json pj = nlohmann::json::parse(praw, nullptr, false);
          primaryValid = !pj.is_discarded() && pj.is_object() &&
                         (!pj.contains("schemaVersion") || pj["schemaVersion"].is_number_unsigned()) &&
                         (!pj.contains("schemaVersion") || pj["schemaVersion"].get<std::uint32_t>() <= 1);
        }
      }
    }
    if (primaryValid) {
      std::error_code bec;
      std::filesystem::copy_file(filePath_, backupPath_, std::filesystem::copy_options::overwrite_existing, bec);
      if (bec) {
        std::filesystem::remove(tmpPath, ec);
        return domain::Error::make(domain::ErrorDomain::Io, "settings.backup_failed", bec.value());
      }
    }
  }

  if (!MoveFileExW(tmpPath.c_str(), filePath_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    const auto err = static_cast<std::int32_t>(GetLastError());
    std::filesystem::remove(tmpPath, ec);
    return domain::Error::make(domain::ErrorDomain::Io, "settings.atomic_replace_failed", err);
  }
  loadedFromBackup_ = false;
  return domain::okVoid();
}

}  // namespace wd::platform
