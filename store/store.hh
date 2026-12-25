#pragma once
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "model.hh"

struct sqlite3;
namespace cf {
struct Progress { int total = 0, recorded = 0, approved = 0, flagged = 0, missing = 0; };
struct SessionRow { int64_t id = 0; std::string productionId, engineId, startedAt, settingsJson; double gainDb = 0, noiseFloorDbfs = -200; };

// SQLite is the source of truth. PRAGMA user_version is the schema version;
// opening a database written by a newer build fails rather than guessing.
class Store {
public:
    static constexpr int kVersion = 1;
    static std::unique_ptr<Store> open(const std::string& path, std::string* err);   // ":memory:" works
    ~Store();

    // Production tree
    bool putProduction(const Production& p);
    std::optional<Production> production(const std::string& id);
    std::vector<Production> productions();
    bool putPerformer(const Performer& p);
    std::vector<Performer> performers(const std::string& productionId);
    bool putClipDef(const ClipDef& c);
    std::vector<ClipDef> clipDefs(const std::string& productionId);
    std::optional<ClipDef> clipDef(const std::string& productionId, const std::string& id);

    // Takes. addTake assigns take_no (next for that clip+performer) and returns the row id, 0 on failure.
    int64_t addTake(Take& t);
    bool putTakeFile(const TakeFile& f);
    std::vector<TakeFile> takeFiles(int64_t takeId);
    std::vector<Take> takes(const std::string& productionId, const std::string& clipId = "");
    std::optional<Take> take(int64_t id);
    bool setTakeStatus(int64_t id, const std::string& status);
    bool setTakeNotes(int64_t id, const std::string& notes);
    // Marks one take chosen for its clip+performer and clears the others. Rejected takes cannot be chosen.
    bool chooseTake(int64_t id);
    bool putAlignment(const Alignment& a);
    std::vector<Alignment> alignments(int64_t takeId);
    int64_t addOperation(Operation& o);
    std::vector<Operation> operations(int64_t takeId);
    int64_t addSession(SessionRow& s);
    std::vector<SessionRow> sessions(const std::string& productionId);

    // Findings are stored as the evaluator produced them, replaced on every re-evaluation.
    bool setFindings(int64_t takeId, const std::vector<std::tuple<std::string, std::string, std::string>>& rows);
    std::vector<std::tuple<std::string, std::string, std::string>> findings(int64_t takeId);

    // Quietest noise floor among this production's kept takes: the reference for "unusually high". Empty if none.
    std::optional<double> productionNoiseFloor(const std::string& productionId, int64_t excludeTake = 0);

    // Counts required clips only (aliases and optional clips are not counted). `category` and `performerId` narrow it.
    Progress progress(const std::string& productionId, const std::string& performerId = "", const std::string& category = "");
    std::vector<std::string> categories(const std::string& productionId);
    // Clip ids with no non-rejected take for this performer, in clipdef order.
    std::vector<std::string> unrecorded(const std::string& productionId, const std::string& performerId);

    sqlite3* raw() { return db_; }
    int schemaVersion();
private:
    Store() = default;
    bool exec(const char* sql);
    sqlite3* db_ = nullptr;
    std::recursive_mutex mu_;   // one connection shared by the UI, the recorder's worker and the watcher
};
}  // namespace cf
