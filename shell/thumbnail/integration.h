#pragma once
namespace AstraThumbnail
{
enum class Format
{
    Zip,
    Cbz
};
enum class State
{
    Off,
    Owned,
    Conflict,
    Unavailable
};
enum class Result
{
    Ok,
    Conflict,
    Failed
};
State  state ( Format format );
Result setEnabled ( Format format, bool enabled );
} // namespace AstraThumbnail
