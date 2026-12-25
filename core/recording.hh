#pragma once
#include <string>
#include <vector>
#include "engine.hh"
#include "library.hh"

namespace cf {
struct IngestResult {
    bool ok = false;
    std::string error;
    int64_t takeId = 0;
    int takeNo = 0;
    bool bitExact = false;                 // every file reported zero lost bytes and zero bad packets
    Severity worst = Severity::Ok;
    std::vector<Finding> findings;         // device-prefixed when a take has several files
    bool aligned = false;                  // a multi-device take was aligned right after recording
    std::string alignError;                // why it was not, when it should have been
};

// Puts finished recordings into the library: moves each file into performers/<id>/raw/ under the naming
// pattern, reads and hashes the decoded samples, analyses them, validates against the production's
// profile, and writes the take, its files and its findings. The audio is never modified; the stored
// file is made read-only. A take is bit-exact only when the engine reported zero loss on every file.
IngestResult ingestTake(Library& lib, const std::string& productionId, const std::string& clipId, const std::string& performerId,
                        const std::string& engineId, int64_t sessionId, const std::vector<RecordedFile>& files);

// Validates a stored take against its production's profile, from what the database holds (the files'
// analysis, the clip's duration range, the alignment). Rewrites the take's findings and returns them.
// Called after ingest and again after alignment, so there is one place that decides pass or flag.
std::vector<Finding> evaluateTake(Library& lib, int64_t takeId);

struct Plan {
    bool ready = false;
    std::vector<std::string> problems;     // why recording cannot start, in words
    Selection selection;                   // engine choice; when primaryUnavailable the caller must ask
    Settings settings;
};

// One recording sitting: pick the engine (never silently), check settings against engine and profile,
// then record clip after clip.
class Recorder {
public:
    Recorder(Library& lib, EngineRegistry& engines) : lib_(lib), engines_(engines) {}
    // Chooses the production's engine. If it is unavailable the Plan says so and nothing is recorded
    // until the caller passes the user's answer to useFallback().
    Plan prepare(const std::string& productionId, const std::string& performerId, const Settings& settings);
    bool useFallback();                    // the user accepted the configured fallback
    // Next clip without a kept take for this performer (empty when done).
    std::string nextClip() const;

    Status begin(const std::string& clipId);          // starts the engine
    Status end(IngestResult* out);                    // stops it and ingests the result
    Status cancel();
    bool recording() const { return handle_ != 0; }
    // Align the device files of a multi-interface take as soon as it is stored (default on). Derived copies only; masters are untouched.
    bool autoAlign = true;
    const std::string& engineId() const { return engineId_; }
    int64_t sessionId() const { return sessionId_; }

private:
    Status openSession();
    Library& lib_;
    EngineRegistry& engines_;
    std::string prod_, perf_, clip_, engineId_, staging_;
    Plan plan_;
    Settings settings_;
    Handle handle_ = 0;
    int64_t sessionId_ = 0;
    std::shared_ptr<AudioEngine> engine_;
};
}  // namespace cf
