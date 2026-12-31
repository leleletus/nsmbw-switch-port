#pragma once
#include <string>
namespace nwii::runtime::nx {
// Asks GitHub for the latest release of the port. True when it is newer than this build and the player did not skip it.
// Offline, or without an answer in a few seconds: false.
bool newer_release(const char *skip_file, std::string &latest);
void skip_release(const char *skip_file, const std::string &version);
const char *this_version();
}  // namespace nwii::runtime::nx
