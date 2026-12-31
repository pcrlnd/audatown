// SPDX-License-Identifier: GPL-3.0-only
// AudioControl for pcrlnd/audatown v4.0.0-dev.1
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "ac_startup.h"
#include "ac_clock.h"
#include "controlbridge.h"
#include "context/iglobalcontext.h"
#include "record/irecordcontroller.h"
#include "trackedit/itrackeditproject.h"
#include "trackedit/iselectioncontroller.h"
#include "trackedit/itrackeditinteraction.h"
#include "trackedit/iprojecthistory.h"
#include "trackedit/trackeditcommands.h"
#include "playback/playbackcommands.h"
#include "playback/iplaybackcontroller.h"
#include "effects/effects_base/ieffectsprovider.h"
#include "importexport/export/iexporter.h"
#include "framework/rcommand/icommandsregister.h"
#include "framework/rcommand/icommandsstate.h"
#include "framework/rcommand/icommanddispatcher.h"
#include "global/async/asyncable.h"
#include "framework/global/settings.h"
#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QPointer>
#include <QRandomGenerator>
#include <QTimer>
#include <QRegularExpression>
#include <cstring>
#include <deque>
#include <map>
#include <optional>
#include "playback/iplayback.h"
#include "playback/iaudiooutput.h"
#include "control_audio.h"
#include "au3-realtime-effects/RealtimeEffectList.h"
#include "control_buffers.h"
#include "control_view.h"
#include "project/iaudacityproject.h"
#include "projectscene/iprojectviewstate.h"

namespace au::control {
namespace {
using Obj = QJsonObject;
using Arr = QJsonArray;
using Val = QJsonValue;
using TID = trackedit::TrackId;
using Project = trackedit::ITrackeditProjectPtr;
namespace rc = muse::rcommand;
using Command = rc::Command;
constexpr auto null = QJsonValue::Null;
constexpr uint64_t hostFeatures = AC_CAP_SERVICES | AC_CAP_COMMANDS | AC_CAP_CLOCK | AC_CAP_OUTPUT | AC_CAP_EVENTS;
constexpr int eventCapacity = 256;
constexpr int pageLimit = 100;
const char* const names[] = {"stopped", "playing", "paused", "recording", "unknown"};
QString number(uint64_t n) {
    return QString::number(static_cast<qulonglong>(n));
}
QString stamp(int64_t n) {
    return QString::number(static_cast<qlonglong>(n));
}
Val opt(uint64_t n) {
    return n ? Val(number(n)) : Val(null);
}
uint64_t randomId() {
    uint64_t n = QRandomGenerator::system()->generate64();
    return n ? n : 1;
}
QString trackName(TID id) {
    return "t_" + stamp(id);
}
QString clipName(int64_t id) {
    return "c_" + stamp(id);
}
Obj ok(const Obj& data) {
    return {{"ok", true}, {"data", data}};
}
Obj fail(const QString& code, const QString& message, bool retry = false, Val operation = null) {
    return {{"ok", false},
            {"error", Obj{{"code", code}, {"message", message}, {"retryable", retry}, {"operationId", operation}}}};
}
Obj bad() {
    return fail("BAD_REQUEST", "Los parámetros no coinciden con el contrato de la operación.");
}
Obj busy() {
    return fail("BUSY", "Espera a que termine la operación en curso.", true);
}
QByteArray compact(const Obj& o) {
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}
QByteArray digest(const QByteArray& b) {
    return QCryptographicHash::hash(b, QCryptographicHash::Sha256).toHex();
}
bool validKey(const QString& key) {
    static const QRegularExpression allowed(QStringLiteral("\\A[A-Za-z0-9_-]{8,64}\\z"));
    return allowed.match(key).hasMatch();
}
bool validTitle(const QString& t) {
    if (t.trimmed().isEmpty() || t.size() > 512 || t.toUcs4().size() > 256 || !t.isValidUtf16())
        return false;
    for (const QChar ch : t) {
        const auto n = ch.unicode();
        if (n < 32 || n == 127 || (n >= 0x202a && n <= 0x202e) || (n >= 0x2066 && n <= 0x2069))
            return false;
    }
    return true;
}
bool fields(const Obj& o, QStringList required, QStringList optional = {}) {
    for (const auto& k : required)
        if (!o.contains(k) || !o[k].isString())
            return false;
    for (auto it = o.begin(); it != o.end(); ++it)
        if (!required.contains(it.key()) && !optional.contains(it.key()))
            return false;
    return true;
}
std::optional<int64_t> timeField(Val v) {
    bool good = false;
    const auto value = v.toString().toLongLong(&good);
    if (!good || value < 0 || stamp(value) != v.toString())
        return {};
    return value;
}
struct Packet {
    uint64_t id;
    QByteArray data;
    int64_t deadline;
};

// The DLL never owns Qt, the context or a project. No editor service is
// used from a DLL thread. This queue can outlive a late quiesce.
struct Bus {
    explicit Bus(uint64_t sid) : clock(sid) {}
    Clock clock;
    std::mutex lock;
    bool closed = false;
    std::deque<Packet> requests, answers;
    static AcCode AC_CALL post(void* h, uint64_t id, const uint8_t* src, uint32_t bytes) noexcept {
        if (!h || !id || !src || !bytes || bytes > AC_MAX_JSON)
            return AC_INVALID;
        try {
            auto& b = *static_cast<Bus*>(h);
            std::lock_guard g(b.lock);
            if (b.closed)
                return AC_CLOSED;
            if (b.requests.size() >= 16)
                return AC_FULL;
            b.requests.push_back({id, QByteArray(reinterpret_cast<const char*>(src), bytes),
                                  ticks() + static_cast<int64_t>(frequency() * 6)});
            return AC_OK;
        } catch (...) {
            return AC_FAILURE;
        }
    }
    static AcCode AC_CALL read(void* h, uint64_t* id, uint8_t* dst, uint32_t cap, uint32_t* bytes) noexcept {
        if (!h || !id || !dst || !bytes)
            return AC_INVALID;
        try {
            auto& b = *static_cast<Bus*>(h);
            std::lock_guard g(b.lock);
            if (b.closed)
                return AC_CLOSED;
            if (b.answers.empty())
                return AC_EMPTY;
            auto& p = b.answers.front();
            *bytes = static_cast<uint32_t>(p.data.size());
            *id = p.id;
            if (cap < *bytes)
                return AC_BUFFER_SMALL;
            std::memcpy(dst, p.data.constData(), *bytes);
            b.answers.pop_front();
            return AC_OK;
        } catch (...) {
            return AC_FAILURE;
        }
    }
    static AcCode AC_CALL clockNext(void* h, AcClock01* dst, uint32_t cap) noexcept {
        if (!h || !dst)
            return AC_INVALID;
        if (cap < sizeof *dst)
            return AC_BUFFER_SMALL;
        try {
            return static_cast<Bus*>(h)->clock.next(*dst);
        } catch (...) {
            return AC_FAILURE;
        }
    }
    bool take(Packet& p) {
        std::lock_guard g(lock);
        if (closed || requests.empty())
            return false;
        p = std::move(requests.front());
        requests.pop_front();
        return true;
    }
    void reply(uint64_t id, const Obj& result) {
        QByteArray payload = compact(result);
        if (payload.size() > AC_MAX_JSON)
            payload = compact(fail("CAPACITY", "Reduce el tamaño de la página."));
        std::lock_guard g(lock);
        if (answers.size() >= 16)
            answers.pop_front();
        answers.push_back({id, std::move(payload), 0});
    }
};

struct Operation {
    uint64_t id = 0, project = 0, revision = 0, epoch = 0;
    int64_t since = 0;
    QByteArray fingerprint;
    QString method, key;
    Obj args;
    QString status = "queued", evidence = "none", error;
    Val seenPosition = null, seenEpoch = null, seenRevision = null;
    bool dispatchedOk = false;
    bool pending() const { return status == "queued" || status == "dispatched"; }
    bool transport() const { return method.startsWith("transport."); }
    Obj result() const {
        return {{"operationId", number(id)},
                {"status", status},
                {"evidence", evidence},
                {"epoch", seenEpoch},
                {"revision", seenRevision},
                {"positionNs", seenPosition},
                {"failureCode", error.isEmpty() ? Val(null) : Val(error)}};
    }
};
class Context final : public QObject, public muse::modularity::IContextSetup, public muse::async::Asyncable {
    std::shared_ptr<context::IGlobalContext> global;
    std::shared_ptr<record::IRecordController> recorder;
    std::shared_ptr<playback::IPlaybackController> player;
    std::shared_ptr<trackedit::ISelectionController> selection;
    std::shared_ptr<trackedit::ITrackeditInteraction> edit;
    std::shared_ptr<trackedit::IProjectHistory> history;
    std::shared_ptr<effects::IEffectsProvider> effects;
    std::shared_ptr<importexport::IExporter> exporter;
    std::shared_ptr<rc::ICommandsRegister> registry;
    std::shared_ptr<rc::ICommandsState> states;
    std::shared_ptr<rc::ICommandDispatcher> dispatcher;
    HMODULE library = nullptr;
    AcBridge01 bridge{};
    std::unique_ptr<startup::Session> direct;
    std::unique_ptr<Bus> bus;
    QTimer timer;
    QPointer<QMessageBox> prompt;
    uint64_t sid = 0, pid = 0, revision = 0, serial = 0;
    int access = 0;
    uint32_t previous = AC_UNKNOWN;
    int64_t lastCursor = 0;
    double projectRate = 0.;
    std::weak_ptr<trackedit::ITrackeditProject> current;
    QByteArray signature;
    bool serving = false, closing = false;
    std::map<uint64_t, Operation> operations;
    std::map<QString, uint64_t> keys;
    uint64_t active = 0;
    uint64_t eventSeq = 0;
    std::deque<Obj> events;
#include "control_methods.inc"
#include "control_split.inc"
#include "control_timeline.inc"
#include "control_edits.inc"

