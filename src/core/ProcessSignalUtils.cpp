#include "core/ProcessSignalUtils.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <sstream>
#include <string>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace sysmon::proc {

std::optional<std::uint64_t> readProcStartTimeTicks(int pid, int* outErrno) {
    if (outErrno) {
        *outErrno = 0;
    }
    if (pid <= 0) {
        if (outErrno) {
            *outErrno = ESRCH;
        }
        errno = ESRCH;
        return std::nullopt;
    }

    char path[64];
    std::snprintf(path, sizeof(path), "/proc/%d/stat", pid);

    int fd = -1;
    do {
        fd = ::open(path, O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        const int err = errno;
        if (outErrno) {
            *outErrno = err;
        }
        errno = err;
        return std::nullopt;
    }

    std::string line;
    char buf[1024];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            const int err = errno;
            ::close(fd);
            if (outErrno) {
                *outErrno = err;
            }
            errno = err;
            return std::nullopt;
        }
        if (n == 0) {
            break;
        }
        line.append(buf, static_cast<std::size_t>(n));
        if (line.size() >= 8192) {
            break;
        }
    }
    ::close(fd);

    const auto closeParen = line.rfind(')');
    if (closeParen == std::string::npos) {
        if (outErrno) {
            *outErrno = EINVAL;
        }
        return std::nullopt;
    }
    std::istringstream iss(line.substr(closeParen + 1));
    char stateChar = '?';
    std::uint64_t skipU = 0;
    long skipL = 0;
    int skipI = 0;
    std::uint64_t starttime = 0;
    if (!(iss >> stateChar >> skipI >> skipI >> skipI >> skipI >> skipI
              >> skipU >> skipU >> skipU >> skipU >> skipU >> skipU >> skipU
              >> skipU >> skipU >> skipL >> skipL >> skipL >> skipU >> starttime)) {
        if (outErrno) {
            *outErrno = EINVAL;
        }
        return std::nullopt;
    }
    return starttime;
}

VerifyResult verifySameProcessDetailed(int pid,
                                       std::uint64_t expectedStartTime,
                                       int* outErrno) {
    if (outErrno) {
        *outErrno = 0;
    }
    if (expectedStartTime == 0) {
        return VerifyResult::Match;
    }
    int readErr = 0;
    const auto live = readProcStartTimeTicks(pid, &readErr);
    if (!live.has_value()) {
        if (outErrno) {
            *outErrno = readErr;
        }
        if (readErr == ENOENT || readErr == ESRCH) {
            return VerifyResult::NotFound;
        }
        if (readErr == EACCES || readErr == EPERM) {
            return VerifyResult::PermissionDenied;
        }
        return VerifyResult::Mismatch;
    }
    return (*live == expectedStartTime) ? VerifyResult::Match : VerifyResult::Mismatch;
}

bool verifySameProcess(int pid, std::uint64_t expectedStartTime) {
    return verifySameProcessDetailed(pid, expectedStartTime) == VerifyResult::Match;
}

int openPidFd(int pid) {
#ifdef SYS_pidfd_open
    return static_cast<int>(::syscall(SYS_pidfd_open, static_cast<pid_t>(pid), 0U));
#else
    (void)pid;
    errno = ENOSYS;
    return -1;
#endif
}

SignalResult sendSignalSafe(int pid,
                            std::uint64_t expectedStartTime,
                            int sig,
                            int* outErrno) {
    if (outErrno) {
        *outErrno = 0;
    }
    if (sig < 1 || sig > 64) {
        if (outErrno) {
            *outErrno = EINVAL;
        }
        return SignalResult::Failed;
    }
    if (pid <= 0) {
        if (outErrno) {
            *outErrno = ESRCH;
        }
        return SignalResult::NotFound;
    }

    const int pidfd = openPidFd(pid);
    if (pidfd < 0 && errno == ESRCH) {
        if (outErrno) {
            *outErrno = ESRCH;
        }
        return SignalResult::NotFound;
    }

    int verifyErr = 0;
    const VerifyResult verified = verifySameProcessDetailed(pid, expectedStartTime, &verifyErr);
    if (verified != VerifyResult::Match) {
        if (pidfd >= 0) {
            ::close(pidfd);
        }
        if (verified == VerifyResult::NotFound) {
            if (outErrno) {
                *outErrno = ESRCH;
            }
            return SignalResult::NotFound;
        }
        if (verified == VerifyResult::PermissionDenied) {
            if (outErrno) {
                *outErrno = verifyErr;
            }
            return SignalResult::PermissionDenied;
        }
        return SignalResult::PidReused;
    }

    int ret = -1;
    int err = 0;
    if (pidfd >= 0) {
#ifdef SYS_pidfd_send_signal
        ret = static_cast<int>(::syscall(SYS_pidfd_send_signal, pidfd, sig, nullptr, 0U));
#else
        ret = ::kill(static_cast<pid_t>(pid), sig);
#endif
        err = errno;
        ::close(pidfd);
    } else {
        ret = ::kill(static_cast<pid_t>(pid), sig);
        err = errno;
    }

    if (ret == 0) {
        return SignalResult::Ok;
    }
    if (outErrno) {
        *outErrno = err;
    }
    if (err == ESRCH) {
        return SignalResult::NotFound;
    }
    if (err == EPERM || err == EACCES) {
        return SignalResult::PermissionDenied;
    }
    return SignalResult::Failed;
}

SignalResult setPrioritySafe(int pid,
                             std::uint64_t expectedStartTime,
                             int niceValue,
                             int* outErrno) {
    if (outErrno) {
        *outErrno = 0;
    }
    if (pid <= 0) {
        if (outErrno) {
            *outErrno = ESRCH;
        }
        return SignalResult::NotFound;
    }

    const int pidfd = openPidFd(pid);
    if (pidfd < 0 && errno == ESRCH) {
        if (outErrno) {
            *outErrno = ESRCH;
        }
        return SignalResult::NotFound;
    }

    int verifyErr = 0;
    const VerifyResult verified = verifySameProcessDetailed(pid, expectedStartTime, &verifyErr);
    if (verified != VerifyResult::Match) {
        if (pidfd >= 0) {
            ::close(pidfd);
        }
        if (verified == VerifyResult::NotFound) {
            if (outErrno) {
                *outErrno = ESRCH;
            }
            return SignalResult::NotFound;
        }
        if (verified == VerifyResult::PermissionDenied) {
            if (outErrno) {
                *outErrno = verifyErr;
            }
            return SignalResult::PermissionDenied;
        }
        return SignalResult::PidReused;
    }

    errno = 0;
    const int ret = ::setpriority(PRIO_PROCESS, static_cast<id_t>(pid), niceValue);
    const int err = errno;
    if (pidfd >= 0) {
        ::close(pidfd);
    }

    if (ret == 0) {
        return SignalResult::Ok;
    }
    if (outErrno) {
        *outErrno = err;
    }
    if (err == ESRCH) {
        return SignalResult::NotFound;
    }
    if (err == EPERM || err == EACCES) {
        return SignalResult::PermissionDenied;
    }
    return SignalResult::Failed;
}

} // namespace sysmon::proc
