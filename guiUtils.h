#ifndef GUIUTILS_H
#define GUIUTILS_H

#include "imgui.h"

// moves the cursor so that a row of "count" buttons "width" wide (on the same line, default spacing) is centered in
// the window: used by the message boxes
inline void centerButtonRow(int count, float width)
{
	const float rowWidth = (count * width) + ((count - 1) * ImGui::GetStyle().ItemSpacing.x);
	const float offset = (ImGui::GetContentRegionAvail().x - rowWidth) * 0.5f;
	if (offset > 0.0f) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + offset);
}

// the next window (a message box) appears in the center of the main window
inline void centerNextWindow()
{
	ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
}

#endif
