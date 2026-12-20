#include "core/ProcMapsParser.h"

#include "core/FormatUtils.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdio>
#include <string>
#include <unordered_map>

namespace sysmon {

namespace {

bool isSharedObjectName(std::string_view fileName) noexcept {
    if (fileName.size() < 4) {
        return false;
    }
    if (fileName.ends_with(".so")) {
        return true;
    }
    const auto pos = fileName.find(".so.");
    return pos != std::string_view::npos && pos > 0;
}

bool parseAddressRange(std::string_view token, std::uint64_t& outSize) noexcept {
    const auto dash = token.find('-');
    if (dash == std::string_view::npos || dash == 0 || dash + 1 >= token.size()) {
        return false;
    }
    std::uint64_t start = 0;
    std::uint64_t end = 0;
    const auto [p1, ec1] = std::from_chars(token.data(), token.data() + dash, start, 16);
    const auto [p2, ec2] = std::from_chars(token.data() + dash + 1, token.data() + token.size(), end, 16);
    if (ec1 != std::errc{} || p1 != token.data() + dash ||
        ec2 != std::errc{} || p2 != token.data() + token.size()) {
        return false;
    }
    outSize = (end > start) ? (end - start) : 0ULL;
    return true;
}

} // namespace

QVector<MappedLibraryInfo> parseProcMapsLibraries(std::string_view mapsContent) {
    QVector<MappedLibraryInfo> result;
    std::unordered_map<std::string, int> keyToIdx;

    std::size_t lineStart = 0;
    while (lineStart < mapsContent.size()) {
        std::size_t lineEnd = mapsContent.find('\n', lineStart);
        if (lineEnd == std::string_view::npos) {
            lineEnd = mapsContent.size();
        }
        std::string_view line = mapsContent.substr(lineStart, lineEnd - lineStart);
        lineStart = lineEnd + 1;

        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }

        // Format: start-end perms offset dev inode [pathname]
        auto nextToken = [](std::string_view& sv) -> std::string_view {
            while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
                sv.remove_prefix(1);
            }
            std::size_t i = 0;
            while (i < sv.size() && sv[i] != ' ' && sv[i] != '\t') {
                ++i;
            }
            const std::string_view tok = sv.substr(0, i);
            sv.remove_prefix(i);
            return tok;
        };

        const std::string_view addrTok = nextToken(line);
        const std::string_view permsTok = nextToken(line);
        const std::string_view offTok = nextToken(line);
        const std::string_view devTok = nextToken(line);
        const std::string_view inodeTok = nextToken(line);
        if (addrTok.empty() || permsTok.empty() || offTok.empty() ||
            devTok.empty() || inodeTok.empty()) {
            continue;
        }

        std::uint64_t segBytes = 0;
        if (!parseAddressRange(addrTok, segBytes)) {
            continue;
        }

        const std::string trimmedPath = sysfs::trim(line);
        if (trimmedPath.empty() || trimmedPath.front() == '[') {
            continue;
        }

        std::string_view cleanPath(trimmedPath);
        bool isDeleted = false;
        constexpr std::string_view kDeletedSuffix = " (deleted)";
        if (cleanPath.ends_with(kDeletedSuffix)) {
            cleanPath.remove_suffix(kDeletedSuffix.size());
            isDeleted = true;
        }

        const auto slashPos = cleanPath.rfind('/');
        const std::string_view fileName =
            (slashPos == std::string_view::npos) ? cleanPath : cleanPath.substr(slashPos + 1);
        if (!isSharedObjectName(fileName)) {
            continue;
        }

        std::string dedupKey;
        dedupKey.reserve(cleanPath.size() + 2);
        dedupKey.push_back(isDeleted ? '1' : '0');
        dedupKey.push_back('|');
        dedupKey.append(cleanPath);

        if (const auto it = keyToIdx.find(dedupKey); it != keyToIdx.end()) {
            MappedLibraryInfo& existing = result[it->second];
            existing.mappedBytes += segBytes;
            ++existing.segmentCount;
        } else {
            MappedLibraryInfo info;
            info.name = QString::fromUtf8(fileName.data(), static_cast<qsizetype>(fileName.size()));
            info.path = QString::fromUtf8(cleanPath.data(), static_cast<qsizetype>(cleanPath.size()));
            info.mappedBytes = segBytes;
            info.segmentCount = 1;
            info.isDeleted = isDeleted;
            keyToIdx.emplace(std::move(dedupKey), static_cast<int>(result.size()));
            result.push_back(std::move(info));
        }
    }

    std::sort(result.begin(), result.end(), [](const MappedLibraryInfo& a, const MappedLibraryInfo& b) {
        if (a.isDeleted != b.isDeleted) {
            return a.isDeleted;
        }
        const int cmp = a.name.compare(b.name, Qt::CaseInsensitive);
        if (cmp != 0) {
            return cmp < 0;
        }
        return a.path < b.path;
    });

    return result;
}

ProcMapsResult readProcMapsLibraries(int pid) {
    ProcMapsResult out;
    if (pid <= 0) {
        out.error = ProcMapsError::ProcessNotFound;
        out.errnoCode = ESRCH;
        return out;
    }

    char path[128];
    std::snprintf(path, sizeof(path), "/proc/%d/maps", pid);

    int fd = -1;
    do {
        fd = ::open(path, O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);

    if (fd < 0) {
        out.errnoCode = errno;
        if (out.errnoCode == EACCES || out.errnoCode == EPERM) {
            out.error = ProcMapsError::PermissionDenied;
        } else if (out.errnoCode == ENOENT || out.errnoCode == ESRCH) {
            out.error = ProcMapsError::ProcessNotFound;
        } else {
            out.error = ProcMapsError::ReadError;
        }
        return out;
    }

    constexpr std::size_t kMaxMapsBytes = 16U * 1024U * 1024U;
    std::string content;
    content.reserve(65536);
    char buf[16384];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            out.errnoCode = errno;
            out.error = (out.errnoCode == EACCES || out.errnoCode == EPERM)
                ? ProcMapsError::PermissionDenied
                : ((out.errnoCode == ENOENT || out.errnoCode == ESRCH)
                       ? ProcMapsError::ProcessNotFound
                       : ProcMapsError::ReadError);
            ::close(fd);
            return out;
        }
        if (n == 0) {
            break;
        }
        content.append(buf, static_cast<std::size_t>(n));
        if (content.size() >= kMaxMapsBytes) {
            break;
        }
    }
    ::close(fd);

    out.libraries = parseProcMapsLibraries(content);
    return out;
}

} // namespace sysmon
