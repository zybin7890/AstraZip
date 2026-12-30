#pragma once

#include "archive.h"
#include "design.h"

#include <optional>

namespace az
{
void configure ( Engine& engine, const Options& options );
bool runJob (
    QWidget*                               parent,
    Options&                               options,
    const QString&                         title,
    const std::function<void ( Engine& )>& task,
    QString*                               password = nullptr,
    bool                                   canPause = false
);
std::optional<QString> promptPassword (
    QWidget*       parent,
    bool           repeat,
    const QString& message,
    const QString& initial = {}
);
void showPasswords ( QWidget* parent, QString* choice = nullptr );
} // namespace az
