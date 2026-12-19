/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "widget_memory.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>

#include "log.h"

namespace crs {

namespace {

const size_t kMaxFile = 4096;
const size_t kMaxEntries = 32;

}  // namespace

WidgetFileCalls widget_file_calls = {
    [](const char *path, int flags, mode_t mode) { return ::open(path, flags, mode); },
    ::write, ::close, ::rename, ::unlink,
};

WidgetMemory::WidgetMemory(const std::string &path) : path_(path)
{
    if (path_.empty())
        return;
    const int fd = open(path_.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return;
    struct stat st;
    char buf[kMaxFile + 1];
    const ssize_t n = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size <= (off_t)kMaxFile
                          ? read(fd, buf, sizeof buf) : -1;
    close(fd);
    if (n < 0 || n != st.st_size)
        return;
    std::istringstream file(std::string(buf, (size_t)n));
    for (std::string line; std::getline(file, line);) {
        std::istringstream in(line);
        uint32_t layout;
        uint64_t content;
        in >> std::ws;
        if (!std::isdigit(in.peek()) || !(in >> layout >> std::ws) ||
            !std::isdigit(in.peek()) || !(in >> content))
            continue;
        in >> std::ws;
        if (in.eof() && content && (selections_.size() < kMaxEntries || selection(layout)))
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
    const uint64_t was = selection(layout);
    if (path_.empty() || !content || was == content || (!was && selections_.size() >= kMaxEntries))
        return;
    selections_[layout] = content;
    save();
}

void WidgetMemory::forget(uint32_t layout)
{
    const auto it = selections_.find(layout);
    if (it == selections_.end())
        return;
    const uint64_t content = it->second;
    selections_.erase(it);
    save();
    log_info("dcsm: layout %u remembered selection cleared (content %llu)", layout, (unsigned long long)content);
}

int WidgetMemory::write_selections()
{
    const WidgetFileCalls &c = widget_file_calls;
    const std::string tmp = path_ + ".tmp";
    std::string text;
    for (const auto &kv : selections_)
        text += std::to_string(kv.first) + " " + std::to_string(kv.second) + "\n";
    const int fd = c.open_file(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0)
        return errno;
    int err = 0;
    errno = 0;
    if (c.write_file(fd, text.data(), text.size()) != (ssize_t)text.size())
        err = errno ? errno : EIO;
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
        if (c.unlink_file(path_.c_str()) != 0 && errno != ENOENT)
            err = errno;
    } else {
        err = write_selections();
    }
    if (!err || err == EROFS || err == ENOSPC || warned_)
        return;
    warned_ = true;
    log_warn("dcsm: widget selection %s: %s", path_.c_str(), strerror(err));
}

}  // namespace crs
