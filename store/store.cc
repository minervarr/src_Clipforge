#include "store.hh"
#include <sqlite3.h>
#include <ctime>

namespace cf {
namespace {
struct Stmt {
    sqlite3_stmt* s = nullptr;
    Stmt(sqlite3* db, const char* sql) { sqlite3_prepare_v2(db, sql, -1, &s, nullptr); }
    ~Stmt() { sqlite3_finalize(s); }
    Stmt& t(int i, const std::string& v) { sqlite3_bind_text(s, i, v.c_str(), -1, SQLITE_TRANSIENT); return *this; }
    Stmt& i(int idx, int64_t v) { sqlite3_bind_int64(s, idx, v); return *this; }
    Stmt& d(int idx, double v) { sqlite3_bind_double(s, idx, v); return *this; }
    bool step() { return sqlite3_step(s) == SQLITE_ROW; }
    bool done() { return sqlite3_step(s) == SQLITE_DONE; }
    std::string txt(int c) { auto p = sqlite3_column_text(s, c); return p ? (const char*)p : ""; }
    int64_t num(int c) { return sqlite3_column_int64(s, c); }
    double dbl(int c) { return sqlite3_column_double(s, c); }
};
std::string nowIso() {
    char b[32]; std::time_t t = std::time(nullptr); std::tm tm; gmtime_r(&t, &tm);
    std::strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &tm); return b;
}

const char* kSchemaV1 = R"SQL(
CREATE TABLE production(id TEXT PRIMARY KEY, name TEXT NOT NULL, language TEXT, locale TEXT, description TEXT,
  naming_pattern TEXT NOT NULL, validation_profile TEXT NOT NULL, engine_id TEXT, fallback_engine_id TEXT,
  status TEXT NOT NULL DEFAULT 'active', credits TEXT);
CREATE TABLE performer(id TEXT NOT NULL, production_id TEXT NOT NULL REFERENCES production(id) ON DELETE CASCADE,
  display_name TEXT NOT NULL, role TEXT, voice_type TEXT, accent TEXT, languages TEXT, default_gain_db REAL DEFAULT 0,
  mic_notes TEXT, notes TEXT, PRIMARY KEY(production_id, id));
CREATE TABLE clipdef(id TEXT NOT NULL, production_id TEXT NOT NULL REFERENCES production(id) ON DELETE CASCADE,
  seq INTEGER NOT NULL, performer_id TEXT NOT NULL DEFAULT '', category TEXT, prompt TEXT, phonetic_hint TEXT,
  min_dur_ms INTEGER DEFAULT 0, max_dur_ms INTEGER DEFAULT 0, alias_of TEXT, credits TEXT, notes TEXT, optional INTEGER NOT NULL DEFAULT 0,
  PRIMARY KEY(production_id, id));
CREATE TABLE session(id INTEGER PRIMARY KEY, production_id TEXT NOT NULL, engine_id TEXT, started_at TEXT,
  settings_json TEXT, gain_db REAL DEFAULT 0, noise_floor_dbfs REAL);
CREATE TABLE take(id INTEGER PRIMARY KEY, production_id TEXT NOT NULL, clip_id TEXT NOT NULL, performer_id TEXT NOT NULL,
  take_no INTEGER NOT NULL, status TEXT NOT NULL, engine_id TEXT, session_id INTEGER, chosen INTEGER NOT NULL DEFAULT 0,
  notes TEXT, created_at TEXT, UNIQUE(production_id, clip_id, performer_id, take_no));
CREATE TABLE take_file(take_id INTEGER NOT NULL REFERENCES take(id) ON DELETE CASCADE, device_id TEXT NOT NULL,
  path TEXT NOT NULL, sha256_pcm TEXT, sample_rate INTEGER, bit_depth INTEGER, channels INTEGER, duration_ms REAL,
  peak_dbfs REAL, true_peak_dbfs REAL, lufs_i REAL, noise_floor_dbfs REAL, lead_silence_ms REAL, trail_silence_ms REAL,
  lost_bytes INTEGER DEFAULT 0, bad_packets INTEGER DEFAULT 0, start_ns INTEGER DEFAULT -1, end_ns INTEGER DEFAULT -1,
  engine_drift_ppm REAL DEFAULT 0, clipped_samples INTEGER DEFAULT 0, silent INTEGER DEFAULT 0, PRIMARY KEY(take_id, device_id));
CREATE TABLE alignment(take_id INTEGER NOT NULL REFERENCES take(id) ON DELETE CASCADE, device_id TEXT NOT NULL,
  reference_device TEXT, method TEXT, offset_samples INTEGER, drift_ppm REAL, residual_samples REAL, confidence REAL DEFAULT 0, derived_path TEXT,
  PRIMARY KEY(take_id, device_id));
CREATE TABLE operation(id INTEGER PRIMARY KEY, take_id INTEGER NOT NULL REFERENCES take(id) ON DELETE CASCADE,
  kind TEXT NOT NULL, lossless INTEGER NOT NULL, params_json TEXT, output_path TEXT);
CREATE TABLE finding(take_id INTEGER NOT NULL REFERENCES take(id) ON DELETE CASCADE, rule TEXT, severity TEXT, message TEXT);
CREATE INDEX take_clip ON take(production_id, clip_id, performer_id);
)SQL";
}  // namespace