  public:
    explicit Context(const muse::modularity::ContextPtr& c) : IContextSetup(c) {}
    ~Context() override { close(); }
    void onAllInited(const muse::IApplication::RunMode& mode) override {
        if (mode != muse::IApplication::RunMode::GuiApp || qApp->property("_acClaimed").toBool())
            return;
        qApp->setProperty("_acClaimed", true);
        const auto sidecar = startup::manifest();
        const bool external = !qEnvironmentVariableIsEmpty("AUDIOCONTROL_CHANNEL");
        const auto config = QJsonDocument::fromJson(startup::readSmall(sidecar)).object();
        const QStringList levels{"off", "read", "transport", "edit", "audio"};
        int selected = 0;
        if (!sidecar.isEmpty()) {
            const auto key = muse::Settings::Key("controlbridge", "AudioControl/ExtendedStartup");
            const int initial = int(levels.indexOf(config.value("defaultAccess").toString()));
            // A packaged default cannot enable editing. Only the local user may opt into it.
            muse::settings()->setDefaultValue(key, muse::Val(initial >= 1 && initial <= 2 ? initial : 0));
            selected = muse::settings()->value(key).toInt();
            qApp->setProperty("_acStatus", 0);
        }
        QByteArray permissions;
        QByteArray sha;
        if (external) {
            // Preserve explicit launches and isolated clients with a private descriptor.
            permissions = qgetenv("AUDIOCONTROL_ACCESS");
            sha = qgetenv("AUDIOCONTROL_SHA256");
        } else {
            if (selected <= 0 || selected >= levels.size() || !qEnvironmentVariableIsEmpty("AUDIOCONTROL_PROFILE"))
                return;
            permissions = levels.at(selected).toLatin1();
            sha = config.value("bridgeSha256").toString().toLatin1();
            if (config.value("format").toInt() != 1 || sha.size() != 64 || startup::userRoot().isEmpty()) {
                qApp->setProperty("_acStatus", -1);
                qWarning("AudioControl: invalid desktop settings. Skipping automatic startup.");
                return;
            }
            direct = std::make_unique<startup::Session>();
            if (!direct->prepare()) {
                qApp->setProperty("_acStatus", -2);
                qWarning("AudioControl: local session unavailable or already owned.");
                direct.reset();
                return;
            }
        }
        const bool opened = load(permissions, sha);
        qunsetenv("AUDIOCONTROL_CHANNEL");
        qunsetenv("AUDIOCONTROL_TOKEN");
        qunsetenv("AUDIOCONTROL_SHA256");
        qunsetenv("AUDIOCONTROL_ACCESS");
        if (!opened || (direct && !direct->publish(sid))) {
            if (!sidecar.isEmpty())
                qApp->setProperty("_acStatus", -1);
            qWarning("AudioControl: bridge disabled (invalid configuration or DLL).");
            close();
            return;
        }
        if (!sidecar.isEmpty())
            qApp->setProperty("_acStatus", access + 1);
        connect(&timer, &QTimer::timeout, this, [this] { service(); });
        timer.setTimerType(Qt::PreciseTimer);
        timer.start(6);
    }
    void onDeinit() override { close(); }

