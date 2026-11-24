// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Rollback/Challenges.h"
#include "Rollback/BootShortcut.h"
#include "Rollback/Rollback.h"
#include "SIO/Pad/PadTypes.h"

#include "Config.h"
#include "GS/GS.h"
#include "ImGui/ImGuiManager.h"
#include "Memory.h"

#include "common/Console.h"
#include "common/Error.h"
#include "common/FileSystem.h"
#include "common/Path.h"
#include "common/StringUtil.h"
#include "common/YAML.h"

#include "fmt/format.h"
#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <optional>

namespace Challenges
{
	// ---- Game facts (Fate/unlimited codes, SLPM-55108) ----
	static constexpr u32 GAME_MODE = 0x51d894;      // 8 = mission mode
	static constexpr u32 GAME_FLAGS = 0x51d890;     // bit 0x10: the fight runs (not the intro text)
	static constexpr u32 COND0 = 0x51d9e8;          // first condition of group 0: flags (bit 0 = done)
	static constexpr u32 COND0_CHECK = COND0 + 8;   // check function; 0x37b500 = Combination
	static constexpr u32 COMBINATION_CHECK = 0x37b500;
	static constexpr u32 PROGRESS = 0x51d9b4;       // matching steps of the current combo

	// Step routine (re/mission/mission_stub.py in the project notes): the step setter jumps to it; with the
	// flag set it copies the custom steps into the condition on index 0 and ignores the script's values.
	static constexpr u32 SETTER = 0x37c9b0;
	static constexpr u32 FLAG = 0xff400;
	static constexpr u32 STEPS = 0xff404;
	static constexpr u32 STUB = 0xff480;
	static constexpr u32 SETTER_ORIGINAL[2] = {0x10800009, 0x00000000};
	static constexpr u32 SETTER_PATCH[2] = {0x0803fd20, 0x00000000}; // j 0xff480; nop
	static constexpr u32 STUB_CODE[] = {0x1080000E, 0x3C080010, 0x8D09F400, 0x1120000D, 0x00000000, 0x14A00009,
		0x250AF404, 0x248B0014, 0x240C0018, 0x8D4D0000, 0xAD6D0000, 0x254A0004, 0x258CFFFF, 0x1580FFFB, 0x256B0004,
		0x03E00008, 0x00000000, 0x04A0FFFD, 0x28A90018, 0x1120FFFB, 0x00054880, 0x01244821, 0x03E00008, 0xAD260014};

	// Character select grid: the cursor starts on Saber (top row, column 3); column 4 of the top row is
	// "random" and skipped by the cursor.
	static const std::vector<Character> s_characters = {{"Saber", 0, 3, 1}, {"Archer", 0, 5, 2}, {"Lancer", 1, 2, 3},
		{"Rider", 0, 1, 4}, {"Berserker", 0, 2, 5}, {"Caster", 0, 6, 6}, {"Assassin", 1, 6, 7}, {"Gilgamesh", 0, 7, 8},
		{"Shirou", 1, 3, 9}, {"Rin", 1, 5, 10}, {"Sakura", 1, 1, 11}, {"Kirei", 1, 7, 12}, {"Luviagelita", 0, 8, 13},
		{"Saber Alter", 1, 0, 16}, {"Bazett", 0, 0, 17}, {"Leysritt", 1, 8, 18}, {"Kuzuki", 1, 4, 19}};

	static constexpr u32 SCENE = 0x51d898;          // 14 = mission select screen, 12 = mission
	static constexpr u32 CHARACTER = 0x51d8ec;      // character number on the mission select screen

	static constexpr struct
	{
		const char* alias;
		const char* name;
	} s_aliases[] = {{"rin tohsaka", "Rin"}, {"tohsaka", "Rin"}, {"shirou emiya", "Shirou"}, {"emiya", "Shirou"},
		{"luvia", "Luviagelita"}, {"luviagelita edelfelt", "Luviagelita"}, {"kirei kotomine", "Kirei"},
		{"kotomine", "Kirei"}, {"souichirou kuzuki", "Kuzuki"}, {"sakura matou", "Sakura"}, {"dark sakura", "Sakura"},
		{"bazett fraga mcremitz", "Bazett"}, {"saber alter", "Saber Alter"}, {"saberalter", "Saber Alter"},
		{"leysritt", "Leysritt"}, {"lysritt", "Leysritt"}, {"kojiro", "Assassin"}, {"sasaki kojiro", "Assassin"}};

