#ifndef ROMTESTSEDITOR_H
#define ROMTESTSEDITOR_H

// Graphical editor of tests\romtests.json (the ROM regression tests run by run_tests.ps1).
// File menu -> "Edit ROM tests...". Header only: main.cpp calls romTestsEditor::draw() every frame while it is open.
//
// - global settings: ROM directory and the defaults (frames, checkpoints, joypad input) of the tests
// - one entry per test: name, ROM (with a file browser, "archive.7z|entry" for ROMs inside an archive), note,
//   "full" flag (only run by run_tests.ps1 -Full) and optional overrides of frames / checkpoints / input
// - the joypad input is edited as a list of button presses, the checkpoints as a list of frames
// - problems are shown in red (empty or duplicate names, missing ROM files, checkpoints after the last frame...)
// - Save writes the file (the previous one is kept as romtests.json.bak). Unknown keys of the file are preserved

#include "imgui.h"
#include "imfilebrowser.h"
#include "guiUtils.h"
#include "romArchive.h"
#include "json.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

class romTestsEditor
{
private:

	using ojson = nlohmann::ordered_json;

	struct inputEvent
	{
		int frame = 0;
		std::string button = "start";
		int length = 4;
	};

	struct testEntry
	{
		std::string name;
		std::string rom;
		std::string note;
		bool full = false;
		bool zeroRam = false;            // power-on RAM: zeros instead of random bytes
		bool hasFrames = false;
		int frames = 1200;
		bool hasCheckpoints = false;
		std::string checkpoints;
		bool hasInput = false;
		std::string input;
		ojson extra = ojson::object();   // keys this editor doesn't know: written back as they are
		bool romExists = true;
	};

	// file
	std::string filePath = "tests\\romtests.json";
	bool loaded = false;
	bool dirty = false;
	std::string message;
	bool messageIsError = false;

	// content
	std::string romDir;
	int defaultFrames = 1200;
	std::string defaultCheckpoints = "300, 600, 1200";
	std::string defaultInput;
	ojson extraTop = ojson::object();
	std::vector<testEntry> tests;

	// ui state
	int selected = -1;
	char filter[128] = "";
	bool showFullTests = true;
	bool showNormalTests = true;
	enum browseTarget { BROWSE_NONE, BROWSE_ROMDIR, BROWSE_ROM };
	browseTarget browsing = BROWSE_NONE;
	ImGui::FileBrowser romBrowser{ 0 };
	ImGui::FileBrowser dirBrowser{ ImGuiFileBrowserFlags_SelectDirectory };
	bool browsersInited = false;
	bool confirmDelete = false;
	bool confirmReload = false;

	static const char* buttonNames(int i)
	{
		static const char* names[] = { "up", "down", "left", "right", "a", "b", "x", "y", "l", "r", "start", "select" };
		return names[i];
	}
	static const int buttonCount = 12;

	// ---------------------------------------------------------------- text helpers

	static bool inputText(const char* label, std::string& s, ImGuiInputTextFlags flags = 0)
	{
		flags |= ImGuiInputTextFlags_CallbackResize;
		return ImGui::InputText(label, s.data(), s.capacity() + 1, flags, [](ImGuiInputTextCallbackData* data) -> int
		{
			if (data->EventFlag == ImGuiInputTextFlags_CallbackResize)
			{
				std::string* str = (std::string*)data->UserData;
				str->resize(data->BufTextLen);
				data->Buf = str->data();
			}
			return 0;
		}, &s);
	}

	static std::string trim(const std::string& s)
	{
		size_t a = s.find_first_not_of(" \t\r\n");
		if (a == std::string::npos) return "";
		size_t b = s.find_last_not_of(" \t\r\n");
		return s.substr(a, b - a + 1);
	}

	static std::vector<std::string> split(const std::string& s, char sep)
	{
		std::vector<std::string> out;
		std::string cur;
		std::stringstream ss(s);
		while (std::getline(ss, cur, sep)) out.push_back(trim(cur));
		return out;
	}

	static bool parseInt(const std::string& s, int& v)
	{
		if (s.empty()) return false;
		for (size_t i = 0; i < s.size(); i++) if (!isdigit((unsigned char)s[i])) return false;
		v = atoi(s.c_str());
		return true;
	}

