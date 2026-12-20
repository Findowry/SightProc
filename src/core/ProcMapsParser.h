#pragma once

#include <QString>
#include <QVector>

#include <cstdint>
#include <string_view>

namespace sysmon {

struct MappedLibraryInfo {
    QString name;
    QString path;
    std::uint64_t mappedBytes{0};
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
    QVector<MappedLibraryInfo> libraries;
};

[[nodiscard]] QVector<MappedLibraryInfo> parseProcMapsLibraries(std::string_view mapsContent);
[[nodiscard]] ProcMapsResult readProcMapsLibraries(int pid);

} // namespace sysmon
