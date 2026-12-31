// SPDX-License-Identifier: GPL-3.0-only
// Included once inside Context. All access happens on the editor thread.
// Frames have absolute track-rate coordinates. Edits replace [start, end).
struct AudioEdit {
    QString kind, key, clip;
    TID id = -1;
    int rate = 0, channels = 0, frames = 0;
    int64_t start = 0, before = 0, after = 0;
    double volume = 0, pan = 0;
    std::vector<float> samples;
};
struct AudioPlan {
    QString token;
    uint64_t project = 0, version = 0;
    size_t index = 0;
    int64_t expires = 0;
    std::vector<AudioEdit> edits;
    Arr summary;
};
std::map<QString, std::unique_ptr<services::PcmBuffer>> pcmBuffers;
std::map<QString, AudioPlan> pcmPlans;
std::optional<AudioPlan> appliedAudio;
int64_t nextPcmCleanup = 0;

void invalidateAudio() {
    pcmBuffers.clear();
    pcmPlans.clear();
    appliedAudio.reset();
}
void expireAudio(int64_t now) {
    for (auto it = pcmBuffers.begin(); it != pcmBuffers.end();)
        it = it->second->expires <= now ? pcmBuffers.erase(it) : std::next(it);
    for (auto it = pcmPlans.begin(); it != pcmPlans.end();)
        it = it->second.expires <= now ? pcmPlans.erase(it) : std::next(it);
    if (appliedAudio && now >= appliedAudio->expires)
        appliedAudio.reset();
    nextPcmCleanup = now + int64_t(frequency());
}
int64_t pcmUsage() const {
    int64_t total = 0;
    for (const auto &item : pcmBuffers)
        total += item.second->bytes();
    for (const auto &item : pcmPlans)
        for (const auto &op : item.second.edits)
            total += int64_t(op.samples.size() * sizeof(float));
    return total;
}
Obj pcmCapabilities() const {
    const Arr methods{"read", "allocate", "release", "preview", "discard", "apply", "undo"};
    return ok({{"version", 1}, {"sessionId", number(sid)}, {"projectId", number(pid)},
               {"methods", methods}, {"allowed", access >= 3 ? methods : Arr{}},
               {"edits", Arr{"replace", "moveClip", "duplicateTrack", "mix"}},
               {"format", "f32le-planar"}, {"source", "dry"}, {"requiresStopped", true},
               {"maxFrames", services::pcmMaxFrames}, {"maxBytes", services::pcmMaxBytes},
               {"maxEdits", services::pcmMaxEdits}, {"maxPlans", 8},
               {"leaseSeconds", services::pcmLeaseSeconds}, {"planSeconds", services::pcmPlanSeconds}});
}
WaveTrack *audioTarget(const Project &p, au3::Au3Project &doc, const Obj &a, AudioEdit &op) const {
    auto id = trackId(p, a);
    auto *wave = id ? nativeTrack(doc, *id) : nullptr;
    if (!wave || !a["key"].isString() || wave->NChannels() < 1 || wave->NChannels() > 2 ||
        wave->GetRate() < 1 || wave->GetRate() > 768000 || wave->GetRate() != std::round(wave->GetRate()))
        return nullptr;
    op.id = *id;
    op.key = a["key"].toString();
    op.rate = int(wave->GetRate());
    op.channels = int(wave->NChannels());
    if (op.key != services::uid(wave) || duplicateKey(p, doc, *id, op.key))
        return nullptr;
    return wave;
}
static Obj staleAudioTrack() {
    return fail("STALE_TRACK", "Refresh audio tracks. The track is missing, incompatible or has an ambiguous key.");
}
static Obj staleAudioPlan() {
    return fail("STALE_PLAN", "Preview again or review the last operation in the editor.");
}
static Obj audioCapacity() {
    return fail("CAPACITY", "Release unused buffers or discard pending previews. Split large edits into batches.");
}
static QString checkAudioRange(WaveTrack *wave, const AudioEdit &op, bool write) {
    const auto end = op.start + op.frames;
    if (op.start < 0 || !op.frames || end > services::frameAt(wave->GetEndTime(), op.rate))
        return "RANGE";
    int64_t cursor = op.start;
    auto clips = au3::DomAccessor::waveClipsAsList(wave);
    clips.sort([](const auto &a, const auto &b) { return a->GetPlayStartSample() < b->GetPlayStartSample(); });
    for (const auto &clip : clips) {
        const auto start = clip->GetPlayStartSample().as_long_long();
        const auto last = clip->GetPlayEndSample().as_long_long();
        if (last <= op.start || start >= end)
            continue;
        if (clip->HasPitchOrSpeed())
            return "STRETCHED";
        const auto first = std::max<int64_t>(op.start, start);
        if (first < cursor || (write && first != cursor))
            return "GAP_OR_OVERLAP";
        cursor = std::min<int64_t>(end, last);
    }
    return write && cursor != end ? QStringLiteral("GAP_OR_OVERLAP") : QString{};
}
Obj pcmTransfer(const Project &p, au3::Au3Project &doc, const Obj &a, bool upload) {
    if (!fields(a, {"sessionId", "projectId", "expectedRevision", "trackId", "key", "start"}, {"frames"}))
        return bad();
    AudioEdit op;
    auto *wave = audioTarget(p, doc, a, op);
    if (!wave)
        return staleAudioTrack();
    const auto start = timeField(a["start"]);
    op.frames = a["frames"].toInt(-1);
    if (!start || *start > INT64_MAX - services::pcmMaxFrames || op.frames < 1 || op.frames > services::pcmMaxFrames)
        return bad();
    op.start = *start;
    const auto issue = checkAudioRange(wave, op, upload);
    if (!issue.isEmpty())
        return fail(issue, "Check the frame range, clip coverage, pitch and speed.");
    auto buffer = std::make_unique<services::PcmBuffer>();
    auto &b = *buffer;
    b.expires = ticks() + int64_t(frequency()) * services::pcmLeaseSeconds;
    b.frames = op.frames;
    b.channels = op.channels;
    b.rate = op.rate;
    b.upload = upload;
    b.revision = revision;
    b.track = trackName(op.id);
    b.start = op.start;
    b.key = op.key;
    if (pcmBuffers.size() >= services::pcmMaxEdits || pcmUsage() + b.bytes() > services::pcmMaxBytes)
        return audioCapacity();
    if (!b.open())
        return fail("TRANSFER", "Cannot reserve local shared memory.");
    if (!upload) {
        float *planes[2]{b.view, b.view + b.frames};
        if (!wave->GetFloats(0, size_t(b.channels), planes, sampleCount(op.start), size_t(b.frames)))
            return fail("READ_FAILED", "The audio engine could not read this interval.");
    }
    const auto token = b.token;
    Obj reply{{"buffer", token}, {"mapping", b.name}, {"bytes", b.bytes()}, {"frames", b.frames},
              {"start", stamp(b.start)}, {"channels", b.channels}, {"rate", b.rate}, {"revision", number(revision)},
              {"format", "f32le-planar"}, {"expiresInSeconds", services::pcmLeaseSeconds}};
    pcmBuffers.emplace(token, std::move(buffer));
    return ok(reply);
}
static std::shared_ptr<WaveClip> audioClip(WaveTrack *wave, const QString &id) {
    for (const auto &clip : au3::DomAccessor::waveClipsAsList(wave))
        if (clipName(clip->GetId()) == id)
            return clip;
    return {};
}
static bool canMoveAudio(WaveTrack *wave, AudioEdit &op) {
    auto clip = audioClip(wave, op.clip);
    if (!clip || clip->GetGroupId() != -1 || op.start < 0 || op.start > int64_t(op.rate) * 86400 * 365)
        return false;
    op.before = clip->GetPlayStartSample().as_long_long();
    const auto lengthFrames = clip->GetPlayEndSample().as_long_long() - op.before;
    if (lengthFrames <= 0 || op.before == op.start || lengthFrames > INT64_MAX - op.start)
        return false;
    op.after = op.start + lengthFrames;
    for (const auto &other : au3::DomAccessor::waveClipsAsList(wave))
        if (other != clip && other->GetPlayStartSample().as_long_long() < op.after &&
            other->GetPlayEndSample().as_long_long() > op.start)
            return false;
    return true;
}
Obj previewAudio(const Project &p, au3::Au3Project &doc, const Obj &a) {
    if (!fields(a, {"sessionId", "projectId", "requestKey", "expectedRevision"}, {"edits"}))
        return bad();
    const auto edits = a["edits"].toArray();
    if (edits.isEmpty() || edits.size() > services::pcmMaxEdits)
        return bad();
    if (pcmPlans.size() >= 8)
        return audioCapacity();
    AudioPlan plan;
    plan.project = pid;
    plan.version = revision;
    plan.index = history->currentStateIndex();
    plan.token = services::unique();
    std::set<QString> transfers;
    for (const auto &value : edits) {
        const auto row = value.toObject();
        AudioEdit op;
        auto *wave = audioTarget(p, doc, row, op);
        if (!wave)
            return staleAudioTrack();
        op.kind = row["kind"].toString();
        Obj report{{"kind", op.kind}, {"trackId", trackName(op.id)}, {"key", op.key}, {"rate", op.rate},
                   {"channels", op.channels}};
        const QStringList target{"kind", "trackId", "key"};
        if (op.kind == "replace") {
            if (!fields(row, target, {"buffer"}))
                return bad();
            const auto buffer = row["buffer"].toString();
            const auto found = pcmBuffers.find(buffer);
            if (found == pcmBuffers.end() || !transfers.insert(buffer).second)
                return fail("STALE_BUFFER", "Each replacement requires a fresh upload.");
            const auto &b = *found->second;
            if (!b.upload || b.track != trackName(op.id) || b.key != op.key || b.revision != revision ||
                op.channels != b.channels || op.rate != b.rate)
                return fail("STALE_BUFFER", "The upload does not match the track or revision.");
            op.start = b.start;
            op.frames = b.frames;
            const auto issue = checkAudioRange(wave, op, true);
            if (!issue.isEmpty())
                return fail(issue, "The target cannot be written.");
            // Copy exactly once. No process can change the reviewed samples after this point.
            op.samples.resize(size_t(b.frames) * b.channels);
            std::memcpy(op.samples.data(), b.view, size_t(b.bytes()));
            float peak = 0.f;
            for (float sample : op.samples) {
                if (!std::isfinite(sample) || std::abs(sample) > 16.f)
                    return fail("INVALID_PCM", "Invalid float or sample outside the permitted range.");
                peak = std::max(peak, std::abs(sample));
            }
            report.insert("start", stamp(op.start));
            report.insert("end", stamp(op.start + op.frames));
            report.insert("peak", peak);
            report.insert("overFullScale", peak > 1.f);
        } else if (op.kind == "mix") {
            if (!fields(row, target, {"volume", "pan"}))
                return bad();
            op.volume = row["volume"].toDouble(-1);
            op.pan = row["pan"].toDouble(-2);
            if (!(op.volume >= 0. && op.volume <= 4. && op.pan >= -1. && op.pan <= 1.))
                return bad();
            report.insert("volumeBefore", wave->GetVolume());
            report.insert("panBefore", wave->GetPan());
            report.insert("volume", op.volume);
            report.insert("pan", op.pan);
        } else if (op.kind == "moveClip") {
            if (!fields(row, target, {"start", "clipId"}))
                return bad();
            op.clip = row["clipId"].toString();
            op.start = timeField(row["start"]).value_or(-1);
            if (!canMoveAudio(wave, op))
                return fail("RANGE", "Select an ungrouped clip and a free destination on its track.");
            report.insert("clipId", op.clip);
            report.insert("oldStart", stamp(op.before));
            report.insert("start", stamp(op.start));
            report.insert("end", stamp(op.after));
            report.insert("timelineChanged", true);
        } else if (op.kind == "duplicateTrack") {
            if (!fields(row, target))
                return bad();
            report.insert("newKey", services::unique());
        } else {
            return bad();
        }
        // Structural operations need an unambiguous original coordinate system.
        for (const auto &other : plan.edits) {
            if (other.id != op.id)
                continue;
            const bool twoRanges = other.kind == "replace" && op.kind == "replace";
            const bool withMixer = (other.kind == "mix") != (op.kind == "mix");
            if ((twoRanges && other.start < op.start + op.frames && other.start + other.frames > op.start) ||
                (!twoRanges && (!withMixer || op.kind == "duplicateTrack" || other.kind == "duplicateTrack")))
                return fail("CONFLICT", "Use disjoint intervals or a separate batch for structural operations.");
        }
        plan.summary.append(report);
        plan.edits.push_back(std::move(op));
    }
    plan.expires = ticks() + int64_t(frequency()) * services::pcmPlanSeconds;
    Obj reply{{"planId", plan.token}, {"sessionId", number(sid)}, {"projectId", number(pid)},
              {"revision", number(revision)}, {"edits", plan.summary}, {"undoSteps", 1},
              {"expiresInSeconds", services::pcmPlanSeconds}};
    const auto token = plan.token;
    pcmPlans.emplace(token, std::move(plan));
    for (const auto &transfer : transfers)
        pcmBuffers.erase(transfer);
    return ok(reply);
}
bool writeAudioEdit(const Project &p, au3::Au3Project &doc, const AudioEdit &op, Obj &report) {
    auto *wave = nativeTrack(doc, op.id);
    if (!wave || services::uid(wave) != op.key || wave->GetRate() != op.rate ||
        int(wave->NChannels()) != op.channels || duplicateKey(p, doc, op.id, op.key))
        return false;
    if (op.kind == "replace") {
        const float *planes[2]{op.samples.data(), op.samples.data() + op.frames};
        if (!checkAudioRange(wave, op, true).isEmpty() ||
            !wave->SetFloats(planes, sampleCount(op.start), size_t(op.frames)))
            return false;
    } else if (op.kind == "mix") {
        if (wave->GetVolume() != report["volumeBefore"].toDouble() || wave->GetPan() != report["panBefore"].toDouble())
            return false;
        wave->SetVolume(float(op.volume));
        wave->SetPan(float(op.pan));
        if (wave->GetVolume() != float(op.volume) || wave->GetPan() != float(op.pan))
            return false;
    } else if (op.kind == "moveClip") {
        auto check = op;
        auto clip = audioClip(wave, op.clip);
        if (!clip || !canMoveAudio(wave, check) || check.before != op.before || check.after != op.after)
            return false;
        clip->SetPlayStartTime(double(op.start) / op.rate);
        if (clip->GetPlayStartSample().as_long_long() != op.start ||
            clip->GetPlayEndSample().as_long_long() != op.after)
            return false;
    } else if (op.kind == "duplicateTrack") {
        auto clone = wave->Duplicate();
        auto *copy = dynamic_cast<WaveTrack *>(clone.get());
        if (!copy)
            return false;
        RealtimeEffectList::Get(*copy).CloneStates();
        au3::TrackColor::Get(copy).setExternalKey(report["newKey"].toString().toStdString());
        // A single duplicate must never move clips on its source track through a shared group.
        for (auto &clip : au3::DomAccessor::waveClipsAsList(copy))
            clip->SetGroupId(-1);
        auto &tracks = ::TrackList::Get(doc);
        tracks.Add(clone, ::TrackList::DoAssignId::Yes, ::TrackList::EventPublicationSynchrony::Synchronous);
        auto t = au3::DomConverter::track(copy);
        p->notifyAboutTrackAdded(t);
        for (const auto &clip : p->clipList(t.id))
            p->notifyAboutClipAdded(clip);
        report.insert("newTrackId", trackName(t.id));
        return t.id != op.id && services::uid(copy) == report["newKey"].toString() &&
               wave->NIntervals() == copy->NIntervals();
    } else {
        return false;
    }
    return true;
}
Obj commitAudio(const Project &p, au3::Au3Project &doc, const Obj &a, bool undo) {
    const auto token = a["planId"].toString();
    const auto it = pcmPlans.find(token);
    auto *saved = undo ? (appliedAudio ? &*appliedAudio : nullptr)
                       : (it == pcmPlans.end() ? nullptr : &it->second);
    if (!saved || saved->token != token || saved->project != pid || saved->version != revision ||
        saved->expires <= ticks() || saved->index != history->currentStateIndex())
        return staleAudioPlan();
    auto plan = std::move(*saved);
    if (undo) {
        appliedAudio.reset();
        if (!history->undoAvailable() || !plan.index)
            return staleAudioPlan();
        history->undo();
        refresh(p);
        if (history->currentStateIndex() != plan.index - 1)
            return fail("VERIFY", "Review the current history state.");
    } else {
        pcmPlans.erase(it);
        bool complete = true;
        try {
            std::set<TID> changed;
            for (size_t i = 0; i < plan.edits.size(); ++i) {
                auto report = plan.summary.at(qsizetype(i)).toObject();
                auto &op = plan.edits[i];
                if (!writeAudioEdit(p, doc, op, report)) {
                    complete = false;
                    break;
                }
                plan.summary.replace(qsizetype(i), report);
                if (op.kind != "duplicateTrack")
                    changed.insert(op.id);
            }
            if (complete) {
                for (auto id : changed) {
                    const auto track = au3::DomConverter::track(nativeTrack(doc, id));
                    p->notifyAboutTrackChanged(track);
                    p->notifyAboutTrackClipListChanged(track);
                }
                history->pushHistoryState("AudioControl batch edit", "AudioControl");
                complete = history->currentStateIndex() == plan.index + 1;
            }
        } catch (...) {
            complete = false;
        }
        if (!complete) {
            if (history->currentStateIndex() == plan.index)
                history->rollbackState();
            else if (history->currentStateIndex() == plan.index + 1 && history->undoAvailable())
                history->undo();
            p->reload();
            refresh(p);
            return fail("ENGINE_ERROR", "Could not commit the batch. Review the project before retrying.");
        }
        refresh(p);
        plan.edits.clear();
        plan.index = history->currentStateIndex();
        plan.version = revision;
        plan.expires = ticks() + int64_t(frequency()) * services::pcmPlanSeconds;
        appliedAudio = plan;
    }
    ++controlChanges;
    if (observingTimeline) {
        for (const auto &row : plan.summary) {
            const auto data = row.toObject();
            if (data["kind"] == "replace")
                timelineEvent(undo ? "audio.undone" : "audio.replaced", data);
        }
        observeTimeline(p, doc);
    }
    return ok({{"planId", token}, {"status", undo ? "undone" : "applied"}, {"revision", number(revision)},
               {"history", number(history->currentStateIndex())}, {"edits", plan.summary}});
}
Obj audioRequest(const Project &p, const QString &m, const Obj &a) {
    if (m == "audio.capabilities")
        return fields(a, {"sessionId", "projectId"}) ? pcmCapabilities() : bad();
    if (access < 3)
        return fail("FORBIDDEN", "Enable the separate Editing and PCM permission in Audatown.");
    expireAudio(ticks());
    if (m == "audio.release" || m == "audio.discard") {
        const bool release = m == "audio.release";
        const QString field = release ? "buffer" : "planId";
        const auto token = a[field].toString();
        if (!fields(a, {"sessionId", "projectId", field}) || !services::validUid(token))
            return bad();
        const auto count = release ? pcmBuffers.erase(token) : pcmPlans.erase(token);
        return ok({{"released", count > 0}});
    }
    const bool transfer = m == "audio.read" || m == "audio.allocate";
    if (!transfer && m != "audio.preview" && m != "audio.apply" && m != "audio.undo")
        return fail("UNSUPPORTED", "Unknown audio operation.");
    if (active || (controlJob && controlJob->running()) || QApplication::activeModalWidget() ||
        QGuiApplication::modalWindow())
        return busy();
    if (state() != AC_STOPPED || history->interactionOngoing())
        return fail("STATE_MISMATCH", "Stop playback and finish editing before transferring audio.");
    auto *doc = nativeProject();
    if (!doc)
        return fail("NO_PROJECT", "Open a project.");
    refresh(p);
    if (a["expectedRevision"].toString() != number(revision))
        return fail("STALE_REVISION", "The project changed. Read the current revision.");
    if (transfer)
        return pcmTransfer(p, *doc, a, m == "audio.allocate");
    if (m != "audio.preview" &&
        !fields(a, {"sessionId", "projectId", "expectedRevision", "requestKey", "planId"}))
        return bad();
    const auto key = a["requestKey"].toString();
    if (!services::validUid(key))
        return bad();
    if (keys.count(key) || controlKeys.count(key) || usedViewKey(key))
        return fail("KEY_REUSED", "Each intent needs its own request key.");
    if (controlKeys.size() >= 65536)
        return audioCapacity();
    controlKeys.emplace(key, QByteArray{});
    if (m == "audio.preview")
        return previewAudio(p, *doc, a);
    return commitAudio(p, *doc, a, m == "audio.undo");
}