	// "300, 600, 1200" <-> frames
	static bool parseCheckpoints(const std::string& s, std::vector<int>& out)
	{
		out.clear();
		for (auto& p : split(s, ','))
		{
			if (p.empty()) continue;
			int v;
			if (!parseInt(p, v)) return false;
			out.push_back(v);
		}
		return true;
	}

	static std::string joinCheckpoints(const std::vector<int>& v)
	{
		std::string s;
		for (size_t i = 0; i < v.size(); i++) s += (i ? ", " : "") + std::to_string(v[i]);
		return s;
	}

	// "650:start:4,800:start:4" <-> events
	static bool parseInput(const std::string& s, std::vector<inputEvent>& out)
	{
		out.clear();
		if (trim(s).empty()) return true;
		for (auto& e : split(s, ','))
		{
			auto parts = split(e, ':');
			inputEvent ev;
			if (parts.size() != 3 || !parseInt(parts[0], ev.frame) || !parseInt(parts[2], ev.length)) return false;
			ev.button = parts[1];
			bool known = false;
			for (int i = 0; i < buttonCount; i++) if (ev.button == buttonNames(i)) known = true;
			if (!known) return false;
			out.push_back(ev);
		}
		return true;
	}

	static std::string joinInput(const std::vector<inputEvent>& v)
	{
		std::string s;
		for (size_t i = 0; i < v.size(); i++) s += (i ? "," : "") + std::to_string(v[i].frame) + ":" + v[i].button + ":" + std::to_string(v[i].length);
		return s;
	}

	// ---------------------------------------------------------------- file

	static std::string jsonString(const std::string& s) { return ojson(s).dump(); }

	void checkRom(testEntry& t) const
	{
		std::string rom = t.rom.substr(0, t.rom.find('|'));
		if (rom.empty()) { t.romExists = false; return; }
		std::filesystem::path p(rom);
		if (p.is_relative()) p = std::filesystem::path(romDir) / p;
		std::error_code ec;
		t.romExists = std::filesystem::exists(p, ec);
	}

	void checkAllRoms()
	{
		for (auto& t : tests) checkRom(t);
	}

	void setMessage(const std::string& m, bool error)
	{
		message = m;
		messageIsError = error;
	}

	bool load()
	{
		std::ifstream f(filePath, std::ios::binary);
		if (!f.is_open()) f.open("..\\" + filePath, std::ios::binary); // started from the Release folder
		if (!f.is_open())
		{
			setMessage("Cannot open " + filePath + " (the program must run from the project folder)", true);
			return false;
		}

		ojson j;
		try
		{
			j = ojson::parse(f);
		}
		catch (const std::exception& e)
		{
			setMessage(std::string("Invalid JSON: ") + e.what(), true);
			return false;
		}

		romDir = j.value("romDir", "");
		defaultFrames = 1200;
		defaultCheckpoints = "300, 600, 1200";
		defaultInput.clear();
		extraTop = ojson::object();
		tests.clear();

		if (j.contains("defaults") && j["defaults"].is_object())
		{
			const ojson& d = j["defaults"];
			if (d.contains("frames")) defaultFrames = d["frames"].get<int>();
			if (d.contains("checkpoints") && d["checkpoints"].is_array())
			{
				std::vector<int> v;
				for (auto& c : d["checkpoints"]) v.push_back(c.get<int>());
				defaultCheckpoints = joinCheckpoints(v);
			}
			if (d.contains("input")) defaultInput = d["input"].get<std::string>();
		}

		for (auto it = j.begin(); it != j.end(); ++it)
		{
			if (it.key() != "romDir" && it.key() != "defaults" && it.key() != "tests") extraTop[it.key()] = it.value();
		}

		if (j.contains("tests") && j["tests"].is_array())
		{
			for (auto& jt : j["tests"])
			{
				testEntry t;
				for (auto it = jt.begin(); it != jt.end(); ++it)
				{
					const std::string& k = it.key();
					const ojson& v = it.value();
					if (k == "name") t.name = v.get<std::string>();
					else if (k == "rom") t.rom = v.get<std::string>();
					else if (k == "note") t.note = v.get<std::string>();
					else if (k == "full") t.full = v.get<bool>();
					else if (k == "zeroRam") t.zeroRam = v.get<bool>();
					else if (k == "frames") { t.hasFrames = true; t.frames = v.get<int>(); }
					else if (k == "checkpoints" && v.is_array())
					{
						t.hasCheckpoints = true;
						std::vector<int> c;
						for (auto& x : v) c.push_back(x.get<int>());
						t.checkpoints = joinCheckpoints(c);
					}
					else if (k == "input") { t.hasInput = true; t.input = v.get<std::string>(); }
					else t.extra[k] = v;
				}
				tests.push_back(t);
			}
		}

		checkAllRoms();
		selected = tests.empty() ? -1 : 0;
		dirty = false;
		loaded = true;
		setMessage("Loaded " + std::to_string(tests.size()) + " tests", false);
		return true;
	}

