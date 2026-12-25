#include "clipforge_view.hh"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include "app_model.hh"
#include "app_paths.hh"
#include "canvas.hh"
#include "host.hh"
#include "keys.hh"
#include "frame_scheduler.hh"
#include "font_assets.hh"
#include "raster_font.hh"
#include "renderer.hh"
#include "text_atlas.hh"
#include "text_canvas.hh"
#include "ui_metrics.hh"
#include "ui_min_text_size.gen.h"

#ifndef CF_DATA_DIR
#define CF_DATA_DIR "."
#endif
using namespace cf;
namespace {
// Same dark/green language as Matrix_Player: state is the only colour.
constexpr Color kBg{0.020f, 0.020f, 0.020f, 1.f}, kCard{0.055f, 0.055f, 0.055f, 1.f}, kElev{0.086f, 0.086f, 0.086f, 1.f};
constexpr Color kGreen{0.f, 0.784f, 0.325f, 1.f}, kBright{0.f, 0.902f, 0.463f, 1.f}, kDimG{0.106f, 0.369f, 0.125f, 1.f};
constexpr Color kText{0.831f, 0.831f, 0.831f, 1.f}, kDim{0.408f, 0.408f, 0.408f, 1.f};
constexpr Color kAmber{1.f, 0.702f, 0.f, 1.f}, kRed{0.9f, 0.22f, 0.2f, 1.f};
Color sevColor(Severity s) { return s == Severity::Flag ? kRed : s == Severity::Warn ? kAmber : kBright; }
Color colColor(const std::string& c) { return c == "approved" ? kBright : c == "recorded" ? kGreen : c == "flagged" ? kRed : kDim; }
std::string mmss(double s) { char b[24]; std::snprintf(b, sizeof b, "%d:%02d.%d", (int)s / 60, (int)s % 60, (int)(s * 10) % 10); return b; }
std::string pct(const Progress& p) { return std::to_string(p.recorded) + "/" + std::to_string(p.total); }
}  // namespace

struct ClipforgeView::Impl {
    Host* host = nullptr;
    std::unique_ptr<Renderer> renderer;
    std::unique_ptr<RasterFont> font;   // Sharp text: static UI labels
    FrameScheduler frames;              // frames are drawn on demand only
    std::vector<float> curves, quads;
    std::unique_ptr<AppModel> model;
    bool surfaceOk = false, timerOn = false;
    std::string initError;
    struct Btn { float x, y, w, h; std::function<void()> fn; };
    std::vector<Btn> btns;
    float scroll[8] = {};
    float contentH = 0, viewTop = 0, viewBot = 0;
    int mx = -1, my = -1;
    std::string notesEdit; bool editingNotes = false; int64_t notesTake = 0;
    int64_t openTake = 0;      // take whose detail is expanded
    bool showFallbackDialog = false;
    // ------------------------------------------------------------------
    void armTimer() {
        bool want = model && (model->recording() || model->finishing());
        if (want && !timerOn) { host->startTimer(1, 100); timerOn = true; }
        else if (!want && timerOn) { host->stopTimer(1); timerOn = false; }
    }
    float& sc() { return scroll[(int)model->screen]; }
    void tryRecord() {
        if (model->recording()) { model->stopRecording(); armTimer(); return; }
        if (model->finishing()) return;
        if (!model->plan.ready && !model->prepare()) {
            if (model->plan.selection.primaryUnavailable && model->plan.selection.fallbackHealthy) showFallbackDialog = true;
            else model->say(model->plan.problems.empty() ? "Not ready to record" : model->plan.problems[0], Severity::Flag);
            return;
        }
        if (model->startRecording()) armTimer();
    }