	// Move IDs that are the same for every character (measured): used when a step has no id.
	static constexpr struct
	{
		const char* input;
		u32 id;
	} s_known_ids[] = {{"5M", 145}, {"5H", 146}, {"2M", 148}, {"2H", 149}, {"236L", 160}, {"236M", 161}};

	static std::mutex s_mutex;
	static bool s_pending_set = false;
	static Challenge s_pending;
	static bool s_installed = false; // the routine and steps are in the game (this boot)

	// Challenge mode (all guarded by s_mutex).
	static bool s_mode = false;
	static std::vector<Challenge> s_all;
	static std::string s_start_name;     // shown first, once
	static std::string s_start_character;
	static u32 s_list_character = 0;     // game character number s_list belongs to, 0 = none
	static std::vector<size_t> s_list;   // indices into s_all for the current character
	static size_t s_cursor = 0;
	static bool s_on_select = false;     // mission select screen seen in the last poll

	// Input state (CPU thread only).
	static bool s_injecting = false;
	static u16 s_prev_pressed = 0;
	static int s_sequence = -1; // frame of the start sequence (up, wait, circle), -1 = none

	static u32 ReadEE32(u32 addr)
	{
		u32 v = 0;
		if (eeMem && addr + 4 <= Ps2MemSize::MainRam)
			std::memcpy(&v, eeMem->Main + addr, sizeof(v));
		return v;
	}
} // namespace Challenges

const std::vector<Challenges::Character>& Challenges::Characters()
{
	return s_characters;
}

std::string Challenges::FindCharacter(std::string_view name)
{
	const std::string lower = StringUtil::toLower(StringUtil::StripWhitespace(name));
	for (const Character& c : s_characters)
	{
		if (StringUtil::toLower(c.name) == lower)
			return c.name;
	}
	for (const auto& a : s_aliases)
	{
		if (lower == a.alias)
			return a.name;
	}
	return {};
}

std::string Challenges::Folder()
{
	return Path::Combine(EmuFolders::AppRoot, "challenges");
}

bool Challenges::ParseInput(std::string_view input, Notation* out)
{
	Notation n;
	std::string s = StringUtil::toUpper(StringUtil::StripWhitespace(input));
	if (s.starts_with("J.") || s.starts_with("J"))
	{
		n.jump = true;
		s.erase(0, s.starts_with("J.") ? 2 : 1);
	}
	if (s.empty())
		return false;
	const char button = s.back();
	if (button != 'L' && button != 'M' && button != 'H')
		return false;
	n.button = button;
	s.pop_back();
	for (const char c : s)
	{
		if (c < '1' || c > '9')
			return false;
		if (c != '5')
			n.directions += c;
	}
	if (n.directions.size() > 6)
		return false;
	*out = std::move(n);
	return true;
}

