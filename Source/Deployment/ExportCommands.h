#pragma once

#include "Exporter.h"

namespace ce::deployment
{
bool IsExportCommand(const juce::ArgumentList&);
int RunExportCommand(const juce::ArgumentList&);
bool InstallExportDemo(creation::assets::ProjectSession&,project::GameDocumentInfo&,project::SceneDocumentInfo&,juce::String&);
void ShowExportDialog(creation::assets::ProjectSession,project::GameDocumentInfo);
}
