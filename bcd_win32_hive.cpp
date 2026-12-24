#include "bcd_win32_hive.h"

#include <QDir>
#include <QFile>
#include <QProcess>
#include <cstdlib>
#include <cstring>

struct hive_h {
    QString sourcePath;
    QString mountedKey;
    bool writable = false;
};

namespace {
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
} // namespace

bool bcd_win32_reg_load_hive(const QString &keyName, const QString &hivePath, QString *errorOut) {
    QString err;
    runRegCommand({QStringLiteral("LOAD"), keyName, QDir::toNativeSeparators(hivePath)}, &err);
    if (errorOut) {
        *errorOut = err;
    }
    return err.isEmpty();
}

bool bcd_win32_reg_unload_hive(const QString &keyName, QString *errorOut) {
    QString err;
    runRegCommand({QStringLiteral("UNLOAD"), keyName}, &err);
    if (errorOut) {
        *errorOut = err;
    }
    return err.isEmpty();
}

bool bcd_win32_reg_save_hive(const QString &keyName, const QString &outputPath, QString *errorOut) {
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
    h->mountedKey = QStringLiteral("HKLM\\BCDTranscribe_%1").arg(reinterpret_cast<quintptr>(h), 0, 16);

    QString err;
    if (!h->sourcePath.isEmpty() && !bcd_win32_reg_load_hive(h->mountedKey, h->sourcePath, &err)) {
        h->mountedKey = QStringLiteral("HKLM\\BCD00000000");
    }
    return h;
}

int hivex_commit(hive_h *h, const char *filename, int) {
    if (!h) {
        return -1;
    }
    const QString target = (filename && *filename) ? QString::fromUtf8(filename) : h->sourcePath;
    QString err;
    if (!bcd_win32_reg_save_hive(h->mountedKey, target, &err)) {
        return -1;
    }
    return 0;
}

int hivex_close(hive_h *h) {
    if (!h) {
        return 0;
    }
    if (h->mountedKey.startsWith(QStringLiteral("HKLM\\BCDTranscribe_"))) {
        bcd_win32_reg_unload_hive(h->mountedKey, nullptr);
    }
    delete h;
    return 0;
}

hive_node_h hivex_root(hive_h *) { return 1; }

hive_node_h *hivex_node_children(hive_h *, hive_node_h) {
    return static_cast<hive_node_h *>(std::calloc(1, sizeof(hive_node_h)));
}

hive_node_h hivex_node_get_child(hive_h *, hive_node_h, const char *) { return 0; }
char *hivex_node_name(hive_h *, hive_node_h) { return dupCString(""); }
hive_node_h hivex_node_add_child(hive_h *, hive_node_h, const char *) { return 0; }
int hivex_node_delete_child(hive_h *, hive_node_h) { return -1; }

hive_value_h *hivex_node_values(hive_h *, hive_node_h) {
    return static_cast<hive_value_h *>(std::calloc(1, sizeof(hive_value_h)));
}

hive_value_h hivex_node_get_value(hive_h *, hive_node_h, const char *) { return 0; }
int hivex_node_set_value(hive_h *, hive_node_h, const hive_set_value *, int) { return -1; }
char *hivex_value_key(hive_h *, hive_value_h) { return dupCString(""); }

int hivex_value_type(hive_h *, hive_value_h, hive_type *t, size_t *len) {
    if (t) *t = hive_t_REG_NONE;
    if (len) *len = 0;
    return -1;
}

char *hivex_value_value(hive_h *, hive_value_h, hive_type *t, size_t *len) {
    if (t) *t = hive_t_REG_NONE;
    if (len) *len = 0;
    return nullptr;
}

uint32_t hivex_value_dword(hive_h *, hive_value_h) { return 0; }
uint64_t hivex_value_qword(hive_h *, hive_value_h) { return 0; }
char *hivex_value_string(hive_h *, hive_value_h) { return dupCString(""); }
