#include "bcd_win32_hive.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QVector>
#include <windows.h>
#include <cstdlib>
#include <cstring>
#include <memory>

namespace {

struct WinValueRecord {
    QString key;
    hive_type type = hive_t_REG_NONE;
    QByteArray data;
    hive_value_h handle = 0;
};

struct WinNodeRecord {
    QString name;
    QString fullPath;
    hive_node_h handle = 0;
    hive_node_h parent = 0;
    QVector<hive_node_h> children;
    QVector<WinValueRecord> values;
    bool loaded = false;
};

char *dupCString(const QByteArray &bytes) {
    const size_t n = static_cast<size_t>(bytes.size());
    auto *copy = static_cast<char *>(std::malloc(n + 1));
    if (copy) {
        if (n > 0) {
            std::memcpy(copy, bytes.constData(), n);
        }
        copy[n] = '\0';
    }
    return copy;
}

char *dupCString(const char *src) {
    const size_t n = src ? std::strlen(src) : 0;
    auto *copy = static_cast<char *>(std::malloc(n + 1));
    if (copy) {
        if (n > 0) {
            std::memcpy(copy, src, n);
        }
        copy[n] = '\0';
    }
    return copy;
}

bool enableBackupRestorePrivileges() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        return false;
    }

    auto closeToken = [](HANDLE h) {
        if (h) {
            CloseHandle(h);
        }
    };
    std::unique_ptr<void, decltype(closeToken)> tokenGuard(token, closeToken);

    const wchar_t *privNames[] = {SE_BACKUP_NAME, SE_RESTORE_NAME};
    bool anyOk = false;
    for (const wchar_t *name : privNames) {
        LUID luid{};
        if (!LookupPrivilegeValueW(nullptr, name, &luid)) {
            continue;
        }
        TOKEN_PRIVILEGES tp{};
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Luid = luid;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        if (AdjustTokenPrivileges(token, FALSE, &tp, sizeof(tp), nullptr, nullptr) &&
            GetLastError() == ERROR_SUCCESS) {
            anyOk = true;
        }
    }
    return anyOk;
}

QString runRegCommand(const QStringList &args, QString *errorOut) {
    QProcess proc;
    proc.start(QStringLiteral("reg.exe"), args);
    if (!proc.waitForFinished(15000)) {
        if (errorOut) {
            *errorOut = QStringLiteral("reg.exe timed out or failed to start");
        }
        return {};
    }
    const QString out = QString::fromLocal8Bit(proc.readAllStandardOutput());
    const QString err = QString::fromLocal8Bit(proc.readAllStandardError());
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        if (errorOut) {
            *errorOut = err.trimmed().isEmpty() ? out.trimmed() : err.trimmed();
        }
    }
    return out;
}

HKEY splitKeyPath(const QString &fullPath, QString &subKey) {
    if (fullPath.startsWith(QStringLiteral("HKLM\\"), Qt::CaseInsensitive)) {
        subKey = fullPath.mid(5);
        return HKEY_LOCAL_MACHINE;
    }
    if (fullPath.startsWith(QStringLiteral("HKEY_LOCAL_MACHINE\\"), Qt::CaseInsensitive)) {
        subKey = fullPath.mid(19);
        return HKEY_LOCAL_MACHINE;
    }
    subKey = fullPath;
    return HKEY_LOCAL_MACHINE;
}

} // namespace

struct hive_h {
    QString sourcePath;
    QString mountedSubKey;
    QString mountedKey;
    bool writable = false;
    bool mounted = false;
    bool dirty = false;
    hive_node_h nextNodeHandle = 1;
    hive_value_h nextValueHandle = 1;
    hive_node_h rootHandle = 0;
    QHash<hive_node_h, WinNodeRecord> nodes;
    QHash<hive_value_h, hive_node_h> valueOwners;
};