std::vector<Challenges::Challenge> Challenges::LoadFolder(const std::string& folder, std::vector<std::string>* errors)
{
	std::vector<Challenge> result;
	FileSystem::FindResultsArray files;
	FileSystem::FindFiles(folder.c_str(), "*.yaml", FILESYSTEM_FIND_FILES | FILESYSTEM_FIND_SORT_BY_NAME, &files);
	for (const FILESYSTEM_FIND_DATA& fd : files)
	{
		const std::string file(Path::GetFileName(fd.FileName));
		auto problem = [&](const std::string& where, const std::string& what) {
			if (errors)
				errors->push_back(fmt::format("{}: {}{}", file, where.empty() ? "" : where + ": ", what));
		};
		const std::optional<std::string> text = FileSystem::ReadFileToString(fd.FileName.c_str());
		if (!text.has_value())
		{
			problem({}, "cannot read the file");
			continue;
		}
		Error error;
		std::optional<ryml::Tree> tree = ParseYAMLFromString(ryml::to_csubstr(*text), ryml::to_csubstr(file), &error);
		if (!tree.has_value())
		{
			problem({}, error.GetDescription());
			continue;
		}
		const ryml::ConstNodeRef root = tree->crootref();
		if (!root.is_map() || !root.has_child("characters") || !root["characters"].is_map())
		{
			problem({}, "expected 'characters:' with one entry per character");
			continue;
		}
		for (const ryml::ConstNodeRef chr : root["characters"].children())
		{
			const std::string chr_key(chr.key().str, chr.key().len);
			const std::string character = FindCharacter(chr_key);
			if (character.empty())
			{
				problem(chr_key, "unknown character");
				continue;
			}
			if (!chr.is_seq())
			{
				problem(chr_key, "expected a list of challenges (lines starting with '- name:')");
				continue;
			}
			int index = 0;
			for (const ryml::ConstNodeRef ch : chr.children())
			{
				index++;
				Challenge c;
				c.character = character;
				c.file = file;
				auto str = [&](const char* key) {
					if (!ch.is_map() || !ch.has_child(ryml::to_csubstr(key)) || !ch[ryml::to_csubstr(key)].has_val())
						return std::string();
					const ryml::csubstr v = ch[ryml::to_csubstr(key)].val();
					return std::string(v.str, v.len);
				};
				c.name = str("name");
				if (c.name.empty())
					c.name = fmt::format("Combo {}", index);
				const std::string where = fmt::format("{} / {}", character, c.name);
				c.description = str("description");
				if (const std::string d = str("difficulty"); !d.empty())
					c.difficulty = std::clamp(StringUtil::FromChars<int>(d).value_or(0), 0, 5);
				if (!ch.is_map() || !ch.has_child("steps") || !ch["steps"].is_seq())
				{
					problem(where, "expected 'steps:' with a list of steps");
					continue;
				}
				bool ok = true;
				int step_no = 0;
				for (const ryml::ConstNodeRef st : ch["steps"].children())
				{
					step_no++;
					Step step;
					auto field = [&](const char* key) {
						if (!st.is_map() || !st.has_child(ryml::to_csubstr(key)) || !st[ryml::to_csubstr(key)].has_val())
							return std::string();
						const ryml::csubstr v = st[ryml::to_csubstr(key)].val();
						return std::string(v.str, v.len);
					};
					step.input = field("input");
					Notation n;
					if (!ParseInput(step.input, &n))
					{
						problem(where, fmt::format("step {}: input '{}' is not numpad notation like 5M, 2H, 236L or j.H",
										   step_no, step.input));
						ok = false;
						break;
					}
					if (const std::string id = field("id"); !id.empty())
					{
						const std::optional<u32> v = StringUtil::FromChars<u32>(id);
						if (!v.has_value() || *v == 0 || *v > 0xffff)
						{
							problem(where, fmt::format("step {}: id '{}' is not a move ID", step_no, id));
							ok = false;
							break;
						}
						step.id = *v;
					}
					else
					{
						const std::string key = fmt::format("{}{}{}", n.jump ? "j." : "",
							n.directions.empty() ? std::string("5") : n.directions, n.button);
						for (const auto& k : s_known_ids)
						{
							if (key == k.input)
								step.id = k.id;
						}
						if (step.id == 0)
						{
							problem(where, fmt::format("step {}: '{}' needs an id (move ID; record the combo to get it)",
											   step_no, step.input));
							ok = false;
							break;
						}
					}
					c.steps.push_back(std::move(step));
				}
				if (!ok)
					continue;
				if (c.steps.empty() || c.steps.size() > MAX_STEPS)
				{
					problem(where, fmt::format("a challenge has 1 to {} steps", MAX_STEPS));
					continue;
				}
				result.push_back(std::move(c));
			}
		}
	}
	return result;
}

std::string Challenges::BootScript(const std::string& character)
{
	const Character* chr = nullptr;
	for (const Character& c : s_characters)
	{
		if (character == c.name)
			chr = &c;
	}
	if (!chr)
		return {};
	// Main menu -> MISSION (7 down) -> character select with the cursor on Saber.
	std::string s = BootShortcut::MenuScript(7);
	if (chr->row == 1)
		s += " DOWN w40";
	int presses = static_cast<int>(chr->col) - 3;
	if (chr->row == 0 && presses > 0)
		presses--; // the cursor skips "random" (top row, column 4)
	for (int i = 0; i < std::abs(presses); i++)
		s += (presses > 0) ? " RIGHT w40" : " LEFT w40";
	// Character and colour: the mission select screen, where challenge mode takes over.
	s += " CIRCLE w100 CIRCLE w400";
	return s;
}

void Challenges::SetMode(std::vector<Challenge> all, const Challenge& start)
{
	std::unique_lock lock(s_mutex);
	s_all = std::move(all);
	s_start_name = start.name;
	s_start_character = start.character;
	s_list_character = 0;
	s_list.clear();
	s_cursor = 0;
	s_mode = true;
	s_pending_set = false;
	s_installed = false;
}

