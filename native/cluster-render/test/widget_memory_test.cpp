/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <glob.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>

#include "../src/widget_memory.h"
#include "log.h"

using namespace crs;

static int failures;

static void ok(const char *name, bool cond)
{
    std::printf("%-4s %s\n", cond ? "ok" : "FAIL", name);
    if (!cond)
        failures++;
}

static std::string read_all(const std::string &path)
{
    std::ifstream file(path);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

int main()
{
    char dir[] = "/tmp/widget_memory_test.XXXXXX";
    if (!mkdtemp(dir))
        return 1;
    const std::string path = std::string(dir) + "/widget-selection";
    WidgetMemory memory(path);
    ok("missing file: no selection", memory.selection(4) == 0);
    memory.remember(5, 43204001);
    memory.remember(4, 43204002);
    ok("selections written in layout order", read_all(path) == "4 43204002\n5 43204001\n");
    WidgetMemory read_back(path);
    ok("both layouts read back", read_back.selection(4) == 43204002 && read_back.selection(5) == 43204001);
    const WidgetFileCalls real = widget_file_calls;
    static int writes = 0;
    widget_file_calls.make_temp = [](char *path) {
        ++writes;
        return ::mkstemps(path, 4);
    };
    widget_file_calls.unlink_file = [](const char *path) {
        ++writes;
        return ::unlink(path);
    };
    read_back.remember(4, 43204002);
    read_back.forget(6);
    ok("the same selection and a missing layout do not touch the file", writes == 0);
    read_back.forget(4);
    ok("forgetting one layout keeps the other", read_all(path) == "5 43204001\n");
    read_back.forget(5);
    ok("forgetting the final layout unlinks the file", access(path.c_str(), F_OK) == -1 && errno == ENOENT);
    read_back.forget(5);
    ok("only the two saved changes touch the file", writes == 2);
    widget_file_calls = real;

    std::ofstream(path) << "\nunknown key\n4 43204002\n4 corrupt\n5 43204001\n5 99 junk\n"
                          "4294967296 50\n7 18446744073709551616\n8 -1\n-1 43204001\n0 43204005\n"
                          "4294967295 18446744073709551615";
    WidgetMemory from_text(path);
    ok("empty, unknown, negative, overflowing and damaged lines ignored",
       from_text.selection(4) == 43204002 && from_text.selection(5) == 43204001 &&
       from_text.selection(0) == 43204005 && from_text.selection(7) == 0 && from_text.selection(8) == 0 &&
       from_text.selection(UINT32_MAX) == UINT64_MAX);

    uint64_t log_seq = 0;
    std::vector<std::string> logs;
    cld::log_lines_since(&log_seq, &logs);
    logs.clear();
    const std::string before = read_all(path);
    widget_file_calls.make_temp = [](char *) {
        errno = EROFS;
        return -1;
    };
    from_text.remember(4, 43204003);
    cld::log_lines_since(&log_seq, &logs);
    ok("read-only writes are silent and preserve the old file", logs.empty() && read_all(path) == before);

    widget_file_calls = real;
    widget_file_calls.write_file = [](int fd, const void *buf, size_t n) { return ::write(fd, buf, n - 1); };
    from_text.remember(4, 43204004);
    from_text.remember(5, 43204006);
    cld::log_lines_since(&log_seq, &logs);
    glob_t files{};
    const int found = glob((path + ".*.tmp").c_str(), 0, nullptr, &files);
    globfree(&files);
    ok("short writes warn once, preserve the old file and remove the temporary file",
       logs.size() == 1 && read_all(path) == before && found == GLOB_NOMATCH);

    widget_file_calls = real;
    widget_file_calls.sync_file = [](int) {
        errno = ENOSPC;
        return -1;
    };
    WidgetMemory full(path);
    logs.clear();
    full.remember(4, 43204007);
    cld::log_lines_since(&log_seq, &logs);
    ok("a full disk during sync is silent and preserves the old file", logs.empty() && read_all(path) == before);
    widget_file_calls = real;

    WidgetMemory disabled("");
    disabled.remember(4, 43204001);
    ok("an empty path disables memory", disabled.selection(4) == 0);
    unlink(path.c_str());
    rmdir(dir);
    std::printf(failures ? "%d FAILED\n" : "all ok\n", failures);
    return failures ? 1 : 0;
}