namespace {

bool ensureNodeLoaded(hive_h *h, hive_node_h nodeHandle) {
    if (!h || !h->mounted) {
        return false;
    }
    auto it = h->nodes.find(nodeHandle);
    if (it == h->nodes.end()) {
        return false;
    }
    if (it->loaded) {
        return true;
    }

    QString subKey;
    HKEY root = splitKeyPath(it->fullPath, subKey);
    HKEY hKey = nullptr;
    const std::wstring wSubKey = subKey.toStdWString();
    if (RegOpenKeyExW(root, wSubKey.c_str(), 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        it->loaded = true;
        return false;
    }

    DWORD subKeyCount = 0;
    DWORD maxSubKeyLen = 0;
    DWORD valueCount = 0;
    DWORD maxValueNameLen = 0;
    DWORD maxValueLen = 0;
    if (RegQueryInfoKeyW(hKey, nullptr, nullptr, nullptr,
                         &subKeyCount, &maxSubKeyLen, nullptr,
                         &valueCount, &maxValueNameLen, &maxValueLen,
                         nullptr, nullptr) == ERROR_SUCCESS) {
        QVector<hive_node_h> childHandles;
        childHandles.reserve(static_cast<int>(subKeyCount));
        for (DWORD i = 0; i < subKeyCount; ++i) {
            std::wstring nameBuf(maxSubKeyLen + 1, L'\0');
            DWORD nameLen = maxSubKeyLen + 1;
            if (RegEnumKeyExW(hKey, i, nameBuf.data(), &nameLen,
                              nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
                continue;
            }
            nameBuf.resize(nameLen);
            const QString childName = QString::fromStdWString(nameBuf);
            const hive_node_h childHandle = h->nextNodeHandle++;

            WinNodeRecord childRecord;
            childRecord.name = childName;
            childRecord.fullPath = it->fullPath + QLatin1Char('\\') + childName;
            childRecord.handle = childHandle;
            childRecord.parent = nodeHandle;
            childRecord.loaded = false;
            h->nodes.insert(childHandle, childRecord);
            childHandles.append(childHandle);
        }
        h->nodes[nodeHandle].children = childHandles;

        QVector<WinValueRecord> valueRecords;
        valueRecords.reserve(static_cast<int>(valueCount));
        for (DWORD i = 0; i < valueCount; ++i) {
            std::wstring valNameBuf(maxValueNameLen + 1, L'\0');
            DWORD valNameLen = maxValueNameLen + 1;
            DWORD valType = REG_NONE;
            DWORD dataSize = maxValueLen;
            QByteArray dataBuf(static_cast<int>(dataSize), '\0');

            LONG status = RegEnumValueW(
                hKey, i, valNameBuf.data(), &valNameLen, nullptr, &valType,
                reinterpret_cast<LPBYTE>(dataBuf.data()), &dataSize);
            if (status == ERROR_MORE_DATA) {
                dataBuf.resize(static_cast<int>(dataSize));
                valNameLen = maxValueNameLen + 1;
                status = RegEnumValueW(
                    hKey, i, valNameBuf.data(), &valNameLen, nullptr, &valType,
                    reinterpret_cast<LPBYTE>(dataBuf.data()), &dataSize);
            }
            if (status != ERROR_SUCCESS) {
                continue;
            }
            valNameBuf.resize(valNameLen);
            dataBuf.resize(static_cast<int>(dataSize));

            WinValueRecord rec;
            rec.key = QString::fromStdWString(valNameBuf);
            rec.type = static_cast<hive_type>(valType);
            rec.data = dataBuf;
            rec.handle = h->nextValueHandle++;
            h->valueOwners.insert(rec.handle, nodeHandle);
            valueRecords.append(rec);
        }
        h->nodes[nodeHandle].values = valueRecords;
    }

    RegCloseKey(hKey);
    h->nodes[nodeHandle].loaded = true;
    return true;
}

bool writeValueToRegistry(hive_h *h, const WinNodeRecord &node, const WinValueRecord &val) {
    if (!h || !h->mounted) {
        return false;
    }
    QString subKey;
    HKEY root = splitKeyPath(node.fullPath, subKey);
    HKEY hKey = nullptr;
    const std::wstring wSubKey = subKey.toStdWString();
    if (RegOpenKeyExW(root, wSubKey.c_str(), 0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    const std::wstring wKey = val.key.toStdWString();
    const LONG status = RegSetValueExW(
        hKey, wKey.c_str(), 0, static_cast<DWORD>(val.type),
        reinterpret_cast<const BYTE *>(val.data.constData()),
        static_cast<DWORD>(val.data.size()));
    RegCloseKey(hKey);
    return status == ERROR_SUCCESS;
}

} // namespace

bool bcd_win32_reg_load_hive(const QString &keyName, const QString &hivePath, QString *errorOut) {
    enableBackupRestorePrivileges();
    QString err;
    runRegCommand({QStringLiteral("LOAD"), keyName, QDir::toNativeSeparators(hivePath)}, &err);
    if (errorOut) {
        *errorOut = err;
    }
    return err.isEmpty();
}

bool bcd_win32_reg_unload_hive(const QString &keyName, QString *errorOut) {
    enableBackupRestorePrivileges();
    QString err;
    runRegCommand({QStringLiteral("UNLOAD"), keyName}, &err);
    if (errorOut) {
        *errorOut = err;
    }
    return err.isEmpty();
}

bool bcd_win32_reg_save_hive(const QString &keyName, const QString &outputPath, QString *errorOut) {
    enableBackupRestorePrivileges();
    QString err;
    QFile::remove(outputPath);
    runRegCommand({QStringLiteral("SAVE"), keyName, QDir::toNativeSeparators(outputPath), QStringLiteral("/y")}, &err);
    if (errorOut) {
        *errorOut = err;
    }
    return err.isEmpty();
}

hive_h *hivex_open(const char *filename, int flags) {
    auto *h = new hive_h();
    h->sourcePath = QString::fromUtf8(filename ? filename : "");
    h->writable = (flags & HIVEX_OPEN_WRITE) != 0;
    h->mountedSubKey = QStringLiteral("BCDTranscribe_%1")
                           .arg(reinterpret_cast<quintptr>(h), 0, 16);
    h->mountedKey = QStringLiteral("HKLM\\%1").arg(h->mountedSubKey);

    QString err;
    if (!h->sourcePath.isEmpty() && bcd_win32_reg_load_hive(h->mountedKey, h->sourcePath, &err)) {
        h->mounted = true;
    } else {
        // Fallback if caller already loaded BCD00000000 or is inspecting an active mount
        h->mountedKey = QStringLiteral("HKLM\\BCD00000000");
        HKEY probe = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"BCD00000000", 0, KEY_READ, &probe) == ERROR_SUCCESS) {
            RegCloseKey(probe);
            h->mounted = true;
        }
    }

    if (!h->mounted) {
        delete h;
        return nullptr;
    }

    WinNodeRecord rootRec;
    rootRec.name = QStringLiteral("BCD");
    rootRec.fullPath = h->mountedKey;
    rootRec.handle = h->nextNodeHandle++;
    rootRec.parent = 0;
    rootRec.loaded = false;
    h->rootHandle = rootRec.handle;
    h->nodes.insert(rootRec.handle, rootRec);
    ensureNodeLoaded(h, h->rootHandle);
    return h;
}

int hivex_commit(hive_h *h, const char *filename, int) {
    if (!h || !h->mounted) {
        return -1;
    }
    const QString target = (filename && *filename) ? QString::fromUtf8(filename) : h->sourcePath;
    QString err;
    if (!bcd_win32_reg_save_hive(h->mountedKey, target, &err)) {
        return -1;
    }
    h->dirty = false;
    return 0;
}

int hivex_close(hive_h *h) {
    if (!h) {
        return 0;
    }
    if (h->mounted && h->mountedKey.startsWith(QStringLiteral("HKLM\\BCDTranscribe_"))) {
        bcd_win32_reg_unload_hive(h->mountedKey, nullptr);
    }
    delete h;
    return 0;
}

hive_node_h hivex_root(hive_h *h) {
    return h ? h->rootHandle : 0;
}

hive_node_h *hivex_node_children(hive_h *h, hive_node_h node) {
    if (!h || !ensureNodeLoaded(h, node)) {
        return static_cast<hive_node_h *>(std::calloc(1, sizeof(hive_node_h)));
    }
    const QVector<hive_node_h> &children = h->nodes.value(node).children;
    auto *arr = static_cast<hive_node_h *>(
        std::calloc(static_cast<size_t>(children.size()) + 1, sizeof(hive_node_h)));
    if (!arr) {
        return nullptr;
    }
    for (int i = 0; i < children.size(); ++i) {
        arr[i] = children.at(i);
    }
    return arr;
}

hive_node_h hivex_node_get_child(hive_h *h, hive_node_h parent, const char *name) {
    if (!h || !name || !ensureNodeLoaded(h, parent)) {
        return 0;
    }
    const QString target = QString::fromUtf8(name);
    for (hive_node_h child : h->nodes.value(parent).children) {
        if (h->nodes.value(child).name.compare(target, Qt::CaseInsensitive) == 0) {
            return child;
        }
    }
    return 0;
}

char *hivex_node_name(hive_h *h, hive_node_h node) {
    if (!h || !h->nodes.contains(node)) {
        return dupCString("");
    }
    return dupCString(h->nodes.value(node).name.toUtf8());
}

hive_node_h hivex_node_add_child(hive_h *h, hive_node_h parent, const char *name) {
    if (!h || !name || !ensureNodeLoaded(h, parent)) {
        return 0;
    }
    const QString childName = QString::fromUtf8(name);
    if (const hive_node_h existing = hivex_node_get_child(h, parent, name)) {
        return existing;
    }

    const WinNodeRecord &parentRec = h->nodes.value(parent);
    const QString childPath = parentRec.fullPath + QLatin1Char('\\') + childName;
    QString subKey;
    HKEY root = splitKeyPath(childPath, subKey);
    HKEY created = nullptr;
    const std::wstring wSubKey = subKey.toStdWString();
    if (RegCreateKeyExW(root, wSubKey.c_str(), 0, nullptr,
                        REG_OPTION_NON_VOLATILE, KEY_ALL_ACCESS,
                        nullptr, &created, nullptr) != ERROR_SUCCESS) {
        return 0;
    }
    RegCloseKey(created);

    const hive_node_h childHandle = h->nextNodeHandle++;
    WinNodeRecord rec;
    rec.name = childName;
    rec.fullPath = childPath;
    rec.handle = childHandle;
    rec.parent = parent;
    rec.loaded = true;
    h->nodes.insert(childHandle, rec);
    h->nodes[parent].children.append(childHandle);
    h->dirty = true;
    return childHandle;
}

int hivex_node_delete_child(hive_h *h, hive_node_h node) {
    if (!h || !h->nodes.contains(node) || node == h->rootHandle) {
        return -1;
    }
    const WinNodeRecord rec = h->nodes.value(node);
    QString subKey;
    HKEY root = splitKeyPath(rec.fullPath, subKey);
    const std::wstring wSubKey = subKey.toStdWString();
    if (RegDeleteTreeW(root, wSubKey.c_str()) != ERROR_SUCCESS) {
        return -1;
    }
    if (h->nodes.contains(rec.parent)) {
        h->nodes[rec.parent].children.removeAll(node);
    }
    for (const WinValueRecord &v : rec.values) {
        h->valueOwners.remove(v.handle);
    }
    h->nodes.remove(node);
    h->dirty = true;
    return 0;
}

hive_value_h *hivex_node_values(hive_h *h, hive_node_h node) {
    if (!h || !ensureNodeLoaded(h, node)) {
        return static_cast<hive_value_h *>(std::calloc(1, sizeof(hive_value_h)));
    }
    const QVector<WinValueRecord> &vals = h->nodes.value(node).values;
    auto *arr = static_cast<hive_value_h *>(
        std::calloc(static_cast<size_t>(vals.size()) + 1, sizeof(hive_value_h)));
    if (!arr) {
        return nullptr;
    }
    for (int i = 0; i < vals.size(); ++i) {
        arr[i] = vals.at(i).handle;
    }
    return arr;
}

hive_value_h hivex_node_get_value(hive_h *h, hive_node_h node, const char *key) {
    if (!h || !key || !ensureNodeLoaded(h, node)) {
        return 0;
    }
    const QString target = QString::fromUtf8(key);
    for (const WinValueRecord &v : h->nodes.value(node).values) {
        if (v.key.compare(target, Qt::CaseInsensitive) == 0) {
            return v.handle;
        }
    }
    return 0;
}

int hivex_node_set_value(hive_h *h, hive_node_h node, const hive_set_value *val, int) {
    if (!h || !val || !ensureNodeLoaded(h, node)) {
        return -1;
    }
    const QString key = QString::fromUtf8(val->key ? val->key : "");
    QByteArray bytes(val->value ? val->value : nullptr, static_cast<int>(val->len));

    WinNodeRecord &nodeRec = h->nodes[node];
    WinValueRecord *target = nullptr;
    for (WinValueRecord &existing : nodeRec.values) {
        if (existing.key.compare(key, Qt::CaseInsensitive) == 0) {
            target = &existing;
            break;
        }
    }

    if (!target) {
        WinValueRecord created;
        created.key = key;
        created.type = val->t;
        created.data = bytes;
        created.handle = h->nextValueHandle++;
        nodeRec.values.append(created);
        h->valueOwners.insert(created.handle, node);
        target = &nodeRec.values.last();
    } else {
        target->type = val->t;
        target->data = bytes;
    }

    if (!writeValueToRegistry(h, nodeRec, *target)) {
        return -1;
    }
    h->dirty = true;
    return 0;
}

char *hivex_value_key(hive_h *h, hive_value_h val) {
    if (!h || !h->valueOwners.contains(val)) {
        return dupCString("");
    }
    const hive_node_h owner = h->valueOwners.value(val);
    for (const WinValueRecord &rec : h->nodes.value(owner).values) {
        if (rec.handle == val) {
            return dupCString(rec.key.toUtf8());
        }
    }
    return dupCString("");
}

int hivex_value_type(hive_h *h, hive_value_h val, hive_type *t, size_t *len) {
    if (!h || !h->valueOwners.contains(val)) {
        if (t) *t = hive_t_REG_NONE;
        if (len) *len = 0;
        return -1;
    }
    const hive_node_h owner = h->valueOwners.value(val);
    for (const WinValueRecord &rec : h->nodes.value(owner).values) {
        if (rec.handle == val) {
            if (t) *t = rec.type;
            if (len) *len = static_cast<size_t>(rec.data.size());
            return 0;
        }
    }
    return -1;
}

char *hivex_value_value(hive_h *h, hive_value_h val, hive_type *t, size_t *len) {
    if (!h || !h->valueOwners.contains(val)) {
        if (t) *t = hive_t_REG_NONE;
        if (len) *len = 0;
        return nullptr;
    }
    const hive_node_h owner = h->valueOwners.value(val);
    for (const WinValueRecord &rec : h->nodes.value(owner).values) {
        if (rec.handle == val) {
            if (t) *t = rec.type;
            if (len) *len = static_cast<size_t>(rec.data.size());
            return dupCString(rec.data);
        }
    }
    return nullptr;
}

uint32_t hivex_value_dword(hive_h *h, hive_value_h val) {
    hive_type t = hive_t_REG_NONE;
    size_t len = 0;
    char *raw = hivex_value_value(h, val, &t, &len);
    if (!raw || len < sizeof(uint32_t)) {
        std::free(raw);
        return 0;
    }
    uint32_t out = 0;
    std::memcpy(&out, raw, sizeof(uint32_t));
    std::free(raw);
    return out;
}

uint64_t hivex_value_qword(hive_h *h, hive_value_h val) {
    hive_type t = hive_t_REG_NONE;
    size_t len = 0;
    char *raw = hivex_value_value(h, val, &t, &len);
    if (!raw || len < sizeof(uint64_t)) {
        std::free(raw);
        return 0;
    }
    uint64_t out = 0;
    std::memcpy(&out, raw, sizeof(uint64_t));
    std::free(raw);
    return out;
}

char *hivex_value_string(hive_h *h, hive_value_h val) {
    hive_type t = hive_t_REG_NONE;
    size_t len = 0;
    char *raw = hivex_value_value(h, val, &t, &len);
    if (!raw || len < 2) {
        std::free(raw);
        return dupCString("");
    }
    const size_t wcharCount = len / sizeof(wchar_t);
    std::wstring wstr(wcharCount, L'\0');
    std::memcpy(wstr.data(), raw, wcharCount * sizeof(wchar_t));
    std::free(raw);
    while (!wstr.empty() && wstr.back() == L'\0') {
        wstr.pop_back();
    }
    const QByteArray utf8 = QString::fromStdWString(wstr).toUtf8();
    return dupCString(utf8);
}