  private:
    bool load(const QByteArray& permissions, const QByteArray& sha) {
        if (permissions == "transport")
            access = 1;
        else if (permissions == "edit")
            access = 2;
        else if (permissions == "audio")
            access = 3;
        else if (!permissions.isEmpty() && permissions != "read")
            return false;
        if (sha.size() != 64)
            return false;
        const QString root = QFileInfo(QCoreApplication::applicationDirPath()).canonicalFilePath();
        if (root.isEmpty())
            return false;
        const QString path = QDir(root).filePath("AudioControlBridge.dll");
        if (QFileInfo(path).canonicalFilePath().compare(path, Qt::CaseInsensitive) != 0)
            return false;
        const std::wstring native = QDir::toNativeSeparators(path).toStdWString();
        HANDLE file = CreateFileW(native.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return false;
        bool verified = false;
        BY_HANDLE_FILE_INFORMATION info{};
        if (GetFileInformationByHandle(file, &info) && !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
            info.nFileSizeHigh == 0 && info.nFileSizeLow > 0 && info.nFileSizeLow <= 33554432) {
            QByteArray contents(info.nFileSizeLow, Qt::Uninitialized);
            DWORD n = 0;
            verified = ReadFile(file, contents.data(), info.nFileSizeLow, &n, nullptr) && n == info.nFileSizeLow &&
                       digest(contents) == sha;
        }
        if (verified)
            library = LoadLibraryExW(native.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        CloseHandle(file);
        if (!library)
            return false;
        AcOpen01 open = nullptr;
        auto raw = GetProcAddress(library, AC_ENTRY);
        static_assert(sizeof(open) == sizeof(raw));
        std::memcpy(&open, &raw, sizeof open);
        if (!open)
            return false;
        const auto module = "controlbridge";
        const auto gi = muse::modularity::globalIoc();
        global = ioc()->resolve<context::IGlobalContext>(module);
        controlScene = ioc()->resolve<projectscene::IProjectSceneActionsController>(module);
        controlMix = ioc()->resolve<playback::ITrackPlaybackControl>(module);
        controlPlayback = ioc()->resolve<playback::IPlayback>(module);
        player = ioc()->resolve<playback::IPlaybackController>(module);
        recorder = ioc()->resolve<record::IRecordController>(module);
        selection = ioc()->resolve<trackedit::ISelectionController>(module);
        edit = ioc()->resolve<trackedit::ITrackeditInteraction>(module);
        history = ioc()->resolve<trackedit::IProjectHistory>(module);
        exporter = ioc()->resolve<importexport::IExporter>(module);
        dispatcher = ioc()->resolve<rc::ICommandDispatcher>(module);
        states = ioc()->resolve<rc::ICommandsState>(module);
        registry = gi->resolve<rc::ICommandsRegister>(module);
        effects = gi->resolve<effects::IEffectsProvider>(module);
        if (!global || !player || !selection || !recorder || !dispatcher || !states || !registry || !effects || !edit ||
            !history)
            return false;
        sid = randomId();
        // Invalidate a preview and its targeted undo on every native history change.
        // Our own operation installs the undo handle only after the history push.
        history->historyChanged().onReceive(this, [this](auto) {
            pendingSplit.reset();
            appliedSplit.reset();
            invalidateAudio();
        });
        controlView.open();
        bus = std::make_unique<Bus>(sid);
        AcHost01 h{sizeof(AcHost01),
                   AC_ABI_MAJOR,
                   AC_ABI_MINOR,
                   hostFeatures,
                   sid,
                   bus.get(),
                   Bus::post,
                   Bus::read,
                   Bus::clockNext};
        bridge = {sizeof(AcBridge01), AC_ABI_MAJOR, AC_ABI_MINOR, nullptr, nullptr, nullptr};
        if (direct && !direct->beginOpen()) {
            startup::Session::endOpen();
            return false;
        }
        const auto valid = ac_validate_open_01(&h, &bridge);
        const auto code = valid == AC_OK ? open(&h, &bridge) : valid;
        if (direct)
            startup::Session::endOpen();
        if (code != AC_OK) {
            bridge = {};
            return false;
        }
        return bridge.size >= sizeof(AcBridge01) && bridge.major == AC_ABI_MAJOR && bridge.minor == AC_ABI_MINOR &&
               bridge.bridge && bridge.quiesce && bridge.release;
    }
    void close() {
        if (closing)
            return;
        closing = true;
        timer.stop();
        invalidateAudio();
        controlView.publish(0, 0, {});
        legacyView.publish(0, 0, {});
        controlJob.reset();
        direct.reset();
        if (prompt) {
            prompt->disconnect(this);
            prompt->close();
        }
        if (bus) {
            engine::project.store(0);
            std::lock_guard g(bus->lock);
            bus->closed = true;
        }
        if (bridge.bridge) {
            if (!bridge.quiesce || !bridge.release || bridge.quiesce(bridge.bridge, 3000) != AC_OK) {
                // Leave both the code and callback context alive until process exit.
                (void)bus.release();
                library = nullptr;
                bridge = {};
                return;
            }
            bridge.release(bridge.bridge);
            bridge = {};
        }
        if (library)
            FreeLibrary(library);
        library = nullptr;
        bus.reset();
    }
    uint32_t state() const {
        if (global->isRecording() || recorder->isRecording() || recorder->isLeadInRecording())
            return AC_RECORDING;
        auto p = global->playbackState();
        if (!p || !pid)
            return AC_UNKNOWN;
        switch (p->playbackStatus()) {
        case playback::PlaybackStatus::Running:
            return AC_PLAYING;
        case playback::PlaybackStatus::Stopped:
            return AC_STOPPED;
        case playback::PlaybackStatus::Paused:
            return AC_PAUSED;
        default:
            return AC_UNKNOWN;
        }
    }
    int64_t position() const {
        auto p = global->playbackState();
        return p ? ns(p->playbackPosition().raw()) : 0;
    }
    uint64_t epoch() const { return bus->clock.epoch.load(); }
    int64_t length(const Project& p) const { return std::max<int64_t>(0, ns(p->totalTime().raw())); }
    Obj range() const {
        const auto start = std::max<int64_t>(0, ns(selection->dataSelectedStartTime().raw()));
        const auto end = std::max<int64_t>(start, ns(selection->dataSelectedEndTime().raw()));
        return {{"startNs", stamp(start)}, {"endNs", stamp(end)}};
    }
    Obj loop() const {
        const auto r = player->loopRegion();
        return {{"active", player->isLoopRegionActive()},
                {"startNs", stamp(std::max<int64_t>(0, ns(r.start.raw())))},
                {"endNs", stamp(std::max<int64_t>(0, ns(r.end.raw())))}};
    }
    void event(const QString& kind, Val op = null) {
        if (events.size() == eventCapacity)
            events.pop_front();
        events.push_back({{"id", number(++eventSeq)},
                          {"type", kind},
                          {"projectId", opt(pid)},
                          {"revision", number(revision)},
                          {"epoch", number(epoch())},
                          {"operationId", op},
                          {"state", names[state()]}});
    }
    void sync(const Project& p) {
        if (current.lock() != p || (pid && !p)) {
            if (pid) {
                if (prompt) {
                    prompt->disconnect(this);
                    prompt->close();
                    prompt = nullptr;
                }
                controlJob.reset();
                controlLevels.clear();
                controlKeys.clear();
                invalidateAudio();
                pendingSplit.reset();
                appliedSplit.reset();
                operations.clear();
                keys.clear();
                events.clear();
                clearTimeline();
                active = 0;
                // Each launch grants a single profile to the initial project.
                // A different project requires a new trusted launch.
                access = -1;
                if (qApp->property("_acStatus").isValid())
                    qApp->setProperty("_acStatus", -3);
            }
            pid = p && access >= 0 ? randomId() : 0;
            current = p;
            projectRate = pid && exporter ? exporter->projectSampleRate() : 0.;
            signature.clear();
            revision = pid ? 1 : 0;
            engine::project.store(pid);
            bus->clock.epoch.fetch_add(1);
            event("project");
        }
        const auto s = state();
        const auto pos = pid ? position() : 0;
        if (s != previous || (s == AC_STOPPED && lastCursor != pos)) {
            bus->clock.epoch.fetch_add(1);
            previous = s;
            event("transport");
        }
        lastCursor = pos;
        bus->clock.cursor(pid, double(pos) / 1e9, s, projectRate);
    }
    // Compute a content signature only when serving a request, never on a
    // periodic audio or UI tick. Include manual edits, undo, track identity,
    // clip intervals, selection and the effective plug-in catalogue.
    void refresh(const Project& p) {
        if (!p || !pid)
            return;
        QCryptographicHash sha(QCryptographicHash::Sha256);
        auto feed = [&](const QByteArray& b) {
            sha.addData(QByteArray::number(b.size()));
            sha.addData(QByteArray(":"));
            sha.addData(b);
        };
        feed(number(history->currentStateIndex()).toLatin1());
        feed(number(history->undoRedoActionCount()).toLatin1());
        feed(compact(range()));
        auto region = loop();
        if (region["active"].toBool())
            feed(compact(region));
        for (const auto track : selection->selectedTracks())
            feed(trackName(track).toLatin1());
        for (const auto& t : p->trackList()) {
            feed(trackName(t.id).toLatin1());
            feed(t.title.toQString().toUtf8());
            feed(number(t.rate).toLatin1());
            feed(number(static_cast<uint64_t>(t.type)).toLatin1());
            if (t.type != trackedit::TrackType::Mono && t.type != trackedit::TrackType::Stereo)
                continue;
            for (const auto& c : p->clipList(t.id)) {
                feed(clipName(c.key.itemId).toLatin1());
                feed(c.title.toQString().toUtf8());
                feed(stamp(ns(c.startTime)).toLatin1());
                feed(stamp(ns(c.endTime)).toLatin1());
            }
        }
        for (const auto& e : effects->effectMetaList()) {
            feed(e.id.toQString().toUtf8());
            feed(e.title.toQString().toUtf8());
            feed(QByteArray::number((e.isActivated ? 2 : 0) + (e.isLoadable() ? 1 : 0)));
        }
        projectRate = exporter ? exporter->projectSampleRate() : 0.;
        auto value = sha.result();
        if (!signature.isEmpty() && signature != value) {
            ++revision;
            event("content");
        }
        signature = std::move(value);
    }
    Obj transport() const {
        auto& clock = bus->clock;
        AcClock01 c{};
        if (pid && state() == AC_PLAYING && clock.atPresent(pid, c)) {
            return {{"state", "playing"},           {"epoch", number(c.epoch)},    {"positionNs", stamp(c.project_ns)},
                    {"quality", "output_estimate"}, {"sequence", opt(c.sequence)}, {"streamId", opt(c.stream_id)},
                    {"relatedOperationId", null}};
        }
        return {{"state", names[state()]},
                {"epoch", number(epoch())},
                {"positionNs", pid ? Val(stamp(position())) : Val(null)},
                {"quality", pid ? "cursor" : "none"},
                {"sequence", opt(clock.published.load())},
                {"streamId", opt(clock.stream.load())},
                {"relatedOperationId", null}};
    }
    // Discovery is session-scoped, including before opening the first project.
    // Report authorization separately from implementation and runtime state.
    Obj capabilities() const {
        Arr methods, allowed;
        const auto add = [&](const char* name, int minAccess, bool needsProject = true) {
            methods.append(QString::fromLatin1(name));
            if (access >= minAccess && (!needsProject || pid))
                allowed.append(QString::fromLatin1(name));
        };
        for (auto name : {"session.get", "bridge.info", "bridge.capabilities"})
            add(name, 0, false);
        for (auto name : {"tracks.list", "clips.list", "effects.list", "commands.list", "commands.describe",
                          "commands.state", "events.list", "operation.get", "transport.get", "loop.get"})
            add(name, 0);
        for (auto name : {"transport.seek", "transport.pause", "transport.resume", "transport.stop",
                          "selection.set", "track.select", "loop.set", "loop.clear"})
            add(name, 1);
        add("clip.rename", 2);
        const Obj services{{"core", 1}, {"clock", 1}, {"control", 1}, {"audio", 1}, {"timeline", 1}};
        return ok({{"version", 1}, {"abi", "0.1"}, {"features", number(hostFeatures)},
                   {"editorVersion", QCoreApplication::applicationVersion()},
                   {"sessionId", number(sid)}, {"projectId", opt(pid)}, {"services", services},
                   {"methods", methods}, {"allowed", allowed},
                   {"limits", Obj{{"jsonBytes", int(AC_MAX_JSON)}, {"pageItems", pageLimit},
                                  {"events", eventCapacity}, {"clockSlots", int(AC_CLOCK_SLOTS)}}}});
    }
    Obj session(const Project& p) const {
        Arr grants;
        if (access >= 0)
            grants.append("read");
        if (access >= 1) {
            grants.append("transport");
            grants.append("selection");
        }
        if (access >= 2)
            grants.append("rename");
        return ok({{"sessionId", number(sid)},
                   {"projectId", opt(pid)},
                   {"revision", number(revision)},
                   {"durationNs", pid ? Val(stamp(length(p))) : Val(null)},
                   {"grants", grants},
                   {"transport", transport()}});
    }
    std::optional<TID> trackId(const Project& p, const Obj& a) const {
        const auto target = a["trackId"].toString();
        for (const auto t : p->trackIdList())
            if (trackName(t) == target)
                return t;
        return {};
    }
    std::optional<trackedit::Clip> clip(const Project& p, const Obj& a) const {
        auto id = trackId(p, a);
        if (!id)
            return {};
        auto t = p->track(*id);
        if (!t || (t->type != trackedit::TrackType::Mono && t->type != trackedit::TrackType::Stereo))
            return {};
        for (const auto& c : p->clipList(*id))
            if (clipName(c.key.itemId) == a["clipId"].toString())
                return c;
        return {};
    }
    Obj commandInfo(const rc::CommandInfo& info, bool detail) const {
        const auto uri = QString::fromStdString(info.command.toString());
        Obj row{{"command", uri}, {"module", QString::fromStdString(registry->commandModuleName(info.command))}};
        if (detail) {
            auto live = states->commandState(info.command);
            row.insert("enabled", live.enabled);
            row.insert("checked", live.checked);
            Arr args;
            const char* const types[] = {"undefined", "bool",   "int",  "int64", "float",
                                         "double",    "string", "enum", "list",  "map"};
            for (const auto& pair : info.inputSchema.args) {
                const auto& arg = pair.second;
                auto i = static_cast<unsigned>(arg.dataType);
                args.append(Obj{{"name", QString::fromStdString(pair.first)},
                                {"type", i < 10 ? types[i] : "undefined"},
                                {"required", arg.presence == rc::Presence::Required}});
            }
            row.insert("input", args);
        }
        return row;
    }
    Obj list(const Project& p, const QString& m, const Obj& a) {
        QStringList required{"sessionId", "projectId"};
        if (m == "clips.list")
            required.append("trackId");
        if (!fields(a, required, {"limit", "cursor"}))
            return bad();
        const int limit = a.contains("limit") ? a["limit"].toInt(-1) : 50;
        if (limit < 1 || limit > pageLimit)
            return bad();
        const QByteArray context = number(sid).toLatin1() + '|' + number(pid).toLatin1() + '|' +
                                   number(revision).toLatin1() + '|' + m.toUtf8() + '|' +
                                   a["trackId"].toString().toUtf8() + '|';
        auto token = [&](int i) {
            auto index = QByteArray::number(i);
            return QString::fromLatin1(index + '_' + digest(context + index).left(32));
        };
        int offset = 0;
        if (a.contains("cursor")) {
            auto cursor = a["cursor"].toString();
            offset = cursor.section('_', 0, 0).toInt();
            if (offset <= 0 || offset > INT_MAX - limit || cursor != token(offset))
                return fail("STALE_CURSOR", "El listado cambió. Vuelve a solicitar la primera página.");
        }
        Arr items;
        int index = 0;
        auto push = [&](const Obj& row) {
            if (index >= offset && index < offset + limit)
                items.append(row);
            ++index;
            return index > offset + limit;
        };
        if (m == "tracks.list") {
            auto chosen = selection->selectedTracks();
            for (const auto& t : p->trackList()) {
                auto selected = std::find(chosen.begin(), chosen.end(), t.id) != chosen.end();
                auto kind = t.type == trackedit::TrackType::Label       ? "label"
                            : t.type == trackedit::TrackType::Undefined ? "other"
                                                                        : "audio";
                if (push({{"trackId", trackName(t.id)},
                          {"name", t.title.toQString()},
                          {"kind", kind},
                          {"selected", selected}}))
                    break;
            }
        } else if (m == "clips.list") {
            auto id = trackId(p, a);
            if (!id)
                return fail("NOT_FOUND", "La pista ya no está disponible.");
            auto t = p->track(*id);
            if (t && (t->type == trackedit::TrackType::Mono || t->type == trackedit::TrackType::Stereo)) {
                for (const auto& c : p->clipList(*id)) {
                    if (push({{"trackId", trackName(*id)},
                              {"clipId", clipName(c.key.itemId)},
                              {"title", c.title.toQString()},
                              {"startNs", stamp(ns(c.startTime))},
                              {"endNs", stamp(ns(c.endTime))}}))
                        break;
                }
            }
        } else if (m == "effects.list") {
            for (const auto& e : effects->effectMetaList()) {
                auto id = QString::fromLatin1(digest(e.id.toQString().toUtf8()));
                if (push({{"effectId", id},
                          {"name", e.title.toQString()},
                          {"active", e.isActivated},
                          {"loadable", e.isLoadable()}}))
                    break;
            }
        } else {
            for (const auto& info : registry->commandInfoList())
                if (push(commandInfo(info, false)))
                    break;
        }
        return ok({{"revision", number(revision)},
                   {"items", items},
                   {"nextCursor", index > offset + limit ? Val(token(offset + limit)) : Val(null)}});
    }
    void finish(Operation& op, const QString& error = {}) {
        if (!op.pending())
            return;
        op.error = error;
        op.status = error.isEmpty() ? "observed" : "failed";
        if (error.isEmpty())
            op.evidence = op.transport() ? "transport" : "project";
        op.seenEpoch = number(epoch());
        op.seenPosition = stamp(position());
        op.seenRevision = number(revision);
        if (active == op.id)
            active = 0;
        event("operation", number(op.id));
    }
    void verify(const Project& p, Operation& op) {
        if (op.status != "dispatched")
            return;
        if (!op.dispatchedOk) {
            if (ticks() - op.since > static_cast<int64_t>(frequency() * 4))
                finish(op, "TIMEOUT");
            return;
        }
        const auto s = state();
        const auto& a = op.args;
        if (!p || pid != op.project || s == AC_RECORDING) {
            finish(op, "STATE_MISMATCH");
            return;
        }
        bool observed = false;
        if (op.method == "selection.set") {
            auto now = range();
            observed = now["startNs"] == a["startNs"] && now["endNs"] == a["endNs"];
        } else if (op.method == "track.select") {
            auto ids = selection->selectedTracks();
            observed = ids.size() == 1 && trackName(ids.front()) == a["trackId"].toString();
        } else if (op.method == "transport.seek") {
            const bool play = a["mode"] == "play";
            const auto target = *timeField(a["targetNs"]);
            const double delta = double(position()) - target;
            observed = play ? (s == AC_PLAYING && delta >= -2000000 && delta < 250000000)
                            : (s == AC_STOPPED && std::abs(delta) <= 1000.);
        } else if (op.method == "transport.pause") {
            observed = s == AC_PAUSED;
            if (s == AC_STOPPED) {
                finish(op, "STATE_MISMATCH");
                return;
            }
        } else if (op.method == "transport.resume") {
            observed = s == AC_PLAYING;
        } else if (op.method == "transport.stop") {
            observed = s == AC_STOPPED;
        }
        if (observed) {
            if (!op.transport())
                refresh(p);
            if (op.method == "transport.seek" && op.epoch == epoch())
                bus->clock.epoch.fetch_add(1);
            finish(op);
        } else if (ticks() - op.since > static_cast<int64_t>(frequency() * 3)) {
            finish(op, "STATE_MISMATCH");
        }
    }
    void rename(Operation& op, const Project& p) {
        const auto old = clip(p, op.args);
        const auto title = op.args["title"].toString();
        if (!old) {
            finish(op, "NOT_FOUND");
            return;
        }
        if (old->title.toQString() == title) {
            finish(op);
            return;
        }
        const auto t = p->track(old->key.trackId);
        auto appProject = global->currentProject();
        if (!t || !appProject) {
            finish(op, "STALE_PROJECT");
            return;
        }
        auto* box = new QMessageBox(QMessageBox::Question, QStringLiteral("AudioControl · Confirmar cambio"), QString(),
                                    QMessageBox::Yes | QMessageBox::No, QApplication::activeWindow());
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setTextFormat(Qt::PlainText);
        box->setDefaultButton(QMessageBox::No);
        box->setEscapeButton(QMessageBox::No);
        box->setText(QStringLiteral("¿Cambiar el título del clip en Audatown?\n\nProyecto  %1\nPista  %2\nTítulo "
                                    "actual  %3\nNuevo título  %4\n\nSe podrá deshacer. El proyecto no se guardará.")
                         .arg(appProject->displayName(), t->title.toQString(), old->title.toQString(), title));
        prompt = box;
        const uint64_t id = op.id;
        connect(box, &QMessageBox::finished, this, [this, id, title, old](int answer) {
            prompt = nullptr;
            if (closing || active != id)
                return;
            auto hit = operations.find(id);
            if (hit == operations.end())
                return;
            auto& target = hit->second;
            if (answer != QMessageBox::Yes) {
                finish(target, "CANCELLED");
                return;
            }
            auto project = global->currentTrackeditProject();
            if (!project || current.lock() != project || target.project != pid) {
                finish(target, "STALE_PROJECT");
                return;
            }
            refresh(project);
            const auto now = clip(project, target.args);
            if (!now || now->key != old->key || now->title != old->title || now->clipVersion != old->clipVersion ||
                target.revision != revision || state() != AC_STOPPED || access < 2) {
                finish(target, "STALE_REVISION");
                return;
            }
            const auto before = history->currentStateIndex();
            const auto success = edit->changeClipTitle(now->key, muse::String::fromQString(title));
            refresh(project);
            auto after = clip(project, target.args);
            if (!success || !after || after->title.toQString() != title)
                finish(target, "ENGINE_ERROR");
            else if (history->currentStateIndex() != before + 1)
                finish(target, "HISTORY_MISMATCH");
            else
                finish(target);
        });
        box->open();
    }
    Obj mutate(const Project& p, const QString& m, const Obj& a) {
        QStringList required{"sessionId", "projectId", "expectedRevision", "requestKey"};
        const bool loopChange = m == "loop.set" || m == "loop.clear";
        const bool isTransport = m.startsWith("transport.") || loopChange;
        if (isTransport)
            required.append("expectedEpoch");
        if (m == "transport.seek")
            required.append({"targetNs", "mode"});
        else if (m == "selection.set" || m == "loop.set")
            required.append({"startNs", "endNs"});
        else if (m == "loop.clear") { /* guards only */
        } else if (m == "track.select")
            required.append("trackId");
        else if (m == "clip.rename")
            required.append({"trackId", "clipId", "title"});
        else if (m != "transport.pause" && m != "transport.resume" && m != "transport.stop")
            return fail("UNSUPPORTED", "Método no habilitado en el puente.");
        if (!fields(a, required) || !validKey(a["requestKey"].toString()))
            return bad();
        if (access < 1 || (m == "clip.rename" && access < 2))
            return fail("FORBIDDEN", "La sesión no ha concedido este permiso.");
        const auto key = a["requestKey"].toString();
        if (controlKeys.count(key) || usedViewKey(key)) {
            return fail("KEY_REUSED", "La clave de solicitud ya se utilizó.");
        }
        const auto fingerprint = digest(m.toUtf8() + '|' + compact(a));
        auto repeat = keys.find(key);
        if (repeat != keys.end()) {
            const auto& previousOperation = operations.at(repeat->second);
            return previousOperation.fingerprint == fingerprint
                       ? ok(previousOperation.result())
                       : fail("KEY_REUSED", "La clave de solicitud ya se utilizó con otros parámetros.");
        }
        if (operations.size() >= 8192)
            return fail("CAPACITY", "Se ha agotado el registro de operaciones de esta sesión.");
        if (active || QApplication::activeModalWidget() || QGuiApplication::modalWindow())
            return busy();
        if (a["expectedRevision"].toString() != number(revision))
            return fail("STALE_REVISION", "Vuelve a leer la revisión del proyecto.");
        if (isTransport && a["expectedEpoch"].toString() != number(epoch()))
            return fail("STALE_EPOCH", "El transporte ha cambiado. Vuelve a leer su estado.");
        const auto s = state();
        if (s == AC_RECORDING || s == AC_UNKNOWN)
            return fail("STATE_MISMATCH", "El transporte está grabando o no está disponible.");
        auto mismatch = []() { return fail("STATE_MISMATCH", "La acción no es válida en el estado actual."); };
        const Command* command = nullptr;
        rc::Params args;
        if (loopChange) {
            if (s != AC_STOPPED)
                return mismatch();
            if (m == "loop.set") {
                auto from = timeField(a["startNs"]), to = timeField(a["endNs"]);
                if (!from || !to || *from >= *to || *to > length(p) || *to - *from < 1000000)
                    return bad();
            }
        } else if (m == "transport.seek") {
            auto target = timeField(a["targetNs"]);
            auto play = a["mode"] == "play";
            if (!target || (!play && a["mode"] != "cursor") || *target > length(p) || (play && *target == length(p)))
                return bad();
            if (!play && s != AC_STOPPED)
                return mismatch();
            command = &playback::PLAYBACK_SEEK_COMMAND;
            args[playback::PLAYBACK_SEEK_TIME_PARAM] = muse::Val(double(*target) / 1e9);
            args[playback::PLAYBACK_SEEK_TRIGGER_PLAY_PARAM] = muse::Val(play);
        } else if (m == "transport.pause") {
            if (s != AC_PLAYING)
                return mismatch();
            command = &playback::PLAYBACK_PAUSE_COMMAND;
        } else if (m == "transport.resume") {
            if (s != AC_PAUSED)
                return mismatch();
            command = &playback::PLAYBACK_TOGGLE_PLAY_PAUSE_COMMAND;
        } else if (m == "transport.stop") {
            if (s != AC_STOPPED)
                command = &playback::PLAYBACK_STOP_COMMAND;
        } else if (m == "selection.set") {
            auto from = timeField(a["startNs"]), to = timeField(a["endNs"]);
            if (!from || !to || *from > *to || *to > length(p))
                return bad();
            command = &trackedit::TRACKEDIT_SET_SELECTION_COMMAND;
            args[trackedit::TRACKEDIT_START_PARAM] = muse::Val(double(*from) / 1e9);
            args[trackedit::TRACKEDIT_END_PARAM] = muse::Val(double(*to) / 1e9);
        } else if (m == "track.select") {
            auto id = trackId(p, a);
            if (!id)
                return fail("NOT_FOUND", "No se encuentra la pista.");
            auto ids = p->trackIdList();
            const auto it = std::find(ids.begin(), ids.end(), *id);
            if (it == ids.end())
                return fail("NOT_FOUND", "La pista cambió.");
            command = &trackedit::TRACKEDIT_SELECT_TRACK_COMMAND;
            args[trackedit::TRACKEDIT_TRACK_INDEX_PARAM] = muse::Val(static_cast<int>(it - ids.begin()));
        } else {
            if (s != AC_STOPPED)
                return mismatch();
            if (!validTitle(a["title"].toString()))
                return bad();
            if (!clip(p, a))
                return fail("NOT_FOUND", "No se encuentra el clip en esa pista.");
        }
        if (command && !states->commandState(*command).enabled)
            return fail("DISABLED", "Audatown ha deshabilitado esta acción.");
        auto id = ++serial;
        auto& op = operations[id];
        op.id = id;
        op.project = pid;
        op.revision = revision;
        op.epoch = epoch();
        op.since = ticks();
        op.fingerprint = fingerprint;
        op.method = m;
        op.key = key;
        op.args = a;
        keys.emplace(key, id);
        active = id;
        if (m == "clip.rename") {
            rename(op, p);
            return ok(op.result());
        }
        if (loopChange) {
            if (m == "loop.clear")
                player->clearLoopRegion();
            else
                player->setLoopRegion({double(*timeField(a["startNs"])) / 1e9, double(*timeField(a["endNs"])) / 1e9});
            refresh(p);
            auto result = loop();
            bool matches = m == "loop.clear" ? !result["active"].toBool()
                                             : result["active"].toBool() && result["startNs"] == a["startNs"] &&
                                                   result["endNs"] == a["endNs"];
            if (matches) {
                bus->clock.epoch.fetch_add(1);
                finish(op);
            } else
                finish(op, "STATE_MISMATCH");
            return ok(op.result());
        }
        if (!command) {
            finish(op);
            return ok(op.result());
        }
        op.status = "dispatched";
        auto promise = dispatcher->dispatch(rc::make_request(*command, args), false);
        promise.onResolve(this, [this, id](const rc::Response& response) {
            if (closing || active != id)
                return;
            auto found = operations.find(id);
            if (found == operations.end())
                return;
            if (response.ret)
                found->second.dispatchedOk = true;
            else
                finish(found->second, "ENGINE_ERROR");
        });
        if (global->currentTrackeditProject() != p)
            finish(op, "STALE_PROJECT");
        else {
            sync(p);
            verify(p, op);
        }
        return ok(op.result());
    }
    Obj handle(const QByteArray& data, const Project& p) {
        QJsonParseError err{};
        auto doc = QJsonDocument::fromJson(data, &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject())
            return bad();
        const auto root = doc.object();
        if (root.size() != 2 || !root["method"].isString() || !root["params"].isObject())
            return bad();
        auto m = root["method"].toString();
        auto a = root["params"].toObject();
        if (access < 0)
            return fail("PROJECT_CLOSED",
                        "El proyecto autorizado se cerró. Inicia otra sesión para el nuevo proyecto.");
        if (m == "session.get") {
            if (!a.isEmpty())
                return bad();
            refresh(p);
            return session(p);
        }
        if (a["sessionId"].toString() != number(sid))
            return fail("STALE_SESSION", "La sesión ha cambiado.");
        if (m == "bridge.capabilities")
            return fields(a, {"sessionId"}) ? capabilities() : bad();
        if (m == "bridge.info") {
            if (!fields(a, {"sessionId"}))
                return bad();
            auto& c = bus->clock;
            return ok({{"abi", "0.1"},
                       {"build", QCoreApplication::applicationVersion() + QStringLiteral("+AudioControl.1")},
                       {"revision", number(revision)},
                       {"projectId", opt(pid)},
                       {"projectRateHz", projectRate},
                       {"clockSequence", number(c.published.load())},
                       {"outputIntervals", number(c.outputCount.load())},
                       {"dropped", number(engine::overflows.load())},
                       {"lastEventId", number(eventSeq)},
                       {"registeredCommands", int(registry->commandInfoList().size())}});
        }
        if (!pid || !p)
            return fail("NO_PROJECT", "Abre un proyecto en Audatown.");
        if (a["projectId"].toString() != number(pid))
            return fail("STALE_PROJECT", "El proyecto ya no coincide.");
        const QStringList basic{"sessionId", "projectId"};
        if (m == "timeline.events")
            return timelineEvents(p, a);
        if (m.startsWith("audio."))
            return audioRequest(p, m, a);
        if (m.startsWith("control.")) {
            return controlRequest(p, m, a, false);
        }
        // Keep version 1 wire names readable by existing local clients.
        if (m.startsWith("meta.")) {
            return controlRequest(p, "control." + m.mid(5), a, true);
        }
        if (m == "operation.get") {
            if (!fields(a, {"sessionId", "projectId", "operationId"}))
                return bad();
            auto n = a["operationId"].toString().toULongLong();
            auto it = operations.find(n);
            if (it == operations.end() || number(n) != a["operationId"].toString())
                return fail("NOT_FOUND", "Esa operación no pertenece a esta sesión.");
            return ok(it->second.result());
        }
        refresh(p);
        if (m == "loop.get") {
            if (!fields(a, basic))
                return bad();
            auto result = loop();
            result.insert("epoch", number(epoch()));
            result.insert("revision", number(revision));
            return ok(result);
        }
        if (m == "transport.get") {
            if (!fields(a, basic))
                return bad();
            auto t = transport();
            t.insert("selection", range());
            t.insert("revision", number(revision));
            return ok(t);
        }
        if (m == "events.list") {
            if (!fields(a, {"sessionId", "projectId", "after"}))
                return bad();
            auto after = a["after"].toString().toULongLong();
            if (after > eventSeq || a["after"].toString() != number(after))
                return bad();
            Arr rows;
            for (const auto& e : events)
                if (e["id"].toString().toULongLong() > after)
                    rows.append(e);
            return ok({{"items", rows}, {"next", number(eventSeq)}, {"gap", eventSeq - after > events.size()}});
        }
        if (m == "tracks.list" || m == "clips.list" || m == "effects.list" || m == "commands.list")
            return list(p, m, a);
        if (m == "commands.describe" || m == "commands.state") {
            if (!fields(a, {"sessionId", "projectId", "command"}))
                return bad();
            for (const auto& info : registry->commandInfoList())
                if (QString::fromStdString(info.command.toString()) == a["command"].toString())
                    return ok(commandInfo(info, true));
            return fail("NOT_FOUND", "El comando no está registrado.");
        }
        if (controlJob && controlJob->running()) return busy();
        return mutate(p, m, a);
    }
    void service() {
        if (serving || closing || !bus)
            return;
        serving = true;
        Packet packet{};
        try {
            auto p = global->currentTrackeditProject();
            sync(p);
            controlPublishView();
            controlStep(p);
            if (access >= 3 && ticks() >= nextPcmCleanup)
                expireAudio(ticks());
            if (active) {
                auto i = operations.find(active);
                if (i != operations.end())
                    verify(p, i->second);
            }
            if (bus->take(packet)) {
                auto response = ticks() > packet.deadline
                                    ? fail("TIMEOUT", "Se agotó la espera antes de ejecutar la orden.")
                                    : handle(packet.data, p);
                if (bus)
                    bus->reply(packet.id, response);
            }
        } catch (...) {
            if (bus && packet.id)
                bus->reply(packet.id, fail("ENGINE_ERROR", "El editor no pudo completar la operación."));
        }
        serving = false;
    }
};
} // namespace
QString ControlBridgeModule::startupProfile() {
    return startup::profile();
}
muse::modularity::IContextSetup* ControlBridgeModule::newContext(const muse::modularity::ContextPtr& ctx) const {
    return new Context(ctx);
}
} // namespace au::control
