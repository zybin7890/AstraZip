#pragma once
class QWidget;
class QString;

namespace AstraUpdates
{
void check ( QWidget* owner, bool includePreview );
void onLaunch ( QWidget* owner, const QString& configFile );
} // namespace AstraUpdates
