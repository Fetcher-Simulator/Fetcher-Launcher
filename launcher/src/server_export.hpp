#pragma once
#include "native_platform.hpp"

namespace fetcher {
Json exportServerZip(const fs::path &config, const fs::path &output, const Log &log);
Json exportServerProfile(const Json &request, const Json &archive, const Log &log);
}
