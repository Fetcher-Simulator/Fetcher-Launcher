#pragma once
#include "umo_helper.hpp"
#include <string_view>
namespace fetcher {
// All calls are serialized on the launcher's worker thread. UI sees snapshots
// only.
class Backend {
  public:
    using DiscoveryFetch = std::function<std::string(const std::string &, std::uint64_t, bool)>;
    using UpdateProgress = std::function<void(std::string_view phase, int percent)>;
    explicit Backend(fs::path root, Log log = {}, DiscoveryFetch discoveryFetch = {},
                     UmoActivity umoActivity = {}, UpdateProgress updateProgress = {});
    void disableSelfUpdate() { mNoSelfUpdate = true; }
    Json command(const Json &request);
    Json state() const;
    Json check(bool repair = false, bool install = false, bool toolsOnly = false, bool engineOnly = false);
    static Json fetchServers(const DiscoveryFetch &fetch = httpGet);
    Json applyServerList(Json refreshed);
    static Json parseServers(const Json &value);
    static std::vector<std::string> loadOrder(const std::vector<std::string> &content,
                                              const std::vector<fs::path> &roots);
    static void installClient(const fs::path &root, const fs::path &stage, const Json &policy,
                              const Progress &progress = {});
    static void installTools(const fs::path &root, const fs::path &stage, const Progress &progress = {});

  private:
    fs::path mRoot, mManaged;
    Json mSettings, mCatalog, mServers = Json::array(), mStatus, mReview, mStorage, mCleanup, mMigration;
    Json mServerDetails, mServerExport, mEngineUpdates = Json::array();
    bool mEngineUpdatesChecked = false;
    bool mConnectionChecked = false;
    bool mNoSelfUpdate = false;
    Log mLog;
    DiscoveryFetch mDiscoveryFetch;
    UmoActivity mUmoActivity;
    UpdateProgress mUpdateProgress;
    void save();
    Json profile() const;
    Json resolve(const Json &definition);
    Progress updateProgress(std::string_view phase);
    fs::path package(const Json &definition, bool repair, bool reportUpdate = false);
    void discardUpdatePayload(const fs::path &stage, const Json &reference);
    fs::path layout(const fs::path &raw, const Json &definition, const fs::path &gameData,
                    bool fullHash = false);
    fs::path prepare(bool fullHash = false);
    fs::path gameData() const;
    Json identity() const;
    void saveIdentity(const Json &request);
    void validateProfile(const Json &profile) const;
    Json discoveredProfile(const std::string &host, int port);
    void acceptProfile(const Json &profile);
    void syncDiscoveredProfile();
    Json serverFor(const std::string &host, int port) const;
    Json serverDetails(const Json &server, const Json &profile);
    void launchClient(const Json &request, const fs::path &config, bool promptForLogin);
    static void measurePings(Json &servers);
    Json serverRows(Json servers) const;
    Json legacyReplacements();
    void automaticallyMigrateLegacyContent();
};
} // namespace fetcher
