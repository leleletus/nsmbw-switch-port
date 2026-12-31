#ifdef __SWITCH__
// Start of the game: is there a newer version of the port? The .nro is built by each person, so this only tells them.
#include "update_check.h"

#include <switch.h>

#define LNX_USE_CURL
#include "kit/lnx_updater.h"

#ifndef NSMBWNX_VERSION  // from the VERSION file (runtime/CMakeLists.txt of each console)
#error "NSMBWNX_VERSION is not defined"
#endif

namespace nwii::runtime::nx {

const char *this_version() { return NSMBWNX_VERSION; }

static bool online() {
  NifmInternetConnectionType type;
  NifmInternetConnectionStatus status;
  u32 strength = 0;
  bool on = false;
  if (R_FAILED(nifmInitialize(NifmServiceType_User))) return false;
  if (R_SUCCEEDED(nifmGetInternetConnectionStatus(&type, &strength, &status)))
    on = status == NifmInternetConnectionStatus_Connected;
  nifmExit();
  return on;
}

bool newer_release(const char *skip_file, std::string &latest) {
  if (!online()) {
    std::printf("[NX] update check: no internet\n");
    return false;
  }
  const bool sockets = R_SUCCEEDED(socketInitializeDefault());  // fails when the nxlink log already has them open
  curl_global_init(CURL_GLOBAL_DEFAULT);
  lnx_updater_cfg cfg = {};
  cfg.repo = "leleletus/nsmbw-switch-port";
  cfg.current_version = NSMBWNX_VERSION;
  cfg.asset_switch1 = cfg.asset_switch2 = "";
  cfg.user_agent = "NSMBWnx/" NSMBWNX_VERSION;
  cfg.timeout_s = 4;
  static lnx_update_offer offer;
  long http = 0;
  const bool ok = lnx_check_latest_release(&cfg, &offer, &http) == 0;
  curl_global_cleanup();
  if (sockets) socketExit();
  std::printf("[NX] update check: this %s, latest %s (HTTP %ld)\n", NSMBWNX_VERSION, ok ? offer.version : "?", http);
  if (!ok || lnx_compare_versions(offer.version, NSMBWNX_VERSION) <= 0) return false;
  latest = offer.version;
  return !lnx_is_version_skipped(skip_file, offer.version);
}

void skip_release(const char *skip_file, const std::string &version) { lnx_write_skip_version(skip_file, version.c_str()); }

}  // namespace nwii::runtime::nx
#endif  // __SWITCH__
