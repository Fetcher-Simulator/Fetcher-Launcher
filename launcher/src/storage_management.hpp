#pragma once
#include "native_platform.hpp"
namespace fetcher {
using StorageResolver = std::function<Json(const Json &)>;
Json estimateStorage(const fs::path &root, const Json &profile, const StorageResolver &resolve);
Json scanUnusedCache(const fs::path &root, const StorageResolver &resolve, bool engineOnly = false);
Json cleanUnusedCache(const fs::path &root, const std::string &token,
                      const StorageResolver &resolve, bool engineOnly = false);
}