void Challenges::ClearMode()
{
	std::unique_lock lock(s_mutex);
	s_mode = false;
	s_all.clear();
	s_list.clear();
	s_on_select = false;
}

bool Challenges::OwnsInput()
{
	return s_injecting;
}

void Challenges::OnInputPolled()
{
	bool mode;
	{
		std::unique_lock lock(s_mutex);
		mode = s_mode;
	}
	const bool on_select = mode && memRead32(GAME_MODE) == 8 && memRead32(SCENE) == 14;
	if (!on_select && s_sequence < 0)
	{
		{
			std::unique_lock lock(s_mutex);
			s_on_select = false;
		}
		if (s_injecting)
		{
			Rollback::EndInputInjection();
			s_injecting = false;
		}
		return;
	}
	if (!s_injecting)
	{
		Error error;
		if (!Rollback::BeginInputInjection(&error, false))
			return;
		s_injecting = true;
		s_prev_pressed = 0xffff; // ignore buttons held while the screen appears
	}

	// The start sequence: the game's list never moved, so "Combination 1" is one entry up.
	if (s_sequence >= 0)
	{
		Rollback::PadInput in{};
		if (s_sequence < 4)
			in.buttons = static_cast<u16>(~(1u << 12)); // UP
		else if (s_sequence >= 34 && s_sequence < 38)
			in.buttons = static_cast<u16>(~(1u << 5)); // CIRCLE
		Rollback::SetInput(0, in);
		Rollback::SetInput(1, Rollback::PadInput{});
		if (++s_sequence >= 40)
			s_sequence = -1;
		return;
	}

	// Challenges of the character on screen.
	const u32 chr_id = memRead32(CHARACTER);
	std::optional<Challenge> chosen;
	bool up = false, down = false, start = false;
	const Rollback::PadInput real = Rollback::CaptureLocalInput(0);
	const u16 pressed = static_cast<u16>(~real.buttons);
	const u16 edge = static_cast<u16>(pressed & ~s_prev_pressed);
	s_prev_pressed = pressed;
	up = (edge & (1u << 12)) != 0;
	down = (edge & (1u << 14)) != 0;
	start = (edge & (1u << 5)) != 0;
	{
		std::unique_lock lock(s_mutex);
		s_on_select = true;
		if (chr_id != s_list_character)
		{
			s_list_character = chr_id;
			s_list.clear();
			s_cursor = 0;
			std::string name;
			for (const Character& c : s_characters)
			{
				if (c.id == chr_id)
					name = c.name;
			}
			for (size_t i = 0; i < s_all.size(); i++)
			{
				if (s_all[i].character == name)
				{
					if (name == s_start_character && s_all[i].name == s_start_name)
						s_cursor = s_list.size();
					s_list.push_back(i);
				}
			}
			s_start_name.clear();
		}
		const size_t n = s_list.size();
		if (n > 0)
		{
			if (up)
				s_cursor = (s_cursor + n - 1) % n;
			if (down)
				s_cursor = (s_cursor + 1) % n;
			if (start)
				chosen = s_all[s_list[s_cursor]];
		}
	}
	if (chosen.has_value())
	{
		SetPending(*chosen);
		if (Install())
			s_sequence = 0;
	}

	// The game sees everything except the list controls (and no character change with left/right).
	Rollback::PadInput filtered = real;
	filtered.buttons |= static_cast<u16>((1u << 12) | (1u << 13) | (1u << 14) | (1u << 15) | (1u << 5));
	filtered.lx = filtered.ly = Pad::ANALOG_NEUTRAL_POSITION;
	Rollback::SetInput(0, filtered);
	Rollback::SetInput(1, Rollback::PadInput{});
}

void Challenges::SetPending(const Challenge& challenge)
{
	std::unique_lock lock(s_mutex);
	s_pending = challenge;
	s_pending_set = true;
}

void Challenges::ClearPending()
{
	std::unique_lock lock(s_mutex);
	s_pending_set = false;
	s_installed = false;
}