	// "[ 300, 600, 1200 ]" like the hand written file
	static std::string checkpointsJson(const std::string& s)
	{
		std::vector<int> v;
		parseCheckpoints(s, v);
		return v.empty() ? "[]" : "[ " + joinCheckpoints(v) + " ]";
	}

	// one line per test, like the hand written file
	std::string serialize() const
	{
		std::string out = "{\n";
		out += "  \"romDir\": " + jsonString(romDir) + ",\n";
		out += "  \"defaults\": { \"frames\": " + std::to_string(defaultFrames) + ", \"checkpoints\": " + checkpointsJson(defaultCheckpoints) + ", \"input\": " + jsonString(defaultInput) + " },\n";
		for (auto it = extraTop.begin(); it != extraTop.end(); ++it) out += "  " + jsonString(it.key()) + ": " + it.value().dump() + ",\n";
		out += "  \"tests\": [\n";
		for (size_t i = 0; i < tests.size(); i++)
		{
			const testEntry& t = tests[i];
			std::string line = "{ \"name\": " + jsonString(t.name) + ", \"rom\": " + jsonString(t.rom);
			if (!t.note.empty()) line += ", \"note\": " + jsonString(t.note);
			if (t.hasFrames) line += ", \"frames\": " + std::to_string(t.frames);
			if (t.hasCheckpoints) line += ", \"checkpoints\": " + checkpointsJson(t.checkpoints);
			if (t.hasInput) line += ", \"input\": " + jsonString(t.input);
			if (t.zeroRam) line += ", \"zeroRam\": true";
			if (t.full) line += ", \"full\": true";
			for (auto it = t.extra.begin(); it != t.extra.end(); ++it) line += ", " + jsonString(it.key()) + ": " + it.value().dump();
			line += " }";
			out += "    " + line + (i + 1 < tests.size() ? "," : "") + "\n";
		}
		out += "  ]\n}\n";
		return out;
	}

	bool hasErrors() const
	{
		for (size_t i = 0; i < tests.size(); i++) if (!testProblem(i).empty()) return true;
		return false;
	}

	bool save()
	{
		// a wrong file would break run_tests.ps1: check that what is written parses back
		const std::string text = serialize();
		try { (void)ojson::parse(text); }
		catch (const std::exception& e) { setMessage(std::string("Not saved, internal error: ") + e.what(), true); return false; }

		std::string path = filePath;
		if (!std::filesystem::exists(path) && std::filesystem::exists("..\\" + filePath)) path = "..\\" + filePath;

		std::error_code ec;
		if (std::filesystem::exists(path, ec)) std::filesystem::copy_file(path, path + ".bak", std::filesystem::copy_options::overwrite_existing, ec);

		std::ofstream f(path, std::ios::binary | std::ios::trunc);
		if (!f.is_open()) { setMessage("Cannot write " + path, true); return false; }
		f << text;
		f.close();
		if (!f) { setMessage("Error writing " + path, true); return false; }

		dirty = false;
		setMessage("Saved " + std::to_string(tests.size()) + " tests to " + path + " (previous file: " + path + ".bak)", false);
		return true;
	}

	// ---------------------------------------------------------------- validation