std::unique_ptr<Store> Store::open(const std::string& path, std::string* err) {
    std::unique_ptr<Store> s(new Store());
    if (sqlite3_open(path.c_str(), &s->db_) != SQLITE_OK) { if (err) *err = sqlite3_errmsg(s->db_); return nullptr; }
    s->exec("PRAGMA foreign_keys=ON; PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL;");
    int v = s->schemaVersion();
    if (v > kVersion) { if (err) *err = "database schema " + std::to_string(v) + " is newer than this build (" + std::to_string(kVersion) + ")"; return nullptr; }
    if (v < 1) {
        if (!s->exec("BEGIN") || !s->exec(kSchemaV1) || !s->exec("PRAGMA user_version=1") || !s->exec("COMMIT")) {
            if (err) *err = sqlite3_errmsg(s->db_);
            return nullptr;
        }
    }
    return s;
}
Store::~Store() { if (db_) sqlite3_close(db_); }
bool Store::exec(const char* sql) { return sqlite3_exec(db_, sql, nullptr, nullptr, nullptr) == SQLITE_OK; }
int Store::schemaVersion() { std::lock_guard<std::recursive_mutex> guard_(mu_); Stmt q(db_, "PRAGMA user_version"); return q.step() ? (int)q.num(0) : 0; }

