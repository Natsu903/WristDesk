#include "platform/ime/rime_engine.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <rime_api.h>

#include <cstring>
#include <fstream>

#include "platform/win32/win32_utils.hpp"

namespace wd::platform {

namespace {
// X11 keysyms expected by librime (not Win32 VK codes - spec 13.3.4).
constexpr int kRimeKeyBackSpace = 0xff08;
constexpr int kRimeKeyReturn = 0xff0d;
constexpr int kRimeKeyEscape = 0xff1b;
constexpr int kRimeKeyDelete = 0xffff;
constexpr int kRimeKeyLeft = 0xff51;
constexpr int kRimeKeyRight = 0xff53;
constexpr int kRimeKeySpace = 0x0020;

using GetApiFn = RimeApi* (*)();

void noopNotify(void* /*ctx*/, RimeSessionId /*sid*/, const char* /*type*/, const char* /*val*/) {}

void writeUserDictPatchIfNeeded(const std::filesystem::path& userDir, bool enableUserDict) {
  std::error_code ec;
  std::filesystem::create_directories(userDir, ec);
  const auto customPath = userDir / "wristdesk_pinyin.custom.yaml";
  std::ofstream ofs(customPath, std::ios::binary | std::ios::trunc);
  if (!ofs.is_open()) return;
  ofs << "patch:\n";
  ofs << "  translator/enable_user_dict: " << (enableUserDict ? "true" : "false") << "\n";
}

}  // namespace

RimeEngine::RimeEngine(std::filesystem::path dllPath) : dllPath_(std::move(dllPath)) {}

RimeEngine::~RimeEngine() {
  shutdown();
}

domain::VoidResult RimeEngine::initialize(
    const std::string& sharedDataDirUtf8,
    const std::string& userDataDirUtf8,
    const std::string& schemaId,
    bool enableUserDict) {
  shutdown();

  if (dllPath_.empty()) {
    dllPath_ = executableDir() / L"rime.dll";
  }

  HMODULE mod = LoadLibraryW(dllPath_.c_str());
  if (!mod) {
    return domain::Error::make(
        domain::ErrorDomain::Ime, "ime.dll_missing", static_cast<std::int32_t>(GetLastError()),
        domain::RecoveryKind::FallbackMode);
  }
  module_ = mod;

  auto getApi = reinterpret_cast<GetApiFn>(GetProcAddress(mod, "rime_get_api"));
  if (!getApi) {
    shutdown();
    return domain::Error::make(
        domain::ErrorDomain::Ime, "ime.entry_missing", 0, domain::RecoveryKind::FallbackMode);
  }

  api_ = getApi();
  if (!api_ || !RIME_API_AVAILABLE(api_, setup) || !RIME_API_AVAILABLE(api_, initialize) ||
      !RIME_API_AVAILABLE(api_, create_session) || !RIME_API_AVAILABLE(api_, process_key)) {
    shutdown();
    return domain::Error::make(
        domain::ErrorDomain::Ime, "ime.api_incompatible", 0, domain::RecoveryKind::FallbackMode);
  }

  if (RIME_API_AVAILABLE(api_, get_version)) {
    const char* v = api_->get_version();
    version_ = v ? v : "unknown";
  }

  sharedDir_ = sharedDataDirUtf8;
  userDir_ = userDataDirUtf8;

  const std::filesystem::path userFsPath(utf8ToWide(userDir_));
  const auto customPath = userFsPath / "wristdesk_pinyin.custom.yaml";
  std::error_code ec;
  std::string prevCustom;
  if (std::filesystem::exists(customPath, ec)) {
    std::ifstream ifs(customPath, std::ios::binary);
    if (ifs.is_open()) {
      prevCustom.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
    }
  }
  writeUserDictPatchIfNeeded(userFsPath, enableUserDict);
  const std::string expectedCustom =
      std::string("patch:\n  translator/enable_user_dict: ") + (enableUserDict ? "true" : "false") + "\n";
  const bool userDictChanged = (prevCustom != expectedCustom);

  const std::string stagingDir = wideToUtf8((userFsPath / L"build").wstring());
  const std::string logDir = "";

  std::filesystem::create_directories(userFsPath / L"build", ec);

  RIME_STRUCT(RimeTraits, traits);
  traits.shared_data_dir = sharedDir_.c_str();
  traits.user_data_dir = userDir_.c_str();
  traits.distribution_name = "WristDesk";
  traits.distribution_code_name = "wristdesk";
  traits.distribution_version = "1.0.0";
  traits.app_name = "rime.wristdesk";
  traits.min_log_level = 2;
  traits.log_dir = logDir.c_str();
  traits.staging_dir = stagingDir.c_str();

  api_->setup(&traits);
  if (RIME_API_AVAILABLE(api_, set_notification_handler)) {
    api_->set_notification_handler(&noopNotify, nullptr);
  }
  api_->initialize(&traits);
  initialized_ = true;

  // Rebuild when compiled schema missing OR enable_user_dict setting changed (fixes H04!).
  const auto schemaYaml = userFsPath / L"build" / (utf8ToWide(schemaId) + L".schema.yaml");
  if (userDictChanged || !std::filesystem::exists(schemaYaml, ec)) {
    if (RIME_API_AVAILABLE(api_, start_maintenance)) {
      if (api_->start_maintenance(True) && RIME_API_AVAILABLE(api_, join_maintenance_thread)) {
        api_->join_maintenance_thread();
      }
    }
  }

  session_ = api_->create_session();
  if (!session_) {
    shutdown();
    return domain::Error::make(
        domain::ErrorDomain::Ime, "ime.session_failed", 0, domain::RecoveryKind::FallbackMode);
  }

  if (RIME_API_AVAILABLE(api_, select_schema)) {
    api_->select_schema(session_, schemaId.c_str());
  }
  if (RIME_API_AVAILABLE(api_, set_option)) {
    api_->set_option(session_, "ascii_mode", False);
    api_->set_option(session_, "full_shape", False);
    api_->set_option(session_, "ascii_punct", False);
  }

  // Verify selected schema matches requested schema.
  if (RIME_API_AVAILABLE(api_, get_current_schema)) {
    char activeSchema[128]{};
    if (!api_->get_current_schema(session_, activeSchema, sizeof(activeSchema)) ||
        schemaId != activeSchema) {
      shutdown();
      return domain::Error::make(
          domain::ErrorDomain::Ime, "ime.schema_load_failed", 0, domain::RecoveryKind::FallbackMode);
    }
  }

  available_ = true;
  sessionId_ = nextSessionId_++;
  compId_ = domain::CompositionId{1};
  editSeq_ = 0;
  return domain::okVoid();
}

void RimeEngine::shutdown() {
  if (api_ && initialized_) {
    if (session_) {
      if (RIME_API_AVAILABLE(api_, clear_composition)) {
        api_->clear_composition(session_);
      }
      if (RIME_API_AVAILABLE(api_, destroy_session)) {
        api_->destroy_session(session_);
      }
      session_ = 0;
    }
    if (RIME_API_AVAILABLE(api_, set_notification_handler)) {
      api_->set_notification_handler(nullptr, nullptr);
    }
    if (RIME_API_AVAILABLE(api_, join_maintenance_thread)) {
      api_->join_maintenance_thread();
    }
    if (RIME_API_AVAILABLE(api_, finalize)) {
      api_->finalize();
    }
    initialized_ = false;
  }
  api_ = nullptr;
  available_ = false;
  if (module_) {
    FreeLibrary(static_cast<HMODULE>(module_));
    module_ = nullptr;
  }
}

domain::ImeResult RimeEngine::readState(bool emitCommit) {
  domain::ImeResult res{};
  if (!api_ || !session_) return res;
  res.imeSessionId = sessionId_;

  if (emitCommit && RIME_API_AVAILABLE(api_, get_commit) && RIME_API_AVAILABLE(api_, free_commit)) {
    RIME_STRUCT(RimeCommit, commit);
    if (api_->get_commit(session_, &commit)) {
      if (commit.text && commit.text[0] != '\0') {
        res.commitUtf8 = std::string(commit.text);
        res.commitId = nextCommitId_;
        nextCommitId_ = nextCommitId_.next();
      }
      api_->free_commit(&commit);
    }
  }

  if (RIME_API_AVAILABLE(api_, get_context) && RIME_API_AVAILABLE(api_, free_context)) {
    RIME_STRUCT(RimeContext, ctx);
    if (api_->get_context(session_, &ctx)) {
      ++editSeq_;
      res.snapshot.compositionId = compId_;
      res.snapshot.editSequence = editSeq_;
      if (ctx.composition.preedit && ctx.composition.preedit[0] != '\0') {
        res.snapshot.preeditUtf8 = ctx.composition.preedit;
        const std::size_t caretBytes =
            ctx.composition.cursor_pos >= 0 ? static_cast<std::size_t>(ctx.composition.cursor_pos) : 0;
        res.snapshot.caretUtf16 =
            domain::utf8ByteOffsetToUtf16(res.snapshot.preeditUtf8, caretBytes);
      } else {
        compId_ = compId_.next();
      }

      res.snapshot.pageNo = ctx.menu.page_no >= 0 ? static_cast<std::uint32_t>(ctx.menu.page_no) : 0;
      res.snapshot.isLastPage = (ctx.menu.is_last_page != False);
      res.snapshot.highlightedIndex = ctx.menu.highlighted_candidate_index;
      res.snapshot.candidates.reserve(static_cast<std::size_t>(std::max(0, ctx.menu.num_candidates)));
      for (int i = 0; i < ctx.menu.num_candidates; ++i) {
        domain::ImeCandidate c{};
        if (ctx.menu.candidates[i].text) c.textUtf8 = ctx.menu.candidates[i].text;
        if (ctx.menu.candidates[i].comment) c.commentUtf8 = ctx.menu.candidates[i].comment;
        res.snapshot.candidates.push_back(std::move(c));
      }
      api_->free_context(&ctx);
    }
  }
  return res;
}

domain::ImeResult RimeEngine::processIntent(const domain::KeyIntent& intent) {
  if (!available_ || !api_ || !session_) return {};

  switch (intent.kind) {
    case domain::KeyIntentKind::Char:
      if (!intent.textUtf8.empty()) {
        const auto ch = static_cast<unsigned char>(intent.textUtf8[0]);
        api_->process_key(session_, static_cast<int>(ch), 0);
      }
      return readState(true);

    case domain::KeyIntentKind::Backspace:
      api_->process_key(session_, kRimeKeyBackSpace, 0);
      return readState(false);

    case domain::KeyIntentKind::Delete:
      api_->process_key(session_, kRimeKeyDelete, 0);
      return readState(false);

    case domain::KeyIntentKind::ArrowLeft:
      api_->process_key(session_, kRimeKeyLeft, 0);
      return readState(false);

    case domain::KeyIntentKind::ArrowRight:
      api_->process_key(session_, kRimeKeyRight, 0);
      return readState(false);

    case domain::KeyIntentKind::Space:
      api_->process_key(session_, kRimeKeySpace, 0);
      return readState(true);

    case domain::KeyIntentKind::Enter:
      api_->process_key(session_, kRimeKeyReturn, 0);
      return readState(true);

    case domain::KeyIntentKind::Cancel:
      api_->process_key(session_, kRimeKeyEscape, 0);
      clearComposition();
      return readState(false);

    case domain::KeyIntentKind::SelectCandidate:
      if (RIME_API_AVAILABLE(api_, select_candidate_on_current_page)) {
        api_->select_candidate_on_current_page(session_, intent.candidateIndex);
      } else {
        // Fallback digit select key (1-based)
        const int digitKey = static_cast<int>('1' + intent.candidateIndex);
        api_->process_key(session_, digitKey, 0);
      }
      return readState(true);

    case domain::KeyIntentKind::PagePrev:
      if (RIME_API_AVAILABLE(api_, change_page)) {
        api_->change_page(session_, True);
      }
      return readState(false);

    case domain::KeyIntentKind::PageNext:
      if (RIME_API_AVAILABLE(api_, change_page)) {
        api_->change_page(session_, False);
      }
      return readState(false);

    default:
      return readState(false);
  }
}

void RimeEngine::clearComposition() {
  if (api_ && session_ && RIME_API_AVAILABLE(api_, clear_composition)) {
    api_->clear_composition(session_);
  }
  compId_ = compId_.next();
  editSeq_ = 0;
}

domain::VoidResult RimeEngine::clearUserData(const std::string& userDataDirUtf8) {
  shutdown();
  std::error_code ec;
  const std::filesystem::path dir(utf8ToWide(userDataDirUtf8));
  if (std::filesystem::exists(dir, ec)) {
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
      if (ec) {
        return domain::Error::make(domain::ErrorDomain::Io, "ime.clear_enum_failed", ec.value());
      }
      const auto name = entry.path().filename().wstring();
      if (name.find(L"userdb") != std::wstring::npos || name.find(L".user.") != std::wstring::npos) {
        std::filesystem::remove_all(entry.path(), ec);
        if (ec) {
          return domain::Error::make(domain::ErrorDomain::Io, "ime.clear_remove_failed", ec.value());
        }
      }
    }
  }
  return domain::okVoid();
}

}  // namespace wd::platform
