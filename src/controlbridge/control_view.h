// SPDX-License-Identifier: GPL-3.0-only
// Local, read-only consumer view. Separate from the realtime audio stream:
// changing a view must not seek, restart or reconfigure an audio device.
#pragma once

#include "projectscene/iprojectsceneactionscontroller.h"
#include "projectscene/itimelineviewcontroller.h"
#include <QUuid>
#include <array>
#include <cmath>
#include <cstring>

namespace au::control::services {
class ViewPublisher final {
  public:
    ViewPublisher() = default;
    ViewPublisher(const ViewPublisher &) = delete;
    ViewPublisher &operator=(const ViewPublisher &) = delete;

    ~ViewPublisher() {
        if (m_words) {
            publish(0, 0, {});
            UnmapViewOfFile(m_words);
        }
        if (m_handle) {
            CloseHandle(m_handle);
        }
    }

    void open(bool legacy = false) {
        if (m_handle) {
            return;
        }
        const auto token = QUuid::createUuid().toString(QUuid::Id128);
        const auto name =
            (legacy ? QStringLiteral("Local\\Meta3D-View-") : QStringLiteral("Local\\AudioControl-View-")) + token;
        HANDLE handle = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 64,
                                           reinterpret_cast<const wchar_t *>(name.utf16()));
        if (!handle) {
            return;
        }
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(handle);
            return;
        }
        auto *address = static_cast<LONG64 *>(MapViewOfFile(handle, FILE_MAP_WRITE, 0, 0, 64));
        if (!address) {
            CloseHandle(handle);
            return;
        }
        m_handle = handle;
        m_words = address;
        m_token = token;
    }

    void publish(uint64_t session, uint64_t project, const projectscene::VisibleTimeRange &range) {
        const auto valid = project && std::isfinite(range.start) && range.start >= 0.0 && std::isfinite(range.span) &&
                           range.span > 0.0;
        const uint64_t flags = (range.pinned ? 1ULL : 0ULL) | (range.follow ? 2ULL : 0ULL);
        const std::array<uint64_t, 6> data = {0x4d33565400010001ULL, session,          valid ? project : 0,
                                              bits(range.start),     bits(range.span), flags};
        if (m_last == data) {
            return;
        }
        m_last = data;
        m_sequence += 2;
        if (m_words) {
            // Single GUI writer, aligned 64-bit stores, even sequence =
            // published. Reader validates both sequence reads and scope.
            InterlockedExchange64(m_words, static_cast<LONG64>(m_sequence - 1));
            for (size_t i = 0; i < data.size(); ++i) {
                InterlockedExchange64(m_words + 1 + i, static_cast<LONG64>(data[i]));
            }
            InterlockedExchange64(m_words, static_cast<LONG64>(m_sequence));
        }
    }

    const QString &token() const { return m_token; }
    uint64_t sequence() const { return m_sequence; }

  private:
    static uint64_t bits(double value) {
        uint64_t result;
        static_assert(sizeof(value) == sizeof(result));
        std::memcpy(&result, &value, sizeof(result));
        return result;
    }

    HANDLE m_handle = nullptr;
    LONG64 *m_words = nullptr;
    QString m_token;
    uint64_t m_sequence = 0;
    std::array<uint64_t, 6> m_last{};
};
} // namespace au::control::services
