/*
 * Copyright (c) 2022-2026, Krisna Pranav
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <LibBase/String.h>
#include <LibCore/File.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Core {

namespace {

// Closed however it's left.
class FileHandle {
public:
    explicit FileHandle(int fd)
        : m_fd(fd)
    {
    }
    ~FileHandle()
    {
        if (m_fd >= 0)
            close(m_fd);
    }
    FileHandle(FileHandle const&) = delete;
    FileHandle& operator=(FileHandle const&) = delete;

    [[nodiscard]] int fd() const { return m_fd; }

private:
    int m_fd { -1 };
};

}

ErrorOr<Vector<u8>> read_file(StringView path, size_t largest)
{
    auto const name = TRY(String::from_view(path));
    FileHandle file(open(name.characters(), O_RDONLY | O_CLOEXEC));
    if (file.fd() < 0)
        return Error::from_errno(errno);
    struct stat information;
    if (fstat(file.fd(), &information) < 0)
        return Error::from_errno(errno);
    if (information.st_size < 0 || static_cast<u64>(information.st_size) > largest)
        return Error::from_errno(EFBIG);
    Vector<u8> bytes;
    TRY(bytes.try_resize(static_cast<size_t>(information.st_size)));
    size_t got = 0;
    while (got < bytes.size()) {
        ssize_t const now = read(file.fd(), bytes.data() + got, bytes.size() - got);
        if (now < 0 && errno == EINTR)
            continue;
        if (now < 0)
            return Error::from_errno(errno);
        // Shorter than it was: what there is.
        if (now == 0)
            break;
        got += static_cast<size_t>(now);
    }
    TRY(bytes.try_resize(got));
    return bytes;
}

}
