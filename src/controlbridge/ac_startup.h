// SPDX-License-Identifier: GPL-3.0-only
// Optional Windows desktop bootstrap. The bridge ABI and wire formats are unchanged.
#pragma once
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QStringList>
#include <memory>

namespace au::control::startup {
inline QString userRoot() {
    const auto base = QDir::fromNativeSeparators(qEnvironmentVariable("LOCALAPPDATA"));
    if (base.isEmpty() || !QDir::isAbsolutePath(base))
        return {};
    return QDir(base).filePath("AudatownAudioControl");
}

// Called before QApplication exists. A build without the optional sidecar
// retains the original application identity and ordinary settings paths.
inline QString manifest() {
    wchar_t file[32768]{};
    const DWORD n = GetModuleFileNameW(nullptr, file, 32768);
    if (n == 0 || n >= 32768)
        return {};
    const auto path = QFileInfo(QString::fromWCharArray(file, int(n))).dir().filePath("AudioControl.json");
    return QFileInfo(path).isFile() ? path : QString{};
}

inline QString profile() {
    const auto custom = QDir::fromNativeSeparators(qEnvironmentVariable("AUDIOCONTROL_PROFILE"));
    if (!custom.isEmpty() || !qEnvironmentVariableIsEmpty("AUDIOCONTROL_CHANNEL") || manifest().isEmpty())
        return custom;
    const auto base = userRoot();
    return base.isEmpty() ? QString{} : QDir(base).filePath("Perfil");
}

inline QByteArray readSmall(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() <= 0 || f.size() > 16384)
        return {};
    return f.read(16384);
}
inline bool replace(const QString& path, const QByteArray& data) {
    QSaveFile file(path);
    return !data.isEmpty() && file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}

// Match the Python and C++ readers. The clock file contains no control token.
inline QByteArray protect(QByteArray& data, bool encrypt = true) {
    DATA_BLOB input{DWORD(data.size()), reinterpret_cast<BYTE*>(data.data())}, output{};
    const auto ok = encrypt
                        ? CryptProtectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)
                        : CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output);
    SecureZeroMemory(data.data(), data.size());
    if (!ok)
        return {};
    QByteArray result(reinterpret_cast<const char*>(output.pbData), output.cbData);
    SecureZeroMemory(output.pbData, output.cbData);
    LocalFree(output.pbData);
    return result;
}

inline QByteArray randomHex(int length) {
    QByteArray bytes(length, Qt::Uninitialized);
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(bytes.data()), ULONG(length),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        return {};
    const auto hex = bytes.toHex();
    SecureZeroMemory(bytes.data(), bytes.size());
    return hex;
}

inline bool liveChannel(const QString& clockPath) {
    const auto raw = readSmall(clockPath);
    if (!raw.startsWith("ACR1"))
        return false;
    auto encoded = raw.mid(4);
    const auto descriptor = protect(encoded, false);
    if (descriptor.size() != 44)
        return false;
    const auto channel = descriptor.right(32);
    if (QByteArray::fromHex(channel).toHex() != channel)
        return false;
    const auto pipe = std::wstring(LR"(\\.\pipe\AudioControl.)") + QString::fromLatin1(channel).toStdWString();
    if (WaitNamedPipeW(pipe.c_str(), 1))
        return true;
    const auto error = GetLastError();
    return error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND;
}

class Session final {
    QString path;
    std::unique_ptr<QLockFile> lock;
    QByteArray protectedSession;
    QByteArray protectedClock;
    QByteArray channel;
    QByteArray token;

  public:
    Session() = default;
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    ~Session() { release(); }
    bool prepare() {
        const auto base = userRoot();
        if (base.isEmpty() || !QDir().mkpath(base))
            return false;
        path = QDir(base).filePath("sesion.ac");
        lock = std::make_unique<QLockFile>(path + ".lock");
        lock->setStaleLockTime(0);
        if (!lock->tryLock(0) || liveChannel(path + ".clock"))
            return false;
        channel = randomHex(16);
        token = randomHex(32);
        return channel.size() == 32 && token.size() == 64;
    }

    // The independently built DLL consumes the launch capability only during open().
    // Avoid exposing it during module initialization or plug-in discovery.
    bool beginOpen() const {
        const auto key = QString::fromLatin1(token).toStdWString();
        return SetEnvironmentVariableW(L"AUDIOCONTROL_CHANNEL", QString::fromLatin1(channel).toStdWString().c_str()) &&
               SetEnvironmentVariableW(L"AUDIOCONTROL_TOKEN", key.c_str());
    }
    static void endOpen() {
        SetEnvironmentVariableW(L"AUDIOCONTROL_CHANNEL", nullptr);
        SetEnvironmentVariableW(L"AUDIOCONTROL_TOKEN", nullptr);
    }
    bool publish(quint64 sessionId) {
        const auto pid = quint32(GetCurrentProcessId());
        QByteArray clock;
        QDataStream stream(&clock, QIODevice::WriteOnly);
        stream.setByteOrder(QDataStream::LittleEndian);
        stream << sessionId << pid;
        clock += channel;
        auto body = QJsonDocument(QJsonObject{
            {"pid", qint64(pid)}, {"channel", QString::fromLatin1(channel)}, {"token", QString::fromLatin1(token)},
            {"sessionId", QString::number(sessionId)}}).toJson(QJsonDocument::Compact);
        SecureZeroMemory(token.data(), token.size());
        token.clear();
        auto c = protect(clock);
        auto s = protect(body);
        if (c.isEmpty() || s.isEmpty())
            return false;
        protectedClock = "ACR1" + c;
        protectedSession = "AC01" + s;
        return replace(path + ".clock", protectedClock) && replace(path, protectedSession);
    }
    void release() {
        if (!token.isEmpty()) {
            SecureZeroMemory(token.data(), token.size());
            token.clear();
        }
        if (!lock)
            return;
        // Do not remove the files if a different launch has taken ownership.
        if (!protectedSession.isEmpty() && readSmall(path) == protectedSession)
            QFile::remove(path);
        if (!protectedClock.isEmpty() && readSmall(path + ".clock") == protectedClock)
            QFile::remove(path + ".clock");
        lock.reset();
    }
};
} // namespace au::control::startup