    // Returns true while something still moves. Nothing animates by itself: the 100 ms timer
    // (recording/finishing only) and input request the frames.
    bool draw(int W, int H) {
        if (!renderer || W <= 0 || H <= 0) return false;
        UiMetrics m = computeUiMetrics((float)std::min(W, H), kMinReadableTextSizePx);
        curves.clear(); quads.clear(); btns.clear();
        Canvas c(curves, (uint32_t)W, (uint32_t)H, 0, 0, 0, 0);
        TextCanvas& tc = TextCanvas::of(c);
        if (font) tc.useTextAtlas(font.get(), &quads);
        c.clear(kBg);
        const float body = m.text.body, cap = m.text.caption, pad = m.space(14.f), gap = m.space(8.f);
        const float railW = m.space(150.f), topH = m.space(52.f), botH = m.space(34.f);
        auto button = [&](float x, float y, float w, float h, const std::string& t, bool on, std::function<void()> fn, Color fg = kText, bool enabled = true) {
            bool hover = mx >= x && mx < x + w && my >= y && my < y + h;
            c.rect(x, y, w, h, on ? kDimG : hover && enabled ? kElev : kCard, 0.f);
            tc.textCentered(t, x + w * 0.5f, y + (h - body) * 0.45f, body, !enabled ? kDim : on ? kBright : fg);
            if (enabled) btns.push_back({x, y, w, h, std::move(fn)});
        };
        auto bar = [&](float x, float y, float w, float h, float frac, Color col) { c.rect(x, y, w, h, kDimG, 0.f); c.rect(x, y, w * std::min(1.f, std::max(0.f, frac)), h, col, 0.f); };

        if (!model) {
            tc.text("Clipforge could not open its library", pad, pad, body * 1.3f, kRed);
            tc.text(initError, pad, pad + body * 2.f, body, kText);
        } else {
            // ---- top bar
            c.rect(0, 0, (float)W, topH, kCard, 0.f);
            tc.text("Clipforge", pad, (topH - body) * 0.45f, body * 1.15f, kBright);
            float x = railW + pad;
            auto prods = model->productions();
            for (auto& p : prods) {
                float w = tc.textWidth(p.name, body) + pad * 2;
                bool sel = p.id == model->productionId;
                button(x, gap * 0.5f, w, topH - gap, p.name, sel, [this, id = p.id] { model->selectProduction(id); model->screen = Screen::Record; }, kText, !model->recording());
                x += w + gap;
            }
            button((float)W - m.space(150.f) - pad, gap * 0.5f, m.space(150.f), topH - gap, "Import template", model->screen == Screen::Productions, [this] { model->screen = Screen::Productions; }, kText, !model->recording());
            // ---- rail
            c.rect(0, topH, railW, (float)H - topH, kCard, 0.f);
            float ry = topH + gap;
            const Screen order[] = {Screen::Record, Screen::Inventory, Screen::Progress, Screen::Report, Screen::Guidance, Screen::Settings};
            for (Screen s : order) {
                button(gap, ry, railW - gap * 2, m.space(40.f), screenName(s), model->screen == s, [this, s] { model->screen = s; if (s == Screen::Report && !model->haveReport) model->runVerify(true); }, kText, model->screen != s || true);
                ry += m.space(44.f);
            }
            // ---- status line
            const float cx = railW + pad, cw = (float)W - railW - pad * 2, top = topH + pad, bot = (float)H - botH;
            viewTop = topH; viewBot = bot;
            c.rect(0, bot, (float)W, botH, kCard, 0.f);
            std::string st = model->message.empty() ? (model->productionId.empty() ? "No production selected" : model->productionId + " · " + model->performerId + (model->engineInUse().empty() ? "" : " · engine " + model->engineInUse())) : model->message;
            tc.text(st, pad, bot + (botH - cap) * 0.45f, cap, model->message.empty() ? kDim : sevColor(model->messageSev));
            if (model->watching()) tc.textRight("watching drop folder", (float)W - pad, bot + (botH - cap) * 0.45f, cap, kGreen);

            c.setClip(railW, topH, (float)W - railW, bot - topH);
            float y = top - sc();
            auto head = [&](const std::string& t) { tc.text(t, cx, y, body * 1.25f, kBright); y += body * 1.25f + gap * 1.5f; };
            auto line = [&](const std::string& t, Color col = kText, float sz = 0) {
                if (sz == 0) sz = body;
                std::string cur, word;   // word-wrap to the content width
                auto flush = [&] { tc.text(cur, cx, y, sz, col); y += sz + gap * 0.6f; cur.clear(); };
                for (size_t i = 0; i <= t.size(); ++i) {
                    if (i == t.size() || t[i] == ' ') {
                        if (!cur.empty() && tc.textWidth(cur + " " + word, sz) > cw) flush();
                        cur += (cur.empty() ? "" : " ") + word; word.clear();
                    } else word += t[i];
                }
                flush();
            };

            switch (model->screen) {
            case Screen::Productions: {
                head("Import a template");
                if (model->draft.open) {
                    ImportDraft& d = model->draft;
                    if (!d.error.empty()) { line("Cannot read this template: " + d.error, kRed); button(cx, y, m.space(120.f), m.space(40.f), "Close", false, [this] { model->cancelImport(); }); y += m.space(48.f); break; }
                    line(d.bundle.meta.value("name", d.bundle.id()) + "  (" + d.path + ")");
                    line("Production id", kDim, cap);
                    c.rect(cx, y, cw * 0.5f, m.space(36.f), kElev, 0.f); tc.text(d.productionId, cx + gap, y + (m.space(36.f) - body) * 0.45f, body, kText); y += m.space(44.f);
                    for (size_t i = 0; i < d.placeholderKeys.size(); ++i) {
                        line("Performer name for '" + d.placeholderKeys[i] + "'  (type, then Enter)", kDim, cap);
                        bool f = (int)i == d.focus;
                        c.rect(cx, y, cw * 0.5f, m.space(36.f), kElev, 0.f);
                        if (f) c.rect(cx, y, 2.f, m.space(36.f), kBright, 0.f);
                        tc.text(d.names[i] + (f ? "_" : ""), cx + gap, y + (m.space(36.f) - body) * 0.45f, body, kText);
                        btns.push_back({cx, y, cw * 0.5f, m.space(36.f), [&d, i] { d.focus = (int)i; }});
                        y += m.space(44.f);
                    }
                    line("Audio engine", kDim, cap);
                    float bx = cx;
                    for (size_t i = 0; i < d.engines.size(); ++i) { float w = tc.textWidth(d.engines[i], body) + pad * 2; button(bx, y, w, m.space(36.f), d.engines[i], (int)i == d.engineIdx, [this, i] { model->draft.engineIdx = (int)i; model->draft.refresh(model->lib().installed(model->engines().ids())); }); bx += w + gap; }
                    y += m.space(44.f);
                    line("Validation profile", kDim, cap);
                    bx = cx;
                    for (size_t i = 0; i < d.profiles.size(); ++i) { float w = tc.textWidth(d.profiles[i], body) + pad * 2; button(bx, y, w, m.space(36.f), d.profiles[i], (int)i == d.profileIdx, [this, i] { model->draft.profileIdx = (int)i; model->draft.refresh(model->lib().installed(model->engines().ids())); }); bx += w + gap; }
                    y += m.space(48.f);
                    for (auto& u : d.unmet) line("Missing: " + u, kRed);
                    button(cx, y, m.space(150.f), m.space(44.f), "Import", false, [this] { model->commitImport(); }, kBright, d.unmet.empty());
                    button(cx + m.space(160.f), y, m.space(120.f), m.space(44.f), "Cancel", false, [this] { model->cancelImport(); });
                    y += m.space(56.f);
                } else {
                    for (auto& t : model->templates()) {
                        c.rect(cx, y, cw, m.space(56.f), kCard, 0.f);
                        tc.text(t.name, cx + pad, y + gap, body, kText);
                        tc.text(t.id + " · " + std::to_string(t.clips) + " clips · " + t.source, cx + pad, y + gap + body + 2, cap, kDim);
                        button(cx + cw - m.space(110.f) - gap, y + gap * 0.5f, m.space(110.f), m.space(56.f) - gap, "Import", false, [this, p = t.path] { model->beginImport(p); });
                        y += m.space(56.f) + gap;
                    }
                    line("Drop a template .zip into <library>/watch to import it from there.", kDim, cap);
                }
                break;
            }
            case Screen::Record: {
                if (model->productionId.empty()) { line("Import a template to begin.", kDim); break; }
                // performers
                float px = cx;
                for (auto& p : model->performers()) { float w = tc.textWidth(p.displayName, body) + pad * 2; button(px, y, w, m.space(34.f), p.displayName, p.id == model->performerId, [this, id = p.id] { model->selectPerformer(id); }, kText, !model->recording()); px += w + gap; }
                y += m.space(42.f);
                auto cs = model->lib().store->clipDef(model->productionId, model->selectedClip);
                // the clip to say
                c.rect(cx, y, cw, m.space(120.f), kCard, 0.f);
                if (cs) {
                    tc.text(cs->category + " · " + cs->id + (cs->optional ? " · optional" : ""), cx + pad, y + gap, cap, kDim);
                    tc.text(cs->prompt, cx + pad, y + gap + cap + 4, body * 2.2f, kBright);
                    if (!cs->phoneticHint.empty()) tc.text(cs->phoneticHint, cx + pad, y + m.space(86.f), body, kText);
                    if (!cs->notes.empty()) tc.text(cs->notes, cx + pad, y + m.space(86.f) + body + 4, cap, kDim);
                } else tc.text("All required clips recorded. Pick any clip from Inventory to add takes.", cx + pad, y + pad, body, kBright);
                y += m.space(132.f);
                // record button
                bool rec = model->recording(), fin = model->finishing();
                float rw = m.space(200.f), rh = m.space(56.f);
                c.rect(cx, y, rw, rh, rec ? kRed : kDimG, 0.f);
                tc.textCentered(rec ? "Stop  [Space]" : fin ? "Saving…" : "Record  [Space]", cx + rw * 0.5f, y + (rh - body) * 0.45f, body * 1.1f, rec ? kText : kBright);
                if (!fin) btns.push_back({cx, y, rw, rh, [this] { tryRecord(); }});
                button(cx + rw + gap, y, m.space(110.f), rh, "Next clip", false, [this] { model->selectNextClip(); }, kText, !rec);
                tc.text(rec ? mmss(model->elapsedSec()) : "", cx + rw + m.space(130.f) + gap * 2, y + (rh - body * 1.5f) * 0.45f, body * 1.5f, kText);
                y += rh + gap;
                // plan problems
                if (!model->plan.ready && !rec) {
                    for (auto& pr : model->plan.problems) line(pr, kAmber);
                    if (model->plan.selection.primaryUnavailable) {
                        line("Primary engine unavailable: " + model->plan.selection.reason, kAmber);
                        if (model->plan.selection.fallbackHealthy)
                            button(cx, y, m.space(360.f), m.space(40.f), "Use fallback engine '" + model->plan.selection.fallbackId + "'", false, [this] { model->acceptFallback(); }, kAmber), y += m.space(48.f);
                    }
                    button(cx, y, m.space(150.f), m.space(34.f), "Check again", false, [this] { model->prepare(); }); y += m.space(42.f);
                }
                // live meters with loss counters
                auto meters = model->meters();
                if (rec && meters.empty()) line("Recording (this engine reports no live meters).", kDim, cap);
                for (auto& mt : meters) {
                    c.rect(cx, y, cw, m.space(44.f), kCard, 0.f);
                    tc.text(mt.label.empty() ? mt.id : mt.label, cx + pad, y + 4, cap, kText);
                    bar(cx + pad, y + cap + 10, cw * 0.5f, m.space(8.f), (mt.peakDb + 60.f) / 60.f, mt.peakDb > -1.f ? kAmber : kBright);
                    bool lossy = mt.lostBytes > 0 || mt.badPackets > 0;
                    tc.textRight("lost " + std::to_string(mt.lostBytes) + " B · bad " + std::to_string(mt.badPackets) + (lossy ? " · NOT bit-exact" : " · bit-exact so far"), cx + cw - pad, y + 4, cap, lossy ? kRed : kGreen);
                    y += m.space(50.f);
                }
                // last result and this clip's takes
                if (!model->lastTakeClip.empty() && !rec) {
                    for (auto& f : model->lastTake.findings) line(f.rule + ": " + f.message, f.severity == Severity::Flag ? kRed : f.severity == Severity::Warn ? kAmber : kDim, cap);
                }
                y += gap;
                head("Takes of " + model->selectedClip);
                for (auto& t : model->takesOf(model->selectedClip)) {
                    float rh2 = m.space(40.f);
                    c.rect(cx, y, cw, rh2, kCard, 0.f);
                    if (t.chosen) c.rect(cx, y, 3.f, rh2, kBright, 0.f);
                    Color sc2 = t.status == "approved" ? kBright : t.status == "rejected" ? kDim : kText;
                    tc.text("take " + std::to_string(t.takeNo) + " · " + t.status + " · " + t.engineId + (t.chosen ? " · CHOSEN" : ""), cx + pad, y + (rh2 - body) * 0.45f, body, sc2);
                    float bx2 = cx + cw - gap;
                    auto mini = [&](const char* label, std::function<void()> fn) { float w = m.space(86.f); bx2 -= w; button(bx2, y + 3, w - 4, rh2 - 6, label, false, std::move(fn)); };
                    mini("Reject", [this, id = t.id] { model->setStatus(id, "rejected"); });
                    mini("Approve", [this, id = t.id] { model->setStatus(id, "approved"); });
                    mini("Choose", [this, id = t.id] { model->choose(id); });
                    mini(openTake == t.id ? "Hide" : "Detail", [this, id = t.id] { openTake = openTake == id ? 0 : id; });
                    y += rh2 + 2;
                    if (openTake == t.id) {
                        for (auto& f : model->filesOf(t.id)) {
                            bool ok = f.lostBytes == 0 && f.badPackets == 0;
                            line(f.deviceId + "  " + f.path, kDim, cap);
                            line("   " + std::to_string(f.sampleRate) + " Hz · " + std::to_string(f.channels) + " ch · " + std::to_string(f.bitDepth) + " bit · peak " + std::to_string((int)f.peakDbfs) + " dBFS · loss " + (f.lostBytes < 0 ? "unknown" : std::to_string(f.lostBytes) + "/" + std::to_string(f.badPackets)), ok ? kText : kRed, cap);
                        }
                        for (auto& [r, sv, msg] : model->findingsOf(t.id)) line("   " + sv + " " + r + ": " + msg, sv == "flag" ? kRed : sv == "warn" ? kAmber : kDim, cap);
                        button(cx, y, m.space(200.f), m.space(32.f), "Align (lossless)", false, [this, id = t.id] { model->alignSelected(id, false); });
                        button(cx + m.space(208.f), y, m.space(260.f), m.space(32.f), "Align + drift (ALTERED copy)", false, [this, id = t.id] { model->alignSelected(id, true); }, kAmber);
                        y += m.space(40.f);
                    }
                }
                break;
            }
            case Screen::Inventory: {
                // category filter
                float fx = cx;
                button(fx, y, m.space(70.f), m.space(32.f), "All", model->categoryFilter.empty(), [this] { model->categoryFilter.clear(); }); fx += m.space(78.f);
                for (auto& [cat, p] : model->byCategory()) { (void)p; float w = tc.textWidth(cat, body) + pad * 2; button(fx, y, w, m.space(32.f), cat, model->categoryFilter == cat, [this, cat = cat] { model->categoryFilter = cat; }); fx += w + gap; }
                y += m.space(42.f);
                const char* cols[] = {"missing", "recorded", "approved", "flagged"};
                auto all = model->cards();
                float colW = (cw - gap * 3) / 4.f;
                float ytop = y;
                float maxY = y;
                for (int ci = 0; ci < 4; ++ci) {
                    float yy = ytop, xx = cx + ci * (colW + gap);
                    int n = 0; for (auto& k : all) n += k.column == cols[ci];
                    tc.text(std::string(cols[ci]) + "  " + std::to_string(n), xx, yy, body, colColor(cols[ci])); yy += body + gap;
                    for (auto& k : all) if (k.column == cols[ci]) {
                        float ch = m.space(46.f);
                        bool sel = k.def.id == model->selectedClip;
                        c.rect(xx, yy, colW, ch, sel ? kDimG : kCard, 0.f);
                        c.rect(xx, yy, 3.f, ch, colColor(cols[ci]), 0.f);
                        std::string label = k.def.prompt.empty() ? k.def.id : k.def.prompt;
                        tc.text(label, xx + gap + 4, yy + 3, body, kText);
                        tc.text(k.def.id + (k.def.optional ? " · optional" : "") + (k.takes ? " · " + std::to_string(k.takes) + " take(s)" : ""), xx + gap + 4, yy + 3 + body, cap, kDim);
                        btns.push_back({xx, yy, colW, ch, [this, id = k.def.id] { model->selectedClip = id; model->screen = Screen::Record; }});
                        yy += ch + 3;
                    }
                    maxY = std::max(maxY, yy);
                }
                y = maxY;
                break;
            }
            case Screen::Progress: {
                auto o = model->overall();
                head("Progress  " + pct(o) + "  ·  approved " + std::to_string(o.approved) + "  ·  flagged " + std::to_string(o.flagged) + "  ·  missing " + std::to_string(o.missing));
                bar(cx, y, cw, m.space(14.f), o.total ? (float)o.recorded / o.total : 0.f, kBright); y += m.space(30.f);
                line("By performer", kDim, cap);
                for (auto& [n, p] : model->byPerformer()) { tc.text(n, cx, y, body, kText); bar(cx + m.space(220.f), y + 4, cw - m.space(320.f), m.space(10.f), p.total ? (float)p.recorded / p.total : 0.f, kGreen); tc.textRight(pct(p), cx + cw, y, body, kText); y += body + gap; }
                y += gap; line("By category", kDim, cap);
                for (auto& [n, p] : model->byCategory()) { tc.text(n, cx, y, body, kText); bar(cx + m.space(220.f), y + 4, cw - m.space(320.f), m.space(10.f), p.total ? (float)p.recorded / p.total : 0.f, kGreen); tc.textRight(pct(p), cx + cw, y, body, kText); y += body + gap; }
                break;
            }
            case Screen::Report: {
                head("Verification");
                button(cx, y, m.space(140.f), m.space(36.f), "Verify now", false, [this] { model->runVerify(true); });
                button(cx + m.space(150.f), y, m.space(200.f), m.space(36.f), "Verify + export", false, [this] { model->exportNow(); });
                y += m.space(48.f);
                if (!model->haveReport) model->runVerify(false);   // quick check on opening; "Verify now" re-hashes every decoded master
                line(std::to_string(model->report.errors) + " error(s) · " + std::to_string(model->report.warnings) + " warning(s)", model->report.errors ? kRed : model->report.warnings ? kAmber : kBright);
                for (auto& i : model->report.issues) line(i.severity + "  " + i.kind + "  " + i.subject + "  " + i.detail, i.severity == "error" ? kRed : i.severity == "warning" ? kAmber : kDim, cap);
                break;
            }
            case Screen::Guidance: {
                head("Guidance");
                std::string g = model->guidance(), ln;
                if (g.empty()) line("This production has no guidance.", kDim);
                for (size_t i = 0; i <= g.size(); ++i) {
                    if (i == g.size() || g[i] == '\n') { bool h = ln.rfind("#", 0) == 0; while (!ln.empty() && ln[0] == '#') ln.erase(0, 1); if (!ln.empty() && ln[0] == ' ') ln.erase(0, 1); if (ln.empty()) y += gap; else line(ln, h ? kBright : kText, h ? body * 1.15f : body); ln.clear(); }
                    else ln += g[i];
                }
                break;
            }
            case Screen::Settings: {
                head("Settings");
                line("Library: " + model->root(), kDim, cap); line("Shipped data: " + model->dataDir(), kDim, cap);
                y += gap; line("Recording format (what a take must meet)", kDim, cap);
                auto& s = model->settings;
                auto pick = [&](const char* label, std::vector<int> vals, int& cur, const char* suffix) {
                    tc.text(label, cx, y + 6, body, kText); float bx = cx + m.space(150.f);
                    for (int v : vals) { float w = m.space(130.f); button(bx, y, w - 6, m.space(32.f), std::to_string(v) + suffix, cur == v, [this, &cur, v] { cur = v; model->plan.ready = false; model->prepare(); }, kText, !model->recording()); bx += w; }
                    y += m.space(40.f);
                };
                pick("Sample rate", {44100, 48000, 96000, 192000}, s.sampleRate, " Hz");
                pick("Bit depth", {16, 24, 32}, s.bitDepth, " bit");
                pick("Channels", {1, 2, 4, 8}, s.channels, " ch");
                button(cx, y, m.space(300.f), m.space(34.f), model->autoAlign ? "Align multi-device takes: on" : "Align multi-device takes: off", model->autoAlign, [this] { model->autoAlign = !model->autoAlign; }); y += m.space(46.f);
                button(cx, y, m.space(300.f), m.space(34.f), model->watching() ? "Drop folder: watching" : "Drop folder: off", model->watching(), [this] { model->setWatching(!model->watching()); }); y += m.space(46.f);
                for (auto& l : model->watchLog()) line(l, kDim, cap);
                y += gap; line("Engines", kDim, cap);
                for (auto& id : model->engines().ids()) {
                    auto e = model->engines().get(id);
                    auto h = e ? e->health() : Health{};
                    line(id + " · " + (e ? e->version() : "?") + " · " + (h.state == HealthState::Ok ? "ready" : "unavailable: " + h.reason), h.state == HealthState::Ok ? kBright : kAmber);
                }
                break;
            }
            }
            contentH = y + sc() - top;
            float maxS = std::max(0.f, contentH - (bot - topH) + pad * 2);
            if (sc() > maxS) sc() = maxS;
            if (sc() < 0) sc() = 0;
            c.clearClip();

            if (showFallbackDialog) {
                btns.clear();
                c.rect(0, 0, (float)W, (float)H, Color{0, 0, 0, 0.7f}, 0.f);
                float dw = m.space(680.f), dh = m.space(220.f), dx = ((float)W - dw) / 2, dy = ((float)H - dh) / 2;
                c.rect(dx, dy, dw, dh, kElev, 0.f);
                tc.text("The engine for this production is unavailable", dx + pad, dy + pad, body * 1.1f, kAmber);
                tc.text(model->plan.selection.reason, dx + pad, dy + pad + body * 2, cap, kText);
                tc.text("Use '" + model->plan.selection.fallbackId + "' instead? Every take records which engine made it.", dx + pad, dy + pad + body * 3.4f, cap, kText);
                button(dx + pad, dy + dh - m.space(56.f), m.space(200.f), m.space(40.f), "Use fallback", false, [this] { showFallbackDialog = false; model->acceptFallback(); }, kAmber);
                button(dx + pad + m.space(210.f), dy + dh - m.space(56.f), m.space(160.f), m.space(40.f), "Don't record", false, [this] { showFallbackDialog = false; });
            }
        }
        renderer->draw(curves, 0, {}, {}, quads);
        return false;
    }
};

