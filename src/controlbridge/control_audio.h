// SPDX-License-Identifier: GPL-3.0-only
// Local track and CAF services. This code runs on the editor thread, never the device callback.
#pragma once
#include "control_pcm24.h"
#include "playback/itrackplaybackcontrol.h"
#include "au3wrap/internal/domaccessor.h"
#include "au3wrap/internal/domconverter.h"
#include "au3wrap/internal/trackcolor.h"
#include "au3-track/Track.h"
#include "au3-wave-track/WaveTrack.h"
#include "au3-wave-track/WaveClip.h"
#include "au3-clip-processing/PlayableSequenceFactory.h"
#include "au3-effects/MixAndRender.h"
#include "au3-mixer/Mix.h"
#include <QElapsedTimer>
#include <QFile>
#include <QUuid>
#include <QtEndian>
#include <QSet>
#include <climits>
#include <cmath>
#include <set>

namespace au::control::services {
inline QString unique() { return QUuid::createUuid().toString(QUuid::Id128); }
inline bool validUid(const QString &text) {
    static const QRegularExpression pattern(QStringLiteral("\\A[0-9a-f]{32}\\z"));
    return pattern.match(text).hasMatch();
}
inline int rgb(const QString &s) {
    static const QRegularExpression pattern(QStringLiteral("\\A#[0-9a-fA-F]{6}\\z"));
    return pattern.match(s).hasMatch() ? 0x01000000 | s.mid(1).toInt(nullptr, 16) : 0;
}
inline QString color(int index) {
    return (index & 0xff000000) == 0x01000000 ? QString("#%1").arg(index & 0xffffff, 6, 16, QChar('0')).toUpper()
                                              : QString{};
}
inline QString uid(WaveTrack *t) { return QString::fromStdString(au3::TrackColor::Get(t).externalKey()); }
inline QString ensureUid(WaveTrack *t, bool renew = false) {
    auto key = uid(t);
    if (renew || !validUid(key)) {
        key = unique();
        au3::TrackColor::Get(t).setExternalKey(key.toStdString());
    }
    return key;
}
inline int64_t frameAt(double at, int rate) { return static_cast<int64_t>(std::llround(at * rate)); }
struct Format {
    int rate = 0, channels = 0, width = 0, bits = 0;
    bool little = false, floating = false;
    qint64 frames = 0, start = 0;
    qint64 stride() const { return static_cast<qint64>(channels) * width; }
    bool read(QFile &file) {
        const auto header = file.read(8);
        if (header.size() != 8 || header.left(4) != "caff" || qFromBigEndian<quint16>(header.data() + 4) != 1)
            return false;
        qint64 count = 0;
        const auto bytes = file.size();
        for (int i = 0; i < 65536 && file.pos() < bytes; ++i) {
            const auto part = file.read(12);
            if (part.size() != 12)
                return false;
            const auto type = part.left(4);
            auto size = qFromBigEndian<qint64>(part.constData() + 4);
            const auto pos = file.pos();
            if (type == "data" && size == -1)
                size = bytes - pos;
            if (size < 0 || size > bytes - pos)
                return false;
            if (type == "desc") {
                if (size < 32 || rate != 0)
                    return false;
                const auto info = file.read(32);
                if (info.size() != 32 || info.mid(8, 4) != "lpcm")
                    return false;
                const auto p = info.constData();
                auto val = [p](int n) { return qFromBigEndian<quint32>(p + n); };
                const auto raw = qFromBigEndian<quint64>(p);
                double hz;
                std::memcpy(&hz, &raw, sizeof hz);
                if (!(hz >= 1000 && hz <= 768000) || hz != std::floor(hz))
                    return false;
                rate = static_cast<int>(hz);
                const auto flags = val(12);
                if (flags & ~3u)
                    return false;
                little = (flags & 2) != 0;
                floating = (flags & 1) != 0;
                if (val(20) != 1 || val(24) == 0 || val(24) > 128 || val(28) > 64)
                    return false;
                channels = static_cast<int>(val(24));
                bits = static_cast<int>(val(28));
                if (floating ? (bits != 32 && bits != 64) : (bits != 16 && bits != 24 && bits != 32))
                    return false;
                width = bits / 8;
                if (val(16) != stride())
                    return false;
            } else if (type == "data") {
                if (size <= 4 || start)
                    return false;
                start = pos + 4;
                count = size - 4;
            }
            if (rate && start)
                break;
            if (!file.seek(pos + size))
                return false;
        }
        if (!rate || !start || !stride() || count % stride())
            return false;
        frames = count / stride();
        return frames > 0 && file.seek(start);
    }
    bool writeHeader(QFile &out) const {
        QByteArray b(68, 0);
        auto p = b.data();
        std::memcpy(p, "caff\0\1\0\0desc", 12);
        qToBigEndian<quint64>(32, p + 12);
        const double hz = rate;
        quint64 raw;
        std::memcpy(&raw, &hz, sizeof raw);
        qToBigEndian<quint64>(raw, p + 20);
        std::memcpy(p + 28, "lpcm", 4);
        qToBigEndian<quint32>((floating ? 1 : 0) | (little ? 2 : 0), p + 32);
        qToBigEndian<quint32>(static_cast<quint32>(stride()), p + 36);
        qToBigEndian<quint32>(1, p + 40);
        qToBigEndian<quint32>(channels, p + 44);
        qToBigEndian<quint32>(bits, p + 48);
        std::memcpy(p + 52, "data", 4);
        qToBigEndian<quint64>(4 + stride() * frames, p + 56);
        return out.write(b) == b.size();
    }
    // Test the encoded sample before narrowing double to float. Treat only
    // digital zero (including signed floating-point zero) as an empty bed.
    bool silent(const unsigned char *p) const {
        if (floating) {
            if (width == 4) {
                const auto bits32 = little ? qFromLittleEndian<quint32>(p) : qFromBigEndian<quint32>(p);
                return (bits32 & 0x7fffffffu) == 0;
            }
            const auto bits64 = little ? qFromLittleEndian<quint64>(p) : qFromBigEndian<quint64>(p);
            return (bits64 & 0x7fffffffffffffffULL) == 0;
        }
        for (int i = 0; i < width; ++i)
            if (p[i])
                return false;
        return true;
    }
    float load(const unsigned char *p) const {
        if (floating) {
            if (width == 4) {
                const auto v = little ? qFromLittleEndian<quint32>(p) : qFromBigEndian<quint32>(p);
                float f;
                std::memcpy(&f, &v, 4);
                return f;
            }
            const auto v = little ? qFromLittleEndian<quint64>(p) : qFromBigEndian<quint64>(p);
            double f;
            std::memcpy(&f, &v, 8);
            return static_cast<float>(f);
        }
        quint32 u = 0;
        for (int i = 0; i < width; ++i)
            u = (u << 8) | p[little ? width - 1 - i : i];
        return static_cast<float>(static_cast<qint32>(u << (32 - bits)) * (1.0 / 2147483648.0));
    }
    bool store(unsigned char *p, float f) const {
        if (!std::isfinite(f))
            return false;
        if (floating) {
            if (width == 4) {
                quint32 v;
                std::memcpy(&v, &f, 4);
                if (little)
                    qToLittleEndian(v, p);
                else
                    qToBigEndian(v, p);
            } else {
                const double value = f;
                quint64 v;
                std::memcpy(&v, &value, 8);
                if (little)
                    qToLittleEndian(v, p);
                else
                    qToBigEndian(v, p);
            }
            return true;
        }
        if (f < -1.f || f > 1.f)
            return false; // no clipping without notice
        const auto scale = 1LL << (bits - 1);
        auto value = static_cast<quint32>(std::clamp(std::llround(static_cast<double>(f) * scale), -scale, scale - 1));
        for (int i = 0; i < width; ++i) {
            p[little ? i : width - 1 - i] = static_cast<unsigned char>(value);
            value >>= 8;
        }
        return true;
    }
};
struct Channel {
    QString label, key;
    int color = 0, slot = 0;
    int64_t id = -1;
    std::shared_ptr<WaveTrack> track;
    std::unique_ptr<Mixer> mixer;
    std::vector<float> samples;
};
struct Transfer {
    QString id, error, status = "running";
    bool importing = false, created = false;
    qint64 at = 0;
    uint64_t project = 0, revision = 0;
    size_t historyIndex = 0, historySize = 0;
    Format fmt;
    QFile source, output;
    std::vector<Channel> channels;
    QJsonArray rows;
    QSet<int> empty;
    bool running() const { return status == "running"; }
    ~Transfer() {
        if (running())
            abort("cancelado");
    }
    void abort(const QString &text) {
        source.close();
        output.close();
        if (created) {
            output.remove();
            created = false;
        }
        error = text;
        status = "failed";
        channels.clear();
    }
    void complete() {
        source.close();
        if (created) {
            if (!output.flush() || output.size() != 68 + fmt.stride() * fmt.frames) {
                abort("El CAF exportado quedó incompleto. Comprueba el espacio en disco.");
                return;
            }
            output.close();
        }
        status = "done";
        channels.clear();
    }
    QJsonObject report() const {
        return {{"job", id},
                {"status", status},
                {"error", error},
                {"progress", fmt.frames ? double(at) / fmt.frames : 0.},
                {"frames", QString::number(fmt.frames)},
                {"rate", fmt.rate},
                {"tracks", rows}};
    }
    // All tracks are staged before adding the group to the document. Bound each
    // service slice so that the normal UI, cancellation and heartbeats keep running.
    void advance() {
        constexpr int capacity = 8192;
        if (!running() || at >= fmt.frames)
            return;
        const int n = static_cast<int>(std::min<qint64>(capacity, fmt.frames - at));
        const auto length = static_cast<qsizetype>(n * fmt.stride());
        if (importing) {
            const auto block = source.read(length);
            if (block.size() != length) {
                abort("Lectura incompleta del CAF.");
                return;
            }
            auto p = reinterpret_cast<const unsigned char *>(block.constData());
            if (!fmt.floating && fmt.bits == 24 && fmt.width == 3) {
                pcm24::Outputs dest{};
                for (auto &ch : channels) {
                    ch.samples.resize(n);
                    dest[ch.slot] = ch.samples.data();
                }
                const int slot = fmt.little ? pcm24::unpack<true>(p, n, fmt.channels, dest)
                                            : pcm24::unpack<false>(p, n, fmt.channels, dest);
                if (slot >= 0) {
                    abort(QString("Hay señal en el canal omitido %1. Inclúyelo antes de importar.").arg(slot + 1));
                    return;
                }
            } else {
                for (auto &ch : channels) {
                    ch.samples.resize(n);
                    for (int i = 0; i < n; ++i) {
                        const auto f = fmt.load(p + i * fmt.stride() + ch.slot * fmt.width);
                        if (!std::isfinite(f)) {
                            abort("Muestra no finita en el CAF.");
                            return;
                        }
                        ch.samples[i] = f;
                    }
                }
                for (int slot : empty) {
                    for (int i = 0; i < n; ++i) {
                        if (!fmt.silent(p + i * fmt.stride() + slot * fmt.width)) {
                            abort(QString("Hay señal en el canal omitido %1. Inclúyelo antes de importar.")
                                      .arg(slot + 1));
                            return;
                        }
                    }
                }
            }
            for (auto &ch : channels) {
                ch.track->Append(0, reinterpret_cast<constSamplePtr>(ch.samples.data()), floatSample, n, 1,
                                 floatSample);
            }
        } else {
            QByteArray block(length, 0);
            auto p = reinterpret_cast<unsigned char *>(block.data());
            if (!empty.isEmpty()) {
                const auto original = source.read(length);
                if (original.size() != length) {
                    abort("Lectura incompleta del CAF original.");
                    return;
                }
                auto raw = reinterpret_cast<const unsigned char *>(original.constData());
                for (int slot : empty)
                    for (int i = 0; i < n; ++i)
                        if (!fmt.silent(raw + i * fmt.stride() + slot * fmt.width)) {
                            abort(QString("Hay señal en el canal %1. Debes asociarlo.").arg(slot + 1));
                            return;
                        }
            }
            for (auto &ch : channels) {
                int pos = 0;
                while (pos < n) {
                    auto &mix = *ch.mixer;
                    const size_t count = mix.Process(std::min<size_t>(n - pos, mix.BufferSize()));
                    if (!count || count > static_cast<size_t>(n - pos)) {
                        abort(QString("Faltan muestras en %1. Posición %2 de %3.")
                                  .arg(ch.label)
                                  .arg(at + pos)
                                  .arg(fmt.frames));
                        return;
                    }
                    const auto data = reinterpret_cast<const float *>(mix.GetBuffer(0));
                    for (size_t i = 0; i < count; ++i) {
                        if (!fmt.store(p + (pos + i) * fmt.stride() + ch.slot * fmt.width, data[i])) {
                            abort("Nivel fuera de rango o no finito en " + ch.label +
                                  ". Ajusta la ganancia antes de exportar.");
                            return;
                        }
                    }
                    pos += static_cast<int>(count);
                }
            }
            if (output.write(block) != length) {
                abort("Error escribiendo el CAF. Comprueba el espacio en disco.");
                return;
            }
        }
        at += n;
    }
};
} // namespace au::control::services