bool Challenges::Install()
{
	std::vector<u32> ids;
	{
		std::unique_lock lock(s_mutex);
		if (!s_pending_set)
		{
			Console.Error("Challenge: no challenge chosen.");
			return false;
		}
		for (const Step& st : s_pending.steps)
			ids.push_back(st.id);
	}
	// Only patch the game we know: the setter must be the original (or already patched by us).
	const u32 w0 = memRead32(SETTER);
	const u32 w1 = memRead32(SETTER + 4);
	const bool original = (w0 == SETTER_ORIGINAL[0] && w1 == SETTER_ORIGINAL[1]);
	const bool patched = (w0 == SETTER_PATCH[0] && w1 == SETTER_PATCH[1]);
	if (!original && !patched)
	{
		Console.Error(fmt::format("Challenge: unexpected game code at {:08x} ({:08x}), not Fate/unlimited codes SLPM-55108?", SETTER, w0));
		return false;
	}
	for (size_t i = 0; i < std::size(STUB_CODE); i++)
		memWrite32(STUB + static_cast<u32>(i) * 4, STUB_CODE[i]);
	for (size_t i = 0; i < MAX_STEPS; i++)
		memWrite32(STEPS + static_cast<u32>(i) * 4, (i < ids.size()) ? ids[i] : 0);
	memWrite32(FLAG, 1);
	memWrite32(SETTER, SETTER_PATCH[0]);
	memWrite32(SETTER + 4, SETTER_PATCH[1]);
	{
		std::unique_lock lock(s_mutex);
		s_installed = true;
	}
	Console.WriteLn(fmt::format("Challenge: installed ({} steps).", ids.size()));
	return true;
}

void Challenges::OnShutdown()
{
	ClearPending();
	ClearMode();
	if (s_injecting)
	{
		Rollback::EndInputInjection();
		s_injecting = false;
	}
	s_sequence = -1;
}

// ---- Combo bar ----

namespace Challenges
{
	static void DrawArrow(ImDrawList* dl, ImVec2 c, float size, char dir, ImU32 col)
	{
		// Direction from the numpad digit (y grows downwards).
		static constexpr float dx[] = {0, -1, 0, 1, -1, 0, 1, -1, 0, 1};
		static constexpr float dy[] = {0, 1, 1, 1, 0, 0, 0, -1, -1, -1};
		const int d = dir - '0';
		float vx = dx[d], vy = dy[d];
		const float len = std::sqrt(vx * vx + vy * vy);
		if (len == 0.0f)
			return;
		vx /= len;
		vy /= len;
		const float px = -vy, py = vx; // perpendicular
		const float h = size * 0.5f;
		const ImVec2 tip(c.x + vx * h, c.y + vy * h);
		const ImVec2 base(c.x - vx * h * 0.05f, c.y - vy * h * 0.05f);
		dl->AddTriangleFilled(tip, ImVec2(base.x + px * h * 0.8f, base.y + py * h * 0.8f),
			ImVec2(base.x - px * h * 0.8f, base.y - py * h * 0.8f), col);
		const ImVec2 tail(c.x - vx * h, c.y - vy * h);
		const float w = h * 0.32f;
		dl->AddQuadFilled(ImVec2(base.x + px * w, base.y + py * w), ImVec2(tail.x + px * w, tail.y + py * w),
			ImVec2(tail.x - px * w, tail.y - py * w), ImVec2(base.x - px * w, base.y - py * w), col);
	}

	static ImU32 Dim(ImU32 col, bool dim)
	{
		if (!dim)
			return col;
		const ImVec4 v = ImGui::ColorConvertU32ToFloat4(col);
		return ImGui::ColorConvertFloat4ToU32(ImVec4(v.x * 0.35f, v.y * 0.35f, v.z * 0.35f, v.w));
	}
} // namespace Challenges

