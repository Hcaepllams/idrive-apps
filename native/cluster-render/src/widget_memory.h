/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef CRS_WIDGET_MEMORY_H
#define CRS_WIDGET_MEMORY_H

#include <stdint.h>
#include <sys/types.h>

#include <map>
#include <string>

namespace crs {

/* The file calls used when saving; host tests swap them. */
struct WidgetFileCalls {
    int (*make_temp)(char *path);
    int (*open_file)(const char *path, int flags, mode_t mode);
    ssize_t (*write_file)(int fd, const void *buf, size_t n);
    int (*sync_file)(int fd);
    int (*close_file)(int fd);
    int (*rename_file)(const char *from, const char *to);
    int (*unlink_file)(const char *path);
};
extern WidgetFileCalls widget_file_calls;

/* The last opted-in widget shown in each layout. An empty path disables
 * memory. Read once, written only when a selection changes. */
class WidgetMemory {
public:
    explicit WidgetMemory(const std::string &path);
    uint64_t selection(uint32_t layout) const;
    void remember(uint32_t layout, uint64_t content);
    void forget(uint32_t layout);

private:
    void save();
    int write_selections();

    std::string path_;
    std::map<uint32_t, uint64_t> selections_;
    bool warned_ = false;
};

}  // namespace crs

#endif
