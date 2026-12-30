#pragma once

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

/* Each diagnostic has one owner. A quiet start or an empty crash report
 * must not displace the most recent useful evidence. */
static inline int hz_open_retained_log(const char *path, const char *previous)
{
    struct stat current;
    if (stat(path, &current) < 0) {
        if (errno != ENOENT) return -1;
    } else {
        if (!S_ISREG(current.st_mode)) { errno = EINVAL; return -1; }
        if (current.st_size > 0) {
            if (rename(path, previous) < 0) {
                /* Some filesystems reject rename over an existing target. */
                if (errno != EEXIST || unlink(previous) < 0 || rename(path, previous) < 0) return -1;
            }
        }
    }
    return open(path, O_WRONLY | O_CREAT, 0666);
}
