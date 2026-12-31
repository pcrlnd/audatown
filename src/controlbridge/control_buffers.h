// SPDX-License-Identifier: GPL-3.0-only
// Editor-owned, bounded, per-session PCM transfers on Windows. The editor never
// opens a file, mapping or handle supplied by the caller. No callback work.
#pragma once
#include <windows.h>
#include <QString>
#include <cstdint>
#include <memory>

namespace au::control::services {
constexpr int pcmMaxFrames = 1 << 20;
constexpr int pcmMaxEdits = 128;
constexpr int pcmMaxBytes = 64 << 20;
constexpr int pcmLeaseSeconds = 120;
constexpr int pcmPlanSeconds = 300;

struct PcmBuffer final {
    QString token = unique();
    QString name = QStringLiteral("Local\\AudioControl-PCM-") + token;
    QString track, key;
    int64_t expires = 0, start = 0;
    uint64_t revision = 0;
    int frames = 0, channels = 0, rate = 0;
    bool upload = false;
    HANDLE handle = nullptr;
    float *view = nullptr;

    PcmBuffer() = default;
    PcmBuffer(const PcmBuffer &) = delete;
    PcmBuffer &operator=(const PcmBuffer &) = delete;
    ~PcmBuffer() {
        if (view)
            UnmapViewOfFile(view);
        if (handle)
            CloseHandle(handle);
    }
    int bytes() const { return frames * channels * int(sizeof(float)); }
    bool open() {
        static_assert(sizeof(float) == 4);
        handle = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                    static_cast<DWORD>(bytes()), name.toStdWString().c_str());
        if (!handle || GetLastError() == ERROR_ALREADY_EXISTS)
            return false;
        view = static_cast<float *>(MapViewOfFile(handle, FILE_MAP_WRITE, 0, 0, size_t(bytes())));
        return view != nullptr;
    }
};
} // namespace au::control::services