bool Store::putProduction(const Production& p) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    // An upsert, not INSERT OR REPLACE: replacing deletes the row first and would cascade away its performers and clips.
    Stmt q(db_, "INSERT INTO production VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11) ON CONFLICT(id) DO UPDATE SET name=?2,language=?3,locale=?4,description=?5,"
                "naming_pattern=?6,validation_profile=?7,engine_id=?8,fallback_engine_id=?9,status=?10,credits=?11");
    q.t(1,p.id).t(2,p.name).t(3,p.language).t(4,p.locale).t(5,p.description).t(6,p.namingPattern)
     .t(7,p.validationProfile).t(8,p.engineId).t(9,p.fallbackEngineId).t(10,p.status).t(11,p.credits);
    return q.done();
}
static Production rowProd(Stmt& q) {
    Production p; p.id=q.txt(0); p.name=q.txt(1); p.language=q.txt(2); p.locale=q.txt(3); p.description=q.txt(4);
    p.namingPattern=q.txt(5); p.validationProfile=q.txt(6); p.engineId=q.txt(7); p.fallbackEngineId=q.txt(8);
    p.status=q.txt(9); p.credits=q.txt(10); return p;
}
std::optional<Production> Store::production(const std::string& id) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    Stmt q(db_, "SELECT * FROM production WHERE id=?"); q.t(1, id);
    if (q.step()) return rowProd(q);
    return std::nullopt;
}
std::vector<Production> Store::productions() {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    std::vector<Production> o; Stmt q(db_, "SELECT * FROM production ORDER BY id");
    while (q.step()) o.push_back(rowProd(q));
    return o;
}
bool Store::putPerformer(const Performer& p) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    Stmt q(db_, "INSERT OR REPLACE INTO performer VALUES(?,?,?,?,?,?,?,?,?,?)");
    q.t(1,p.id).t(2,p.productionId).t(3,p.displayName).t(4,p.role).t(5,p.voiceType).t(6,p.accent).t(7,p.languages)
     .d(8,p.defaultGainDb).t(9,p.micNotes).t(10,p.notes);
    return q.done();
}
std::vector<Performer> Store::performers(const std::string& prod) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    std::vector<Performer> o;
    Stmt q(db_, "SELECT id,production_id,display_name,role,voice_type,accent,languages,default_gain_db,mic_notes,notes FROM performer WHERE production_id=? ORDER BY id");
    q.t(1, prod);
    while (q.step()) { Performer p; p.id=q.txt(0); p.productionId=q.txt(1); p.displayName=q.txt(2); p.role=q.txt(3);
        p.voiceType=q.txt(4); p.accent=q.txt(5); p.languages=q.txt(6); p.defaultGainDb=q.dbl(7); p.micNotes=q.txt(8); p.notes=q.txt(9); o.push_back(p); }
    return o;
}
bool Store::putClipDef(const ClipDef& c) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    // seq keeps the authored order; replacing a row keeps its position.
    Stmt q(db_, "INSERT INTO clipdef(id,production_id,seq,performer_id,category,prompt,phonetic_hint,min_dur_ms,max_dur_ms,alias_of,credits,notes,optional) "
                "VALUES(?1,?2,COALESCE((SELECT seq FROM clipdef WHERE production_id=?2 AND id=?1),(SELECT COALESCE(MAX(seq),0)+1 FROM clipdef WHERE production_id=?2)),?3,?4,?5,?6,?7,?8,?9,?10,?11,?12) "
                "ON CONFLICT(production_id,id) DO UPDATE SET performer_id=?3,category=?4,prompt=?5,phonetic_hint=?6,min_dur_ms=?7,max_dur_ms=?8,alias_of=?9,credits=?10,notes=?11,optional=?12");
    q.t(1,c.id).t(2,c.productionId).t(3,c.performerId).t(4,c.category).t(5,c.prompt).t(6,c.phoneticHint)
     .i(7,c.minDurMs).i(8,c.maxDurMs).t(9,c.aliasOf).t(10,c.credits).t(11,c.notes).i(12,c.optional);
    return q.done();
}
static ClipDef rowClip(Stmt& q) {
    ClipDef c; c.id=q.txt(0); c.productionId=q.txt(1); c.performerId=q.txt(3); c.category=q.txt(4); c.prompt=q.txt(5);
    c.phoneticHint=q.txt(6); c.minDurMs=(int)q.num(7); c.maxDurMs=(int)q.num(8); c.aliasOf=q.txt(9); c.credits=q.txt(10); c.notes=q.txt(11); c.optional=q.num(12)!=0; return c;
}
std::vector<ClipDef> Store::clipDefs(const std::string& prod) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    std::vector<ClipDef> o; Stmt q(db_, "SELECT * FROM clipdef WHERE production_id=? ORDER BY seq"); q.t(1, prod);
    while (q.step()) o.push_back(rowClip(q));
    return o;
}
std::optional<ClipDef> Store::clipDef(const std::string& prod, const std::string& id) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    Stmt q(db_, "SELECT * FROM clipdef WHERE production_id=? AND id=?"); q.t(1, prod).t(2, id);
    if (q.step()) return rowClip(q);
    return std::nullopt;
}

