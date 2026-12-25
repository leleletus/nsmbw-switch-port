// Frequency of the system tick (cntpct_el0, armGetSystemTick, InfoType_ThreadTickCount):
// 19.2 MHz on Switch 1, 31.25 MHz on Switch 2. Everything that turns ticks into time uses this.
#pragma once
#include <cstdint>
namespace nwii::runtime::nx {
#if defined(__SWITCH2__)
constexpr uint64_t kTickHz = 31250000;
#else
constexpr uint64_t kTickHz = 19200000;
#endif
constexpr double kTicksPerUs = (double)kTickHz / 1e6;
}