	// empty if the test is fine
	std::string testProblem(size_t index) const
	{
		const testEntry& t = tests[index];
		if (t.name.empty()) return "the name is empty";
		for (size_t i = 0; i < tests.size(); i++) if (i != index && tests[i].name == t.name) return "the name is used by another test";
		if (t.rom.empty()) return "the ROM is empty";
		if (t.hasCheckpoints)
		{
			std::vector<int> v;
			if (!parseCheckpoints(t.checkpoints, v)) return "the checkpoints are not numbers";
			const int frames = t.hasFrames ? t.frames : defaultFrames;
			for (int c : v) if (c > frames) return "a checkpoint is after the last frame";
		}
		if (t.hasInput)
		{
			std::vector<inputEvent> ev;
			if (!parseInput(t.input, ev)) return "the input is not valid";
		}
		return "";
	}

	// ---------------------------------------------------------------- widgets

	// list of frames: each one editable, with a button to remove it and one to add
	bool checkpointsEditor(const char* id, std::string& s, int lastFrame)
	{
		ImGui::PushID(id);
		bool changed = false;
		std::vector<int> v;
		if (!parseCheckpoints(s, v))
		{
			ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "Not a list of numbers:");
			ImGui::SetNextItemWidth(-1);
			changed |= inputText("##raw", s);
			if (ImGui::Button("Reset")) { s = "300, 600, 1200"; changed = true; }
			ImGui::PopID();
			return changed;
		}

