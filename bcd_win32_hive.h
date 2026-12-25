#pragma once

#include <QByteArray>
#include <QString>
#include <cstddef>
#include <cstdint>

struct hive_h;
using hive_node_h = long long;
using hive_value_h = long long;

enum hive_type {
    hive_t_REG_NONE = 0,
    hive_t_REG_SZ = 1,
    hive_t_REG_EXPAND_SZ = 2,
    hive_t_REG_BINARY = 3,
    hive_t_REG_DWORD = 4,
    hive_t_REG_DWORD_BIG_ENDIAN = 5,
    hive_t_REG_LINK = 6,
    hive_t_REG_MULTI_SZ = 7,
    hive_t_REG_QWORD = 11
};

struct hive_set_value {
    const char *key;
    hive_type t;
    size_t len;
    const char *value;
};

enum {
    HIVEX_OPEN_WRITE = 1
};

#ifdef __cplusplus
extern "C" {
#endif

    hive_h *hivex_open(const char *filename, int flags);
    int hivex_close(hive_h *h);
    int hivex_commit(hive_h *h, const char *filename, int flags);
    hive_node_h hivex_root(hive_h *h);
    hive_node_h *hivex_node_children(hive_h *h, hive_node_h node);
    hive_node_h hivex_node_get_child(hive_h *h, hive_node_h parent, const char *name);
    char *hivex_node_name(hive_h *h, hive_node_h node);
    hive_node_h hivex_node_add_child(hive_h *h, hive_node_h parent, const char *name);
    int hivex_node_delete_child(hive_h *h, hive_node_h node);
    hive_value_h *hivex_node_values(hive_h *h, hive_node_h node);
    hive_value_h hivex_node_get_value(hive_h *h, hive_node_h node, const char *key);
    int hivex_node_set_value(hive_h *h, hive_node_h node, const hive_set_value *val, int flags);
    char *hivex_value_key(hive_h *h, hive_value_h val);
    int hivex_value_type(hive_h *h, hive_value_h val, hive_type *t, size_t *len);
    char *hivex_value_value(hive_h *h, hive_value_h val, hive_type *t, size_t *len);
    uint32_t hivex_value_dword(hive_h *h, hive_value_h val);
    uint64_t hivex_value_qword(hive_h *h, hive_value_h val);
    char *hivex_value_string(hive_h *h, hive_value_h val);

#ifdef __cplusplus
}
#endif

// Helpers used by Windows backend to stage/unload offline hives via `reg.exe`
bool bcd_win32_reg_load_hive(const QString &keyName, const QString &hivePath, QString *errorOut = nullptr);
bool bcd_win32_reg_unload_hive(const QString &keyName, QString *errorOut = nullptr);
bool bcd_win32_reg_save_hive(const QString &keyName, const QString &outputPath, QString *errorOut = nullptr);
bool bcd_win32_hive_is_available(QString *reasonOut = nullptr);