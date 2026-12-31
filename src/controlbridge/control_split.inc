// SPDX-License-Identifier: GPL-3.0-only
// One pending plan per live project. No clipboard, sample transfers or arbitrary dispatch.
struct SplitPlan {
    QString token, key;
    uint64_t project = 0, version = 0;
    int64_t expires = 0, first = 0, last = 0;
    size_t before = 0, index = 0;
    TID track = -1;
    int rate = 0;
    std::vector<trackedit::secs_t> points;
};
std::optional<SplitPlan> pendingSplit;
std::optional<SplitPlan> appliedSplit;

Obj planSplit(const Project &p, au3::Au3Project &doc, const Obj &a) {
    if (!fields(a, {"sessionId", "projectId", "requestKey", "expectedRevision", "trackId", "key"}, {"frames"}) ||
        !a["frames"].isArray())
        return bad();
    const auto id = trackId(p, a);
    const auto key = a["key"].toString();
    auto *wave = id ? nativeTrack(doc, *id) : nullptr;
    if (!wave || !services::validUid(key) || key != services::uid(wave) || duplicateKey(p, doc, *id, key))
        return fail("STALE_TRACK", "Select one track with a unique, current key.");
    const auto frames = a["frames"].toArray();
    if (frames.isEmpty() || frames.size() > 256)
        return bad();
    SplitPlan plan;
    plan.track = *id;
    plan.project = pid;
    plan.version = revision;
    plan.key = key;
    plan.rate = static_cast<int>(std::llround(wave->GetRate()));
    if (plan.rate < 1 || plan.rate != wave->GetRate())
        return bad();
    plan.first = services::frameAt(wave->GetStartTime(), plan.rate);
    plan.last = services::frameAt(wave->GetEndTime(), plan.rate);
    plan.before = wave->NIntervals();
    plan.index = history->currentStateIndex();
    const auto clips = au3::DomAccessor::waveClipsAsList(wave);
    int64_t priorFrame = -1;
    for (const auto &value : frames) {
        const auto frame = timeField(value);
        if (!frame || *frame <= priorFrame || *frame <= plan.first || *frame >= plan.last)
            return fail("RANGE", "Use increasing frame positions strictly inside clips.");
        size_t matches = 0;
        for (const auto &clip : clips) {
            if (services::frameAt(clip->GetPlayStartTime(), plan.rate) < *frame &&
                *frame < services::frameAt(clip->GetPlayEndTime(), plan.rate)) {
                if (std::abs(clip->GetStretchRatio() - 1.) > 1e-10)
                    return fail("STRETCHED", "This operation requires an unstretched clip.");
                ++matches;
            }
        }
        if (matches != 1)
            return fail("RANGE", "A split cannot land on a boundary, gap or overlap.");
        priorFrame = *frame;
        plan.points.emplace_back(double(*frame) / plan.rate);
    }
    plan.token = services::unique();
    plan.expires = ticks() + int64_t(frequency()) * 300;
    pendingSplit = plan;
    return ok({{"planId", plan.token},
               {"sessionId", number(sid)},
               {"projectId", number(pid)},
               {"revision", number(revision)},
               {"trackId", trackName(plan.track)},
               {"key", key},
               {"frames", frames},
               {"rate", plan.rate},
               {"clipsBefore", int(plan.before)},
               {"clipsAfter", int(plan.before + plan.points.size())},
               {"durationFrames", stamp(plan.last - plan.first)},
               {"expiresInSeconds", 300}});
}

Obj commitSplit(const Project &p, au3::Au3Project &doc, const Obj &a, bool undo) {
    if (!fields(a, {"sessionId", "projectId", "requestKey", "expectedRevision", "planId"}))
        return bad();
    auto &saved = undo ? appliedSplit : pendingSplit;
    if (!saved || saved->token != a["planId"].toString() || saved->project != pid || saved->version != revision ||
        ticks() > saved->expires || saved->index != history->currentStateIndex())
        return fail("STALE_PLAN", "Preview the edit again or review the current history in the editor.");
    const auto plan = *saved;
    auto *wave = nativeTrack(doc, plan.track);
    if (!wave || plan.key != services::uid(wave) || duplicateKey(p, doc, plan.track, plan.key) ||
        wave->GetRate() != plan.rate || wave->NIntervals() != plan.before + (undo ? plan.points.size() : 0) ||
        services::frameAt(wave->GetStartTime(), plan.rate) != plan.first ||
        services::frameAt(wave->GetEndTime(), plan.rate) != plan.last)
        return fail("STALE_TRACK", "Track identity or extent changed.");
    saved.reset();
    if (undo) {
        if (!history->undoAvailable() || !plan.index)
            return fail("STALE_PLAN", "The split is no longer undoable.");
        history->undo();
        pendingSplit.reset();
    } else {
        try {
            if (!edit->splitTracksAt({plan.track}, plan.points)) {
                history->rollbackState();
                p->reload();
                return fail("ENGINE_ERROR", "The editor rejected the split.");
            }
        } catch (...) {
            if (history->currentStateIndex() == plan.index) {
                history->rollbackState();
                p->reload();
            }
            refresh(p);
            return fail("ENGINE_ERROR", "Review the project before retrying.");
        }
    }
    refresh(p);
    wave = nativeTrack(doc, plan.track);
    const size_t expected = undo ? plan.before : plan.before + plan.points.size();
    if (!wave || wave->NIntervals() != expected || services::uid(wave) != plan.key ||
        history->currentStateIndex() != (undo ? plan.index - 1 : plan.index + 1) ||
        services::frameAt(wave->GetStartTime(), plan.rate) != plan.first ||
        services::frameAt(wave->GetEndTime(), plan.rate) != plan.last) {
        if (!undo && history->currentStateIndex() == plan.index + 1 && history->undoAvailable()) {
            history->undo();
            refresh(p);
        }
        return fail("VERIFY", "Unexpected clip count, history or track duration. Check the project.");
    }
    if (!undo) {
        appliedSplit = plan;
        appliedSplit->version = revision;
        appliedSplit->index = history->currentStateIndex();
        appliedSplit->expires = ticks() + int64_t(frequency()) * 300;
    }
    ++controlChanges;
    return ok({{"planId", plan.token},
               {"sessionId", number(sid)},
               {"projectId", number(pid)},
               {"revision", number(revision)},
               {"trackId", trackName(plan.track)},
               {"key", plan.key},
               {"clips", int(expected)},
               {"undone", undo},
               {"durationFrames", stamp(plan.last - plan.first)}});
}