		int removeAt = -1;
		for (size_t i = 0; i < v.size(); i++)
		{
			ImGui::PushID((int)i);
			ImGui::SetNextItemWidth(110);
			if (ImGui::InputInt("##cp", &v[i], 10, 100)) { v[i] = (std::max)(1, v[i]); changed = true; }
			if (v[i] > lastFrame)
			{
				ImGui::SameLine();
				ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "after the last frame");
			}
			ImGui::SameLine();
			if (ImGui::SmallButton("x")) removeAt = (int)i;
			ImGui::PopID();
		}
		if (removeAt >= 0) { v.erase(v.begin() + removeAt); changed = true; }
		if (ImGui::SmallButton("+ checkpoint"))
		{
			v.push_back(v.empty() ? 300 : v.back() + 300);
			changed = true;
		}
		ImGui::SameLine();
		if (ImGui::SmallButton("sort") && !v.empty()) { std::sort(v.begin(), v.end()); changed = true; }
		if (changed) s = joinCheckpoints(v);
		ImGui::PopID();
		return changed;
	}

	// table of button presses: at frame N the button is pressed for L frames
	bool inputEditor(const char* id, std::string& s)
	{
		ImGui::PushID(id);
		bool changed = false;
		std::vector<inputEvent> v;
		if (!parseInput(s, v))
		{
			ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "Not valid (frame:button:length,...):");
			ImGui::SetNextItemWidth(-1);
			changed |= inputText("##raw", s);
			if (ImGui::Button("Clear")) { s.clear(); changed = true; }
			ImGui::PopID();
			return changed;
		}

		int removeAt = -1;
		if (!v.empty() && ImGui::BeginTable("##ev", 4, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders))
		{
			ImGui::TableSetupColumn("Frame");
			ImGui::TableSetupColumn("Button");
			ImGui::TableSetupColumn("Held for (frames)");
			ImGui::TableSetupColumn("");
			ImGui::TableHeadersRow();
			for (size_t i = 0; i < v.size(); i++)
			{
				ImGui::PushID((int)i);
				ImGui::TableNextRow();
				ImGui::TableSetColumnIndex(0);
				ImGui::SetNextItemWidth(110);
				if (ImGui::InputInt("##f", &v[i].frame, 10, 100)) { v[i].frame = (std::max)(1, v[i].frame); changed = true; }
				ImGui::TableSetColumnIndex(1);
				ImGui::SetNextItemWidth(90);
				int cur = 0;
				for (int b = 0; b < buttonCount; b++) if (v[i].button == buttonNames(b)) cur = b;
				if (ImGui::BeginCombo("##b", buttonNames(cur)))
				{
					for (int b = 0; b < buttonCount; b++)
					{
						if (ImGui::Selectable(buttonNames(b), b == cur)) { v[i].button = buttonNames(b); changed = true; }
					}
					ImGui::EndCombo();
				}
				ImGui::TableSetColumnIndex(2);
				ImGui::SetNextItemWidth(110);
				if (ImGui::InputInt("##l", &v[i].length, 1, 10)) { v[i].length = (std::max)(1, v[i].length); changed = true; }
				ImGui::TableSetColumnIndex(3);
				if (ImGui::SmallButton("x")) removeAt = (int)i;
				ImGui::PopID();
			}
			ImGui::EndTable();
		}
		if (removeAt >= 0) { v.erase(v.begin() + removeAt); changed = true; }
		if (ImGui::SmallButton("+ button press"))
		{
			inputEvent e;
			e.frame = v.empty() ? 650 : v.back().frame + 150;
			v.push_back(e);
			changed = true;
		}
		ImGui::SameLine();
		if (ImGui::SmallButton("sort by frame") && !v.empty())
		{
			std::stable_sort(v.begin(), v.end(), [](const inputEvent& a, const inputEvent& b) { return a.frame < b.frame; });
			changed = true;
		}
		if (changed) s = joinInput(v);
		ImGui::PopID();
		return changed;
	}

	void initBrowsers()
	{
		if (browsersInited) return;
		browsersInited = true;

		romBrowser.SetTitle("Choose the ROM of the test");
		romBrowser.SetTypeFilters({ ".smc", ".sfc", ".zip", ".7z" });
		romBrowser.SetHiddenDirExtensions({ ".szsnes" });
		// double-clicking a .zip/.7z shows the ROMs inside it: the test then uses "archive.7z|entry"
		romBrowser.SetArchiveLister({ ".zip", ".7z" }, [](const std::filesystem::path& archive, std::vector<std::string>& entries)
		{
			std::vector<std::string> allEntries;
			std::string errorMsg;
			if (!listArchiveEntries(archive.string(), allEntries, errorMsg)) return false;
			entries.clear();
			for (auto& e : allEntries) if (isRomFileName(e)) entries.push_back(e);
			if (entries.empty()) entries = allEntries;
			return true;
		});
		dirBrowser.SetTitle("Choose the ROM directory");
	}

	static std::string slug(const std::string& fileName)
	{
		std::string s;
		for (char c : std::filesystem::path(fileName).stem().string())
		{
			if (isalnum((unsigned char)c)) s += (char)tolower((unsigned char)c);
			else if (!s.empty() && s.back() != '-') s += '-';
		}
		while (!s.empty() && s.back() == '-') s.pop_back();
		return s;
	}

	// the ROM path as written in the file: relative to romDir if the ROM is inside it
	std::string romForFile(const std::filesystem::path& chosen, const std::string& archiveEntry) const
	{
		std::string p = chosen.generic_string();
		if (!romDir.empty())
		{
			std::error_code ec;
			std::filesystem::path rel = std::filesystem::relative(chosen, std::filesystem::path(romDir), ec);
			if (!ec && !rel.empty() && rel.native().compare(0, 2, L"..") != 0) p = rel.generic_string();
		}
		if (!archiveEntry.empty()) p += "|" + archiveEntry;
		return p;
	}

	void handleBrowsers()
	{
		romBrowser.Display();
		dirBrowser.Display();

		if (dirBrowser.HasSelected())
		{
			romDir = dirBrowser.GetSelected().generic_string();
			dirBrowser.ClearSelected();
			checkAllRoms();
			dirty = true;
		}
		if (romBrowser.HasSelected())
		{
			const std::string archiveEntry = romBrowser.GetSelectedArchiveEntry();
			const std::string rom = romForFile(romBrowser.GetSelected(), archiveEntry);
			romBrowser.ClearSelected();
			if (selected >= 0 && selected < (int)tests.size())
			{
				testEntry& t = tests[selected];
				t.rom = rom;
				if (t.name.empty()) t.name = slug(archiveEntry.empty() ? rom : archiveEntry);
				checkRom(t);
				dirty = true;
			}
		}
	}

	bool matchesFilter(const testEntry& t) const
	{
		if (t.full && !showFullTests) return false;
		if (!t.full && !showNormalTests) return false;
		if (!filter[0]) return true;
		std::string f = filter;
		std::transform(f.begin(), f.end(), f.begin(), [](unsigned char c) { return (char)tolower(c); });
		auto has = [&](const std::string& s)
		{
			std::string l = s;
			std::transform(l.begin(), l.end(), l.begin(), [](unsigned char c) { return (char)tolower(c); });
			return l.find(f) != std::string::npos;
		};
		return has(t.name) || has(t.rom) || has(t.note);
	}

	void drawGlobalSettings()
	{
		if (!ImGui::CollapsingHeader("Global settings", ImGuiTreeNodeFlags_DefaultOpen)) return;

		ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 90);
		if (inputText("##romDir", romDir)) { checkAllRoms(); dirty = true; }
		ImGui::SameLine();
		if (ImGui::Button("Browse...##dir"))
		{
			browsing = BROWSE_ROMDIR;
			if (std::filesystem::exists(romDir)) dirBrowser.SetPwd(romDir);
			dirBrowser.Open();
		}
		ImGui::SameLine();
		ImGui::TextUnformatted("ROM directory");
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("The ROM of a test is relative to this directory");

		ImGui::TextUnformatted("Defaults, for the tests that don't override them:");
		ImGui::SetNextItemWidth(130);
		if (ImGui::InputInt("Frames to run", &defaultFrames, 100, 1000)) { defaultFrames = (std::max)(1, defaultFrames); dirty = true; }
		if (ImGui::TreeNode("Default checkpoints (video and audio hash recorded at these frames)"))
		{
			if (checkpointsEditor("defcp", defaultCheckpoints, defaultFrames)) dirty = true;
			ImGui::TreePop();
		}
		if (ImGui::TreeNode("Default joypad input"))
		{
			if (inputEditor("definput", defaultInput)) dirty = true;
			ImGui::TreePop();
		}
	}

	void drawTestList(float width)
	{
		ImGui::BeginChild("##list", ImVec2(width, 0), true);

		ImGui::SetNextItemWidth(-1);
		ImGui::InputTextWithHint("##filter", "filter by name, ROM or note", filter, sizeof(filter));
		ImGui::Checkbox("normal", &showNormalTests);
		ImGui::SameLine();
		ImGui::Checkbox("full", &showFullTests);

		if (ImGui::BeginTable("##tests", 3, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV, ImVec2(0, -ImGui::GetFrameHeightWithSpacing())))
		{
			ImGui::TableSetupScrollFreeze(0, 1);
			ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthFixed, 150.0f);
			ImGui::TableSetupColumn("ROM", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableSetupColumn("Full", ImGuiTableColumnFlags_WidthFixed, 34.0f);
			ImGui::TableHeadersRow();

			for (int i = 0; i < (int)tests.size(); i++)
			{
				const testEntry& t = tests[i];
				if (!matchesFilter(t) && i != selected) continue;
				const bool bad = !testProblem(i).empty() || !t.romExists;

				ImGui::PushID(i);
				ImGui::TableNextRow();
				if (bad) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0.45f, 0.4f, 1));
				ImGui::TableSetColumnIndex(0);
				if (ImGui::Selectable(t.name.empty() ? "(no name)" : t.name.c_str(), selected == i, ImGuiSelectableFlags_SpanAllColumns))
				{
					selected = i;
				}
				ImGui::TableSetColumnIndex(1);
				ImGui::TextUnformatted(t.rom.c_str());
				ImGui::TableSetColumnIndex(2);
				ImGui::TextUnformatted(t.full ? "yes" : "");
				if (bad) ImGui::PopStyleColor();
				ImGui::PopID();
			}
			ImGui::EndTable();
		}

		if (ImGui::Button("Add"))
		{
			testEntry t;
			if (selected >= 0)
			{
				t.full = tests[selected].full;
			}
			tests.insert(tests.begin() + (selected >= 0 ? selected + 1 : (int)tests.size()), t);
			selected = selected >= 0 ? selected + 1 : (int)tests.size() - 1;
			filter[0] = 0;
			dirty = true;
		}
		ImGui::SameLine();
		const bool hasSel = selected >= 0 && selected < (int)tests.size();
		if (!hasSel) ImGui::BeginDisabled();
		if (ImGui::Button("Duplicate"))
		{
			testEntry t = tests[selected];
			t.name += "-copy";
			tests.insert(tests.begin() + selected + 1, t);
			selected++;
			dirty = true;
		}
		ImGui::SameLine();
		if (ImGui::Button("Delete")) confirmDelete = true;
		ImGui::SameLine();
		if (ImGui::ArrowButton("##up", ImGuiDir_Up) && selected > 0)
		{
			std::swap(tests[selected], tests[selected - 1]);
			selected--;
			dirty = true;
		}
		ImGui::SameLine();
		if (ImGui::ArrowButton("##down", ImGuiDir_Down) && selected + 1 < (int)tests.size())
		{
			std::swap(tests[selected], tests[selected + 1]);
			selected++;
			dirty = true;
		}
		if (!hasSel) ImGui::EndDisabled();

		ImGui::EndChild();
	}

	void drawTestDetails()
	{
		ImGui::BeginChild("##details", ImVec2(0, 0), true);
		if (selected < 0 || selected >= (int)tests.size())
		{
			ImGui::TextDisabled("No test selected");
			ImGui::EndChild();
			return;
		}

		testEntry& t = tests[selected];
		ImGui::PushID(selected);

		const std::string problem = testProblem(selected);
		if (!problem.empty()) ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "Problem: %s", problem.c_str());
		else if (!t.romExists) ImGui::TextColored(ImVec4(1, 0.7f, 0.3f, 1), "The ROM file doesn't exist in the ROM directory");

		ImGui::SetNextItemWidth(-1);
		if (inputText("Name", t.name)) dirty = true;

		const float browseWidth = 90.0f;
		ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - browseWidth - ImGui::CalcTextSize("ROM").x - ImGui::GetStyle().ItemSpacing.x * 2);
		if (inputText("ROM", t.rom)) { checkRom(t); dirty = true; }
		ImGui::SameLine();
		if (ImGui::Button("Browse...", ImVec2(browseWidth, 0)))
		{
			browsing = BROWSE_ROM;
			if (!romDir.empty() && std::filesystem::exists(romDir)) romBrowser.SetPwd(romDir);
			romBrowser.Open();
		}
		if (ImGui::IsItemHovered()) ImGui::SetTooltip("A ROM inside a .zip/.7z is written \"archive.7z|file.smc\" (double-click the archive)");

		ImGui::SetNextItemWidth(-1);
		if (inputText("Note", t.note)) dirty = true;
		if (ImGui::Checkbox("Full test (only run with run_tests.ps1 -Full)", &t.full)) dirty = true;
		if (ImGui::Checkbox("Power-on RAM filled with zeros (default: random bytes)", &t.zeroRam)) dirty = true;

		ImGui::Separator();
		ImGui::TextUnformatted("Overrides of the defaults");

		if (ImGui::Checkbox("Frames", &t.hasFrames)) { if (t.hasFrames) t.frames = defaultFrames; dirty = true; }
		if (t.hasFrames)
		{
			ImGui::SameLine();
			ImGui::SetNextItemWidth(130);
			if (ImGui::InputInt("##frames", &t.frames, 100, 1000)) { t.frames = (std::max)(1, t.frames); dirty = true; }
		}
		else
		{
			ImGui::SameLine();
			ImGui::TextDisabled("(default: %d)", defaultFrames);
		}

		if (ImGui::Checkbox("Checkpoints", &t.hasCheckpoints)) { if (t.hasCheckpoints) t.checkpoints = defaultCheckpoints; dirty = true; }
		if (t.hasCheckpoints)
		{
			if (checkpointsEditor("cp", t.checkpoints, t.hasFrames ? t.frames : defaultFrames)) dirty = true;
		}
		else
		{
			ImGui::SameLine();
			ImGui::TextDisabled("(default: %s)", defaultCheckpoints.c_str());
		}

		if (ImGui::Checkbox("Joypad input", &t.hasInput)) { if (t.hasInput) t.input = defaultInput; dirty = true; }
		if (t.hasInput)
		{
			if (inputEditor("in", t.input)) dirty = true;
		}
		else
		{
			ImGui::SameLine();
			ImGui::TextDisabled("(default input)");
		}

		if (!t.extra.empty())
		{
			ImGui::Separator();
			ImGui::TextDisabled("Other keys kept as they are: %s", t.extra.dump().c_str());
		}

		ImGui::PopID();
		ImGui::EndChild();
	}

