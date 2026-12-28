/* Foreground-approved navigation on the single-user phone. A lease is a
 * liveness hint within the login, never permission to operate the GPS. */
#pragma once
#include <stdbool.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static inline long long nav_clock(void) {
    struct timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static inline pid_t nav_owner(const char *runtime, uid_t uid, const char *session) {
    char path[384], token[33], data[128];
    if (!runtime || snprintf(path, sizeof path, "%s/ztos-navigation", runtime) >= (int)sizeof path)
        return 0;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return 0;
    struct stat st;
    ssize_t n = -1;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == uid &&
            !(st.st_mode & 077) && st.st_size > 0 && st.st_size < (off_t)sizeof data)
        n = read(fd, data, sizeof data - 1);
    close(fd);
    if (n <= 0 || n != st.st_size) return 0;
    data[n] = '\0';
    long long pid, until;
    char extra;
    if (sscanf(data, "%lld %lld %32[0-9a-f] %c", &pid, &until, token, &extra) != 3 ||
            pid < 2 || pid > 4194304 || strlen(token) != 32 ||
            (session && strcmp(session, token))) return 0;
    long long now = nav_clock();
    if (until <= now || until > now + 10000 || kill((pid_t)pid, 0) != 0) return 0;
    return (pid_t)pid;
}
