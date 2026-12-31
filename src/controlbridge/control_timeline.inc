// SPDX-License-Identifier: GPL-3.0-only
// A separate extension stream keeps the original event schema unchanged.
// Polling is coalesced. There is no track traversal on the clock or UI timer.
using TimelineRows = std::map<QString, Obj>;
TimelineRows observedTimeline;
std::deque<Obj> timelineLog;
uint64_t timelineSeq = 0;
bool observingTimeline = false;
void clearTimeline() {
    timelineSeq = 0;
    observedTimeline.clear();
    timelineLog.clear();
    observingTimeline = false;
}
void timelineEvent(const QString &type, const Obj &data) {
    if (timelineLog.size() == eventCapacity)
        timelineLog.pop_front();
    timelineLog.push_back({{"id", number(++timelineSeq)}, {"revision", number(revision)},
                           {"type", type}, {"data", data}});
}
void observeTimeline(const Project &p, au3::Au3Project &doc) {
    TimelineRows rows;
    int index = 0;
    for (const auto &t : p->trackList()) {
        auto *wave = nativeTrack(doc, t.id);
        if (!wave)
            continue;
        const auto track = trackName(t.id);
        const auto rate = int(std::llround(wave->GetRate()));
        rows.emplace(track, Obj{{"trackId", track}, {"index", index++}, {"key", services::uid(wave)},
                                {"name", t.title.toQString().left(256)}, {"rate", rate},
                                {"channels", int(wave->NChannels())}, {"volume", wave->GetVolume()},
                                {"pan", wave->GetPan()}, {"color", services::color(t.colorIndex)},
                                {"mute", controlMix->muted(t.id)}, {"solo", controlMix->solo(t.id)}});
        for (const auto &clip : au3::DomAccessor::waveClipsAsList(wave)) {
            const auto id = clipName(clip->GetId());
            rows.emplace(track + "/" + id, Obj{{"trackId", track}, {"clipId", id},
                {"name", QString::fromStdWString(clip->GetName().ToStdWstring()).left(256)},
                {"start", stamp(clip->GetPlayStartSample().as_long_long())},
                {"end", stamp(clip->GetPlayEndSample().as_long_long())},
                {"trim", stamp(services::frameAt(clip->GetTrimLeft(), rate))},
                {"ratio", clip->GetStretchRatio()}, {"cents", clip->GetCentShift()}});
        }
    }
    if (observingTimeline) {
        for (const auto &pair : observedTimeline) {
            if (!rows.count(pair.first))
                timelineEvent(pair.second.contains("clipId") ? "clip.removed" : "track.removed", pair.second);
        }
        for (const auto &pair : rows) {
            const auto prev = observedTimeline.find(pair.first);
            if (prev != observedTimeline.end() && prev->second == pair.second)
                continue;
            const auto prefix = pair.second.contains("clipId") ? QStringLiteral("clip.") : QStringLiteral("track.");
            timelineEvent(prefix + (prev == observedTimeline.end() ? "added" : "changed"), pair.second);
        }
    }
    observedTimeline = std::move(rows);
    observingTimeline = true;
}
Obj timelineEvents(const Project &p, const Obj &a) {
    if (!fields(a, {"sessionId", "projectId"}, {"after", "limit"}))
        return bad();
    auto *doc = nativeProject();
    if (!doc || !controlMix)
        return fail("NO_PROJECT", "Open a project.");
    const auto after = a.contains("after") ? timeField(a["after"]) : std::optional<int64_t>(0);
    const int limit = a.contains("limit") ? a["limit"].toInt(-1) : pageLimit;
    if (!after || limit < 1 || limit > pageLimit)
        return bad();
    refresh(p);
    observeTimeline(p, *doc);
    if (uint64_t(*after) > timelineSeq)
        return fail("STALE_CURSOR", "Invalid event cursor for this project.");
    const bool reset = !a.contains("after") || uint64_t(*after) < timelineSeq - timelineLog.size();
    uint64_t cursor = reset ? timelineSeq : uint64_t(*after);
    Arr items;
    for (const auto &item : timelineLog) {
        const auto id = item["id"].toString().toULongLong();
        if (id > cursor && items.size() < limit) {
            cursor = id;
            items.append(item);
        }
    }
    return ok({{"version", 1}, {"sessionId", number(sid)}, {"projectId", number(pid)},
               {"cursor", number(cursor)}, {"head", number(timelineSeq)}, {"reset", reset}, {"items", items}});
}