namespace Challenges
{
	/// Draws a combo (steps as icons) from x, vertically centred on cy; returns the x after it.
	static float DrawCombo(ImDrawList* dl, float x, float cy, float cell, const std::vector<Step>& steps, u32 progress, bool all_dim)
	{
		ImFont* kanji = ImGuiManager::GetChallengeFont();
		static constexpr ImU32 tile = IM_COL32(110, 110, 118, 255);
		static constexpr ImU32 arrow = IM_COL32(190, 150, 255, 255);
		const float gap = cell * 0.12f;
		for (size_t i = 0; i < steps.size(); i++)
		{
			Notation n;
			if (!ParseInput(steps[i].input, &n))
				continue;
			const bool dim = all_dim || i < progress;
			if (i > 0)
			{
				const float s = cell * 0.30f, cx = x + cell * 0.18f;
				dl->AddTriangleFilled(ImVec2(cx - s * 0.5f, cy - s), ImVec2(cx + s * 0.5f, cy), ImVec2(cx - s * 0.5f, cy + s), Dim(tile, dim));
				x += cell * 0.45f;
			}
			if (n.jump)
			{
				dl->AddRectFilled(ImVec2(x, cy - cell * 0.42f), ImVec2(x + cell * 0.7f, cy + cell * 0.42f), Dim(tile, dim), cell * 0.12f);
				DrawArrow(dl, ImVec2(x + cell * 0.35f, cy), cell * 0.62f, '8', Dim(IM_COL32(255, 210, 90, 255), dim));
				x += cell * 0.7f + gap;
			}
			for (const char d : n.directions)
			{
				dl->AddRectFilled(ImVec2(x, cy - cell * 0.42f), ImVec2(x + cell * 0.82f, cy + cell * 0.42f), Dim(tile, dim), cell * 0.12f);
				DrawArrow(dl, ImVec2(x + cell * 0.41f, cy), cell * 0.66f, d, Dim(arrow, dim));
				x += cell * 0.82f + gap;
			}
			// Button: coloured disc with the game's kanji (weak / medium / strong).
			const ImU32 disc = (n.button == 'L') ? IM_COL32(230, 190, 40, 255) :
			                   (n.button == 'M') ? IM_COL32(40, 170, 70, 255) : IM_COL32(50, 110, 230, 255);
			const ImVec2 c(x + cell * 0.5f, cy);
			dl->AddCircleFilled(c, cell * 0.5f, Dim(disc, dim));
			dl->AddCircle(c, cell * 0.5f, Dim(IM_COL32(255, 255, 255, 200), dim), 0, cell * 0.06f);
			const char* label = (n.button == 'L') ? (kanji ? "\xE5\xBC\xB1" : "L") :
			                    (n.button == 'M') ? (kanji ? "\xE4\xB8\xAD" : "M") : (kanji ? "\xE5\xBC\xB7" : "H");
			ImFont* font = kanji ? kanji : ImGui::GetFont();
			const float fs = cell * 0.72f;
			const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, label);
			dl->AddText(font, fs, ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f), Dim(IM_COL32(255, 255, 255, 255), dim), label);
			x += cell + gap;
		}
		return x;
	}

	/// Mission select screen in challenge mode: covers the game's mission list and description with the
	/// challenges of the character on screen.
	static void DrawSelectPanel(float x0, float y0, float w, float h)
	{
		std::vector<Challenge> list;
		size_t cursor = 0;
		{
			std::unique_lock lock(s_mutex);
			for (const size_t i : s_list)
				list.push_back(s_all[i]);
			cursor = s_cursor;
		}
		ImDrawList* dl = ImGui::GetBackgroundDrawList();
		ImFont* font = ImGui::GetFont();
		auto X = [&](float px) { return x0 + w * (px / 827.0f); };
		auto Y = [&](float py) { return y0 + h * (py / 620.0f); };
		auto text = [&](float px, float py, float size_px, ImU32 col, const std::string& t) {
			dl->AddText(font, h * (size_px / 620.0f), ImVec2(X(px), Y(py)), col, t.c_str());
		};
		static constexpr ImU32 gold = IM_COL32(200, 162, 74, 255);
		static constexpr ImU32 cream = IM_COL32(243, 231, 196, 255);
		static constexpr ImU32 grey = IM_COL32(169, 159, 147, 255);

		// Mission list: previous, current (highlighted), next.
		dl->AddRectFilled(ImVec2(X(215), Y(160)), ImVec2(X(655), Y(312)), IM_COL32(8, 6, 12, 255), h * 0.01f);
		dl->AddRect(ImVec2(X(215), Y(160)), ImVec2(X(655), Y(312)), IM_COL32(200, 162, 74, 120), h * 0.01f);
		if (list.empty())
		{
			text(235, 220, 24, cream, "No challenges for this character");
			text(235, 255, 16, grey, "Add some in the challenges folder (see default.yaml).");
		}
		else
		{
			const size_t n = list.size();
			const std::string header = fmt::format("CHALLENGE {} / {}", cursor + 1, n);
			text(235, 168, 16, gold, header);
			if (n > 1)
				text(250, 194, 18, grey, list[(cursor + n - 1) % n].name);
			dl->AddRectFilled(ImVec2(X(225), Y(222)), ImVec2(X(645), Y(258)),
				IM_COL32(200, 16, 46, 200), h * 0.006f);
			text(245, 226, 26, IM_COL32(255, 255, 255, 255), list[cursor].name);
			if (n > 2)
				text(250, 268, 18, grey, list[(cursor + 1) % n].name);
		}

		// Description box: difficulty, description, combo, controls.
		dl->AddRectFilled(ImVec2(X(40), Y(392)), ImVec2(X(640), Y(566)), IM_COL32(8, 6, 12, 255), h * 0.01f);
		dl->AddRect(ImVec2(X(40), Y(392)), ImVec2(X(640), Y(566)), IM_COL32(200, 162, 74, 120), h * 0.01f);
		if (!list.empty())
		{
			const Challenge& c = list[cursor];
			std::string stars;
			for (int i = 0; i < 5; i++)
				stars += (i < c.difficulty) ? "\xE2\x98\x85" : "\xE2\x98\x86";
			text(56, 400, 18, gold, c.difficulty > 0 ? fmt::format("{}   {}", c.character, stars) : c.character);
			std::string desc = c.description.empty() ? std::string("Land the combo shown below.") : c.description;
			if (desc.size() > 70)
			{
				const size_t cut = desc.rfind(' ', 70);
				desc.insert(cut == std::string::npos ? 70 : cut, "\n");
			}
			text(56, 426, 17, cream, desc);
			DrawCombo(dl, X(56), Y(500), h * (30.0f / 620.0f), c.steps, 0, false);
		}
		text(56, 538, 14, grey, "UP / DOWN  choose      CIRCLE  start      CROSS  back");
	}
} // namespace Challenges

