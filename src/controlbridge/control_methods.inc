// SPDX-License-Identifier: GPL-3.0-only
// Included once inside Context. All mutations are guarded by session, project,
// edit grant, request key and an expected revision. No dispatch of arbitrary commands.
std::shared_ptr<projectscene::IProjectSceneActionsController> controlScene;
services::ViewPublisher controlView;
services::ViewPublisher legacyView;
bool usedViewKey(const QString &key) const {
    return std::find(controlViewKeys.begin(), controlViewKeys.end(), key) != controlViewKeys.end();
}
bool duplicateKey(const Project &p, au3::Au3Project &doc, TID id, const QString &key) const {
    if (key.isEmpty())
        return false;
    for (const auto &other : p->trackList()) {
        if (other.id == id || (other.type != trackedit::TrackType::Mono && other.type != trackedit::TrackType::Stereo))
            continue;
        auto *wave = nativeTrack(doc, other.id);
        if (wave && services::uid(wave) == key)
            return true;
    }
    return false;
}
std::deque<QString> controlViewKeys;
std::shared_ptr<playback::ITrackPlaybackControl> controlMix;
std::shared_ptr<playback::IPlayback> controlPlayback;
struct ControlLevel {
    float peak = -100.f, rms = -100.f;
    int64_t tick = 0;
};
std::map<TID, ControlLevel> controlLevels;
std::unique_ptr<services::Transfer> controlJob;
std::map<QString, QByteArray> controlKeys;
uint64_t controlChanges = 0;
au3::Au3Project *nativeProject() const {
    auto prj = global->currentProject();
    return prj ? reinterpret_cast<au3::Au3Project *>(prj->au3ProjectPtr()) : nullptr;
}
static WaveTrack *nativeTrack(au3::Au3Project &doc, TID id) {
    return au3::DomAccessor::findWaveTrack(doc, au3::Au3TrackId(id));
}
projectscene::ITimelineViewController *controlTimeline() const {
    return controlScene && pid ? controlScene->timelineViewController() : nullptr;
}
projectscene::VisibleTimeRange controlPublishView() {
    auto *timeline = controlTimeline();
    const auto range = timeline ? timeline->visibleTimeRange() : projectscene::VisibleTimeRange{};
    controlView.publish(sid, pid, range);
    if (!legacyView.token().isEmpty())
        legacyView.publish(sid, pid, range);
    return range;
}
Obj controlViewState(bool legacy) {
    if (legacy && legacyView.token().isEmpty())
        legacyView.open(true);
    auto &published = legacy ? legacyView : controlView;
    const auto range = controlPublishView();
    if (!std::isfinite(range.start) || range.start < 0 || !std::isfinite(range.span) || range.span <= 0) {
        return {};
    }
    return {{"start", range.start},
            {"span", range.span},
            {"sequence", double(published.sequence())},
            {"pinned", range.pinned},
            {"follow", range.follow},
            {"write", access >= 1},
            {"map", published.token()},
            {"trackAreaHeight", controlTimeline()->trackAreaHeight()}};
}
Obj controlSetView(const Obj &a, bool legacy) {
    if (access < 1)
        return fail("FORBIDDEN", "La sesión solo permite lectura.");
    auto *timeline = controlTimeline();
    if (!timeline || active || (controlJob && controlJob->running()) || QApplication::activeModalWidget() ||
        QGuiApplication::modalWindow() || state() == AC_RECORDING || state() == AC_UNKNOWN)
        return busy();
    if (a["expectedRevision"].toString() != number(revision)) {
        return fail("STALE_REVISION", "El proyecto cambió durante el gesto.");
    }
    const auto key = a["requestKey"].toString();
    const double start = a["start"].toDouble(-1.0), span = a["span"].toDouble(-1.0);
    if (!services::validUid(key) || !std::isfinite(start) || !std::isfinite(span) || start < 0 || span < 0.000001 ||
        start + span > 1e9)
        return bad();
    if (keys.count(key) || controlKeys.count(key) || usedViewKey(key)) {
        return fail("KEY_REUSED", "Vista ya aplicada.");
    }
    // Absolute view changes do not edit audio and must not consume the
    // edit-key quota throughout a long drag. Keep only a short replay window.
    controlViewKeys.push_back(key);
    if (controlViewKeys.size() > 256)
        controlViewKeys.pop_front();
    if (!timeline->setVisibleTimeRange(start, span))
        return fail("VIEW", "La línea de tiempo aún no está disponible.");
    return ok(controlViewState(legacy));
}
Obj controlSnapshot(const Project &p, bool detail, bool legacy) {
    const auto project = global->currentProject();
    auto *doc = nativeProject();
    if (!project || !doc || !controlMix)
        return fail("NO_PROJECT", "Abre un proyecto de audio.");
    const bool canEdit = access >= 2;
    const auto local = project->path().toQString();
    auto savedPath = (!project->isNewlyCreated() && local.endsWith(".aup4", Qt::CaseInsensitive)) ? local : QString{};
    Arr tracks;
    const auto view = project->viewState();
    const auto now = ticks();
    const auto perSecond = frequency();
    for (const auto &t : p->trackList()) {
        if (t.type != trackedit::TrackType::Mono && t.type != trackedit::TrackType::Stereo)
            continue;
        auto *wave = nativeTrack(*doc, t.id);
        if (!wave)
            continue;
        if (controlPlayback && !controlLevels.count(t.id)) {
            controlLevels.emplace(t.id, ControlLevel{});
            controlPlayback->audioOutput()->playbackTrackSignalChanges(t.id).onReceive(
                this, [this, id = t.id](audio::audioch_t channel, const au::audio::MeterSignal &value) {
                    if (channel != 0 || closing)
                        return;
                    auto &entry = controlLevels[id];
                    entry.peak = std::isfinite(value.peak.pressure) ? value.peak.pressure : -100.f;
                    entry.rms = std::isfinite(value.rms.pressure) ? value.rms.pressure : -100.f;
                    entry.tick = ticks();
                });
        }
        const auto &level = controlLevels[t.id];
        const bool fresh = level.tick && state() == AC_PLAYING && now - level.tick < int64_t(perSecond / 4);
        const auto rate = static_cast<int>(std::llround(wave->GetRate()));
        Obj track{{"id", trackName(t.id)},
                  {"key", services::uid(wave)},
                  {"name", t.title.toQString()},
                  {"mono", t.type == trackedit::TrackType::Mono},
                  {"mute", controlMix->muted(t.id)},
                  {"solo", controlMix->solo(t.id)},
                  {"rate", rate},
                  {"color", services::color(t.colorIndex)},
                  {"peak", fresh ? level.peak : -100.},
                  {"rms", fresh ? level.rms : -100.},
                  {"start", stamp(services::frameAt(wave->GetStartTime(), rate))},
                  {"end", stamp(services::frameAt(wave->GetEndTime(), rate))}};
        if (detail) {
            track.insert("volume", wave->GetVolume());
            track.insert("pan", wave->GetPan());
            track.insert("channels", int(wave->NChannels()));
            if (view)
                track.insert("height", view->trackHeight(t.id).val);
            Arr clips;
            for (auto &clip : au3::DomAccessor::waveClipsAsList(wave)) {
                clips.append(Obj{{"id", clipName(clip->GetId())},
                                 {"start", stamp(services::frameAt(clip->GetPlayStartTime(), rate))},
                                 {"end", stamp(services::frameAt(clip->GetPlayEndTime(), rate))},
                                 {"trim", stamp(services::frameAt(clip->GetTrimLeft(), rate))},
                                 {"sequence", stamp(clip->GetSequenceSamplesCount().as_long_long())},
                                 {"ratio", clip->GetStretchRatio()}});
            }
            track.insert("clips", clips);
        }
        tracks.append(track);
    }
    Obj result{{"version", 1},
               {"sessionId", number(sid)},
               {"projectId", number(pid)},
               {"revision", number(revision)},
               {"history", number(history->currentStateIndex())},
               {"project", project->displayName()},
               {"path", canEdit ? savedPath : QString{}},
               {"modified", project->hasUnsavedChanges()},
               {"edit", canEdit},
               {"detail", detail},
               {"state", names[state()]},
               {"tracks", tracks},
               {"changes", number(controlChanges)}};
    const auto viewport = controlViewState(legacy);
    if (!viewport.isEmpty())
        result.insert("viewport", viewport);
    if (detail && view) {
        result.insert("trackHeightTotal", view->totalTrackHeight().val);
        result.insert("trackScrollY", view->tracksVerticalOffset().val);
    }
    if (controlJob)
        result.insert("job", controlJob->report());
    if (compact(result).size() > AC_MAX_JSON - 1024)
        return fail("TOO_LARGE", "El proyecto supera el tamaño de respuesta del puente.");
    return ok(result);
}
Obj controlStart(const Project &p, const Obj &a, bool importing, bool legacy) {
    auto *doc = nativeProject();
    if (!doc || state() != AC_STOPPED || history->interactionOngoing())
        return fail("STATE_MISMATCH", "Detén la reproducción y termina las ediciones antes de transferir.");
    auto j = std::make_unique<services::Transfer>();
    j->id = a["requestKey"].toString();
    j->project = pid;
    j->importing = importing;
    j->revision = revision;
    j->historyIndex = history->currentStateIndex();
    j->historySize = history->undoRedoActionCount();
    const auto source = a["caf"].toString();
    const QFileInfo file(source);
    if (!file.isAbsolute() || !file.isFile() ||
        !(source.endsWith(".audio", Qt::CaseInsensitive) || source.endsWith(".caf", Qt::CaseInsensitive)))
        return fail("BAD_MEDIA", "Selecciona un archivo .audio o .caf.");
    j->source.setFileName(source);
    if (!j->source.open(QIODevice::ReadOnly) || !j->fmt.read(j->source))
        return fail("BAD_MEDIA", "CAF LPCM incompatible o incompleto.");
    const auto &fmt = j->fmt;
    const auto layout = a["layout"].toArray();
    if (layout.size() != fmt.channels || a["frames"].toString() != stamp(fmt.frames) || a["rate"].toInt() != fmt.rate)
        return fail("LAYOUT", "El orden, la frecuencia o la duración no coinciden con el CAF original.");
    std::set<TID> used;
    QSet<QString> channelNames;
    for (int i = 0; i < layout.size(); ++i) {
        if (layout[i].isNull()) {
            j->empty.insert(i);
            continue;
        }
        auto slot = layout[i].toObject();
        services::Channel ch;
        ch.slot = i;
        ch.label = slot["label"].toString();
        ch.color = services::rgb(slot["color"].toString());
        if (!ch.color || !validTitle(ch.label) || channelNames.contains(ch.label))
            return bad();
        channelNames.insert(ch.label);
        if (importing) {
            ch.track = WaveTrackFactory::Get(*doc).Create(1, floatSample, fmt.rate);
            if (!ch.track)
                return fail("ENGINE_ERROR", "No se pudo preparar una pista mono.");
            ch.track->SetName(wxString(ch.label.toStdWString()));
            auto &attachment = au3::TrackColor::Get(ch.track.get());
            attachment.SetColorIndex(ch.color);
            ch.key = services::ensureUid(ch.track.get(), true);
        } else {
            const auto tid = trackId(p, slot);
            if (!tid || !used.insert(*tid).second)
                return fail("UNBOUND", "Falta una asociación o una pista está repetida.");
            auto *wave = nativeTrack(*doc, *tid);
            if (!wave || !services::validUid(services::uid(wave)) || services::uid(wave) != slot["key"].toString() ||
                duplicateKey(p, *doc, *tid, services::uid(wave)))
                return fail("STALE_TRACK", "La pista asociada a " + ch.label + " ya no coincide.");
            if (wave->NChannels() != 1 || wave->GetRate() != fmt.rate || wave->NIntervals() == 0 ||
                services::frameAt(wave->GetStartTime(), fmt.rate) != 0 ||
                services::frameAt(wave->GetEndTime(), fmt.rate) != fmt.frames)
                return fail("DURATION", ch.label + " debe empezar en 0 y medir " + stamp(fmt.frames) +
                                            " muestras mono a " + QString::number(fmt.rate) + " Hz.");
            ch.id = static_cast<int64_t>(*tid);
            // One input per channel, including muted tracks. No master bus,
            // no global selection and no global solo/mute changes.
            auto sequence = PlayableSequenceFactory::Create(*wave, wave->GetClipInterfaces());
            Mixer::Inputs inputs;
            inputs.emplace_back(std::move(sequence), GetEffectStages(*wave));
            ch.mixer = std::make_unique<Mixer>(std::move(inputs), std::nullopt, true,
                                               // MixerSource truncates the floating point difference between
                                               // the target time and the accumulated block times. A quarter
                                               // frame avoids dropping a final sample without requesting an
                                               // additional frame. The writer always counts integer frames.
                                               Mixer::WarpOptions(1., 1.), 0., (double(fmt.frames) + 0.25) / fmt.rate,
                                               1, 8192, false, fmt.rate, floatSample);
        }
        j->channels.emplace_back(std::move(ch));
    }
    if (j->channels.empty())
        return fail("UNBOUND", "Asocia al menos una pista.");
    if (!importing) {
        const QString dir = a["folder"].toString();
        QFileInfo destination(dir);
        if (!destination.isAbsolute() || !destination.isDir() || destination.isSymLink() ||
            destination.fileName() != (legacy ? QString(".meta3d-") : QString(".audiocontrol-")) + j->id)
            return fail("BAD_PATH", "Selecciona la carpeta temporal de esta transferencia.");
        j->output.setFileName(QDir(dir).filePath(legacy ? "render.audio" : "render.caf"));
        if (!j->output.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            return fail("IO", "No se pudo crear el CAF sin sobrescribir datos.");
        j->created = true;
        if (!fmt.writeHeader(j->output))
            return fail("IO", "No se pudo escribir la cabecera CAF.");
    }
    controlJob = std::move(j);
    return ok(controlJob->report());
}
void controlStep(const Project &p) {
    if (!controlJob || !controlJob->running())
        return;
    auto &j = *controlJob;
    try {
        auto *doc = nativeProject();
        if (!p || !doc || pid != j.project || state() != AC_STOPPED || active || history->interactionOngoing() ||
            history->currentStateIndex() != j.historyIndex || history->undoRedoActionCount() != j.historySize) {
            j.abort("El proyecto o el transporte cambiaron. Revisa las pistas y vuelve a iniciar la transferencia.");
            return;
        }
        QElapsedTimer span;
        span.start();
        do {
            j.advance();
        } while (j.running() && j.at < j.fmt.frames && span.elapsed() < 5);
        if (!j.running() || j.at != j.fmt.frames)
            return;
        refresh(p);
        if (j.revision != revision) {
            j.abort("La revisión del proyecto ha cambiado.");
            return;
        }
        if (j.importing) {
            for (auto &ch : j.channels) {
                ch.track->Flush();
                const auto clip = ch.track->GetRightmostClip();
                if (clip)
                    clip->SetName(wxString(ch.label.toStdWString()));
                if (services::frameAt(ch.track->GetEndTime(), j.fmt.rate) != j.fmt.frames) {
                    j.abort("La duración importada no coincide con el CAF.");
                    return;
                }
            }
            auto &tracks = ::TrackList::Get(*doc);
            try {
                for (auto &ch : j.channels) {
                    tracks.Add(ch.track, ::TrackList::DoAssignId::Yes,
                               ::TrackList::EventPublicationSynchrony::Synchronous);
                    auto t = au3::DomConverter::track(ch.track.get());
                    ch.id = static_cast<int64_t>(t.id);
                    p->notifyAboutTrackAdded(t);
                    for (const auto &clip : p->clipList(t.id))
                        p->notifyAboutClipAdded(clip);
                    p->notifyAboutTrackChanged(t);
                    j.rows.append(Obj{{"slot", ch.slot}, {"id", trackName(t.id)}, {"key", ch.key}, {"name", ch.label}});
                }
                history->pushHistoryState("Import CAF channels", "Import CAF");
            } catch (...) {
                history->rollbackState();
                p->reload();
                throw;
            }
            refresh(p);
            ++controlChanges;
        }
        j.complete();
    } catch (...) {
        j.abort("El motor no pudo terminar la transferencia. Comprueba los medios y el espacio disponible.");
    }
}
Obj controlRequest(const Project &p, const QString &m, const Obj &a, bool legacy) {
    const QStringList scope{"sessionId", "projectId"};
    if (m == "control.capabilities" && !legacy) {
        if (!fields(a, scope))
            return bad();
        Arr methods{"snapshot", "viewport", "bind", "color", "mix", "import", "render", "job", "cancel", "save",
                    "previewSplit", "applySplit", "undoSplit"};
        Arr allowed{"snapshot"};
        if (access >= 1)
            allowed.append("viewport");
        if (access >= 2)
            allowed = methods;
        return ok({{"version", 1},
                   {"methods", methods},
                   {"allowed", allowed},
                   {"sessionId", number(sid)},
                   {"projectId", number(pid)}});
    }
    const bool detail = a["detail"].toBool(true);
    if (m == "control.snapshot") {
        if (!fields(a, scope, {"detail"}) || (a.contains("detail") && !a["detail"].isBool()))
            return bad();
        if (detail)
            refresh(p);
        return controlSnapshot(p, detail, legacy);
    }
    const QStringList guard{"sessionId", "projectId", "expectedRevision", "requestKey"};
    if (m == "control.viewport") {
        if (!fields(a, guard, {"start", "span"}))
            return bad();
        refresh(p);
        return controlSetView(a, legacy);
    }
    if (access < 2)
        return fail("FORBIDDEN", "Activa Edición y archivos en Preferencias > General y reinicia Audatown.");
    if (m == "control.job" || m == "control.cancel") {
        if (!fields(a, {"sessionId", "projectId", "job"}))
            return bad();
        if (!controlJob || a["job"].toString() != controlJob->id || controlJob->project != pid)
            return fail("NOT_FOUND", "No se encuentra la transferencia en este proyecto.");
        if (m == "control.cancel" && controlJob->running())
            controlJob->abort("Transferencia cancelada.");
        return ok(controlJob->report());
    }
    auto *doc = nativeProject();
    if (!controlMix || !doc || !p)
        return fail("NO_PROJECT", "Abre un proyecto de Audatown.");
    if (active || (controlJob && controlJob->running()) || QApplication::activeModalWidget() ||
        QGuiApplication::modalWindow())
        return busy();
    if (state() == AC_RECORDING || state() == AC_UNKNOWN)
        return fail("STATE_MISMATCH", "El transporte no está disponible.");
    const auto key = a["requestKey"].toString();
    if (!services::validUid(key))
        return bad();
    if (keys.count(key) || controlKeys.count(key) || usedViewKey(key))
        return fail("KEY_REUSED", "Esa orden ya se procesó. Consulta el estado actual.");
    refresh(p);
    if (a["expectedRevision"].toString() != number(revision))
        return fail("STALE_REVISION", "El proyecto cambió. Comprueba las pistas y repite la acción.");
    if (controlKeys.size() >= 65536)
        return fail("CAPACITY", "Cierra y vuelve a abrir el proyecto para iniciar otra sesión.");
    controlKeys.emplace(key, QByteArray{});
    if (!legacy && (m == "control.previewSplit" || m == "control.applySplit" || m == "control.undoSplit")) {
        if (state() != AC_STOPPED || history->interactionOngoing())
            return fail("STATE_MISMATCH", "Stop playback and finish editing first.");
        if (m == "control.previewSplit")
            return planSplit(p, *doc, a);
        return commitSplit(p, *doc, a, m == "control.undoSplit");
    }
    if (m == "control.import" || m == "control.render") {
        if (!legacy && !fields(a, guard, {"layout", "frames", "rate", "caf", "folder"}))
            return bad();
        return controlStart(p, a, m == "control.import", legacy);
    }
    if (m == "control.save") {
        if (!fields(a, guard, {"path"}))
            return bad();
        if (state() != AC_STOPPED || history->interactionOngoing())
            return busy();
        const auto appProject = global->currentProject();
        const auto path = a["path"].toString();
        const QFileInfo file(path);
        if (!appProject || !file.isAbsolute() || !path.endsWith(".aup4", Qt::CaseInsensitive) || file.isSymLink() ||
            !file.dir().exists())
            return fail("BAD_PATH", "Selecciona un archivo .aup4 en una carpeta existente.");
        const bool same = !appProject->isNewlyCreated() && QFileInfo(appProject->path().toQString()) == file;
        if (file.exists() && !same)
            return fail("EXISTS", "El destino ya existe. Elige otro nombre de proyecto.");
        if (!appProject->canSave())
            return fail("CANNOT_SAVE", "Audatown no permite guardar en este momento.");
        if (!appProject->save(muse::io::path_t(path), same ? project::SaveMode::Save : project::SaveMode::SaveAs))
            return fail("IO", "Audatown no ha podido guardar el archivo .aup4.");
        return ok({{"path", appProject->path().toQString()}});
    }
    const bool binding = m == "control.bind";
    const bool coloring = m == "control.color" && !legacy;
    const bool mixing = m == "control.mix";
    if (!binding && !coloring && !mixing)
        return fail("UNSUPPORTED", "Método de control desconocido.");
    if (!fields(a, guard,
                mixing ? QStringList{"trackId", "key", "control", "value"} : QStringList{"trackId", "key", "color"}) ||
        !a["key"].isString())
        return bad();
    const auto id = trackId(p, a);
    if (!id)
        return fail("NOT_FOUND", "La pista ya no existe.");
    auto *track = nativeTrack(*doc, *id);
    if (!track || (legacy && track->NChannels() != 1))
        return fail("TRACK_TYPE", "Tipo de pista incompatible.");
    const auto before = services::uid(track);
    const bool duplicate = duplicateKey(p, *doc, *id, before);
    if (a["key"].toString() != before || (duplicate && !binding))
        return fail("STALE_TRACK", "La clave de la pista ha cambiado o está duplicada.");
    if (m == "control.mix") {
        if (!services::validUid(services::uid(track)) || !a["value"].isBool())
            return bad();
        const auto setting = a["control"].toString();
        const auto value = a["value"].toBool();
        if (setting == "mute")
            controlMix->setMuted(*id, value, false);
        else if (setting == "solo")
            controlMix->setSolo(*id, value, false);
        else
            return bad();
        ++controlChanges;
        return ok({{"mute", controlMix->muted(*id)}, {"solo", controlMix->solo(*id)}});
    }
    if (state() != AC_STOPPED || history->interactionOngoing())
        return fail("STATE_MISMATCH", "Detén la reproducción para asociar o cambiar el color.");
    const bool recolor = a.contains("color");
    if ((legacy || coloring) && !recolor)
        return bad();
    if (coloring && !services::validUid(before))
        return fail("UNBOUND", "Vincula la pista antes de cambiar su color.");
    const int color = recolor ? services::rgb(a["color"].toString()) : au3::TrackColor::Get(track).GetColorIndex();
    if (recolor && !color)
        return bad();
    const auto persistent = binding ? services::ensureUid(track, duplicate) : before;
    if (persistent == before && color == au3::TrackColor::Get(track).GetColorIndex()) {
        return ok({{"key", persistent}, {"id", trackName(*id)}, {"color", services::color(color)}});
    }
    if (!edit->changeTracksColor({*id}, color)) {
        au3::TrackColor::Get(track).setExternalKey(before.toStdString());
        return fail("ENGINE_ERROR", "No se pudo aplicar el color.");
    }
    ++controlChanges;
    refresh(p);
    return ok({{"key", persistent}, {"id", trackName(*id)}, {"color", services::color(color)}});
}