public:

	// shows the window, "open" is cleared by its close button
	void draw(bool& open)
	{
		if (!open) return;

		if (!loaded && message.empty()) load();

		ImGui::SetNextWindowSize(ImVec2(1050, 640), ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowPos(ImVec2(80, 60), ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowBgAlpha(1.0f);   // opaque, as the other tool windows
		bool visible = ImGui::Begin("ROM tests editor", &open, ImGuiWindowFlags_MenuBar | (dirty ? ImGuiWindowFlags_UnsavedDocument : 0));
		if (!visible)
		{
			ImGui::End();
			return;
		}

		initBrowsers();

		if (ImGui::BeginMenuBar())
		{
			if (ImGui::MenuItem("Save", "Ctrl+S", false, loaded && dirty)) save();
			if (ImGui::MenuItem("Reload from disk", nullptr, false, true))
			{
				if (dirty) confirmReload = true;
				else load();
			}
			if (ImGui::MenuItem("Check ROM files", nullptr, false, loaded))
			{
				checkAllRoms();
				int missing = 0;
				for (auto& t : tests) if (!t.romExists) missing++;
				setMessage(std::to_string(missing) + " ROM file(s) missing", missing > 0);
			}
			ImGui::EndMenuBar();
		}

		if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false) && loaded && dirty) save();

		ImGui::TextDisabled("%s", filePath.c_str());
		ImGui::SameLine();
		if (dirty) ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "  * unsaved changes");
		if (!message.empty())
		{
			ImGui::SameLine();
			ImGui::TextColored(messageIsError ? ImVec4(1, 0.4f, 0.4f, 1) : ImVec4(0.5f, 0.9f, 0.5f, 1), "  %s", message.c_str());
		}

		if (loaded)
		{
			drawGlobalSettings();
			ImGui::Separator();

			const float listWidth = ImGui::GetContentRegionAvail().x * 0.45f;
			drawTestList(listWidth);
			ImGui::SameLine();
			drawTestDetails();

			// bottom bar buttons live in the window menu; the save button is also here for visibility
		}

		if (confirmDelete) { ImGui::OpenPopup("Delete test?"); confirmDelete = false; }
		ImGui::SetNextWindowBgAlpha(1.0f);
		centerNextWindow();
		if (ImGui::BeginPopupModal("Delete test?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
		{
			if (selected >= 0 && selected < (int)tests.size()) ImGui::Text("Delete \"%s\"?", tests[selected].name.c_str());
			centerButtonRow(2, 100);
			if (ImGui::Button("Delete", ImVec2(100, 0)))
			{
				if (selected >= 0 && selected < (int)tests.size())
				{
					tests.erase(tests.begin() + selected);
					if (selected >= (int)tests.size()) selected = (int)tests.size() - 1;
					dirty = true;
				}
				ImGui::CloseCurrentPopup();
			}
			ImGui::SameLine();
			if (ImGui::Button("Cancel", ImVec2(100, 0))) ImGui::CloseCurrentPopup();
			ImGui::EndPopup();
		}

		if (confirmReload) { ImGui::OpenPopup("Discard changes?"); confirmReload = false; }
		ImGui::SetNextWindowBgAlpha(1.0f);
		centerNextWindow();
		if (ImGui::BeginPopupModal("Discard changes?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
		{
			ImGui::TextUnformatted("Reload the file and lose the unsaved changes?");
			centerButtonRow(2, 100);
			if (ImGui::Button("Reload", ImVec2(100, 0))) { load(); ImGui::CloseCurrentPopup(); }
			ImGui::SameLine();
			if (ImGui::Button("Cancel", ImVec2(100, 0))) ImGui::CloseCurrentPopup();
			ImGui::EndPopup();
		}

		handleBrowsers();

		// save button, always visible at the bottom
		if (loaded)
		{
			ImGui::Separator();
			if (!dirty) ImGui::BeginDisabled();
			if (ImGui::Button("Save", ImVec2(120, 0))) save();
			if (!dirty) ImGui::EndDisabled();
			if (hasErrors())
			{
				ImGui::SameLine();
				ImGui::TextColored(ImVec4(1, 0.7f, 0.3f, 1), "Some tests have problems (in red): run_tests.ps1 may fail on them");
			}
		}

		ImGui::End();
	}
};

#endif