ClipforgeView::ClipforgeView() = default;
ClipforgeView::~ClipforgeView() = default;

bool ClipforgeView::create(std::unique_ptr<Host> host) {
    host_ = std::move(host);
    self_ = std::make_unique<Impl>();
    self_->host = host_.get();
    if (!host_->init(this)) return false;
    self_->renderer = std::make_unique<Renderer>(host_->surfaceProvider(), host_->assetReader());
    auto font = std::make_unique<RasterFont>();
    VfeAssets fontAssets(host_->assetReader());   // the font engine has its own asset interface
    bool fontOk = font->open(fontAssets, "fonts/cmu.ttf");
    std::fprintf(stderr, "clipforge: font %s\n", fontOk ? "ok" : "FAILED");
    if (fontOk) {
        // Seed one size so the atlas is non-empty; every other size/glyph is baked by draw() itself.
        std::vector<uint32_t> ascii;
        for (uint32_t cp = 32; cp < 127; ++cp) ascii.push_back(cp);
        (void)font->ensureGlyphs(ascii, {18});
        vce::uploadTextAtlas(*self_->renderer, *font);
        self_->font = std::move(font);
    }
    const char* r = std::getenv("CLIPFORGE_ROOT"); const char* h = std::getenv("HOME"); const char* d = std::getenv("CLIPFORGE_DATA");
    std::string root = r ? r : std::string(h ? h : ".") + "/Clipforge";
    Host* hp = host_.get();
    auto model = std::make_unique<AppModel>(root, d ? d : CF_DATA_DIR, [hp] { hp->postAppEvent(1); });
    if (!model->init(&self_->initError)) { self_->model.reset(); } else self_->model = std::move(model);
    if (self_->model)
        if (const char* sc = std::getenv("CLIPFORGE_SCREEN"))   // lets a screenshot script open a given screen
            for (int i = 0; i < 7; ++i) if (std::string(screenName((Screen)i)) == sc) self_->model->screen = (Screen)i;
    if (self_->model && std::getenv("CLIPFORGE_PRESS_RECORD")) self_->tryRecord();   // screenshot scripts: behave as if Space was pressed
    host_->showWindow();
    self_->surfaceOk = true; self_->frames.requestFrame();
    return true;
}
void ClipforgeView::run() {
    while (running_) {
        host_->pump(self_->frames.haveWork());   // blocks with no timeout while idle
        if (host_->quitRequested()) break;
        if (host_->takeFrameRequest()) self_->frames.requestFrame();
        if (self_->frames.takeFrame() && self_->surfaceOk && self_->renderer) {
            bool animating = self_->draw(self_->renderer->width(), self_->renderer->height());
            self_->frames.endFrame(animating, self_->renderer->takeTextAtlasBaked());
        }
    }
    if (self_->model) self_->model.reset();
}
void ClipforgeView::onHostResized() { if (self_ && self_->renderer) self_->renderer->notifyResized(); if (self_) self_->frames.requestFrame(); }
void ClipforgeView::onHostLayoutInvalidated() { if (self_) self_->frames.requestFrame(); }
void ClipforgeView::onHostExposed() { if (self_) self_->frames.requestFrame(); }
void ClipforgeView::shutdown() { running_ = false; }
void ClipforgeView::onHostFocusGained() { if (self_) { if (self_->model) self_->model->prepare(); self_->frames.requestFrame(); } }
void ClipforgeView::onSurfaceLost() { if (self_) self_->surfaceOk = false; }
bool ClipforgeView::onSurfaceRecreated() { if (!self_ || !self_->renderer) return false; self_->surfaceOk = self_->renderer->recreate_surface(); self_->frames.requestFrame(); return self_->surfaceOk; }
void ClipforgeView::onAppEvent(int, intptr_t, intptr_t) { if (self_ && self_->model) { self_->model->poll(); self_->armTimer(); self_->frames.requestFrame(); } }
void ClipforgeView::onMouseMove(int x, int y) { if (!self_) return; self_->mx = x; self_->my = y; self_->frames.requestFrame(); }
void ClipforgeView::onLButtonUp(int x, int y) {
    if (!self_) return;
    for (int i = (int)self_->btns.size() - 1; i >= 0; --i) {
        auto& b = self_->btns[(size_t)i];
        if (x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h && y >= self_->viewTop && y < self_->viewBot + 40) { auto fn = b.fn; fn(); break; }
    }
    if (self_->model) self_->armTimer();
    self_->frames.requestFrame();
}
void ClipforgeView::onMouseWheel(int, int, int delta) { if (self_ && self_->model) { self_->sc() -= (float)delta; self_->frames.requestFrame(); } }
void ClipforgeView::onKeyDownPortable(int key) {
    if (!self_ || !self_->model) return;
    auto& m = *self_->model;
    if (m.screen == Screen::Productions && m.draft.open && !m.draft.names.empty()) {
        auto& n = m.draft.names[(size_t)m.draft.focus];
        if (key == key::Backspace && !n.empty()) n.pop_back();
        else if (key == key::Tab) m.draft.focus = (m.draft.focus + 1) % (int)m.draft.names.size();
        else if (key == key::Enter) m.commitImport();
        else if (key == key::Escape) m.cancelImport();
        self_->frames.requestFrame(); return;
    }
    if (key == key::Escape && self_->showFallbackDialog) self_->showFallbackDialog = false;
    else if (key == key::Space && m.screen == Screen::Record) self_->tryRecord();
    else if (key == key::Right && !m.recording()) m.selectNextClip();
    self_->armTimer();
    self_->frames.requestFrame();
}
void ClipforgeView::onCharPortable(uint32_t ch) {
    if (!self_ || !self_->model) return;
    auto& m = *self_->model;
    if (m.screen == Screen::Productions && m.draft.open && !m.draft.names.empty() && ch >= 32 && ch != 127) {
        std::string& n = m.draft.names[(size_t)m.draft.focus];
        if (ch < 0x80) n += (char)ch;
        else if (ch < 0x800) { n += (char)(0xC0 | (ch >> 6)); n += (char)(0x80 | (ch & 0x3F)); }
        else { n += (char)(0xE0 | (ch >> 12)); n += (char)(0x80 | ((ch >> 6) & 0x3F)); n += (char)(0x80 | (ch & 0x3F)); }
        self_->frames.requestFrame();
    }
}
void ClipforgeView::onTimer(int) {
    if (!self_ || !self_->model) return;
    self_->model->poll(); self_->armTimer(); self_->frames.requestFrame();
}