int64_t Store::addTake(Take& t) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    Stmt n(db_, "SELECT COALESCE(MAX(take_no),0)+1 FROM take WHERE production_id=? AND clip_id=? AND performer_id=?");
    n.t(1,t.productionId).t(2,t.clipId).t(3,t.performerId);
    t.takeNo = n.step() ? (int)n.num(0) : 1;
    t.createdAt = nowIso();
    Stmt q(db_, "INSERT INTO take(production_id,clip_id,performer_id,take_no,status,engine_id,session_id,chosen,notes,created_at) VALUES(?,?,?,?,?,?,?,0,?,?)");
    q.t(1,t.productionId).t(2,t.clipId).t(3,t.performerId).i(4,t.takeNo).t(5,t.status).t(6,t.engineId).i(7,t.sessionId).t(8,t.notes).t(9,t.createdAt);
    if (!q.done()) return 0;
    t.id = sqlite3_last_insert_rowid(db_); return t.id;
}
static Take rowTake(Stmt& q) {
    Take t; t.id=q.num(0); t.productionId=q.txt(1); t.clipId=q.txt(2); t.performerId=q.txt(3); t.takeNo=(int)q.num(4);
    t.status=q.txt(5); t.engineId=q.txt(6); t.sessionId=q.num(7); t.chosen=q.num(8)!=0; t.notes=q.txt(9); t.createdAt=q.txt(10); return t;
}
bool Store::putTakeFile(const TakeFile& f) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    Stmt q(db_, "INSERT OR REPLACE INTO take_file VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
    q.i(1,f.takeId).t(2,f.deviceId).t(3,f.path).t(4,f.sha256Pcm).i(5,f.sampleRate).i(6,f.bitDepth).i(7,f.channels).d(8,f.durationMs)
     .d(9,f.peakDbfs).d(10,f.truePeakDbfs).d(11,f.lufsI).d(12,f.noiseFloorDbfs).d(13,f.leadSilenceMs).d(14,f.trailSilenceMs)
     .i(15,f.lostBytes).i(16,f.badPackets).i(17,f.startNs).i(18,f.endNs).d(19,f.engineDriftPpm).i(20,f.clippedSamples).i(21,f.silent);
    return q.done();
}
std::vector<TakeFile> Store::takeFiles(int64_t id) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    std::vector<TakeFile> o; Stmt q(db_, "SELECT * FROM take_file WHERE take_id=? ORDER BY device_id"); q.i(1, id);
    while (q.step()) { TakeFile f; f.takeId=q.num(0); f.deviceId=q.txt(1); f.path=q.txt(2); f.sha256Pcm=q.txt(3); f.sampleRate=(int)q.num(4);
        f.bitDepth=(int)q.num(5); f.channels=(int)q.num(6); f.durationMs=q.dbl(7); f.peakDbfs=q.dbl(8); f.truePeakDbfs=q.dbl(9);
        f.lufsI=q.dbl(10); f.noiseFloorDbfs=q.dbl(11); f.leadSilenceMs=q.dbl(12); f.trailSilenceMs=q.dbl(13); f.lostBytes=q.num(14); f.badPackets=q.num(15); f.startNs=q.num(16); f.endNs=q.num(17); f.engineDriftPpm=q.dbl(18); f.clippedSamples=(int)q.num(19); f.silent=q.num(20)!=0; o.push_back(f); }
    return o;
}
std::vector<Take> Store::takes(const std::string& prod, const std::string& clip) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    std::vector<Take> o;
    Stmt q(db_, "SELECT id,production_id,clip_id,performer_id,take_no,status,engine_id,session_id,chosen,notes,created_at FROM take "
                "WHERE production_id=?1 AND (?2='' OR clip_id=?2) ORDER BY clip_id,performer_id,take_no");
    q.t(1, prod).t(2, clip);
    while (q.step()) o.push_back(rowTake(q));
    return o;
}
std::optional<Take> Store::take(int64_t id) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    Stmt q(db_, "SELECT id,production_id,clip_id,performer_id,take_no,status,engine_id,session_id,chosen,notes,created_at FROM take WHERE id=?"); q.i(1, id);
    if (q.step()) return rowTake(q);
    return std::nullopt;
}
bool Store::setTakeStatus(int64_t id, const std::string& st) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    if (st != "pending" && st != "recorded" && st != "approved" && st != "rejected") return false;
    Stmt q(db_, "UPDATE take SET status=?, chosen=CASE WHEN ?='rejected' THEN 0 ELSE chosen END WHERE id=?"); q.t(1,st).t(2,st).i(3,id);
    return q.done() && sqlite3_changes(db_) == 1;
}
bool Store::setTakeNotes(int64_t id, const std::string& n) { std::lock_guard<std::recursive_mutex> guard_(mu_); Stmt q(db_, "UPDATE take SET notes=? WHERE id=?"); q.t(1,n).i(2,id); return q.done(); }
bool Store::chooseTake(int64_t id) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    auto t = take(id);
    if (!t || t->status == "rejected") return false;
    exec("BEGIN");
    { Stmt a(db_, "UPDATE take SET chosen=0 WHERE production_id=? AND clip_id=? AND performer_id=?"); a.t(1,t->productionId).t(2,t->clipId).t(3,t->performerId); a.done(); }
    { Stmt b(db_, "UPDATE take SET chosen=1 WHERE id=?"); b.i(1, id); b.done(); }
    return exec("COMMIT");
}
bool Store::putAlignment(const Alignment& a) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    Stmt q(db_, "INSERT OR REPLACE INTO alignment VALUES(?,?,?,?,?,?,?,?,?)");
    q.i(1,a.takeId).t(2,a.deviceId).t(3,a.referenceDevice).t(4,a.method).i(5,a.offsetSamples).d(6,a.driftPpm).d(7,a.residualSamples).d(8,a.confidence).t(9,a.derivedPath);
    return q.done();
}
std::vector<Alignment> Store::alignments(int64_t id) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    std::vector<Alignment> o; Stmt q(db_, "SELECT * FROM alignment WHERE take_id=? ORDER BY device_id"); q.i(1, id);
    while (q.step()) { Alignment a; a.takeId=q.num(0); a.deviceId=q.txt(1); a.referenceDevice=q.txt(2); a.method=q.txt(3); a.offsetSamples=q.num(4); a.driftPpm=q.dbl(5); a.residualSamples=q.dbl(6); a.confidence=q.dbl(7); a.derivedPath=q.txt(8); o.push_back(a); }
    return o;
}
int64_t Store::addOperation(Operation& o) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    Stmt q(db_, "INSERT INTO operation(take_id,kind,lossless,params_json,output_path) VALUES(?,?,?,?,?)");
    q.i(1,o.takeId).t(2,o.kind).i(3,o.lossless).t(4,o.paramsJson).t(5,o.outputPath);
    if (!q.done()) return 0;
    o.id = sqlite3_last_insert_rowid(db_);
    return o.id;
}
std::vector<Operation> Store::operations(int64_t id) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    std::vector<Operation> o; Stmt q(db_, "SELECT id,take_id,kind,lossless,params_json,output_path FROM operation WHERE take_id=? ORDER BY id"); q.i(1, id);
    while (q.step()) { Operation x; x.id=q.num(0); x.takeId=q.num(1); x.kind=q.txt(2); x.lossless=q.num(3)!=0; x.paramsJson=q.txt(4); x.outputPath=q.txt(5); o.push_back(x); }
    return o;
}
int64_t Store::addSession(SessionRow& s) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    if (s.startedAt.empty()) s.startedAt = nowIso();
    Stmt q(db_, "INSERT INTO session(production_id,engine_id,started_at,settings_json,gain_db,noise_floor_dbfs) VALUES(?,?,?,?,?,?)");
    q.t(1,s.productionId).t(2,s.engineId).t(3,s.startedAt).t(4,s.settingsJson).d(5,s.gainDb).d(6,s.noiseFloorDbfs);
    if (!q.done()) return 0;
    s.id = sqlite3_last_insert_rowid(db_);
    return s.id;
}
std::vector<SessionRow> Store::sessions(const std::string& prod) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    std::vector<SessionRow> o; Stmt q(db_, "SELECT id,production_id,engine_id,started_at,settings_json,gain_db,noise_floor_dbfs FROM session WHERE production_id=? ORDER BY id"); q.t(1, prod);
    while (q.step()) { SessionRow s; s.id=q.num(0); s.productionId=q.txt(1); s.engineId=q.txt(2); s.startedAt=q.txt(3); s.settingsJson=q.txt(4); s.gainDb=q.dbl(5); s.noiseFloorDbfs=q.dbl(6); o.push_back(s); }
    return o;
}
bool Store::setFindings(int64_t id, const std::vector<std::tuple<std::string, std::string, std::string>>& rows) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    exec("BEGIN");
    { Stmt d(db_, "DELETE FROM finding WHERE take_id=?"); d.i(1, id); d.done(); }
    for (auto& [r, s, m] : rows) { Stmt q(db_, "INSERT INTO finding VALUES(?,?,?,?)"); q.i(1,id).t(2,r).t(3,s).t(4,m); q.done(); }
    return exec("COMMIT");
}
std::vector<std::tuple<std::string, std::string, std::string>> Store::findings(int64_t id) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    std::vector<std::tuple<std::string, std::string, std::string>> o; Stmt q(db_, "SELECT rule,severity,message FROM finding WHERE take_id=? ORDER BY rowid"); q.i(1, id);
    while (q.step()) o.emplace_back(q.txt(0), q.txt(1), q.txt(2));
    return o;
}