void Challenges::DrawOverlay()
{
	float x0, y0, x1, y1;
	GSGetLastDrawRect(&x0, &y0, &x1, &y1);
	const float w = x1 - x0, h = y1 - y0;
	if (w <= 0.0f || h <= 0.0f)
		return;

	bool on_select;
	Challenge ch;
	bool have_challenge;
	{
		std::unique_lock lock(s_mutex);
		on_select = s_mode && s_on_select;
		have_challenge = s_pending_set && s_installed;
		if (have_challenge)
			ch = s_pending;
	}
	if (on_select && ReadEE32(SCENE) == 14)
	{
		DrawSelectPanel(x0, y0, w, h);
		return;
	}
	if (!have_challenge)
		return;

	// Only while the challenge's mission runs and the game shows its own bar.
	// (At success the game clears the "fight runs" flag; the bar stays and says CLEAR.)
	const bool done = (ReadEE32(COND0) & 1) != 0;
	if (ReadEE32(GAME_MODE) != 8 || ReadEE32(SCENE) == 14 || ReadEE32(COND0_CHECK) != COMBINATION_CHECK ||
		(!(ReadEE32(GAME_FLAGS) & 0x10) && !done))
	{
		return;
	}
	const u32 progress = std::min<u32>(ReadEE32(PROGRESS), static_cast<u32>(ch.steps.size()));

	// The game's bar: a black band over the full width, rows 31-57 of a 620 line picture.
	const float top = y0 + h * (31.0f / 620.0f);
	const float bottom = y0 + h * (58.0f / 620.0f);
	const float bh = bottom - top;
	ImDrawList* dl = ImGui::GetBackgroundDrawList();
	dl->AddRectFilled(ImVec2(x0, top), ImVec2(x1, bottom), IM_COL32(0, 0, 0, 255));
	const float cy = top + bh * 0.5f;
	const float x = DrawCombo(dl, x0 + w * (12.0f / 827.0f), cy, bh * 0.86f, ch.steps, progress, done);

	// Challenge name at the right end of the band.
	ImFont* font = ImGui::GetFont();
	const float fs = bh * 0.55f;
	const std::string title = done ? fmt::format("{}  -  CLEAR", ch.name) : ch.name;
	const ImVec2 ts = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, title.c_str());
	const float tx = std::max(x + bh * 0.5f, x1 - ts.x - bh * 0.4f);
	dl->AddText(font, fs, ImVec2(tx, cy - ts.y * 0.5f), done ? IM_COL32(120, 230, 120, 255) : IM_COL32(200, 162, 74, 255),
		title.c_str());
}
