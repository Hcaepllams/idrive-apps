/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "widget_memory.h"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

#include "log.h"

namespace crs {

WidgetFileCalls widget_file_calls = {
    [](char *path) { return ::mkstemps(path, 4); },
    [](const char *path, int flags, mode_t mode) { return ::open(path, flags, mode); },
    ::write, ::fsync, ::close, ::rename, ::unlink,
};

WidgetMemory::WidgetMemory(const std::string &path) : path_(path)
{
    if (path_.empty())
        return;
    std::ifstream file(path_);
    for (std::string line; std::getline(file, line);) {
        std::istringstream in(line);
        uint32_t layout;
        uint64_t content;
        in >> std::ws;
        if (!std::isdigit(in.peek()) || !(in >> layout >> std::ws) ||
            !std::isdigit(in.peek()) || !(in >> content))
            continue;
        in >> std::ws;
        if (in.eof() && content != 0)
            selections_[layout] = content;
    }
}

uint64_t WidgetMemory::selection(uint32_t layout) const
{
    const auto it = selections_.find(layout);
    return it == selections_.end() ? 0 : it->second;
}

void WidgetMemory::remember(uint32_t layout, uint64_t content)
{
    if (path_.empty() || selection(layout) == content)
        return;
    selections_[layout] = content;
    save();
}

void WidgetMemory::forget(uint32_t layout)
{
    if (selections_.erase(layout))
        save();
}

int WidgetMemory::write_selections()
{
    const WidgetFileCalls &c = widget_file_calls;
    std::string tmp = path_ + ".XXXXXX.tmp";
    std::string text;
    for (const auto &kv : selections_)
        text += std::to_string(kv.first) + " " + std::to_string(kv.second) + "\n";
    const int fd = c.make_temp(&tmp[0]);
    if (fd < 0)
        return errno;
    int err = 0;
    errno = 0;
    if (c.write_file(fd, text.data(), text.size()) != (ssize_t)text.size())
        err = errno ? errno : EIO;
    if (!err && c.sync_file(fd) != 0)
        err = errno;
    if (c.close_file(fd) != 0 && !err)
        err = errno;
    if (!err && c.rename_file(tmp.c_str(), path_.c_str()) != 0)
        err = errno;
    if (err)
        c.unlink_file(tmp.c_str());
    return err;
}

void WidgetMemory::save()
{
    const WidgetFileCalls &c = widget_file_calls;
    int err = 0;
    if (selections_.empty()) {
        if (c.unlink_file(path_.c_str()) != 0) {
            if (errno == ENOENT)
                return;
            err = errno;
        }
    } else {
        err = write_selections();
    }
    if (err) {
        if (err != EROFS && err != ENOSPC && !warned_) {
            warned_ = true;
            log_warn("dcsm: widget selection %s: %s", path_.c_str(), strerror(err));
        }
        return;
    }
    const size_t slash = path_.rfind('/');
    const std::string dir = slash == std::string::npos ? "." : path_.substr(0, slash + 1);
    const int fd = c.open_file(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);
    if (fd >= 0) {
        c.sync_file(fd);
        c.close_file(fd);
    }
}

}  // namespace crs
