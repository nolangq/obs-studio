// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

// Win32 file identity, pinned directory chain, DPAPI, and strict handle I/O.
// No recursive deletion, no path-based removal of media. Existing file
// handles are held across verification and FileDispositionInfo.
#include <QByteArray>
#include <QDir>
#include <QFileInfo>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dpapi.h>
#ifdef _MSC_VER
#pragma comment(lib, "Crypt32.lib")
#pragma comment(lib, "Advapi32.lib")
#endif
namespace tribucast_retention_win {

class Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
public:
    Handle() = default;
    explicit Handle(HANDLE value) : h(value) {}
    ~Handle() { reset(); }
    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;
    Handle(Handle &&other) noexcept : h(other.h) { other.h = INVALID_HANDLE_VALUE; }
    Handle &operator=(Handle &&other) noexcept {
        if (this != &other) { reset(); h = other.h; other.h = INVALID_HANDLE_VALUE; }
        return *this;
    }
    void reset() {
        if (h != INVALID_HANDLE_VALUE && h != nullptr) CloseHandle(h);
        h = INVALID_HANDLE_VALUE;
    }
    HANDLE get() const { return h; }
    explicit operator bool() const { return h != INVALID_HANDLE_VALUE && h != nullptr; }
};
inline bool samePath(const QString &a, const QString &b) {
    return !a.isEmpty() && !b.isEmpty() &&
        QDir::cleanPath(a).compare(QDir::cleanPath(b), Qt::CaseInsensitive) == 0;
}
inline bool normalLocalPath(const QString &p) {
    // Conservative length restriction also avoids legacy MAX_PATH ambiguity.
    if (p.size() < 3 || p.size() > 240 || p.at(1) != QLatin1Char(':') ||
        p.at(2) != QLatin1Char('/') || p.indexOf(QLatin1Char(':'),2) != -1 ||
        p.contains(QLatin1Char('\\')) || p != QDir::cleanPath(p)) return false;
    const auto drive = QDir::toNativeSeparators(p.left(3)).toStdWString();
    if (GetDriveTypeW(drive.c_str()) != DRIVE_FIXED) return false;
    wchar_t fs[32]{};
    if (!GetVolumeInformationW(drive.c_str(),nullptr,0,nullptr,nullptr,nullptr,fs,32) ||
        QString::fromWCharArray(fs).compare(QStringLiteral("NTFS"),Qt::CaseInsensitive) != 0)
        return false;
    for (const auto &part : p.mid(3).split(QLatin1Char('/'),Qt::SkipEmptyParts)) {
        if (part == QStringLiteral(".") || part == QStringLiteral("..") ||
            part.endsWith(QLatin1Char('.')) || part.endsWith(QLatin1Char(' '))) return false;
    }
    return true;
}
inline QString finalPath(HANDLE h) {
    std::wstring buf(32768, L'\0');
    const DWORD n = GetFinalPathNameByHandleW(h, buf.data(), static_cast<DWORD>(buf.size()),
                                             FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!n || n >= buf.size()) return {};
    auto path = QString::fromWCharArray(buf.data(), static_cast<int>(n));
    if (!path.startsWith(QStringLiteral("\\\\?\\"))) return {};
    path.remove(0,4);
    return QDir::fromNativeSeparators(path);
}
inline QString fileId(HANDLE h) {
    FILE_ID_INFO info{};
    if (!GetFileInformationByHandleEx(h, FileIdInfo, &info, sizeof(info))) return {};
    QByteArray id(reinterpret_cast<const char *>(info.FileId.Identifier), sizeof(info.FileId.Identifier));
    if (id == QByteArray(id.size(),'\0')) return {};
    return QString::number(static_cast<qulonglong>(info.VolumeSerialNumber),16) +
           QLatin1Char(':') + QString::fromLatin1(id.toHex());
}
inline bool details(HANDLE h, const QString &path, bool directory, BY_HANDLE_FILE_INFORMATION &info) {
    if (GetFileType(h) != FILE_TYPE_DISK || !GetFileInformationByHandle(h,&info) ||
        !samePath(finalPath(h),path)) return false;
    const DWORD a=info.dwFileAttributes;
    if (a & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_OFFLINE)) return false;
    if (directory) return (a & FILE_ATTRIBUTE_DIRECTORY) != 0 && !fileId(h).isEmpty();
    return !(a & FILE_ATTRIBUTE_DIRECTORY) && info.nNumberOfLinks == 1 && !fileId(h).isEmpty();
}
inline Handle open(const QString &path, DWORD access, DWORD sharing, bool directory=false,
                   DWORD disposition=OPEN_EXISTING) {
    if (!normalLocalPath(path)) return {};
    const auto native=QDir::toNativeSeparators(path).toStdWString();
    Handle h(CreateFileW(native.c_str(),access|FILE_READ_ATTRIBUTES,sharing,nullptr,disposition,
                        FILE_FLAG_OPEN_REPARSE_POINT | (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0),nullptr));
    BY_HANDLE_FILE_INFORMATION information{};
    if (!h || !details(h.get(),path,directory,information)) return {};
    return h;
}
class PinChain {
    std::vector<Handle> pins;
    QString id;
public:
    explicit PinChain(const QString &path) {
        if (!normalLocalPath(path)) return;
        auto current=path.left(3);
        auto add=[&]() {
            // Deny DELETE sharing for every directory component while verifying
            // and operating on the descendant file.
            auto h=open(current,FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,true);
            if (!h) return false;
            id=fileId(h.get());
            if (id.isEmpty()) return false;
            pins.emplace_back(std::move(h)); return true;
        };
        if (!add()) return;
        for (const auto &part:path.mid(3).split(QLatin1Char('/'),Qt::SkipEmptyParts)) {
            if (!current.endsWith(QLatin1Char('/'))) current+=QLatin1Char('/');
            current+=part;
            if (!add()) { pins.clear(); id.clear(); return; }
        }
    }
    explicit operator bool() const { return !pins.empty() && !id.isEmpty(); }
    const QString &identity() const { return id; }
};
inline QString pair(DWORD high, DWORD low) {
    return QString::number((static_cast<qulonglong>(high)<<32)|low,16);
}
inline QJsonObject fingerprint(HANDLE h, const QString &path) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!details(h,path,false,info)) return {};
    if (!info.nFileSizeHigh && !info.nFileSizeLow) return {};
    return QJsonObject{
        {QStringLiteral("id"),fileId(h)},
        {QStringLiteral("birth"),pair(info.ftCreationTime.dwHighDateTime,info.ftCreationTime.dwLowDateTime)},
        {QStringLiteral("written"),pair(info.ftLastWriteTime.dwHighDateTime,info.ftLastWriteTime.dwLowDateTime)},
        {QStringLiteral("size"),pair(info.nFileSizeHigh,info.nFileSizeLow)}
    };
}
inline QString creationIdentity(const QJsonObject &finger) {
    const auto id=finger.value(QStringLiteral("id")).toString();
    const auto born=finger.value(QStringLiteral("birth")).toString();
    if (id.isEmpty() || born.isEmpty() || born==QStringLiteral("0")) return {};
    return id+QLatin1Char('/')+born;
}
inline QByteArray readBounded(HANDLE h, unsigned limit=32768) {
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h,&size) || size.QuadPart<=0 || size.QuadPart>limit) return {};
    QByteArray b(static_cast<int>(size.QuadPart),'\0');
    DWORD got=0;
    if (!ReadFile(h,b.data(),static_cast<DWORD>(b.size()),&got,nullptr) || got!=static_cast<DWORD>(b.size())) return {};
    return b;
}
inline bool writeAll(HANDLE h, const QByteArray &b) {
    DWORD wrote=0;
    return !b.isEmpty() && WriteFile(h,b.constData(),static_cast<DWORD>(b.size()),&wrote,nullptr) &&
        wrote==static_cast<DWORD>(b.size()) && FlushFileBuffers(h);
}
inline QByteArray dpapi(const QByteArray &input, bool encrypt) {
    if (input.isEmpty() || input.size()>32768) return {};
    // Context binding plus default current-user DPAPI integrity protection.
    // This is not a boundary against malicious code running as the same user.
    QByteArray entropy("TribuCast retention receipt v1");
    DATA_BLOB in{static_cast<DWORD>(input.size()),reinterpret_cast<BYTE *>(const_cast<char *>(input.constData()))};
    DATA_BLOB extra{static_cast<DWORD>(entropy.size()),reinterpret_cast<BYTE *>(entropy.data())};
    DATA_BLOB out{};
    BOOL ok=encrypt ? CryptProtectData(&in,L"TribuCast retention ownership",&extra,nullptr,nullptr,
                                      CRYPTPROTECT_UI_FORBIDDEN,&out)
                    : CryptUnprotectData(&in,nullptr,&extra,nullptr,nullptr,
                                         CRYPTPROTECT_UI_FORBIDDEN,&out);
    QByteArray result;
    if (ok && out.pbData && out.cbData>0 && out.cbData<=32768)
        result=QByteArray(reinterpret_cast<const char *>(out.pbData),static_cast<int>(out.cbData));
    if (out.pbData) LocalFree(out.pbData);
    return result;
}
inline bool absent(const QString &p) {
    const auto native=QDir::toNativeSeparators(p).toStdWString();
    const DWORD a=GetFileAttributesW(native.c_str());
    const DWORD error=GetLastError();
    return a==INVALID_FILE_ATTRIBUTES && (error==ERROR_FILE_NOT_FOUND || error==ERROR_PATH_NOT_FOUND);
}
inline bool currentProcessCannotWritePolicy() {
    HKEY h=nullptr;
    const LONG r=RegOpenKeyExW(HKEY_LOCAL_MACHINE,L"SOFTWARE\\TribuCast\\OBSBackup",0,
                              KEY_SET_VALUE | KEY_WOW64_64KEY,&h);
    if (r==ERROR_SUCCESS) RegCloseKey(h);
    return r==ERROR_ACCESS_DENIED;
}
inline bool deleteVerifiedHandle(Handle &file) {
    FILE_DISPOSITION_INFO disposition{};
    disposition.DeleteFile=TRUE;
    return file && SetFileInformationByHandle(file.get(),FileDispositionInfo,&disposition,sizeof(disposition));
}
}
#endif