// A clip counts for a performer when its definition targets that performer or any performer (''),
// and an alias counts as its target's recording only through the manifest, so it needs no take of its own.
std::vector<std::string> Store::unrecorded(const std::string& prod, const std::string& perf) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    std::vector<std::string> o;
    Stmt q(db_, "SELECT c.id FROM clipdef c WHERE c.production_id=?1 AND (c.performer_id='' OR c.performer_id=?2) AND c.alias_of='' AND c.optional=0"
                " AND NOT EXISTS (SELECT 1 FROM take t WHERE t.production_id=c.production_id AND t.clip_id=c.id AND t.performer_id=?2 AND t.status<>'rejected')"
                " ORDER BY c.seq");
    q.t(1, prod).t(2, perf);
    while (q.step()) o.push_back(q.txt(0));
    return o;
}
std::optional<double> Store::productionNoiseFloor(const std::string& prod, int64_t excludeTake) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    Stmt q(db_, "SELECT MIN(f.noise_floor_dbfs) FROM take_file f JOIN take t ON t.id=f.take_id WHERE t.production_id=? AND t.status<>'rejected' AND f.noise_floor_dbfs>-199 AND t.id<>?2");
    q.t(1, prod).i(2, excludeTake);
    if (q.step() && sqlite3_column_type(q.s, 0) != SQLITE_NULL) return q.dbl(0);
    return std::nullopt;
}
Progress Store::progress(const std::string& prod, const std::string& perf, const std::string& cat) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    Progress p;
    // The set of required clips this view is about; a shared clip (performer '') belongs to every performer.
    const char* clipSet = "SELECT id FROM clipdef WHERE production_id=?1 AND alias_of='' AND optional=0 AND (performer_id='' OR ?2='' OR performer_id=?2) AND (?3='' OR category=?3)";
    auto count = [&](const std::string& sql) {
        Stmt q(db_, sql.c_str()); q.t(1, prod).t(2, perf).t(3, cat);
        return q.step() ? (int)q.num(0) : 0;
    };
    const std::string in = std::string(" clip_id IN (") + clipSet + ")";
    p.total = count(std::string("SELECT COUNT(*) FROM (") + clipSet + ")");
    p.recorded = count("SELECT COUNT(DISTINCT clip_id) FROM take WHERE production_id=?1 AND (?2='' OR performer_id=?2) AND ?3 IS NOT NULL AND status<>'rejected' AND" + in);
    p.approved = count("SELECT COUNT(DISTINCT clip_id) FROM take WHERE production_id=?1 AND (?2='' OR performer_id=?2) AND ?3 IS NOT NULL AND status='approved' AND" + in);
    p.flagged = count("SELECT COUNT(DISTINCT t.id) FROM take t JOIN finding f ON f.take_id=t.id WHERE t.production_id=?1 AND (?2='' OR t.performer_id=?2) AND ?3 IS NOT NULL AND t.status<>'rejected' AND f.severity='flag' AND t.clip_id IN (" + std::string(clipSet) + ")");
    p.missing = std::max(0, p.total - p.recorded);
    return p;
}
std::vector<std::string> Store::categories(const std::string& prod) {
    std::lock_guard<std::recursive_mutex> guard_(mu_);
    std::vector<std::string> o; Stmt q(db_, "SELECT DISTINCT category FROM clipdef WHERE production_id=? ORDER BY category"); q.t(1, prod);
    while (q.step()) o.push_back(q.txt(0));
    return o;
}
}  // namespace cf
