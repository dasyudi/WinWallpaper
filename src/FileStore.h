#pragma once
#include "Common.h"
#include <span>

namespace qj {
// Both files live in the application's data directory. Preserve the previous
// destination until the complete staging file has been written and flushed.
inline void WriteDataFile(const fs::path& destination, const fs::path& staging, std::span<const char> bytes) {
    std::error_code ec;
    fs::create_directories(destination.parent_path(), ec);
    if (ec) throw Failure(L"创建数据目录失败", HRESULT_FROM_WIN32(ec.value()));
    if (bytes.size() > MAXDWORD) throw Failure(L"数据文件过大", E_BOUNDS);
    const HANDLE file = CreateFileW(staging.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) throw Failure(L"写入数据文件失败", HRESULT_FROM_WIN32(GetLastError()));
    DWORD written{};
    DWORD error = ERROR_SUCCESS;
    if (!WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr)) error = GetLastError();
    else if (written != bytes.size()) error = ERROR_WRITE_FAULT;
    else if (!FlushFileBuffers(file)) error = GetLastError();
    CloseHandle(file);
    if (error != ERROR_SUCCESS) throw Failure(L"保存数据文件失败", HRESULT_FROM_WIN32(error));
    CheckWin(MoveFileExW(staging.c_str(), destination.c_str(),
        MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH), L"更新数据文件失败");
}
}
