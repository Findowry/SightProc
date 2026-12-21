#pragma once

#include <QString>
#include <QVector>

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace sysmon {

inline constexpr std::size_t kMaxProcMapsBytes = 16U * 1024U * 1024U;

struct MappedLibraryInfo {
    QString name;
    QString path;
    std::uint64_t mappedBytes{0};
    std::uint64_t inode{0};
    int segmentCount{0};
    bool isDeleted{false};
};

enum class ProcMapsError {
    None = 0,
    PermissionDenied,
    ProcessNotFound,
    ReadError
};

struct ProcMapsResult {
    ProcMapsError error{ProcMapsError::None};
    int errnoCode{0};
    bool truncated{false};
    QVector<MappedLibraryInfo> libraries;
};

[[nodiscard]] QVector<MappedLibraryInfo> parseProcMapsLibraries(std::string_view mapsContent);
[[nodiscard]] ProcMapsResult parseProcMapsBuffer(std::string_view mapsContent,
                                                 std::size_t maxBytes = kMaxProcMapsBytes);
[[nodiscard]] ProcMapsResult readProcMapsLibraries(int pid);

} // namespace sysmon
